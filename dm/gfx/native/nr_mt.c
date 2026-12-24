// nr_mt.c: the submission's Vulkan commands recorded on worker threads (DM_NR_MT=<workers>, 1..8; unset or 0: off, everything recorded where it is made).
//
// Why: on the S25+ (Scarlet field, ~1375 draws and ~139 passes a frame) the replay thread took 40-60 ms a frame, and two thirds of it was the Adreno driver
// recording commands (48 %) and the allocator and locks it calls (~18 %); gr's own walk of the game's lists was ~31 %. Here the walk stays on the replay thread,
// and the driver's recording moves to workers, several command buffers at once.
//
// How: the submission's command buffer (g_nr_sub->cb) is a stand-in handle (VCB), never given to the driver. The nrv entries of every vkCmd* function, of
// vkBegin / vkEndCommandBuffer and of vkQueueSubmit are wrapped (nr_mt_install, at device creation): a call on VCB is written into a stream in memory, with
// every array and structure it points at copied; a call on any other command buffer goes to the driver as before. The stream is cut into chunks where a pass
// has ended (vkCmdEndRendering / vkCmdEndRenderPass) and the chunk holds enough work (DM_NR_MT_CUT, draws and dispatches, default 96); each chunk is handed to the
// workers as it closes, so they record while the walk goes on. At a cut g_nr_cbgen is bumped: what nr_exec.c / gr_vk.c knew was bound in the command buffer is
// forgotten, and set again in the next chunk (a new command buffer starts with nothing bound). vkEndCommandBuffer(VCB) closes the last chunk and waits for the
// workers; vkQueueSubmit puts the chunks' command buffers, in order, where VCB was.
//
// Each worker has a command pool per submission slot (nr_core.c's ring), reset by the worker itself the first time it records for a slot begun again
// (nr_mt_slot_begin: that slot's last submission has finished by then), so no pool is ever touched by two threads.
#include "nr.h"
#include "../../host/cpu_roles.h"   // (thread roles by the phone's cores)
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/prctl.h>

int g_nr_mt;                      // workers recording (0: off)
static nr_vkfn R;                 // the driver's functions, as loaded
static struct { int x; } g_vcb_obj;
#define VCB ((VkCommandBuffer)(void *)&g_vcb_obj)
VkCommandBuffer nr_mt_vcb(void) { return g_nr_mt ? VCB : VK_NULL_HANDLE; }

// ---------- The stream: records in blocks that never move (pointers inside a record point into the record itself) ----------
enum { BLK = 256 << 10, MAXW = 8, MAXSLOT = 8 };
typedef struct blk { struct blk *next; size_t used, cap; uint8_t d[]; } blk;
typedef struct chunk { blk *first, *cur; uint32_t weight, nops, idx; int slot; VkCommandBuffer real; atomic_int done; struct chunk *next, *qnext; } chunk;
typedef struct { uint16_t op; uint16_t pad; uint32_t size; } hdr;   // size: the whole record, header included, a multiple of 16
#define A16(n) (((size_t)(n) + 15) & ~(size_t)15)

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_wcv = PTHREAD_COND_INITIALIZER, g_dcv = PTHREAD_COND_INITIALIZER;
static blk *g_free_blk; static chunk *g_free_chunk;      // (under g_mu)
static chunk *g_qh, *g_qt;                               // chunks waiting for a worker (under g_mu)
static chunk *g_cur, *g_head, *g_tail;                   // the stream being recorded (replay thread only)
static chunk *g_closed; static int g_nclosed;            // the stream vkEndCommandBuffer(VCB) closed, for vkQueueSubmit
static int g_slot = -1; static atomic_uint g_slot_epoch[MAXSLOT];
static uint32_t g_cut = 96; static uint64_t g_nchunks, g_nrec, g_waits_ns, g_stolen;

static blk *blk_get(size_t need) {
    size_t cap = need > BLK ? need : BLK; blk *b = NULL;
    if (cap == BLK) { pthread_mutex_lock(&g_mu); b = g_free_blk; if (b) g_free_blk = b->next; pthread_mutex_unlock(&g_mu); }
    if (!b) { b = malloc(sizeof *b + cap); if (!b) return NULL; b->cap = cap; }
    b->next = NULL; b->used = 0; return b;
}
static void blk_put_list(blk *b) {
    while (b) { blk *n = b->next; if (b->cap == BLK) { pthread_mutex_lock(&g_mu); b->next = g_free_blk; g_free_blk = b; pthread_mutex_unlock(&g_mu); } else free(b); b = n; }
}
static chunk *chunk_new(void) {
    pthread_mutex_lock(&g_mu); chunk *c = g_free_chunk; if (c) g_free_chunk = c->next; pthread_mutex_unlock(&g_mu);
    if (!c) c = malloc(sizeof *c);
    memset(c, 0, sizeof *c); atomic_store(&c->done, 0); c->slot = g_slot; return c;
}
static uint8_t *g_rp;   // the record being written: where its next copied array goes
static void *rec(int op, size_t fixed, size_t extra) {
    if (!g_cur) { g_cur = chunk_new(); g_head = g_tail = g_cur; }
    size_t n = A16(sizeof(hdr)) + A16(fixed) + extra;
    blk *b = g_cur->cur;
    if (!b || b->used + n > b->cap) { blk *nb = blk_get(n); if (!nb) return NULL; if (b) b->next = nb; else g_cur->first = nb; g_cur->cur = b = nb; }
    hdr *h = (hdr *)(b->d + b->used); h->op = (uint16_t)op; h->size = (uint32_t)n; b->used += n; g_cur->nops++; g_nrec++;
    uint8_t *p = (uint8_t *)h + A16(sizeof(hdr)); g_rp = p + A16(fixed); memset(p, 0, fixed); return p;
}
static void *dupx(const void *src, size_t n) { if (!src || !n) return NULL; void *p = g_rp; memcpy(p, src, n); g_rp += A16(n); return p; }

