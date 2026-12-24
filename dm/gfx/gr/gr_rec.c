// The game renderer, stage 2 (DM_GR=2): the game's nn::gfx command functions recording into gr's own lists (gr_cl.h) instead of calling NVN. Each function takes
//   the game's arguments as nn::gfx passes them (galar-re/ghidra-out/gfl-gfx-api.md, every NVN call site checked against the instructions) and records what the NVN
//   backend would have done, with nn::gfx's enums turned into NVN's by the game's own helpers. Nothing here calls NVN.
#include "gr_api.h"
#include "gr_cl.h"
#include "../nvn/nvn_obj.h"
#include "../../host/dm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <unistd.h>

// ---------- Lists ----------
enum { CHUNK = 64 << 10 };
static _Atomic uint64_t g_serial;
// A command buffer object's gr_list, in a table of our own (nothing in the game's object is free: +0xd0 / +0xd8 hold the game's memory callbacks, set by
//   main+0x189cbc0.. after the object is made; using +0xd8 wrote into the game's code on the S25+). Each thread keeps its last lookup; a list freed anywhere
//   (finalize) moves the generation, so no thread goes on with a freed list
enum { OT = 1 << 14 };
static pthread_mutex_t g_obj_mu = PTHREAD_MUTEX_INITIALIZER;
static const void *g_obj_k[OT]; static gr_list *g_obj_v[OT]; static _Atomic uint64_t g_obj_gen = 1;
static __thread const void *t_obj; static __thread gr_list *t_list; static __thread uint64_t t_gen;
static uint32_t obj_slot(const void *o) { return (uint32_t)(((uintptr_t)o >> 4) * 0x9e3779b97f4a7c15ull >> 50) & (OT - 1); }
static gr_list *obj_list(const void *o) {
    uint64_t g = atomic_load_explicit(&g_obj_gen, memory_order_acquire);
    if (t_obj == o && t_gen == g) return t_list;
    pthread_mutex_lock(&g_obj_mu);
    uint32_t s = obj_slot(o), k = 0; gr_list *l = NULL;
    while (k < OT && g_obj_k[s]) { if (g_obj_k[s] == o) { l = g_obj_v[s]; break; } s = (s + 1) & (OT - 1); k++; }
    pthread_mutex_unlock(&g_obj_mu);
    t_obj = o; t_list = l; t_gen = g;
    return l;
}
static void obj_set(const void *o, gr_list *l) {   // (l NULL: the object's list is gone; its key stays, so probes go on past it)
    pthread_mutex_lock(&g_obj_mu);
    // a key whose list is gone stays as a tombstone (probes go on past it); a new key takes the first tombstone on its path once the whole path shows it is not
    //   there. Before, tombstones were never taken and a long session filled the table (Shield, S25+ 12-06: 16384 after ~2.5 min of walking, a list then lost)
    uint32_t s = obj_slot(o), k = 0; int64_t tomb = -1;
    while (k < OT && g_obj_k[s] && g_obj_k[s] != o) { if (tomb < 0 && !g_obj_v[s]) tomb = s; s = (s + 1) & (OT - 1); k++; }
    if (k < OT && g_obj_k[s] == o) g_obj_v[s] = l;
    else if (!l) { }   // (gone, and not in the table: nothing to keep)
    else if (tomb >= 0) { g_obj_k[tomb] = o; g_obj_v[tomb] = l; }
    else if (k < OT) { g_obj_k[s] = o; g_obj_v[s] = l; }
    else { static int red; if (!red++) LOG("[RED] DM_GR=2: more than %d command buffer objects: one is left without a list", OT); }
    pthread_mutex_unlock(&g_obj_mu);
    atomic_fetch_add_explicit(&g_obj_gen, 1, memory_order_release);
}
#define OBJ_LIST(o) obj_list(o)
#define OBJ_HANDLE(o) (*(uint64_t *)((uint8_t *)(o) + 0xc0))
gr_list *gr_list_of(const void *o) { gr_list *l = (gr_list *)(uintptr_t)OBJ_HANDLE(o); return l && l->magic == GR_LIST_MAGIC ? l : NULL; }
const uint8_t *gr_nvn_handle_of(const void *o) { uint64_t h = OBJ_HANDLE(o); return h && !gr_list_of(o) ? (const uint8_t *)(uintptr_t)h : NULL; }