// ---------- The workers ----------
typedef struct { VkCommandPool pool; uint32_t epoch; VkCommandBuffer *cbs; int n, cap, used; } wpool;
static wpool g_wp[MAXW + 1][MAXSLOT];   // (index MAXW: the replay thread's own, for the chunks it records while waiting at a submission's end)
static void replay(VkCommandBuffer cb, chunk *c);
static PFN_vkCmdSetFragmentShadingRateKHR g_fsr_real; static void fsr_set(VkCommandBuffer cb, uint32_t px);   // (the shading rate: below, by replay)
static VkCommandBuffer wcb_get(int w, int slot) {
    wpool *p = &g_wp[w][slot]; uint32_t ep = atomic_load(&g_slot_epoch[slot]);
    if (!p->pool) { VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = N.qf };
        if (R.vkCreateCommandPool(N.dev, &pi, NULL, &p->pool)) return VK_NULL_HANDLE; p->epoch = ep; }
    if (p->epoch != ep) { R.vkResetCommandPool(N.dev, p->pool, 0); p->used = 0; p->epoch = ep; }
    if (p->used < p->n) return p->cbs[p->used++];
    if (p->n == p->cap) { int nc = p->cap ? 2 * p->cap : 16; VkCommandBuffer *x = realloc(p->cbs, (size_t)nc * sizeof *x); if (!x) return VK_NULL_HANDLE; p->cbs = x; p->cap = nc; }
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = p->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb; if (R.vkAllocateCommandBuffers(N.dev, &ai, &cb)) return VK_NULL_HANDLE;
    p->cbs[p->n++] = cb; p->used++; return cb;
}
static void record(int w, chunk *c) {   // (a chunk taken off the queue: into a command buffer of w's pool for its slot)
    VkCommandBuffer cb = c->slot >= 0 ? wcb_get(w, c->slot) : VK_NULL_HANDLE;
    if (cb) { VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        R.vkBeginCommandBuffer(cb, &bi); if (g_fsr_real) fsr_set(cb, 1); replay(cb, c); R.vkEndCommandBuffer(cb); }
    else NRED_ONCE(300, "DM_NR_MT: a worker had no command buffer: a chunk of the frame's commands left out");
    blk_put_list(c->first); c->first = c->cur = NULL; c->real = cb;
    pthread_mutex_lock(&g_mu); atomic_store(&c->done, 1); pthread_cond_broadcast(&g_dcv); pthread_mutex_unlock(&g_mu);
}
static chunk *take_locked(void) { chunk *c = g_qh; if (c) { g_qh = c->qnext; if (!g_qh) g_qt = NULL; } return c; }   // (under g_mu)
static void *worker(void *arg) {
    int w = (int)(intptr_t)arg;
    // named, and at the presenting thread's priority (android_main.c front_frame_work: nice -10): it waits for the workers at each submission end, so a worker
    //   behind the game's threads is a late frame (S25+ 12-06, Shield at nice 0: 743 uneven frame intervals in 10 windows against 142 without the workers).
    //   DM_NR_MT_NICE=<n> sets another (0: leave it); a refused one (a PC without the right) changes nothing
    { char nm[16]; snprintf(nm, sizeof nm, "dm-nrmt%d", w); prctl(PR_SET_NAME, nm, 0, 0, 0);
      const char *e = getenv("DM_NR_MT_NICE"); int nice = e ? atoi(e) : -10; if (nice) setpriority(PRIO_PROCESS, (id_t)gettid(), nice); DM_CPU_ROLE(DM_ROLE_WORKER, 0); }
    for (;;) {
        pthread_mutex_lock(&g_mu); while (!g_qh) pthread_cond_wait(&g_wcv, &g_mu);
        chunk *c = take_locked(); pthread_mutex_unlock(&g_mu);
        record(w, c);
    }
    return NULL;
}
static void chunk_send(chunk *c) {
    if (!c) return; c->idx = (uint32_t)g_nchunks++;
    pthread_mutex_lock(&g_mu); c->qnext = NULL; if (g_qt) g_qt->qnext = c; else g_qh = c; g_qt = c; pthread_cond_signal(&g_wcv);
    static int sy = -1; if (sy < 0) sy = getenv("DM_NR_MT_SYNC") != NULL;   // (diagnosis: each chunk recorded before the walk goes on)
    if (sy) while (!atomic_load(&c->done)) pthread_cond_wait(&g_dcv, &g_mu);
    pthread_mutex_unlock(&g_mu);
}
static void cut(void) {   // (outside any pass: the chunk so far to the workers, the next one begun)
    if (!g_cur || !g_cur->nops) return;
    { static long mx = -2, n; if (mx == -2) { const char *e = getenv("DM_NR_MT_CUTMAX"); mx = e ? atol(e) : -1; } if (mx >= 0 && n++ >= mx) return; }   // (diagnosis: only the first N cuts)
    { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_MT_LOG") != NULL; if (lg) NLOG("DM_NR_MT: cut after %u records (weight %u), chunk %llu", g_cur->nops, g_cur->weight, (unsigned long long)g_nchunks); }
    chunk_send(g_cur); chunk *n = chunk_new(); g_tail->next = n; g_tail = g_cur = n;
    g_nr_cbgen++;
}
void nr_mt_slot_begin(int slot) { if (slot >= 0 && slot < MAXSLOT) { g_slot = slot; atomic_fetch_add(&g_slot_epoch[slot], 1); } }

// ---------- Wrappers: a record per call on VCB ----------
enum { O_RQP = 1, O_TS, O_BR, O_ER, O_PC, O_BP, O_BDS, O_BIB, O_BVB, O_D, O_DI, O_DIN, O_DIIN, O_DINC, O_DIINC, O_DS, O_DSIN, O_PB, O_CB, O_CBI, O_CI, O_CIB,
       O_BLIT, O_RES, O_FILL, O_UPD, O_CLA, O_CCI, O_CDS, O_VP, O_SC, O_DB, O_BC, O_SCM, O_SWM, O_SR, O_BRP, O_ERP, O_PDS, O_EXE, O_FSR };
#define PASS(fn, ...) do { if (cb != VCB) { R.fn(cb, __VA_ARGS__); return; } } while (0)
#define PASS0(fn) do { if (cb != VCB) { R.fn(cb); return; } } while (0)

typedef struct { VkQueryPool p; uint32_t a, n; } a_rqp;
static VKAPI_ATTR void VKAPI_CALL w_rqp(VkCommandBuffer cb, VkQueryPool p, uint32_t a, uint32_t n) { PASS(vkCmdResetQueryPool, p, a, n); a_rqp *x = rec(O_RQP, sizeof *x, 0); if (x) *x = (a_rqp){ p, a, n }; }
typedef struct { VkPipelineStageFlagBits s; VkQueryPool p; uint32_t q; } a_ts;
static VKAPI_ATTR void VKAPI_CALL w_ts(VkCommandBuffer cb, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q) { PASS(vkCmdWriteTimestamp, s, p, q); a_ts *x = rec(O_TS, sizeof *x, 0); if (x) *x = (a_ts){ s, p, q }; }
static size_t att_sz(const VkRenderingAttachmentInfo *a) { return a ? A16(sizeof *a) : 0; }
static VKAPI_ATTR void VKAPI_CALL w_br(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    if (cb != VCB) { R.vkCmdBeginRendering(cb, ri); return; }
    if (ri->pNext) NRED_ONCE(301, "DM_NR_MT: vkCmdBeginRendering with a pNext chain: not copied");
    size_t ex = A16(sizeof(VkRenderingAttachmentInfo) * ri->colorAttachmentCount) + att_sz(ri->pDepthAttachment) + att_sz(ri->pStencilAttachment);
    VkRenderingInfo *x = rec(O_BR, sizeof *x, ex); if (!x) return;
    *x = *ri; x->pNext = NULL;
    x->pColorAttachments = dupx(ri->pColorAttachments, sizeof(VkRenderingAttachmentInfo) * ri->colorAttachmentCount);
    x->pDepthAttachment = dupx(ri->pDepthAttachment, ri->pDepthAttachment ? sizeof *ri->pDepthAttachment : 0);
    x->pStencilAttachment = dupx(ri->pStencilAttachment, ri->pStencilAttachment ? sizeof *ri->pStencilAttachment : 0);
}
static VKAPI_ATTR void VKAPI_CALL w_er(VkCommandBuffer cb) { PASS0(vkCmdEndRendering); rec(O_ER, 0, 0); if (g_cur->weight >= g_cut) cut(); }
typedef struct { VkPipelineLayout l; VkShaderStageFlags s; uint32_t o, n; const void *d; } a_pc;
static VKAPI_ATTR void VKAPI_CALL w_pc(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags s, uint32_t o, uint32_t n, const void *d) {
    PASS(vkCmdPushConstants, l, s, o, n, d); a_pc *x = rec(O_PC, sizeof *x, A16(n)); if (!x) return; *x = (a_pc){ l, s, o, n, NULL }; x->d = dupx(d, n); }
typedef struct { VkPipelineBindPoint bp; VkPipeline p; } a_bp;
static VKAPI_ATTR void VKAPI_CALL w_bp(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) { PASS(vkCmdBindPipeline, bp, p); a_bp *x = rec(O_BP, sizeof *x, 0); if (x) *x = (a_bp){ bp, p }; }
typedef struct { VkPipelineBindPoint bp; VkPipelineLayout l; uint32_t first, n, nd; const VkDescriptorSet *s; const uint32_t *d; } a_bds;
static VKAPI_ATTR void VKAPI_CALL w_bds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s, uint32_t nd, const uint32_t *d) {
    PASS(vkCmdBindDescriptorSets, bp, l, first, n, s, nd, d);
    a_bds *x = rec(O_BDS, sizeof *x, A16(n * sizeof *s) + A16(nd * sizeof *d)); if (!x) return;
    *x = (a_bds){ bp, l, first, n, nd, NULL, NULL }; x->s = dupx(s, n * sizeof *s); x->d = dupx(d, nd * sizeof *d); }