// Chunks come from 4 MB mappings of our own, with a free list: a 64 KB malloc is past the allocator's largest small class on Android (its header added), so
//   each would be a mapping of its own, and every mapping lengthens /proc/self/maps, which nr reads per memory pool the loader makes
#include <sys/mman.h>
enum { SLAB = 4 << 20 };
static pthread_mutex_t g_chunk_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_chunk_free, *g_slab, *g_slab_end;
static uint8_t *chunk_new(void) {
    pthread_mutex_lock(&g_chunk_mu);
    uint8_t *c = g_chunk_free;
    if (c) g_chunk_free = *(uint8_t **)c;
    else {
        if (g_slab == g_slab_end) {
            void *m = mmap(NULL, SLAB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) abort();
            g_slab = m; g_slab_end = g_slab + SLAB;
        }
        c = g_slab; g_slab += CHUNK;
    }
    pthread_mutex_unlock(&g_chunk_mu);
    return c;
}
static void chunk_free(uint8_t *c) { pthread_mutex_lock(&g_chunk_mu); *(uint8_t **)c = g_chunk_free; g_chunk_free = c; pthread_mutex_unlock(&g_chunk_mu); }
// space for one record of size bytes (header included, rounded to 8); a new chunk when the current one is full (GRC_NEXT links them; chunks are kept for reuse)
static void *put(gr_list *l, uint16_t op, uint32_t size) {
    size = (size + 7) & ~7u;
    if (l->cur + size + 16 > l->end) {
        uint8_t *nx = *(uint8_t **)(l->end - 8);   // (a chunk's last 8 bytes: the next chunk kept from an earlier recording, or NULL)
        if (!nx) { nx = chunk_new(); *(uint8_t **)(nx + CHUNK - 8) = NULL; *(uint8_t **)(l->end - 8) = nx; }
        grc_hdr *h = (grc_hdr *)l->cur; h->op = GRC_NEXT; h->size = 16; memcpy(l->cur + 8, &nx, 8);
        l->cur = nx; l->end = nx + CHUNK - 8;
    }
    grc_hdr *h = (grc_hdr *)l->cur; h->op = op; h->_pad = 0; h->size = size; l->cur += size; l->bytes += size; l->ncmd++;
    return h + 1;
}
#define PUT(l, OP, T) ((T *)put((l), (OP), sizeof(grc_hdr) + sizeof(T)))
static gr_list *rec(void *o) { gr_list *l = OBJ_LIST(o); return l && l->recording ? l : NULL; }

// The NVN command buffers inside nn::gfx objects that are recording into gr lists (the object's +0xb8): SiGfx records into them through the host NVN, and those
//   records come here (hle_nvn.c cmd_alloc → gr_nvn_alloc), in order with the nn::gfx commands
//   Read without a lock (12-23): every record of every recording thread asks, and one lock for all of them, held while the record was written, had the render threads
//   queue behind each other (S25+ profile 12-17: 40-50 % of RenderWorker's time in that lock). A command buffer is registered, recorded and ended in order (the
//   game's own synchronisation), so its reader sees its own entry; the key is read again after the list, as a slot whose list is gone may be given to another key
enum { RN = 1024 };
static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER;   // (writers only)
static const void *_Atomic g_reg_cb[RN]; static gr_list *_Atomic g_reg_l[RN]; static _Atomic int g_regany;   // (g_regany: one was registered this run)
static uint32_t reg_slot(const void *cb) { return (uint32_t)(((uintptr_t)cb >> 4) * 0x9e3779b97f4a7c15ull >> 54) & (RN - 1); }
static void reg_set(const void *cb, gr_list *l) {   // l NULL: remove
    if (!cb) return;
    pthread_mutex_lock(&g_reg_mu);
    // a key whose list is gone keeps its slot (probes go on past it) until a new key takes it, once the whole path shows the new key is not there. Before, such
    //   slots were never taken again: after 1024 different addresses no new list got in, and every record searched the whole table
    uint32_t s = reg_slot(cb), k = 0; int64_t tomb = -1; const void *c;
    while (k < RN && (c = atomic_load_explicit(&g_reg_cb[s], memory_order_relaxed)) && c != cb) {
        if (tomb < 0 && !atomic_load_explicit(&g_reg_l[s], memory_order_relaxed)) tomb = s;
        s = (s + 1) & (RN - 1); k++; }
    int here = k < RN && atomic_load_explicit(&g_reg_cb[s], memory_order_relaxed) == cb;
    if (here) atomic_store_explicit(&g_reg_l[s], l, memory_order_release);
    else if (l && (tomb >= 0 || k < RN)) {
        if (tomb >= 0) s = (uint32_t)tomb;
        atomic_store_explicit(&g_reg_cb[s], cb, memory_order_release); atomic_store_explicit(&g_reg_l[s], l, memory_order_release);   // (the key first: see reg_find)
        atomic_store_explicit(&g_regany, 1, memory_order_release);
    } else if (l) { static int red; if (!red++) LOG("[RED] DM_GR=2: more than %d command buffers recording at once: one is left without its list", RN); }
    pthread_mutex_unlock(&g_reg_mu);
}
static gr_list *reg_find(const void *cb) {
    if (!atomic_load_explicit(&g_regany, memory_order_acquire)) return NULL;
    uint32_t s = reg_slot(cb); const void *c;
    for (uint32_t k = 0; k < RN && (c = atomic_load_explicit(&g_reg_cb[s], memory_order_acquire)); k++, s = (s + 1) & (RN - 1)) if (c == cb) {
        gr_list *l = atomic_load_explicit(&g_reg_l[s], memory_order_acquire);
        return atomic_load_explicit(&g_reg_cb[s], memory_order_relaxed) == cb ? l : NULL; }
    return NULL;
}
static int nvn_mode(void); static gr_list *cb_list(const void *cb, int make);
uint8_t *gr_nvn_alloc(void *cb, uint32_t size);
// the list the command buffer records into: an nn::gfx object's own (registered by grl_begin) first, else its own NVN list (nvn_mode: every command buffer).
//   rec_put(): room for a record of size payload bytes in it, NULL when it is not recording into gr
static void *rec_put(void *cb, uint16_t op, uint32_t size) {
    gr_list *l = reg_find(cb);
    if (!l) { if (!nvn_mode()) return NULL; l = cb_list(cb, 0); }
    if (!l || !l->recording) return NULL;
    if (op == GRC_DRAW || op == GRC_DRAW_INDEXED) l->ndraw++;
    return put(l, op, sizeof(grc_hdr) + size);
}
uint8_t *gr_nvn_alloc(void *cb, uint32_t size) { return rec_put(cb, GRC_NVN, size); }