typedef struct { VkBuffer b; VkDeviceSize o; VkIndexType t; } a_bib;
static VKAPI_ATTR void VKAPI_CALL w_bib(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) { PASS(vkCmdBindIndexBuffer, b, o, t); a_bib *x = rec(O_BIB, sizeof *x, 0); if (x) *x = (a_bib){ b, o, t }; }
typedef struct { uint32_t first, n; const VkBuffer *b; const VkDeviceSize *o; } a_bvb;
static VKAPI_ATTR void VKAPI_CALL w_bvb(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o) {
    PASS(vkCmdBindVertexBuffers, first, n, b, o); a_bvb *x = rec(O_BVB, sizeof *x, A16(n * sizeof *b) + A16(n * sizeof *o)); if (!x) return;
    *x = (a_bvb){ first, n, NULL, NULL }; x->b = dupx(b, n * sizeof *b); x->o = dupx(o, n * sizeof *o); }
typedef struct { uint32_t a, b, c, d; } a_d;
static VKAPI_ATTR void VKAPI_CALL w_d(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { PASS(vkCmdDraw, a, b, c, d); a_d *x = rec(O_D, sizeof *x, 0); if (x) { *x = (a_d){ a, b, c, d }; g_cur->weight++; } }
typedef struct { uint32_t a, b, c; int32_t d; uint32_t e; } a_di;
static VKAPI_ATTR void VKAPI_CALL w_di(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) { PASS(vkCmdDrawIndexed, a, b, c, d, e); a_di *x = rec(O_DI, sizeof *x, 0); if (x) { *x = (a_di){ a, b, c, d, e }; g_cur->weight++; } }
typedef struct { VkBuffer b; VkDeviceSize o; uint32_t n, s; } a_din;
static VKAPI_ATTR void VKAPI_CALL w_din(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { PASS(vkCmdDrawIndirect, b, o, n, s); a_din *x = rec(O_DIN, sizeof *x, 0); if (x) { *x = (a_din){ b, o, n, s }; g_cur->weight++; } }
static VKAPI_ATTR void VKAPI_CALL w_diin(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { PASS(vkCmdDrawIndexedIndirect, b, o, n, s); a_din *x = rec(O_DIIN, sizeof *x, 0); if (x) { *x = (a_din){ b, o, n, s }; g_cur->weight++; } }
typedef struct { VkBuffer b; VkDeviceSize o; VkBuffer cbuf; VkDeviceSize co; uint32_t m, s; } a_dinc;
static VKAPI_ATTR void VKAPI_CALL w_dinc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t m, uint32_t s) { PASS(vkCmdDrawIndirectCount, b, o, cbuf, co, m, s); a_dinc *x = rec(O_DINC, sizeof *x, 0); if (x) { *x = (a_dinc){ b, o, cbuf, co, m, s }; g_cur->weight++; } }
static VKAPI_ATTR void VKAPI_CALL w_diinc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t m, uint32_t s) { PASS(vkCmdDrawIndexedIndirectCount, b, o, cbuf, co, m, s); a_dinc *x = rec(O_DIINC, sizeof *x, 0); if (x) { *x = (a_dinc){ b, o, cbuf, co, m, s }; g_cur->weight++; } }
typedef struct { uint32_t x, y, z; } a_ds;
static VKAPI_ATTR void VKAPI_CALL w_ds(VkCommandBuffer cb, uint32_t gx, uint32_t gy, uint32_t gz) { PASS(vkCmdDispatch, gx, gy, gz); a_ds *x = rec(O_DS, sizeof *x, 0); if (x) { *x = (a_ds){ gx, gy, gz }; g_cur->weight++; } }
typedef struct { VkBuffer b; VkDeviceSize o; } a_dsin;
static VKAPI_ATTR void VKAPI_CALL w_dsin(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o) { PASS(vkCmdDispatchIndirect, b, o); a_dsin *x = rec(O_DSIN, sizeof *x, 0); if (x) { *x = (a_dsin){ b, o }; g_cur->weight++; } }
typedef struct { VkPipelineStageFlags s, d; VkDependencyFlags f; uint32_t nm, nb, ni; const VkMemoryBarrier *m; const VkBufferMemoryBarrier *b; const VkImageMemoryBarrier *i; } a_pb;
static VKAPI_ATTR void VKAPI_CALL w_pb(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) {
    PASS(vkCmdPipelineBarrier, s, d, f, nm, m, nb, b, ni, i);
    a_pb *x = rec(O_PB, sizeof *x, A16(nm * sizeof *m) + A16(nb * sizeof *b) + A16(ni * sizeof *i)); if (!x) return;
    *x = (a_pb){ s, d, f, nm, nb, ni, NULL, NULL, NULL }; x->m = dupx(m, nm * sizeof *m); x->b = dupx(b, nb * sizeof *b); x->i = dupx(i, ni * sizeof *i); }
typedef struct { VkBuffer s, d; uint32_t n; const VkBufferCopy *r; } a_cb;
static VKAPI_ATTR void VKAPI_CALL w_cb(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) {
    PASS(vkCmdCopyBuffer, s, d, n, r); a_cb *x = rec(O_CB, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_cb){ s, d, n, NULL }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
typedef struct { VkBuffer b; VkImage i; VkImageLayout l; uint32_t n; const VkBufferImageCopy *r; } a_cbi;
static VKAPI_ATTR void VKAPI_CALL w_cbi(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    PASS(vkCmdCopyBufferToImage, b, i, l, n, r); a_cbi *x = rec(O_CBI, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_cbi){ b, i, l, n, NULL }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
static VKAPI_ATTR void VKAPI_CALL w_cib(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) {
    PASS(vkCmdCopyImageToBuffer, i, l, b, n, r); a_cbi *x = rec(O_CIB, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_cbi){ b, i, l, n, NULL }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
typedef struct { VkImage s; VkImageLayout sl; VkImage d; VkImageLayout dl; uint32_t n; const void *r; VkFilter f; } a_ci;
static VKAPI_ATTR void VKAPI_CALL w_ci(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    PASS(vkCmdCopyImage, s, sl, d, dl, n, r); a_ci *x = rec(O_CI, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_ci){ s, sl, d, dl, n, NULL, 0 }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
static VKAPI_ATTR void VKAPI_CALL w_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) {
    PASS(vkCmdBlitImage, s, sl, d, dl, n, r, f); a_ci *x = rec(O_BLIT, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_ci){ s, sl, d, dl, n, NULL, f }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
static VKAPI_ATTR void VKAPI_CALL w_res(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r) {
    PASS(vkCmdResolveImage, s, sl, d, dl, n, r); a_ci *x = rec(O_RES, sizeof *x, A16(n * sizeof *r)); if (!x) return; *x = (a_ci){ s, sl, d, dl, n, NULL, 0 }; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
typedef struct { VkBuffer b; VkDeviceSize o, n; uint32_t v; const void *d; } a_fill;
static VKAPI_ATTR void VKAPI_CALL w_fill(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t v) { PASS(vkCmdFillBuffer, b, o, n, v); a_fill *x = rec(O_FILL, sizeof *x, 0); if (x) { *x = (a_fill){ b, o, n, v, NULL }; g_cur->weight++; } }
static VKAPI_ATTR void VKAPI_CALL w_upd(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, const void *d) {
    PASS(vkCmdUpdateBuffer, b, o, n, d); a_fill *x = rec(O_UPD, sizeof *x, A16(n)); if (!x) return; *x = (a_fill){ b, o, n, 0, NULL }; x->d = dupx(d, (size_t)n); g_cur->weight++; }
typedef struct { uint32_t na, nr; const VkClearAttachment *a; const VkClearRect *r; } a_cla;
static VKAPI_ATTR void VKAPI_CALL w_cla(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r) {
    PASS(vkCmdClearAttachments, na, a, nr, r); a_cla *x = rec(O_CLA, sizeof *x, A16(na * sizeof *a) + A16(nr * sizeof *r)); if (!x) return;
    *x = (a_cla){ na, nr, NULL, NULL }; x->a = dupx(a, na * sizeof *a); x->r = dupx(r, nr * sizeof *r); g_cur->weight++; }
typedef struct { VkImage i; VkImageLayout l; VkClearValue v; uint32_t n; const VkImageSubresourceRange *r; } a_cci;
static VKAPI_ATTR void VKAPI_CALL w_cci(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) {
    PASS(vkCmdClearColorImage, i, l, v, n, r); a_cci *x = rec(O_CCI, sizeof *x, A16(n * sizeof *r)); if (!x) return;
    x->i = i; x->l = l; x->v.color = *v; x->n = n; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
static VKAPI_ATTR void VKAPI_CALL w_cds(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) {
    PASS(vkCmdClearDepthStencilImage, i, l, v, n, r); a_cci *x = rec(O_CDS, sizeof *x, A16(n * sizeof *r)); if (!x) return;
    x->i = i; x->l = l; x->v.depthStencil = *v; x->n = n; x->r = dupx(r, n * sizeof *r); g_cur->weight++; }
typedef struct { uint32_t first, n; const void *v; } a_vp;
static VKAPI_ATTR void VKAPI_CALL w_vp(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v) {
    PASS(vkCmdSetViewport, first, n, v); a_vp *x = rec(O_VP, sizeof *x, A16(n * sizeof *v)); if (!x) return; *x = (a_vp){ first, n, NULL }; x->v = dupx(v, n * sizeof *v); }
static VKAPI_ATTR void VKAPI_CALL w_sc(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *v) {
    PASS(vkCmdSetScissor, first, n, v); a_vp *x = rec(O_SC, sizeof *x, A16(n * sizeof *v)); if (!x) return; *x = (a_vp){ first, n, NULL }; x->v = dupx(v, n * sizeof *v); }
typedef struct { float f[4]; } a_f4;
static VKAPI_ATTR void VKAPI_CALL w_db(VkCommandBuffer cb, float a, float b, float c) { PASS(vkCmdSetDepthBias, a, b, c); a_f4 *x = rec(O_DB, sizeof *x, 0); if (x) *x = (a_f4){ { a, b, c, 0 } }; }
static VKAPI_ATTR void VKAPI_CALL w_bc(VkCommandBuffer cb, const float c[4]) { PASS(vkCmdSetBlendConstants, c); a_f4 *x = rec(O_BC, sizeof *x, 0); if (x) memcpy(x->f, c, 16); }
typedef struct { VkStencilFaceFlags f; uint32_t v; } a_st;
static VKAPI_ATTR void VKAPI_CALL w_scm(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { PASS(vkCmdSetStencilCompareMask, f, v); a_st *x = rec(O_SCM, sizeof *x, 0); if (x) *x = (a_st){ f, v }; }
static VKAPI_ATTR void VKAPI_CALL w_swm(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { PASS(vkCmdSetStencilWriteMask, f, v); a_st *x = rec(O_SWM, sizeof *x, 0); if (x) *x = (a_st){ f, v }; }
static VKAPI_ATTR void VKAPI_CALL w_sr(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { PASS(vkCmdSetStencilReference, f, v); a_st *x = rec(O_SR, sizeof *x, 0); if (x) *x = (a_st){ f, v }; }
typedef struct { VkRenderPassBeginInfo bi; VkRenderPassAttachmentBeginInfo ab; VkSubpassContents c; } a_brp;
static VKAPI_ATTR void VKAPI_CALL w_brp(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    if (cb != VCB) { R.vkCmdBeginRenderPass(cb, bi, c); return; }
    const VkRenderPassAttachmentBeginInfo *ab = NULL;
    for (const VkBaseInStructure *p = bi->pNext; p; p = p->pNext) { if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) ab = (const void *)p; else NRED_ONCE(302, "DM_NR_MT: vkCmdBeginRenderPass with an unknown pNext (%d): not copied", (int)p->sType); }
    size_t ex = A16(bi->clearValueCount * sizeof(VkClearValue)) + (ab ? A16(ab->attachmentCount * sizeof(VkImageView)) : 0);
    a_brp *x = rec(O_BRP, sizeof *x, ex); if (!x) return;
    x->bi = *bi; x->bi.pNext = NULL; x->c = c; x->bi.pClearValues = dupx(bi->pClearValues, bi->clearValueCount * sizeof(VkClearValue));
    if (ab) { x->ab = *ab; x->ab.pNext = NULL; x->ab.pAttachments = dupx(ab->pAttachments, ab->attachmentCount * sizeof(VkImageView)); x->bi.pNext = &x->ab; }
}
static VKAPI_ATTR void VKAPI_CALL w_erp(VkCommandBuffer cb) { PASS0(vkCmdEndRenderPass); rec(O_ERP, 0, 0); if (g_cur->weight >= g_cut) cut(); }
typedef struct { VkPipelineBindPoint bp; VkPipelineLayout l; uint32_t set, n; VkWriteDescriptorSet *w; } a_pds;
static int wtype(VkDescriptorType t) {   // 1: image infos, 2: buffer infos, 3: texel buffer views
    switch (t) { case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: return 1;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: return 2;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return 3; default: return 0; }
}
static size_t wsz(const VkWriteDescriptorSet *w) { int k = wtype(w->descriptorType); size_t c = w->descriptorCount;
    return A16(k == 1 ? c * sizeof(VkDescriptorImageInfo) : k == 2 ? c * sizeof(VkDescriptorBufferInfo) : k == 3 ? c * sizeof(VkBufferView) : 0); }
static VKAPI_ATTR void VKAPI_CALL w_pds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) {
    PASS(vkCmdPushDescriptorSetKHR, bp, l, set, n, w);
    size_t ex = A16(n * sizeof *w); for (uint32_t i = 0; i < n; i++) ex += wsz(&w[i]);
    a_pds *x = rec(O_PDS, sizeof *x, ex); if (!x) return;
    *x = (a_pds){ bp, l, set, n, NULL }; x->w = dupx(w, n * sizeof *w);
    for (uint32_t i = 0; i < n; i++) { VkWriteDescriptorSet *o = &x->w[i]; int k = wtype(o->descriptorType); size_t c = o->descriptorCount;
        if (o->pNext) NRED_ONCE(303, "DM_NR_MT: a pushed descriptor write with a pNext chain: not copied");
        o->pNext = NULL;
        o->pImageInfo = k == 1 ? dupx(w[i].pImageInfo, c * sizeof(VkDescriptorImageInfo)) : NULL;
        o->pBufferInfo = k == 2 ? dupx(w[i].pBufferInfo, c * sizeof(VkDescriptorBufferInfo)) : NULL;
        o->pTexelBufferView = k == 3 ? dupx(w[i].pTexelBufferView, c * sizeof(VkBufferView)) : NULL; }
}
typedef struct { uint32_t n; const VkCommandBuffer *c; } a_exe;
static PFN_vkCmdExecuteCommands g_exec_real;
static VKAPI_ATTR void VKAPI_CALL w_exe(VkCommandBuffer cb, uint32_t n, const VkCommandBuffer *c) {
    if (cb != VCB) { g_exec_real(cb, n, c); return; }
    a_exe *x = rec(O_EXE, sizeof *x, A16(n * sizeof *c)); if (!x) return; *x = (a_exe){ n, NULL }; x->c = dupx(c, n * sizeof *c); g_cur->weight += n; }
PFN_vkCmdExecuteCommands nr_mt_exec_fn(PFN_vkCmdExecuteCommands real) { if (!g_nr_mt || !real) return real; g_exec_real = real; return w_exe; }

// the fragment shading rate (N.vrs, nr_vrs_set): a record on the stand-in; each chunk's command buffer begins at 1x1 (a new command buffer has no dynamic state, and
//   the game's pipelines take the rate as one), and chunks are cut only after a pass ends, where gr has set 1x1 again, so a pass's 2x2 never reaches another chunk
void nr_mt_fsr_fn(PFN_vkCmdSetFragmentShadingRateKHR f) { g_fsr_real = f; }
static void fsr_set(VkCommandBuffer cb, uint32_t px) { VkExtent2D e = { px, px }; VkFragmentShadingRateCombinerOpKHR ops[2] = { VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR }; g_fsr_real(cb, &e, ops); }
int nr_mt_fsr(VkCommandBuffer cb, uint32_t px) { if (!g_nr_mt || cb != VCB) return 0; a_st *x = rec(O_FSR, sizeof *x, 0); if (x) *x = (a_st){ 0, px }; return 1; }
static void replay(VkCommandBuffer cb, chunk *c) {
    static long tlo = -2, thi; if (tlo == -2) { const char *e = getenv("DM_NR_MT_TRACE"); tlo = -1; if (e) { tlo = atol(e); const char *d = strchr(e, '-'); thi = d ? atol(d + 1) : tlo; } }   // (DM_NR_MT_TRACE=lo-hi: those chunks' records logged)
    int tr = tlo >= 0 && c->idx >= tlo && c->idx <= thi; uint32_t ri = 0;
    for (blk *b = c->first; b; b = b->next)
        for (size_t at = 0; at < b->used; ) {
            const hdr *h = (const hdr *)(b->d + at); const void *p = (const uint8_t *)h + A16(sizeof(hdr)); at += h->size;
            if (tr) { const uint32_t *u = p; NLOG("MT chunk %u rec %u op %u: %08x %08x %08x %08x %08x %08x", c->idx, ri, h->op, u[0], u[1], u[2], u[3], u[4], u[5]); } ri++;
            switch (h->op) {
            case O_RQP: { const a_rqp *x = p; R.vkCmdResetQueryPool(cb, x->p, x->a, x->n); break; }
            case O_TS: { const a_ts *x = p; R.vkCmdWriteTimestamp(cb, x->s, x->p, x->q); break; }
            case O_BR: R.vkCmdBeginRendering(cb, p); break;
            case O_ER: R.vkCmdEndRendering(cb); break;
            case O_PC: { const a_pc *x = p; R.vkCmdPushConstants(cb, x->l, x->s, x->o, x->n, x->d); break; }
            case O_BP: { const a_bp *x = p; R.vkCmdBindPipeline(cb, x->bp, x->p); break; }
            case O_BDS: { const a_bds *x = p; R.vkCmdBindDescriptorSets(cb, x->bp, x->l, x->first, x->n, x->s, x->nd, x->d); break; }
            case O_BIB: { const a_bib *x = p; R.vkCmdBindIndexBuffer(cb, x->b, x->o, x->t); break; }
            case O_BVB: { const a_bvb *x = p; R.vkCmdBindVertexBuffers(cb, x->first, x->n, x->b, x->o); break; }
            case O_D: { const a_d *x = p; R.vkCmdDraw(cb, x->a, x->b, x->c, x->d); break; }
            case O_DI: { const a_di *x = p; R.vkCmdDrawIndexed(cb, x->a, x->b, x->c, x->d, x->e); break; }
            case O_DIN: { const a_din *x = p; R.vkCmdDrawIndirect(cb, x->b, x->o, x->n, x->s); break; }
            case O_DIIN: { const a_din *x = p; R.vkCmdDrawIndexedIndirect(cb, x->b, x->o, x->n, x->s); break; }
            case O_DINC: { const a_dinc *x = p; R.vkCmdDrawIndirectCount(cb, x->b, x->o, x->cbuf, x->co, x->m, x->s); break; }
            case O_DIINC: { const a_dinc *x = p; R.vkCmdDrawIndexedIndirectCount(cb, x->b, x->o, x->cbuf, x->co, x->m, x->s); break; }
            case O_DS: { const a_ds *x = p; R.vkCmdDispatch(cb, x->x, x->y, x->z); break; }
            case O_DSIN: { const a_dsin *x = p; R.vkCmdDispatchIndirect(cb, x->b, x->o); break; }
            case O_PB: { const a_pb *x = p; R.vkCmdPipelineBarrier(cb, x->s, x->d, x->f, x->nm, x->m, x->nb, x->b, x->ni, x->i); break; }
            case O_CB: { const a_cb *x = p; R.vkCmdCopyBuffer(cb, x->s, x->d, x->n, x->r); break; }
            case O_CBI: { const a_cbi *x = p; R.vkCmdCopyBufferToImage(cb, x->b, x->i, x->l, x->n, x->r); break; }
            case O_CIB: { const a_cbi *x = p; R.vkCmdCopyImageToBuffer(cb, x->i, x->l, x->b, x->n, x->r); break; }
            case O_CI: { const a_ci *x = p; R.vkCmdCopyImage(cb, x->s, x->sl, x->d, x->dl, x->n, x->r); break; }
            case O_BLIT: { const a_ci *x = p; R.vkCmdBlitImage(cb, x->s, x->sl, x->d, x->dl, x->n, x->r, x->f); break; }
            case O_RES: { const a_ci *x = p; R.vkCmdResolveImage(cb, x->s, x->sl, x->d, x->dl, x->n, x->r); break; }
            case O_FILL: { const a_fill *x = p; R.vkCmdFillBuffer(cb, x->b, x->o, x->n, x->v); break; }
            case O_UPD: { const a_fill *x = p; R.vkCmdUpdateBuffer(cb, x->b, x->o, x->n, x->d); break; }
            case O_CLA: { const a_cla *x = p; R.vkCmdClearAttachments(cb, x->na, x->a, x->nr, x->r); break; }
            case O_CCI: { const a_cci *x = p; R.vkCmdClearColorImage(cb, x->i, x->l, &x->v.color, x->n, x->r); break; }
            case O_CDS: { const a_cci *x = p; R.vkCmdClearDepthStencilImage(cb, x->i, x->l, &x->v.depthStencil, x->n, x->r); break; }
            case O_VP: { const a_vp *x = p; R.vkCmdSetViewport(cb, x->first, x->n, x->v); break; }
            case O_SC: { const a_vp *x = p; R.vkCmdSetScissor(cb, x->first, x->n, x->v); break; }
            case O_DB: { const a_f4 *x = p; R.vkCmdSetDepthBias(cb, x->f[0], x->f[1], x->f[2]); break; }
            case O_BC: { const a_f4 *x = p; R.vkCmdSetBlendConstants(cb, x->f); break; }
            case O_SCM: { const a_st *x = p; R.vkCmdSetStencilCompareMask(cb, x->f, x->v); break; }
            case O_SWM: { const a_st *x = p; R.vkCmdSetStencilWriteMask(cb, x->f, x->v); break; }
            case O_SR: { const a_st *x = p; R.vkCmdSetStencilReference(cb, x->f, x->v); break; }
            case O_BRP: { const a_brp *x = p; R.vkCmdBeginRenderPass(cb, &x->bi, x->c); break; }
            case O_ERP: R.vkCmdEndRenderPass(cb); break;
            case O_PDS: { const a_pds *x = p; R.vkCmdPushDescriptorSetKHR(cb, x->bp, x->l, x->set, x->n, x->w); break; }
            case O_EXE: { const a_exe *x = p; g_exec_real(cb, x->n, x->c); break; }
            case O_FSR: { const a_st *x = p; if (g_fsr_real) fsr_set(cb, x->v); break; }
            default: NRED_ONCE(304, "DM_NR_MT: an unknown record (%u) in the stream", h->op); return;
            }
        }
}

// ---------- Begin / end / submit ----------
static VKAPI_ATTR VkResult VKAPI_CALL w_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    if (cb != VCB) return R.vkBeginCommandBuffer(cb, bi);
    if (g_head) NRED_ONCE(305, "DM_NR_MT: a stream begun again before it was ended");
    g_cur = g_head = g_tail = NULL; return VK_SUCCESS;
}
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static VKAPI_ATTR VkResult VKAPI_CALL w_end(VkCommandBuffer cb) {
    if (cb != VCB) return R.vkEndCommandBuffer(cb);
    if (g_cur && g_cur->nops) chunk_send(g_cur);
    else if (g_cur) {   // (an empty last chunk: dropped from the list)
        chunk *pv = NULL; for (chunk *k = g_head; k && k != g_cur; k = k->next) pv = k;
        if (pv) pv->next = NULL; else g_head = NULL;
        pthread_mutex_lock(&g_mu); g_cur->next = g_free_chunk; g_free_chunk = g_cur; pthread_mutex_unlock(&g_mu); }
    uint64_t t0 = now_ns();
    pthread_mutex_lock(&g_mu);   // (while chunks still wait for a worker, this thread records them too, with its own pools)
    for (chunk *k = g_head; k; k = k->next) while (!atomic_load(&k->done)) {
        chunk *c = take_locked(); if (c) { pthread_mutex_unlock(&g_mu); record(MAXW, c); g_stolen++; pthread_mutex_lock(&g_mu); continue; }
        pthread_cond_wait(&g_dcv, &g_mu); }
    pthread_mutex_unlock(&g_mu);
    g_waits_ns += now_ns() - t0;
    if (g_closed) NRED_ONCE(306, "DM_NR_MT: a stream ended while the one before was not submitted: that one left out");
    g_closed = g_head; g_nclosed = 0; for (chunk *k = g_head; k; k = k->next) if (k->real) g_nclosed++;
    g_cur = g_head = g_tail = NULL;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    int has = 0; for (uint32_t i = 0; i < n && !has; i++) for (uint32_t j = 0; j < si[i].commandBufferCount; j++) if (si[i].pCommandBuffers[j] == VCB) { has = 1; break; }
    if (!has) return R.vkQueueSubmit(q, n, si, f);
    VkSubmitInfo s2[8]; VkCommandBuffer cbs[512]; uint32_t nc = 0;
    if (n > 8) { NRED_ONCE(307, "DM_NR_MT: a submit of more than 8 batches"); n = 8; }
    for (uint32_t i = 0; i < n; i++) {
        s2[i] = si[i]; s2[i].pCommandBuffers = &cbs[nc]; uint32_t c0 = nc;
        for (uint32_t j = 0; j < si[i].commandBufferCount; j++) {
            if (si[i].pCommandBuffers[j] != VCB) { if (nc < 512) cbs[nc++] = si[i].pCommandBuffers[j]; continue; }
            for (chunk *k = g_closed; k; k = k->next) if (k->real && nc < 512) cbs[nc++] = k->real; }
        s2[i].commandBufferCount = nc - c0; }
    VkResult r = R.vkQueueSubmit(q, n, s2, f);
    for (chunk *k = g_closed, *nx; k; k = nx) { nx = k->next; pthread_mutex_lock(&g_mu); k->next = g_free_chunk; g_free_chunk = k; pthread_mutex_unlock(&g_mu); }
    g_closed = NULL;
    return r;
}

void nr_mt_stats(void) {
    if (!g_nr_mt) return;
    static uint64_t lc, lr, lw, ls; NLOG("DM_NR_MT: %llu chunks (%llu of them recorded by the replay thread while it waited), %llu records, %.2f ms at submission ends (since the last line)",
        (unsigned long long)(g_nchunks - lc), (unsigned long long)(g_stolen - ls), (unsigned long long)(g_nrec - lr), (double)(g_waits_ns - lw) / 1e6);
    lc = g_nchunks; lr = g_nrec; lw = g_waits_ns; ls = g_stolen;
}
void nr_mt_install(void) {
    const char *e = getenv("DM_NR_MT"); int nw = e ? atoi(e) : 0; if (nw <= 0) return; if (nw > MAXW) nw = MAXW;
    { const char *c = getenv("DM_NR_MT_CUT"); if (c && atoi(c) > 0) g_cut = (uint32_t)atoi(c); }
    R = nrv;
    nrv.vkCmdResetQueryPool = w_rqp; nrv.vkCmdWriteTimestamp = w_ts; nrv.vkCmdPushConstants = w_pc;
    if (R.vkCmdBeginRendering && R.vkCmdEndRendering) { nrv.vkCmdBeginRendering = w_br; nrv.vkCmdEndRendering = w_er; }
    nrv.vkCmdBindPipeline = w_bp; nrv.vkCmdBindDescriptorSets = w_bds; nrv.vkCmdBindIndexBuffer = w_bib; nrv.vkCmdBindVertexBuffers = w_bvb; nrv.vkCmdDraw = w_d;
    nrv.vkCmdDrawIndexed = w_di; nrv.vkCmdDrawIndirect = w_din; nrv.vkCmdDrawIndexedIndirect = w_diin;
    if (R.vkCmdDrawIndirectCount) nrv.vkCmdDrawIndirectCount = w_dinc; if (R.vkCmdDrawIndexedIndirectCount) nrv.vkCmdDrawIndexedIndirectCount = w_diinc;
    nrv.vkCmdDispatch = w_ds; nrv.vkCmdDispatchIndirect = w_dsin; nrv.vkCmdPipelineBarrier = w_pb; nrv.vkCmdCopyBuffer = w_cb; nrv.vkCmdCopyBufferToImage = w_cbi;
    nrv.vkCmdCopyImage = w_ci; nrv.vkCmdCopyImageToBuffer = w_cib; nrv.vkCmdBlitImage = w_blit; nrv.vkCmdResolveImage = w_res; nrv.vkCmdFillBuffer = w_fill;
    nrv.vkCmdUpdateBuffer = w_upd; nrv.vkCmdClearAttachments = w_cla; nrv.vkCmdClearColorImage = w_cci; nrv.vkCmdClearDepthStencilImage = w_cds;
    nrv.vkCmdSetViewport = w_vp; nrv.vkCmdSetScissor = w_sc; nrv.vkCmdSetDepthBias = w_db; nrv.vkCmdSetBlendConstants = w_bc;
    nrv.vkCmdSetStencilCompareMask = w_scm; nrv.vkCmdSetStencilWriteMask = w_swm; nrv.vkCmdSetStencilReference = w_sr;
    if (R.vkCmdBeginRenderPass) { nrv.vkCmdBeginRenderPass = w_brp; nrv.vkCmdEndRenderPass = w_erp; }
    if (R.vkCmdPushDescriptorSetKHR) nrv.vkCmdPushDescriptorSetKHR = w_pds;
    nrv.vkBeginCommandBuffer = w_begin; nrv.vkEndCommandBuffer = w_end; nrv.vkQueueSubmit = w_submit;
    int ok = 0;
    for (int w = 0; w < nw; w++) { pthread_t t; if (!pthread_create(&t, NULL, worker, (void *)(intptr_t)w)) { pthread_detach(t); ok++; } }
    if (!ok) { nrv = R; NLOG("[RED] DM_NR_MT: no worker started: commands recorded on the replay thread"); return; }
    g_nr_mt = ok;
    NLOG("DM_NR_MT: the submission's commands recorded on %d worker threads, a new command buffer after a pass once %u draws / dispatches / copies are in it", ok, g_cut);
}