// main+0x189cbf0: begin recording (the object's list is reused: its chunks stay; a new serial)
void grl_begin(uint8_t *o) {
    gr_list *l = OBJ_LIST(o);
    if (!l) { l = calloc(1, sizeof *l); if (!l) abort(); l->magic = GR_LIST_MAGIC; l->first = chunk_new(); *(uint8_t **)(l->first + CHUNK - 8) = NULL; obj_set(o, l); }
    l->cur = l->first; l->end = l->first + CHUNK - 8; l->bytes = l->ncmd = l->ndraw = 0; l->recording = 1; l->cacheable = -1;
    l->serial = atomic_fetch_add(&g_serial, 1) + 1;
    OBJ_HANDLE(o) = 0; o[0] = 2;
    reg_set(*(void *const *)(o + 0xb8), l);
}
// main+0x189cc50: end recording; the handle word holds the list
void grl_end(uint8_t *o) {
    gr_list *l = OBJ_LIST(o); if (!l) return;
    reg_set(*(void *const *)(o + 0xb8), NULL);
    grc_hdr *h = (grc_hdr *)l->cur; h->op = GRC_END; h->size = 8;
    l->recording = 0; OBJ_HANDLE(o) = (uint64_t)(uintptr_t)l; o[0] = 1;
}
// main+0x189cb20: finalize (the list and its chunks go)
void grl_finalize(uint8_t *o, void *device) {
    (void)device; gr_list *l = OBJ_LIST(o);
    if (l) { uint8_t *c = l->first; while (c) { uint8_t *nx = *(uint8_t **)(c + CHUNK - 8); chunk_free(c); c = nx; } obj_set(o, NULL); free(l); }
    OBJ_HANDLE(o) = 0; o[0] = 0;
}
// main+0x189cb80 / +0x189cba0: the game's command / control memory: not needed (lists are host memory)
void grl_add_memory(void *o, void *a, uint64_t b, uint64_t c) { (void)o; (void)a; (void)b; (void)c; }
// main+0x189df70: call another object's last recording
void grl_call(void *o, const void *other) {
    gr_list *l = rec(o); if (!l) return;
    const gr_list *g = gr_list_of(other);
    if (g) { PUT(l, GRC_CALL, grc_call)->list = g; return; }
    const uint8_t *h = gr_nvn_handle_of(other); if (!h) return;
    // (an NVN list: called as NVN's CallCommands would, an OP_CALL record of its handle inside a GRC_NVN record)
    uint8_t *p = put(l, GRC_NVN, sizeof(grc_hdr) + 16); op_hdr oh = { OP_CALL, 16 }; memcpy(p, &oh, 8); uint64_t hv = (uint64_t)(uintptr_t)h; memcpy(p + 8, &hv, 8);
}
// main+0x18a2c20: queue ExecuteCommand (queue, command buffer object, fence): the frame's list runs; the fence follows the submission (gr_exec)
// DM_GR_MAPS: the mapping count, and the kinds most of them are (name, protection and size), to find what makes them
int gr_maps_report(int quiet_below);
static int maps_report_locked(int quiet_below);
int gr_maps_report(int quiet_below) {   // (from more than one thread: one at a time, the others skip)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; if (pthread_mutex_trylock(&mu)) return 0;
    int r = maps_report_locked(quiet_below); pthread_mutex_unlock(&mu); return r;
}
static int maps_report_locked(int quiet_below) {
    static int last_total;
    enum { K = 1024 }; static char nm[K][48]; static unsigned long sz[K]; static int cnt[K]; int nk = 0, total = 0;
    FILE *f = fopen("/proc/self/maps", "r"); char ln[512]; if (!f) return 0;
    while (fgets(ln, sizeof ln, f)) { unsigned long s0, e0; char pr[8]; total++;
        if (sscanf(ln, "%lx-%lx %7s", &s0, &e0, pr) != 3) continue;
        char *name = strchr(ln, '/'); if (!name) name = strchr(ln, '['); char key[48]; snprintf(key, sizeof key, "%.30s %s", name ? name : "anon", pr);
        char *nl = strchr(key, '\n'); if (nl) *nl = ' ';
        unsigned long z = e0 - s0; int i;
        for (i = 0; i < nk; i++) if (sz[i] == z && !strcmp(nm[i], key)) break;
        if (i == nk) { if (nk == K) continue; nk++; strcpy(nm[i], key); sz[i] = z; cnt[i] = 0; }
        cnt[i]++; }
    fclose(f);
    if (quiet_below && total - last_total < quiet_below && last_total - total < quiet_below) return total;
    last_total = total;
    extern int gr_vk_live, gr_vk_dead_n; LOG("[gr] mappings %d; secondaries alive %d (%d waiting for the GPU)", total, gr_vk_live, gr_vk_dead_n);
    for (int r = 0; r < 5; r++) { int b = -1; for (int i = 0; i < nk; i++) if (cnt[i] > 0 && (b < 0 || cnt[i] > cnt[b])) b = i; if (b < 0) break;
        LOG("[gr]   %d x %lu KB %s", cnt[b], sz[b] >> 10, nm[b]); cnt[b] = -cnt[b]; }
    return total;
}
void gr_rq_run(const void *l, const void *nvn, uint64_t serial);
void gr_rq_run(const void *l, const void *nvn, uint64_t serial) {   // (the replay thread: a submission queued by grl_execute)
    if (!l) { gr_exec_submit_nvn(nvn); return; }
    const gr_list *gl = l;
    if (gl->serial != serial || gl->recording) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 10) LOG("[RED] DM_GR=2: a list was recorded again before its queued submission ran: left out"); return; }
    gr_exec_submit(gl);
}
void grl_execute(void *queue, const void *o, uint8_t *fence) {
    const gr_list *l = gr_list_of(o);
    { static int lg = -1; if (lg < 0) lg = getenv("DM_GR_LOG") != NULL; static _Atomic int n;   // (DM_GR_LOG: every submission's thread, list and fence, the first 400)
      if (lg && atomic_fetch_add(&n, 1) < 400) LOG("[gr] submit tid %d queue %p object %p list %p (%u commands, %u draws, recording %d) fence %p", (int)gettid(), queue, o, (const void *)l,
          l ? l->ncmd : 0, l ? l->ndraw : 0, l ? l->recording : -1, (void *)fence); }
    { static int mp = -1; if (mp < 0) mp = getenv("DM_GR_MAPS") != NULL; static _Atomic int n;   // (DM_GR_MAPS: the process's mapping count every 600 submissions)
      if (mp && atomic_fetch_add(&n, 1) % 100 == 0) gr_maps_report(1500); }
    // (queued for the replay thread when it runs, hle_nvn.c nvn_rq_gr; else here)
    extern int nvn_rq_gr(const void *l, const void *nvn, uint64_t serial) __attribute__((weak));
    if (l) { if (!(nvn_rq_gr && nvn_rq_gr(l, NULL, l->serial))) gr_exec_submit(l); }
    else { const uint8_t *h = gr_nvn_handle_of(o); if (h && !(nvn_rq_gr && nvn_rq_gr(NULL, h, 0))) gr_exec_submit_nvn(h); }
    // the fence follows the submission, as nn::gfx's NVN backend does it (+0x18a2c20): fence+8 = its own sync at +0x10, synced on the queue (queue+8): the host's
    //   queue fence takes the last submission's fence, which is gr's (a sync object, not a draw)
    if (fence) { *(void **)(fence + 8) = fence + 0x10; NVNCALL_GOT(0x2614a70, nvnQueueFenceSync, void (*)(void *, void *, int, int))(*(void **)((uint8_t *)queue + 8), fence + 0x10, 0, 1); }
}

// ---------- the game's enum translations (main+0x18a2330.. in its nn::gfx block) ----------
#define PRIM(p)      GR_FN(0x18a2330, uint32_t (*)(uint32_t))(p)
#define IDXTYPE(t)   GR_FN(0x18a2390, uint32_t (*)(uint32_t))(t)
#define STAGE(s)     GR_FN(0x18a2340, uint32_t (*)(uint32_t))(s)
#define STAGEBITS(s) GR_FN(0x18a2350, uint32_t (*)(uint32_t))(s)
typedef struct { uint64_t addr, size; } gaddr;   // nn::gfx GpuAddress {value, reserved}; the game's address helper (+0x18a23b0) is a bare return of the value

// ---------- Draws ----------
void grl_draw(void *o, uint32_t prim, int32_t count, int32_t first) {                                            // +0x189ccb0
    gr_list *l = rec(o); if (!l) return; grc_draw *d = PUT(l, GRC_DRAW, grc_draw);
    d->prim = (int32_t)PRIM(prim); d->count = count; d->first = first; d->instances = 1; d->base_instance = 0; l->ndraw++;
}
void grl_draw_instanced(void *o, uint32_t prim, int32_t count, int32_t first, int32_t instances, int32_t base_instance) {   // +0x189cd00
    gr_list *l = rec(o); if (!l) return; grc_draw *d = PUT(l, GRC_DRAW, grc_draw);
    d->prim = (int32_t)PRIM(prim); d->count = count; d->first = first; d->instances = instances; d->base_instance = base_instance; l->ndraw++;
}
void grl_draw_indexed(void *o, uint32_t prim, uint32_t itype, const gaddr *ib, int32_t count, int32_t base_vertex) {     // +0x189cd70
    gr_list *l = rec(o); if (!l) return; grc_draw_indexed *d = PUT(l, GRC_DRAW_INDEXED, grc_draw_indexed);
    d->prim = (int32_t)PRIM(prim); d->itype = (int32_t)IDXTYPE(itype); d->ib = ib->addr; d->count = count; d->base_vertex = base_vertex; d->instances = 1; d->base_instance = 0; l->ndraw++;
}
void grl_draw_indexed_instanced(void *o, uint32_t prim, uint32_t itype, const gaddr *ib, int32_t count, int32_t base_vertex, int32_t instances, int32_t base_instance) {   // +0x189cdf0
    gr_list *l = rec(o); if (!l) return; grc_draw_indexed *d = PUT(l, GRC_DRAW_INDEXED, grc_draw_indexed);
    d->prim = (int32_t)PRIM(prim); d->itype = (int32_t)IDXTYPE(itype); d->ib = ib->addr; d->count = count; d->base_vertex = base_vertex; d->instances = instances; d->base_instance = base_instance; l->ndraw++;
}
void grl_dispatch(void *o, int32_t x, int32_t y, int32_t z) {                                                     // +0x189cc90
    gr_list *l = rec(o); if (!l) return; grc_dispatch *d = PUT(l, GRC_DISPATCH, grc_dispatch); d->x = x; d->y = y; d->z = z;
}

// ---------- State (objects by pointer: their NVN structs are read at execution; layouts in gr_exec.c) ----------
#define OBJREC(name, OP) void name(void *o, const void *obj) { gr_list *l = rec(o); if (l) PUT(l, OP, grc_obj)->obj = obj; }
OBJREC(grl_set_rasterizer, GRC_RASTER)             // +0x189ce90
OBJREC(grl_set_blend, GRC_BLEND)                   // +0x189cf90
OBJREC(grl_set_depth_stencil, GRC_DEPTH_STENCIL)   // +0x189d040
OBJREC(grl_set_vertex_state, GRC_VERTEX_STATE)     // +0x189d120
OBJREC(grl_set_viewport_scissor, GRC_VIEWPORT_SCISSOR)   // +0x189d2e0
// +0x189d180: shader (NULL unbinds the stages); the NVN program is the shader object's +8, its stages its own (+4) unless +1 bit0 says take the caller's
void grl_set_shader(void *o, const uint8_t *sh, uint32_t stagebits) {
    gr_list *l = rec(o); if (!l) return; grc_shader *s = PUT(l, GRC_SHADER, grc_shader);
    if (!sh) { s->shader = NULL; s->stages = (int32_t)STAGEBITS(stagebits); return; }
    s->shader = *(void *const *)(sh + 8); s->stages = (sh[1] & 1) ? (int32_t)STAGEBITS(stagebits) : *(const int32_t *)(sh + 4);
}
// +0x189d1e0: render targets (colour views' +8 = NVNtexture*, +0x10 = NVNtextureView*; read now, not kept as the view objects: gr_cl.h grc_rt, Paldea #37)
void grl_set_render_targets(void *o, int32_t n, void *const *color, const void *depth) {
    gr_list *l = rec(o); if (!l) return; grc_rt *r = PUT(l, GRC_RT, grc_rt);
    memset(r, 0, sizeof *r); r->n = n < 8 ? n : 8;
    for (int i = 0; i < r->n; i++) grc_rt_view(color ? color[i] : NULL, &r->color[i], r->cview[i], &r->has_cview[i]);
    grc_rt_view(depth, &r->depth, r->dview, &r->has_dview);
}
// +0x189e060: viewports (nn::gfx ViewportStateInfo: x, y, w, h, min depth, max depth, 0x18 bytes each)
void grl_set_viewports(void *o, int32_t first, int32_t n, const float *v) {
    gr_list *l = rec(o); if (!l) return; grc_viewports *p = PUT(l, GRC_VIEWPORTS, grc_viewports);
    p->first = first; p->n = n < 16 ? n : 16; for (int i = 0; i < p->n; i++) memcpy(p->v[i], v + 6 * i, 24);
}
// +0x189e130: scissors (ScissorStateInfo: int x, y, w, h at +0, 0x20 bytes each)
void grl_set_scissors(void *o, int32_t first, int32_t n, const uint8_t *s) {
    gr_list *l = rec(o); if (!l) return; grc_scissors *p = PUT(l, GRC_SCISSORS, grc_scissors);
    p->first = first; p->n = n < 16 ? n : 16; for (int i = 0; i < p->n; i++) memcpy(p->r[i], s + 0x20 * i, 16);
}

// ---------- Resources ----------
void grl_set_vertex_buffer(void *o, int32_t slot, const gaddr *a, uint64_t stride, uint64_t size) {               // +0x189d290
    (void)stride; gr_list *l = rec(o); if (!l) return; grc_vbuf *v = PUT(l, GRC_VERTEX_BUFFER, grc_vbuf); v->slot = slot; v->addr = a->addr; v->size = size;
}
void grl_set_constant_buffer(void *o, int32_t slot, uint32_t stage, const gaddr *a, uint64_t size) {              // +0x189e310
    gr_list *l = rec(o); if (!l) return; grc_buf *b = PUT(l, GRC_CONSTANT_BUFFER, grc_buf); b->slot = slot; b->stage = (int32_t)STAGE(stage); b->addr = a->addr; b->size = size;
}
void grl_set_constant_buffer_desc(void *o, int32_t slot, uint32_t stage, const gaddr *const *d) {                 // +0x189e1b0 (a descriptor slot: {address, size})
    gr_list *l = rec(o); if (!l) return; grc_buf *b = PUT(l, GRC_CONSTANT_BUFFER, grc_buf); b->slot = slot; b->stage = (int32_t)STAGE(stage); b->addr = (*d)->addr; b->size = (*d)->size;
}
void grl_set_storage_buffer(void *o, int32_t slot, uint32_t stage, const gaddr *a, uint64_t size) {               // +0x189e380
    gr_list *l = rec(o); if (!l) return; grc_buf *b = PUT(l, GRC_STORAGE_BUFFER, grc_buf); b->slot = slot; b->stage = (int32_t)STAGE(stage); b->addr = a->addr; b->size = size;
}
void grl_set_texture(void *o, int32_t slot, uint32_t stage, const uint32_t *tex, const uint32_t *samp) {          // +0x189e210 (descriptor-pool slot indices)
    gr_list *l = rec(o); if (!l) return; grc_tex *t = PUT(l, GRC_TEXTURE, grc_tex); t->slot = slot; t->stage = (int32_t)STAGE(stage);
    t->handle = (uint64_t)*tex | (uint64_t)*samp << 20;
}
void grl_set_texel_fetch(void *o, int32_t slot, uint32_t stage, const uint32_t *tex) {                            // +0x189e290
    gr_list *l = rec(o); if (!l) return; grc_tex *t = PUT(l, GRC_TEXTURE, grc_tex); t->slot = slot; t->stage = (int32_t)STAGE(stage); t->handle = *tex;
}
void grl_set_pool(void *o, const void *pool) { gr_list *l = rec(o); if (l) PUT(l, GRC_POOL, grc_pool)->pool = pool; }   // +0x189dfb0

// ---------- Clears, copies, sync ----------
void grl_clear_color(void *o, const void *view, const float *rgba, const int32_t *range) {                        // +0x189dba0
    gr_list *l = rec(o); if (!l) return; grc_clear_color *c = PUT(l, GRC_CLEAR_COLOR, grc_clear_color);
    c->view = view; memcpy(c->rgba, rgba, 16); c->base_layer = range ? range[0] : 0; c->layers = range ? range[1] : -1;
}
// +0x189ddb0: (cb, view, depth in s0, stencil, mode 1 depth / 2 stencil / 3 both, range unused). The NVN backend also leaves a full scissor and depth-only targets
//   bound: gr_exec does the same
void grl_clear_depth_stencil(void *o, const void *view, float depth, int32_t stencil, int32_t mode) {
    gr_list *l = rec(o); if (!l) return; grc_clear_ds *c = PUT(l, GRC_CLEAR_DS, grc_clear_ds); c->view = view; c->depth = depth; c->stencil = stencil; c->mode = mode;
}
void grl_copy_buffer(void *o, const uint8_t *dst, int64_t doff, const uint8_t *src, int64_t soff, uint64_t size) {   // +0x189d3f0 (buffer objects: +8 the NVNbuffer)
    gr_list *l = rec(o); if (!l) return; grc_copy_buffer *c = PUT(l, GRC_COPY_BUFFER, grc_copy_buffer);
    uint64_t (*addr)(void *) = NVNCALL_GOT(0x2614668, nvnBufferGetAddress, uint64_t (*)(void *));   // (nvnBufferGetAddress: a host query, not a command)
    c->dst = addr(*(void *const *)(dst + 8)) + (uint64_t)doff; c->src = addr(*(void *const *)(src + 8)) + (uint64_t)soff; c->size = size;
}
void grl_flush_memory(void *o, uint32_t bits) { gr_list *l = rec(o); if (l) PUT(l, GRC_FLUSH, grc_bits)->bits = bits; }            // +0x189def0
void grl_invalidate_memory(void *o, uint32_t bits) { gr_list *l = rec(o); if (l) PUT(l, GRC_INVALIDATE, grc_bits)->bits = bits; }  // +0x189df20
void grl_write_timestamp(void *o, const gaddr *a) { gr_list *l = rec(o); if (l) PUT(l, GRC_TIMESTAMP, grc_timestamp)->addr = a->addr; }   // +0x189e000
void grl_set_line_width(void *o, float w) { gr_list *l = rec(o); if (l) PUT(l, GRC_LINE_WIDTH, grc_line_width)->w = w; }           // +0x189e040
void grl_resolve(void *o, const uint8_t *dst, int32_t a2, const void *a3, const uint8_t *src_view) {                 // +0x189ded0 (array index / region unused, as the NVN backend)
    (void)a2; (void)a3; gr_list *l = rec(o); if (!l) return; grc_copy *c = PUT(l, GRC_RESOLVE, grc_copy); memset(c, 0, sizeof *c);
    c->dst = dst; c->src = src_view;
}
// Image copies: the game's region structs kept whole (gr_exec reads them as the NVN backend did)
static grc_copy *copy_rec(void *o, int op, const void *dst, const void *src) {
    gr_list *l = rec(o); if (!l) return NULL; grc_copy *c = PUT(l, op, grc_copy); memset(c, 0, sizeof *c); c->dst = dst; c->src = src; return c;
}
// +0x189d470: (cb, dst texture, dst subresource, dst x, y, z, src texture, src region)
void grl_copy_image(void *o, const void *dst, const int32_t *dsub, int32_t x, int32_t y, int32_t z, const void *src, const int32_t *sreg) {
    grc_copy *c = copy_rec(o, GRC_COPY_IMAGE, dst, src); if (!c) return;
    memcpy(c->r0, dsub, 16); memcpy(c->r1, sreg, 36); c->x = x; c->y = y; c->z = z;
}
// +0x189d600 / +0x189d7e0: buffer → image / image → buffer (cb, the image or buffer destination, the source, a BufferTextureCopyRegion)
void grl_buffer_to_image(void *o, const void *dst_tex, const void *src_buf, const int32_t *reg) { grc_copy *c = copy_rec(o, GRC_BUFFER_TO_IMAGE, dst_tex, src_buf); if (c) memcpy(c->r0, reg, 48); }
void grl_image_to_buffer(void *o, const void *dst_buf, const void *src_tex, const int32_t *reg) { grc_copy *c = copy_rec(o, GRC_IMAGE_TO_BUFFER, dst_buf, src_tex); if (c) memcpy(c->r0, reg, 48); }
// +0x189d9c0: blit (cb, dst texture, dst region, src texture, src region, flags: bit0 linear filter)
void grl_blit(void *o, const void *dst, const int32_t *dreg, const void *src, const int32_t *sreg, uint32_t flags) {
    grc_copy *c = copy_rec(o, GRC_BLIT, dst, src); if (!c) return; memcpy(c->r0, dreg, 36); memcpy(c->r1, sreg, 36); c->flags = flags & 1;
}

// ---------- Legends: Arceus (DM_GR=2, game 3): Game Freak's renderer records NVN command buffers itself (main+0x2aac564 a draw object's, +0x2abda10 a pass's),
//   with no nn::gfx object around them. Each NVN command buffer records into a gr list of its own instead (hle_nvn.c BeginRecording / EndRecording /
//   CallCommands / QueueSubmitCommands ask here): its records go in as GRC_NVN (gr_nvn_alloc), a call of another list becomes GRC_CALL, and EndRecording's handle
//   is the list. Game Freak re-records a draw object's buffer only when it changed (its ring slots' dirty bytes), so a called list keeps its serial across frames
//   and gr can keep its secondary. Its functions then move from NVN records to gr's own commands one by one (gr_api_arc.c), as Sword / Shield's did.
static int nvn_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR"); const char *sg = getenv("DM_GR_SIGFX");   // (Sword / Shield: SiGfx's own NVN command buffers too; DM_GR_SIGFX=0 leaves them to the old engine)
        v = e && atoi(e) == 2 && (g_gr_game >= 3 || (g_gr_game >= 1 && !(sg && !strcmp(sg, "0"))));
        if (v) LOG("[gr] %s: its NVN command buffers record into gr lists", g_gr_game == 3 ? "Legends: Arceus" : g_gr_game == 4 ? "Scarlet / Violet" : "Sword / Shield (SiGfx)"); } return v; }
enum { CBN = 1 << 15 };
static pthread_mutex_t g_cbmu = PTHREAD_MUTEX_INITIALIZER;   // (writers only)
static const void *_Atomic g_cbk[CBN]; static gr_list *g_cbl[CBN];   // (an entry never changes or goes once its key is in: read without the lock)
static gr_list *cb_list(const void *cb, int make) {   // the gr list an NVN command buffer records into (kept for its next recordings: its chunks are reused)
    uint32_t s = (uint32_t)(((uintptr_t)cb >> 4) * 0x9e3779b97f4a7c15ull >> 49) & (CBN - 1); gr_list *l = NULL; const void *c;
    for (uint32_t k = 0, i = s; k < CBN && (c = atomic_load_explicit(&g_cbk[i], memory_order_acquire)); k++, i = (i + 1) & (CBN - 1)) if (c == cb) return g_cbl[i];
    if (!make) return NULL;
    pthread_mutex_lock(&g_cbmu);
    for (uint32_t k = 0; k < CBN; k++, s = (s + 1) & (CBN - 1)) {
        c = atomic_load_explicit(&g_cbk[s], memory_order_relaxed);
        if (c == cb) { l = g_cbl[s]; break; }
        if (!c) { l = calloc(1, sizeof *l); if (!l) abort(); l->magic = GR_LIST_MAGIC; l->first = chunk_new(); *(uint8_t **)(l->first + CHUNK - 8) = NULL; g_cbl[s] = l;
                  atomic_store_explicit(&g_cbk[s], cb, memory_order_release); break; }
    }
    pthread_mutex_unlock(&g_cbmu);
    if (!l) { static int once; if (!once++) LOG("[RED] DM_GR=2: more than %d NVN command buffers: the rest record as NVN", CBN); }
    return l;
}
int gr_nvn_begin(void *cb);
int gr_nvn_begin(void *cb) {
    if (!nvn_mode()) return 0;
    gr_list *l = cb_list(cb, 1); if (!l) return 0;
    l->cur = l->first; l->end = l->first + CHUNK - 8; l->bytes = l->ncmd = l->ndraw = 0; l->recording = 1; l->cacheable = -1;
    l->serial = atomic_fetch_add(&g_serial, 1) + 1;
    return 1;
}
uint64_t gr_nvn_end(void *cb);
uint64_t gr_nvn_end(void *cb) {   // 0: not recording into a gr list
    if (!nvn_mode()) return 0;
    gr_list *l = cb_list(cb, 0); if (!l || !l->recording) return 0;
    grc_hdr *h = (grc_hdr *)l->cur; h->op = GRC_END; h->size = 8;
    l->recording = 0;
    return (uint64_t)(uintptr_t)l;
}
static const gr_list *as_list(uint64_t h) { const gr_list *g = (const gr_list *)(uintptr_t)h; return g && g->magic == GR_LIST_MAGIC ? g : NULL; }
int gr_nvn_call(void *cb, uint64_t handle);
int gr_nvn_call(void *cb, uint64_t handle) {   // 1: recorded as a call of a gr list (else hle_nvn records an NVN call)
    if (!nvn_mode()) return 0;
    const gr_list *g = as_list(handle); if (!g) return 0;
    gr_list *l = cb_list(cb, 0); if (!l || !l->recording) { static int once; if (!once++) LOG("[RED] DM_GR=2: a gr list called from an NVN command buffer that is not recording into gr: left out"); return 1; }
    PUT(l, GRC_CALL, grc_call)->list = g;
    return 1;
}
// QueueSubmitCommands: the n handles become one submission (a list of calls, from a ring that outlives the replay queue's lag), in order with fences and presents
int gr_nvn_submit(int n, const uint64_t *h);
int gr_nvn_submit(int n, const uint64_t *h) {
    if (!nvn_mode()) return 0;
    enum { SR = 16 }; static gr_list *ring[SR]; static unsigned ri; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    gr_list *l = ring[ri % SR]; if (!l) { l = calloc(1, sizeof *l); if (!l) abort(); l->magic = GR_LIST_MAGIC; l->first = chunk_new(); *(uint8_t **)(l->first + CHUNK - 8) = NULL; ring[ri % SR] = l; } ri++;
    l->cur = l->first; l->end = l->first + CHUNK - 8; l->bytes = l->ncmd = l->ndraw = 0; l->recording = 1; l->cacheable = -1; l->serial = atomic_fetch_add(&g_serial, 1) + 1;
    for (int i = 0; i < n; i++) {
        const gr_list *g = as_list(h[i]);
        if (g) PUT(l, GRC_CALL, grc_call)->list = g;
        else if (h[i]) { uint8_t *p = put(l, GRC_NVN, sizeof(grc_hdr) + 16); op_hdr oh = { OP_CALL, 16 }; memcpy(p, &oh, 8); memcpy(p + 8, &h[i], 8); }   // (an NVN list: called as NVN's own)
    }
    grc_hdr *e = (grc_hdr *)l->cur; e->op = GRC_END; e->size = 8; l->recording = 0;
    pthread_mutex_unlock(&mu);
    extern int nvn_rq_gr(const void *l, const void *nvn, uint64_t serial) __attribute__((weak));
    if (!(nvn_rq_gr && nvn_rq_gr(l, NULL, l->serial))) gr_exec_submit(l);
    return 1;
}
// gr's own commands from a host version of one of Game Freak's functions (gr_api_arc.c), into the list the NVN command buffer records into; NULL: not recording into gr
int gr_nvn_mode(void) { return nvn_mode(); }
int gr_stage2(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR"); v = e && atoi(e) == 2; } return v; }   // (DM_GR=2 on Legends: Arceus / Scarlet / Violet: every command buffer records into gr)
int gr_nvn_recording(void *cb);   // (the command buffer records into a gr list now: gr_nvn_put would give room)
int gr_nvn_recording(void *cb) {
    gr_list *l = reg_find(cb); if (l) return l->recording;
    if (!nvn_mode()) return 0;
    l = cb_list(cb, 0); return l && l->recording;
}
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload) { return rec_put(cb, op, payload); }
