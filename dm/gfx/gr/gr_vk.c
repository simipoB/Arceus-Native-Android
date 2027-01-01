// The game renderer's Vulkan side (gr_vk.h) on the native renderer's device, images, shaders and pipelines (dm/gfx/native/nr.h: only what it exports). The pass
//   set-up, descriptor writes and draw follow nr_exec.c's (e4's) as they are, with two differences:
//   - passes take their contents from secondary command buffers (Adreno: a pass is all-inline or all-secondary), and a secondary may be kept and run in later frames;
//   - so a secondary owns its descriptor sets and scratch memory (the native renderer's are per submission and reset when it completes), freed with it once the GPU
//     is done with every submission that ran it. A secondary that read the game's memory at record time (handles kept in uniform buffers, misaligned uniform
//     snapshots) is marked volatile: gr_exec does not keep it past its frame.
// When the native renderer's own interface for this (nr_gr.h, e4's) lands, this file moves onto it.
#include "gr_api.h"
#include "gr_vk.h"
#include "../native/nr.h"
#include "../tex/nvn_fmt_vk.h"
#include "game_profile.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <math.h>
#include "../../host/dm.h"
#pragma weak module_of
#pragma weak dm_fault_hook_register
#include <sys/mman.h>
#include <stdatomic.h>
#include <signal.h>
#include <time.h>

static PFN_vkCmdExecuteCommands p_vkCmdExecuteCommands;
static PFN_vkFreeDescriptorSets p_vkFreeDescriptorSets;
static PFN_vkDestroyDescriptorPool p_vkDestroyDescriptorPool;
static VkCommandPool g_pool;

// ---------- Secondaries and what they own ----------
typedef struct { int pool; } gr_dset;   // (the pool a set came from: its count of live sets goes down when the secondary goes)
typedef struct gr_chunk { VkBuffer buf; VkDeviceMemory mem; uint8_t *map; VkDeviceSize base, size, used; int own; struct gr_chunk *next; } gr_chunk;
struct gr_vk_cb {
    VkCommandBuffer cb;
    gr_dset *sets; int nsets, capsets;
    gr_chunk *arena;
    int volatile_;            // read the game's memory at record time: not to be kept past its frame
    uint64_t ids[4];          // the texture and sampler descriptor IDs it bound, as a 256-bit filter (gr_vk_cb_uses: kept until one of them changes)
    uint64_t fence;           // freed once this submission is done (set at free)
    int prim;                 // (inline mode: cb is the submission's primary, no secondary of its own: gr_vk_inline)
    struct gr_vk_cb *next;
};
int gr_vk_cb_volatile(const gr_vk_cb *cb);
int gr_vk_cb_volatile(const gr_vk_cb *cb) { return cb && cb->volatile_; }
static unsigned id_bit(int kind, int id) { return (unsigned)(((uint64_t)(uint32_t)id * 2 + (unsigned)kind) * 0x9e3779b97f4a7c15ull >> 56); }
static void cb_id(gr_vk_cb *c, int kind, int id) { if (id) { unsigned b = id_bit(kind, id); c->ids[b >> 6] |= 1ull << (b & 63); } }
int gr_vk_cb_uses(const gr_vk_cb *cb, int kind, int id);
int gr_vk_cb_uses(const gr_vk_cb *cb, int kind, int id) { unsigned b = id_bit(kind, id); return cb && (cb->ids[b >> 6] >> (b & 63) & 1); }

// Descriptor pools, each with its count of live sets: a set is never freed on its own (on Adreno vkFreeDescriptorSets was ~10 % of the CPU, S25+ 11-30 profile);
//   a pool whose sets have all gone is reset whole and used again. Sets come from the current pool, then from an empty one, then from a new one
static VkDescriptorPool g_dpools[256]; static int g_dlive[256], g_ndpool, g_dcur = -1;
static PFN_vkResetDescriptorPool p_vkResetDescriptorPool;
static int dpool_new(void) {
    VkDescriptorPoolSize ps[] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096 * 16 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096 * 8 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096 * 24 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096 * 4 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096 * 4 }, { VK_DESCRIPTOR_TYPE_SAMPLER, 4096 * 2 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 4096 * 2 }, { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 4096 * 2 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096 * 16 } };
    VkDescriptorPoolCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4096, .poolSizeCount = sizeof ps / sizeof ps[0] - (nr_dynubo_on() ? 0 : 1), .pPoolSizes = ps };
    if (g_ndpool == 256) { NRED_ONCE(208, "DM_GR=2: 256 descriptor pools, all in use"); return -1; }
    VkDescriptorPool p = VK_NULL_HANDLE;
    if (nrv.vkCreateDescriptorPool(N.dev, &ci, NULL, &p) != VK_SUCCESS) return -1;
    g_dpools[g_ndpool] = p; g_dlive[g_ndpool] = 0;
    if (!((g_ndpool + 1) & 7)) NLOG("[gr] descriptor pools %d", g_ndpool + 1);
    return g_ndpool++;
}
static void dpool_release(int i) {   // (a set of pool i has gone)
    if (i < 0 || i >= g_ndpool) return;
    if (--g_dlive[i] == 0 && i != g_dcur && p_vkResetDescriptorPool) p_vkResetDescriptorPool(N.dev, g_dpools[i], 0);
}
static VkDescriptorSet cb_set(gr_vk_cb *c, VkDescriptorSetLayout l) {
    for (int tries = 0; tries < 3; tries++) {
        if (g_dcur < 0) { g_dcur = -1; for (int i = 0; i < g_ndpool && g_dcur < 0; i++) if (!g_dlive[i]) g_dcur = i; if (g_dcur < 0 && (g_dcur = dpool_new()) < 0) return VK_NULL_HANDLE; }
        VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dpools[g_dcur], .descriptorSetCount = 1, .pSetLayouts = &l };
        VkDescriptorSet s = VK_NULL_HANDLE;
        if (nrv.vkAllocateDescriptorSets(N.dev, &ai, &s) == VK_SUCCESS) {
            if (c->nsets == c->capsets) { int nc = c->capsets ? c->capsets * 2 : 64; gr_dset *ns = realloc(c->sets, sizeof *ns * (size_t)nc); if (!ns) return VK_NULL_HANDLE; c->sets = ns; c->capsets = nc; }
            c->sets[c->nsets++] = (gr_dset){ g_dcur }; g_dlive[g_dcur]++; return s;
        }
        // (the current pool is full: it is left, reset once its last set goes; an empty pool, reset already, or a new one takes over)
        int full = g_dcur; g_dcur = -1;
        if (!g_dlive[full] && p_vkResetDescriptorPool) p_vkResetDescriptorPool(N.dev, g_dpools[full], 0);
    }
    return VK_NULL_HANDLE;
}
// Arena chunks: 128 KB pieces of 16 MB allocations, kept on a free list when their secondary goes. One allocation per secondary made a mapping each (every
//   mapped VkDeviceMemory is one in /proc/self/maps): thousands of one-frame secondaries in a load took the process past its mapping limit (S25+ 11-30: 7k → 58k
//   mappings, then the allocator's map error abort). Larger requests keep an allocation of their own
enum { ACHUNK = 128u << 10, ASLAB = 16u << 20 };
#define ARENA_USAGE (VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT)
#define ARENA_MEM (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
static pthread_mutex_t g_arena_mu = PTHREAD_MUTEX_INITIALIZER;
static gr_chunk *g_chunk_free; static int g_nslab;
static gr_chunk *chunk_get(void) {
    pthread_mutex_lock(&g_arena_mu);
    if (!g_chunk_free) {
        VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL;
        VkBuffer buf = nr_buf_make(ASLAB, ARENA_USAGE, ARENA_MEM, &map, &mem);
        gr_chunk *ks = buf && map ? calloc(ASLAB / ACHUNK, sizeof *ks) : NULL;
        if (!ks) { pthread_mutex_unlock(&g_arena_mu); return NULL; }   // (the slab's own memory is never given back: chunks go round)
        for (unsigned i = 0; i < ASLAB / ACHUNK; i++) { ks[i] = (gr_chunk){ .buf = buf, .mem = mem, .map = (uint8_t *)map + (size_t)i * ACHUNK, .base = (VkDeviceSize)i * ACHUNK, .size = ACHUNK };
            ks[i].next = g_chunk_free; g_chunk_free = &ks[i]; }
        if (!(g_nslab++ & 15)) NLOG("[gr] arena slabs %d (%d MB)", g_nslab, g_nslab * (ASLAB >> 20));
    }
    gr_chunk *k = g_chunk_free; g_chunk_free = k->next;
    pthread_mutex_unlock(&g_arena_mu);
    k->used = 0; k->next = NULL; return k;
}
static void chunk_put(gr_chunk *k) {
    if (k->own) { nrv.vkDestroyBuffer(N.dev, k->buf, NULL); nrv.vkFreeMemory(N.dev, k->mem, NULL); free(k); return; }
    pthread_mutex_lock(&g_arena_mu); k->next = g_chunk_free; g_chunk_free = k; pthread_mutex_unlock(&g_arena_mu);
}
static void *cb_arena(gr_vk_cb *c, VkDeviceSize n, VkDeviceSize align, VkBuffer *b, VkDeviceSize *off) {
    if (!align) align = 16;
    gr_chunk *k = c->arena;
    if (!k || ((k->used + align - 1) & ~(align - 1)) + n > k->size) {
        if (n + align > ACHUNK) {
            k = calloc(1, sizeof *k); if (!k) return NULL;
            void *map = NULL; k->buf = nr_buf_make(n + align, ARENA_USAGE, ARENA_MEM, &map, &k->mem);
            if (!k->buf || !map) { free(k); return NULL; }
            k->map = map; k->size = n + align; k->own = 1;
        } else if (!(k = chunk_get())) return NULL;
        k->next = c->arena; c->arena = k;
    }
    VkDeviceSize o = (k->used + align - 1) & ~(align - 1); k->used = o + n; *b = k->buf; *off = k->base + o;
    return k->map + o;
}

static gr_vk_cb *g_dead; static uint64_t g_frame_fence;
enum { CB_KEEP = 2048 }; static VkCommandBuffer g_cb_free[CB_KEEP]; static int g_ncb_free;
static gr_vk_cb *g_cbs_free[CB_KEEP]; static int g_ncbs_free;
int gr_vk_live, gr_vk_dead_n;   // (secondaries alive, and of them waiting for the GPU: DM_GR_MAPS)
static void cb_destroy(gr_vk_cb *c) {
    gr_vk_live--; gr_vk_dead_n--;
    if (c->prim) c->cb = VK_NULL_HANDLE;   // (the primary is the submission's own)
    // (kept and begun again, without a reset of its own: a begin resets it, the pool allowing that. Freed and made anew, each frame's several hundred went
    //   through the kernel for their memory (S25+ 11-30 profile: 47 % of the CPU in ioctl, 13 % in mmap / munmap / madvise). A RELEASE_RESOURCES reset crashed
    //   Adreno before, while draws could still go out without a descriptor set)
    if (c->cb) { if (g_ncb_free < CB_KEEP) g_cb_free[g_ncb_free++] = c->cb; else nrv.vkFreeCommandBuffers(N.dev, g_pool, 1, &c->cb); }
    for (int i = 0; i < c->nsets; i++) dpool_release(c->sets[i].pool);
    for (gr_chunk *k = c->arena, *nx; k; k = nx) { nx = k->next; chunk_put(k); }
    // (the struct and its set list kept for the next secondary: malloc / free of them was ~14 % of the CPU with its locks, S25+ 11-30 profile)
    if (g_ncbs_free < CB_KEEP) { gr_dset *sets = c->sets; int cap = c->capsets; memset(c, 0, sizeof *c); c->sets = sets; c->capsets = cap; g_cbs_free[g_ncbs_free++] = c; }
    else { free(c->sets); free(c); }
}
static PFN_vkTrimCommandPool p_vkTrimCommandPool;
static void sweep_dead(void) {   // (the secondaries whose last submission the GPU has finished)
    gr_vk_cb **pp = &g_dead; int n = 0;
    while (*pp) { gr_vk_cb *c = *pp; if (nr_wait(c->fence, 0)) { *pp = c->next; cb_destroy(c); n++; } else pp = &c->next; }
    // (freed command buffers' memory stays with the pool at its high-water mark: Adreno kept four mappings for each of thousands after they went, S25+ 11-30)
    (void)n;   // (no trim: what the pool keeps is what the kept command buffers above use again)
}

// ---------- Frame ----------
static int setup(void) {
    if (g_pool) return 1;
    nr_init(); if (!N.dev) return 0;
    p_vkCmdExecuteCommands = nr_mt_exec_fn((PFN_vkCmdExecuteCommands)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdExecuteCommands"));   // (DM_NR_MT: on the stand-in, recorded for the workers)
    p_vkFreeDescriptorSets = (PFN_vkFreeDescriptorSets)nrv.vkGetDeviceProcAddr(N.dev, "vkFreeDescriptorSets");
    p_vkDestroyDescriptorPool = (PFN_vkDestroyDescriptorPool)nrv.vkGetDeviceProcAddr(N.dev, "vkDestroyDescriptorPool");
    p_vkResetDescriptorPool = (PFN_vkResetDescriptorPool)nrv.vkGetDeviceProcAddr(N.dev, "vkResetDescriptorPool");
    p_vkTrimCommandPool = (PFN_vkTrimCommandPool)nrv.vkGetDeviceProcAddr(N.dev, N.props.apiVersion >= VK_API_VERSION_1_1 ? "vkTrimCommandPool" : "vkTrimCommandPoolKHR");
    VkCommandPoolCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = N.qf };
    if (!p_vkCmdExecuteCommands || !p_vkFreeDescriptorSets || nrv.vkCreateCommandPool(N.dev, &ci, NULL, &g_pool) != VK_SUCCESS) { NLOG("[RED] DM_GR=2: no command pool for the game renderer"); return 0; }
    NLOG("[gr] the game renderer runs on the native renderer's device");
    return 1;
}
// Textures the CPU wrote since the last frame (hle_nvn.c tex_cpu_written): kept secondaries bind them without asking for them again, so each is brought up to date
//   (the native renderer's own upload, nr_img_ready) at the start of the next frame. Copies of the objects: the game may reuse them
static tex_t g_cpuw[512]; static int g_ncpuw, g_cpuw_lost; static pthread_mutex_t g_cpuw_mu = PTHREAD_MUTEX_INITIALIZER;
void gr_note_cpu_written(const tex_t *t);
void gr_note_cpu_written(const tex_t *t) {
    if (!g_pool || !t) return;   // (before gr's first frame nothing is kept)
    pthread_mutex_lock(&g_cpuw_mu);
    int dup = 0; for (int i = 0; i < g_ncpuw && !dup; i++) dup = g_cpuw[i].mem == t->mem && g_cpuw[i].serial == t->serial;
    if (!dup) { if (g_ncpuw < 512) g_cpuw[g_ncpuw++] = *t; else g_cpuw_lost = 1; }
    pthread_mutex_unlock(&g_cpuw_mu);
}
static void cpuw_flush(void) {
    pthread_mutex_lock(&g_cpuw_mu);
    for (int i = 0; i < g_ncpuw; i++) { nr_img *x = nr_img_for(&g_cpuw[i]); if (x && x->img) nr_img_ready(x, &g_cpuw[i]); }
    g_ncpuw = 0; int lost = g_cpuw_lost; g_cpuw_lost = 0;
    pthread_mutex_unlock(&g_cpuw_mu);
    if (lost) NRED_ONCE(207, "DM_GR=2: more than 512 textures written by the CPU in a frame: some may show old content in kept secondaries");
}
static void gsplit_frame(void); static void vrs_frame(void);
void gr_vk_frame_begin(void) { if (!setup()) return; sweep_dead(); nr_sub_begin(); g_frame_fence = nr_next_fence(); cpuw_flush(); gsplit_frame(); vrs_frame(); }
static void gbar_due_out(void); static int gnarrow_on(void); static uint64_t g_gnarrow, g_gbreak;
static void tb_log(void);
static void ch_flush(void); static void mm_log(void);
void gr_vk_frame_end(void) { if (g_nr_sub) { ch_flush(); mm_log(); gbar_due_out(); nr_sub_commit(); } { static int st = -1; if (st < 0) st = getenv("DM_GR_STATS") != NULL; if (st) tb_log(); }
    { static uint64_t f; if (gnarrow_on() && ++f % 1800 == 0) NLOG("[gr] barriers: %llu narrow, %llu passes ended for a vertex-side read", (unsigned long long)g_gnarrow, (unsigned long long)g_gbreak); } }
void gr_vk_drain(void);
void gr_vk_drain(void) { nr_finish(); sweep_dead(); }   // (the GPU done with everything submitted: what waited for it goes now)
static VkCommandBuffer PRI(void) { return g_nr_sub ? g_nr_sub->cb : VK_NULL_HANDLE; }
int gr_vk_inline(void);   // (inline mode, below)

// ---------- Passes (as nr_exec.c's pass_begin, its contents from secondaries) ----------
static struct { int open, rp, pidx, stw, narrow, dsw, dsr; uint8_t skip[9]; uint32_t cfmt[8], dfmt; int ncolor, hd, hs; uint32_t w, h, layers, samples; nr_img *ax[9]; uint32_t aw[9], ah[9], al[9];
                float scx, scy; int scaled; int anystw, shrunk; uint16_t none_m, wr_m, ln_m; int32_t ar[4], u[4]; const void *rtmem[9]; int again; int defer, dsplit, hbad; int lay_on; uint32_t lay, lay_lvl; uint32_t vrs; int vrs_pri; } P;   // (tile levers, below: slots begun with store NONE, slots written (and TL_TEST), slots begun with load NONE, the render area, the union drawn, a restart's second part)   // (resolution scale, nr_exec.c's: the attachments' own size over the game's; viewports, scissors and clears are multiplied by it)   // (rp: begun as a render pass, nr_rp.c)
// ---------- Loads left out (DM_GR_LOADSKIP, ld_cover below; before 12-09 learnt over 3 frames per place, with a wrong frame when a place changed)
static uint64_t g_ld_skipped;
static int ldskip_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_LOADSKIP"); v = e ? atoi(e) : 0; if (v) NLOG("[gr] loads left out (DM_GR_LOADSKIP=%d)%s", v, v == 2 ? ": as magenta, a test" : ""); } return v; }
static int fs_kills(nr_shader *fs) {   // (OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation: some pixels may go unwritten)
    if (!fs || !fs->nw) return 1;
    static nr_shader *seen[4096]; static uint8_t res[4096]; unsigned h = (unsigned)(((uintptr_t)fs >> 4) * 2654435761u) & 4095;
    for (unsigned k = 0; k < 4096; k++, h = (h + 1) & 4095) { if (seen[h] == fs) return res[h]; if (!seen[h]) break; }
    if (!nr_code_hold(fs)) return 1;
    int r = 0; for (size_t i = 5; i < fs->nw; ) { uint32_t wc = fs->code[i] >> 16, op = fs->code[i] & 0xffff; if (!wc) { r = 1; break; } if (op == 252 || op == 4416 || op == 5380) { r = 1; break; } i += wc; }
    nr_code_let(fs); if (!seen[h]) { seen[h] = fs; res[h] = (uint8_t)r; } return r;
}
static uint32_t fmt_chans(uint32_t f) {   // (the channel-mask bits a format has)
    switch (f) { case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT:
        case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: return 3;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return 7;
    default: return 15; }
}
// ---------- Crowd watch (DM_CROWD_WATCH=1, a probe for Sword / Shield's stadium-crowd flicker above 30): at each draw with a crowd pixel shader, the row the
//   shader picks (fragment c5[5].y, fma(y, -1/16, 0.9688)) is logged when it changes, with the time; and the uniform's page is write-protected so the first
//   game write to it is caught: its pc and lr logged as main+offsets (the code that writes the crowd's constants). DM_CROWD_WATCH_FS=<hex,...> other shaders
static const char *CW_FS = "0b9e4494bac9945e,120f1d670f2b0c4e,3ac35ea0cef56543,58e04e62a3a84283,5d68b595a8366588,d3a572c8f2fc89ca,e590f71c50e276ad,f82b2b782d6136a6";
static int cw_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_CROWD_WATCH"); v = e && !strcmp(e, "1"); } return v; }
static _Atomic uintptr_t cw_pg, cw_lo;   // the armed page, the watched word
static struct { _Atomic uint64_t pc, lr, at; _Atomic int hit; } cw_ring[64];
static _Atomic unsigned cw_n;
static int cw_fault(void *addr, int is_write, void *uc) {
    uintptr_t pg = atomic_load(&cw_pg), a = (uintptr_t)addr, ps = (uintptr_t)getpagesize();
    if (!pg || !is_write || (a & ~(ps - 1)) != pg) return 0;
#if defined(__aarch64__) && defined(__linux__)
    unsigned i = atomic_fetch_add(&cw_n, 1);
    if (i < 64) { const ucontext_t *u = uc; uintptr_t lo = atomic_load(&cw_lo);
        atomic_store(&cw_ring[i].pc, (uint64_t)u->uc_mcontext.pc); atomic_store(&cw_ring[i].lr, (uint64_t)u->uc_mcontext.regs[30]);
        atomic_store(&cw_ring[i].at, (uint64_t)a); atomic_store(&cw_ring[i].hit, a + 8 > lo && a < lo + 4 ? 2 : 1); }
#else
    (void)uc;
#endif
    mprotect((void *)pg, ps, PROT_READ | PROT_WRITE); atomic_store(&cw_pg, 0); return 1;   // (re-armed at the next crowd draw)
}
static void cw_off(uintptr_t a, char *o, size_t n) { module_t *m = module_of ? module_of((void *)a) : NULL; if (m) snprintf(o, n, "%s+%#llx", m->name, (unsigned long long)(a - (uintptr_t)m->base)); else snprintf(o, n, "%#llx", (unsigned long long)a); }
static void cw_draw(nr_prog *pr, const gr_bindings *B) {
    if (!cw_on() || !pr->sh[1] || !dm_fault_hook_register) return;
    static const char *fs; if (!fs) { fs = getenv("DM_CROWD_WATCH_FS"); if (!fs || !*fs) fs = CW_FS; }
    if (!strstr(fs, pr->sh[1]->hex)) return;
    static int init; if (!init) { init = 1; dm_fault_hook_register(cw_fault); LOG("crowd watch: on (%s)", fs); }
    uint64_t ub = B->ubo[1][5].addr; if (!ub || B->ubo[1][5].size < 0x58) return;
    uintptr_t w = (uintptr_t)ub + 0x54; float v; memcpy(&v, (const void *)w, 4);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double ms = ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
    static float last[8]; static uintptr_t lw[8]; static int nl; static double t0;
    if (!t0) t0 = ms;
    int j = 0; while (j < 8 && lw[j] && lw[j] != w) j++;
    if (j < 8 && (!lw[j] || last[j] != v) && nl < 4000) { LOG("crowd watch: %.1f ms buffer %d row %g (%#llx)", ms - t0, j, v, (unsigned long long)w); nl++; last[j] = v; lw[j] = w; }
    unsigned n = atomic_load(&cw_n); static unsigned done;
    for (; done < n && done < 64; done++) { char a[64], b[64]; uint64_t pc = atomic_load(&cw_ring[done].pc); if (!pc) break;
        cw_off((uintptr_t)pc, a, sizeof a); cw_off((uintptr_t)atomic_load(&cw_ring[done].lr), b, sizeof b);
        LOG("crowd watch: write %s to the crowd constants' page at pc %s lr %s (+%#llx in the page)", atomic_load(&cw_ring[done].hit) == 2 ? "OF THE ROW" : "", a, b,
            (unsigned long long)(atomic_load(&cw_ring[done].at) & ((uintptr_t)getpagesize() - 1))); }
    if (n < 64 && !atomic_load(&cw_pg)) { uintptr_t ps = (uintptr_t)getpagesize(), pg = w & ~(ps - 1); atomic_store(&cw_lo, w); atomic_store(&cw_pg, pg); mprotect((void *)pg, ps, PROT_READ); }
}
// ---------- Tile levers (12-09). On a tiler (Mali, PowerVR, mid-range Adreno) every pass loads its targets into tile memory and stores them back; the game was made
//   for the Switch's immediate GPU, where that costs nothing. Each lever is its own switch, A/B'd on the PC goldens of all three games (the pictures with it on and
//   off compared byte for byte). The learnt ones are learnt per place in the frame (nr_st_pass_next, as the stores left out) and GUARDED: a draw or clear that
//   breaks what was learnt ends the pass before it is recorded, and the pass begins again at the same place with what it needs (the restart: what was drawn so
//   far was stored or left as it was, so nothing is lost and no frame is wrong while the table learns again).
//   - DM_GR_STORE_NONE (on where the device has store op NONE: Vulkan 1.3, VK_KHR / VK_EXT_load_store_op_none; VK_QCOM_render_pass_store_ops with render passes;
//     =0 off): an attachment the pass loads and writes nothing into is not written back (STORE_OP_NONE: memory keeps what it held). Read-only depth under sky,
//     fog, water, particles and transparents over a prepass (Scarlet ~35 passes a frame), the targets of an MRT set a pass leaves alone. Exact by the restart.
//   - DM_GR_LOAD_NONE (Qualcomm and, since 12-31, PowerVR where VK_KHR / VK_EXT_load_store_op_none is listed; =1 any GPU with it, =0 off): a store NONE target that the pass does not read
//     either is not loaded (LOAD_OP_NONE; memory is not touched, inside the pass the target is undefined). A colour slot is read by a write (blending, a partial
//     write) or by a draw that samples it, which ends the pass (gr_vk_hazard); depth / stencil also by a test, learnt per place (TL_TEST in the slots written)
//     and guarded as a write is; a draw sampling the pass's own depth (P.dsr) counts as a test. Depth and stencil go together.
//   - DM_GR_AREA (render area; on, =0 off): the pass begins over the union of what its draws and clears touched at that place before (scissor, and for filled triangles
//     the viewport, a pixel wider), not the whole target, where smaller; its loads and stores then cover that rectangle only. Not for a pass that clears as it
//     begins (a clear's load op covers the render area only; the game cleared the whole target).
//   - Either is left out of a pass whose depth / stencil store is left out (DONT_CARE, the stores-left-out table): a restart there would lose depth written before it.
//   - With kept secondaries (DM_GR_CACHE) a pass's draws are not seen one by one here: both off.
static int store_none_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_STORE_NONE"); int dev = N.store_none == 1 || (N.store_none == 2 && nr_rp_on());
    v = !(e && !strcmp(e, "0")) && dev && gr_vk_inline(); NLOG("[gr] tile: store op NONE for attachments a pass writes nothing into: %s", v ? "on" : !dev ? "off (no store op NONE on this device)" : "off"); } return v; }
static int hazard_mode(void) { static int m = -1; if (m < 0) { const char *x = getenv("DM_NR_HAZARD"); m = !x ? 2 : !strcmp(x, "0") ? 0 : !strcmp(x, "log") ? 1 : 2; } return m; }
static int load_none_on(void) { static int v = -1; if (v < 0) { v = N.load_none && store_none_on() && hazard_mode() == 2;
    NLOG("[gr] tile: load op NONE for those a pass does not read either: %s", v ? "on (DM_GR_LOAD_NONE=0 off)" : !N.load_none ? "off (DM_GR_LOAD_NONE, or no load op NONE on this device)" : "off"); } return v; }
enum { TL_TEST = 1 << 9 };   // (beside the slots written: depth / stencil read, by a test or sampled)
// DM_GR_TILE_TEST=1 (PC test of the restart): every place taken as learnt, with nothing written and nothing drawn but the op beginning the pass, so nearly every
//   later draw or clear restarts its pass; the pictures must come out the same as with the levers off
//   =2: nor the op beginning the pass (its first draw or clear restarts it at once; the pass begun again is left to the real table, so it cannot loop)
static int tile_test(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_TILE_TEST"); v = e ? atoi(e) : 0; if (v) NLOG("[gr] tile: restart test (DM_GR_TILE_TEST=%d)", v); } return v; }
static int area_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_AREA"); v = !(e && !strcmp(e, "0")) && gr_vk_inline(); if (v) NLOG("[gr] tile: render area from what the passes draw (DM_GR_AREA; =0 off)"); } return v; }
enum { TL_P = 1024 };
static struct { const void *mem[9]; uint32_t w, h; uint16_t seen, wrote; uint8_t viol, full, disp, dbad; int32_t u[4]; } g_tl[TL_P];   // (disp: ended by a compute dispatch, dbad: dispatches there that could not go before it)   // (per place: its targets, frames seen, slots ever written, area restarts, the union drawn)
static struct { int on, pidx; const void *mem[9]; } g_again;   // (a restart: the next pass begun on the same targets takes this place again)
static struct { const gr_draw_state *S; const p_draw *dw; const p_draw_idx *di; const p_clear_color *cc; const p_clear_ds *cds; } NX;   // (the op that begins the pass: gr_vk_next_op)
static uint64_t g_tl_none, g_tl_area, g_tl_rw, g_tl_ra, g_tl_unsafe, g_tl_lnone, g_tl_rt;   // (g_tl_lnone: passes with a load NONE, g_tl_rt: ended for a read of one)
static uint64_t g_sup_made, g_sup_kept;   // (gr_sup: support blocks written, bound again)
static const gr_bindings *g_opB;   // (the bindings of the draw gr_exec.c is at: gr_vk_bounce_prepare, before any begin for it)
static struct { uint64_t passes, ld, st, ldn, stn, px, pxfull; } TB;   // (this submission's attachment traffic, DM_GR_STATS: bytes as a tiler moves them, over the render area)
void gr_vk_next_op(const gr_draw_state *S, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds);
void gr_vk_next_op(const gr_draw_state *S, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds) { NX.S = S; NX.dw = dw; NX.di = di; NX.cc = cc; NX.cds = cds; }
static VkRect2D scissor_rect(const gr_draw_state *S); static int draw_writes_ds(const gr_draw_state *S);
static int rect_empty(const int32_t r[4]) { return r[2] <= r[0] || r[3] <= r[1]; }
static void rect_join(int32_t u[4], const int32_t r[4]) { if (rect_empty(r)) return; if (rect_empty(u)) { memcpy(u, r, 16); return; }
    if (r[0] < u[0]) u[0] = r[0]; if (r[1] < u[1]) u[1] = r[1]; if (r[2] > u[2]) u[2] = r[2]; if (r[3] > u[3]) u[3] = r[3]; }
static int vertex_side_extra(nr_prog *pr) { return pr && (pr->sh[2] || pr->sh[3] || pr->sh[4]); }   // (tessellation / geometry: what is rasterised is not the draw's primitives)
static int tri_prim(int prim) { return prim >= NVN_DRAW_PRIMITIVE_TRIANGLES && prim <= NVN_DRAW_PRIMITIVE_POLYGON; }
// what an op of the open pass writes (slots 0-7 colour, 8 depth / stencil) and the pixels it may touch (x0 y0 x1 y1 in the attachments' pixels; empty: none)
static void op_effect(const gr_draw_state *S, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds, uint16_t *wm, int32_t r[4]) {
    VkRect2D sc = scissor_rect(S); r[0] = sc.offset.x; r[1] = sc.offset.y; r[2] = sc.offset.x + (int32_t)sc.extent.width; r[3] = sc.offset.y + (int32_t)sc.extent.height; *wm = 0;
    if (cc) { if (cc->index >= 0 && cc->index < 8 && P.ax[cc->index]) *wm = (uint16_t)(1u << cc->index); return; }
    if (cds) { if (P.ax[8] && ((cds->depth_mask && P.hd) || (cds->stencil_mask && P.hs))) *wm = 1u << 8; return; }
    if (!dw && !di) { *wm = 0x1ff | TL_TEST; return; }
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g); nr_shader *fs = pr ? pr->sh[1] : NULL;
    for (int i = 0; i < P.ncolor && i < 8; i++) { if (!P.ax[i]) continue;
        uint32_t m = S->chmask.mask >> (4 * i) & 0xf; if (fs && fs->color_known && !(fs->color_mask >> i & 1)) m = 0;
        if (!pr || (m & fmt_chans(P.cfmt[i]))) *wm |= (uint16_t)(1u << i); }
    if (P.ax[8] && (!pr || draw_writes_ds(S))) *wm |= 1u << 8;
    if (P.ax[8] && (!pr || (P.hd && S->ds.dt) || (P.hs && S->ds.st))) *wm |= TL_TEST;
    if (pr && !vertex_side_extra(pr) && tri_prim(dw ? dw->prim : di->prim) && S->poly.mode == NVN_POLYGON_MODE_FILL && S->nvp > 0) {   // (filled triangles stay inside the viewport: one pixel more each side, for any rounding)
        float vx = S->vp[0][0], vy = S->vp[0][1], vw = S->vp[0][2], vh = S->vp[0][3]; if (P.scaled) { vx *= P.scx; vw *= P.scx; vy *= P.scy; vh *= P.scy; }
        float x0 = vw < 0 ? vx + vw : vx, x1 = vw < 0 ? vx : vx + vw, y0 = vh < 0 ? vy + vh : vy, y1 = vh < 0 ? vy : vy + vh;
        int32_t v[4] = { (int32_t)floorf(x0) - 1, (int32_t)floorf(y0) - 1, (int32_t)ceilf(x1) + 1, (int32_t)ceilf(y1) + 1 };
        if (v[0] > r[0]) r[0] = v[0]; if (v[1] > r[1]) r[1] = v[1]; if (v[2] < r[2]) r[2] = v[2]; if (v[3] < r[3]) r[3] = v[3]; }
}
// before a draw or clear in the open pass (gr_exec.c): 1 when it breaks what the pass began with (writes an attachment begun with store NONE, or touches pixels
//   outside the render area): the caller ends the pass first, and the next begin on these targets takes this place again with the table corrected
static int g_lay_block; static uint64_t g_lay_broken;   // (DM_GR_LAYERED, below)
static int g_nfw; static uint64_t g_fw_broke; static int fw_hits(uint64_t a, uint64_t n); static void fw_flush(VkCommandBuffer cb);   // (DM_GR_CBFWD, below)
int gr_vk_guard(const gr_draw_state *S, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds);
int gr_vk_guard(const gr_draw_state *S, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds) {
    if (P.open && P.lay_on && (dw || di)) {   // (DM_GR_LAYERED: a draw whose shaders cannot take the gl_Layer variant: the pass ends, the next begins on its one layer)
        const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g);
        if (S->tf_on || !pr || pr->sh[2] || pr->sh[3] || pr->sh[4] || !nr_vs_layer_ok(pr->sh[0])) { g_lay_block = 1; g_lay_broken++; return 1; } }
    if (P.open && g_nfw && ((di && (fw_hits(di->ibuf, (uint64_t)(di->count > 0 ? di->count : 1) * 4 + 64) || fw_hits(di->ind, 20 * 64))) || (dw && fw_hits(dw->ind, 16 * 64)))) { g_fw_broke++; return 1; }   // (DM_GR_CBFWD: index / indirect data)
    if (!P.open || P.pidx < 0 || P.pidx >= TL_P || !(store_none_on() || area_on())) return 0;
    uint16_t wm; int32_t r[4]; op_effect(S, dw, di, cc, cds, &wm, r);
    int bad = 0; __typeof__(g_tl[0]) *t = &g_tl[P.pidx];
    if (wm & P.none_m) { t->wrote |= wm; g_tl_rw++; bad = 1; }
    else if ((P.ln_m >> 8 & 1) && (wm & TL_TEST)) { t->wrote |= wm; g_tl_rt++; bad = 1; }   // (it tests depth or stencil that was not loaded)
    if (P.shrunk && !rect_empty(r) && (r[0] < P.ar[0] || r[1] < P.ar[1] || r[2] > P.ar[2] || r[3] > P.ar[3])) { rect_join(t->u, r); if (++t->viol >= 4) t->full = 1; g_tl_ra++; bad = 1; }
    if (bad) { g_again.on = 1; g_again.pidx = P.pidx; memcpy(g_again.mem, P.rtmem, sizeof g_again.mem);
        static uint64_t nl = 1; if (g_tl_rw + g_tl_ra + g_tl_rt >= nl) { NLOG("[gr] tile: passes begun again at their place: %llu for a write into a store NONE target, %llu for a draw outside the render area, %llu for a test of a load NONE target", (unsigned long long)g_tl_rw, (unsigned long long)g_tl_ra, (unsigned long long)g_tl_rt); nl *= 4; }
        return 1; }
    P.wr_m |= wm; rect_join(P.u, r);
    return 0;
}
// ---------- Dispatches before the pass (DM_GR_HOIST=1; 12-09): a compute dispatch ends the open pass (Vulkan has none inside a pass), and the game draws on into the
//   same targets after it: Scarlet's 960x540 particles (14 passes of one draw each, a dispatch between: an emitter's simulation), Legends: Arceus's 2560x1440
//   HDR + mask + depth (12 passes of 2-6 draws). On a tiler each split is a store and a load of the whole target set. Where a place was split so the frame before
//   (table: disp), its pass is recorded into a secondary and begun on the primary only when it ends; a dispatch while it is open is recorded on the primary at once,
//   before the pass's begin, when that changes nothing the draws see: the dispatch writes no image and no storage the pass's draws so far read (buffer ranges of
//   their uniform, storage, vertex, index and indirect buffers and the memory of their textures, generously sized), samples none of the pass's targets, and the
//   draws wrote no storage (a draw after the dispatch saw its writes before and still does; the draws before it ran before it, and read nothing it writes). Else
//   the pass ends there as before (dbad; four such and the place is no longer deferred). Not with carried clears waiting (they would move after the dispatch)
static int res_tid_gr(gr_vk_cb *c, const gr_bindings *B, int st, const spv_res *r, const nr_how *h);
//   Opt-in though identical on every golden: each deferred place costs a real secondary command buffer a frame, which on Adreno has been measured dear (CPU);
//   whether the store + load a merged split saves is worth more than that has to be measured on the phones (Mali, Adreno), not assumed
//   12-08: on by default on Arm's Mali (DM_GR_HOIST=0 off there; =1 on any GPU): the Mali cost model (dm/gfx/tools/mali_model.py, last of 4 repeated golden frames,
//   G615 class) puts it at Arceus field 37.4 -> 23.4 ms (12 of its passes were split by a particle dispatch between effect draws, each a store and load of
//   2560x1440 targets), Scarlet field3 13.0 -> 10.4, Shield route4 10.9 -> 10.0; pictures identical. Adreno stays opt-in (the secondary's CPU cost)
//   12-31: also on the PowerVR phones whose driver lists a load / store op NONE extension (Tensor G5 and later): a tile GPU too, whose maker's guide asks for as few loads and
//   stores as can be. No figure measured there. A BXM does not list it and stays as it was
static int hoist_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_HOIST"); int pvr = N.props.vendorID == 0x1010 && N.none_ext; v = (e && *e ? atoi(e) > 0 : N.props.vendorID == 0x13B5 || pvr) && gr_vk_inline();
    if (v) NLOG("[gr] tile: dispatches recorded before the pass they split (DM_GR_HOIST%s)", e && *e ? "" : pvr ? ": default on this PowerVR, 0 off" : ": default on Arm's Mali"); } return v; }
enum { HR_N = 1024 };
static struct { uint64_t a, b; } HR[HR_N]; static int g_nhr;
static struct { VkRenderingAttachmentInfo ca[8], da, sa; VkRenderingInfo ri; gr_vk_cb *sec[256]; int nsec; } DP;   // (the deferred pass's begin, its secondaries)
static uint64_t g_hoisted, g_hoist_no, g_deferred;
static void hr_add(uint64_t a, uint64_t n) { if (!a) return; if (!n) n = 1;   // (a range already held, or inside one, is not added again: the draws of a pass bind mostly the same)
    for (int k = g_nhr - 1; k >= 0; k--) if (HR[k].a <= a && a + n <= HR[k].b) return;
    if (g_nhr >= HR_N) { P.hbad = 1; return; } HR[g_nhr].a = a; HR[g_nhr].b = a + n; g_nhr++; }
static uint64_t img_span(const nr_img *x) { uint64_t n = (uint64_t)(x->w ? x->w : 1) * (x->h ? x->h : 1) * (x->depth ? x->depth : 1) * (x->layers ? x->layers : 1) * 16;   // (16 bytes a texel, mips and samples doubled: more than any layout)
    return n * 2 * (x->samples > 1 ? x->samples : 1) + 65536; }
static nr_img *g_tr[512]; static int g_ntr, g_trbad;   // (a deferred pass: the images its draws sampled, for a texture copy before it: gr_vk_hoist_copy_ok)
static void hoist_note_draw(nr_prog *pr, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di) {   // (gr_vk_draw, a deferred pass: what the draw reads)
    if (!g_trbad) { static gr_vk_cb scr;   // (images apart from buffers: a buffer read at an unknown address can not see an image's content, which lives in its VkImage)
        for (int st = 0; st < 5 && !g_trbad; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
            for (int i = 0; i < sh->nres && !g_trbad; i++) { const spv_res *r = &sh->res[i]; if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
                int tid = res_tid_gr(&scr, B, st, r, &sh->how[i]); if (!tid) continue; nr_img *x = nr_tex_img(tid); if (!x) { g_trbad = 1; break; }
                int seen = 0; for (int k = g_ntr - 1; k >= 0 && !seen; k--) seen = g_tr[k] == x; if (!seen) { if (g_ntr >= 512) g_trbad = 1; else g_tr[g_ntr++] = x; } } } }
    if (P.hbad) return;
    for (int st = 0; st < 5; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
        for (int q = 0; q < 16; q++) { hr_add(B->ubo[st][q].addr, B->ubo[st][q].size); hr_add(B->ssbo[st][q].addr, B->ssbo[st][q].size); }
        static gr_vk_cb scratch;
        for (int i = 0; i < sh->nres; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];
            if ((r->kind == SPV_RES_UBO || r->kind == SPV_RES_SSBO) && h->what == NW_SBUFU) { P.hbad = 1; return; }   // (an address read from a uniform: anywhere)
            int tid = r->kind == SPV_RES_TBUF ? (h->reg < GR_NTEX ? (int)(B->tex[st][h->reg] & 0xfffff) : 0) : r->kind == SPV_RES_IBUF ? (h->reg < 32 ? (int)(B->img[st][h->reg] & 0xfffff) : 0) : res_tid_gr(&scratch, B, st, r, h);
            if (!tid) continue; nr_img *x = nr_tex_img(tid); if (!x || !x->mem) { P.hbad = 1; return; }
            hr_add((uint64_t)(uintptr_t)x->mem, img_span(x)); } }
    for (int q = 0; q < 16; q++) hr_add(B->vbuf[q], B->vbuf_size[q] ? B->vbuf_size[q] : (1u << 20));
    if (di) { hr_add(di->ibuf, (uint64_t)(di->count > 0 ? di->count : 1) * 4 + 64); hr_add(di->ind, 20 * 64); }
    if (dw) hr_add(dw->ind, 16 * 64);
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; if (mdi) { hr_add(mdi, 8); uint32_t pd = dw ? (uint32_t)dw->pad : (uint32_t)di->pad; hr_add(dw ? dw->ind : di->ind, (uint64_t)(pd & 0xffffu) * (pd >> 16) + 64); }
}
// gr_exec.c, a dispatch while a pass is open: 1 = recorded before the pass (the caller then runs gr_vk_dispatch with the pass left open), 0 = the pass ends as before
int gr_vk_hoist_ok(const gr_draw_state *S, const gr_bindings *B, int carried);
int gr_vk_hoist_ok(const gr_draw_state *S, const gr_bindings *B, int carried) {
    if (!P.open) return 0;
    if (!P.defer) { P.dsplit = 1; return 0; }   // (noted for the place: deferred from the next frame)
    int ok = !P.hbad && !P.anystw && !carried;
    const prog_t *cp = S->bst[5]; const prog_t *only[6] = { NULL, NULL, NULL, NULL, NULL, cp }; nr_prog *pr = cp ? nr_prog_get(only) : NULL; nr_shader *sh = pr ? pr->sh[5] : NULL;
    if (!sh) ok = 0;
    static gr_vk_cb scratch;
    for (int i = 0; ok && i < sh->nres; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];
        if (r->kind == SPV_RES_IMG || r->kind == SPV_RES_IBUF || ((r->kind == SPV_RES_UBO || r->kind == SPV_RES_SSBO) && h->what == NW_SBUFU)) ok = 0;   // (writes an image, or storage at an address from a uniform)
        else if (r->kind == SPV_RES_TEX || r->kind == SPV_RES_SIMG || r->kind == SPV_RES_TBUF) {   // (samples a target of the pass)
            int tid = r->kind == SPV_RES_TBUF ? (h->reg < GR_NTEX ? (int)(B->tex[5][h->reg] & 0xfffff) : 0) : res_tid_gr(&scratch, B, 5, r, h); nr_img *x = tid ? nr_tex_img(tid) : NULL;
            if (tid && !x) ok = 0;
            for (int k = 0; x && k < 9; k++) if (P.ax[k] && (P.ax[k] == x || P.ax[k]->mem == x->mem)) ok = 0; } }
    for (int i = 0; ok && i < sh->nres; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];   // (the storage it writes: its storage bindings the shader writes, by reflection)
        if (r->kind != SPV_RES_SSBO || !h->rw) continue;
        if (h->what != NW_SSBO || h->reg >= 16) { ok = 0; break; }
        int q = h->reg; uint64_t a = B->ssbo[5][q].addr, b = a + (B->ssbo[5][q].size ? B->ssbo[5][q].size : 1);
        if (!a) continue; for (int k = 0; k < g_nhr; k++) if (a < HR[k].b && HR[k].a < b) { ok = 0;
            { static int lg = -1; if (lg < 0) lg = getenv("DM_GR_HOIST_LOG") != NULL; if (lg) NLOG("[gr] hoist: compute storage %d %#llx+%llu overlaps a draw's read %#llx+%llu", q, (unsigned long long)a, (unsigned long long)(b - a), (unsigned long long)HR[k].a, (unsigned long long)(HR[k].b - HR[k].a)); }
            break; } }
    { static int lg = -1; if (lg < 0) lg = getenv("DM_GR_HOIST_LOG") != NULL; if (lg) NLOG("[gr] hoist: place %d: %s (hbad %d anystw %d carried %d, %d reads)", P.pidx, ok ? "before the pass" : "the pass ends", P.hbad, P.anystw, carried, g_nhr); }
    if (!ok) { g_hoist_no++; P.dsplit = 1; if (P.pidx >= 0 && P.pidx < TL_P && g_tl[P.pidx].dbad < 255) g_tl[P.pidx].dbad++; return 0; }
    g_hoisted++; return 1;
}
// gr_exec.c, a texture-to-texture copy while a pass is open (with DM_GR_HOIST; DM_GR_HOIST_COPY=0 off): 1 = recorded before the pass, as a dispatch is, when neither
//   image is a target of the pass, no draw of it so far sampled the destination (the images they sampled, g_tr: buffer reads can not see an image), and no draw wrote storage
//   (the source then holds what it held before the pass). Scarlet's field3 G-buffer (239 draws) ended at such a copy (two 1920x1080 RGBA8 images, neither drawn
//   into): its targets were stored and loaded back for it
static uint64_t g_hoisted_copies;
int gr_vk_hoist_copy_ok(const p_copy_t2t *c, int carried);
int gr_vk_hoist_copy_ok(const p_copy_t2t *c, int carried) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_GR_HOIST_COPY"); on = !(e && !strcmp(e, "0")); }
    if (!P.open || !on || !hoist_on()) return 0;
    if (!P.defer) { P.dsplit = 1; return 0; }   // (noted for the place: deferred from the next frame)
    int ok = !g_trbad && !P.anystw && !carried && c->src && c->dst; const char *why = ok ? "" : g_trbad ? "the images the draws read not all known" : P.anystw ? "a draw wrote storage" : "clears waiting";
    nr_img *s = ok ? nr_img_for(c->src) : NULL, *d = ok ? nr_img_for(c->dst) : NULL;
    if (ok && (!s || !d || !s->mem || !d->mem)) { ok = 0; why = "no image"; }
    for (int k = 0; ok && k < 9; k++) if (P.ax[k] && (P.ax[k] == s || P.ax[k] == d || P.ax[k]->mem == s->mem || P.ax[k]->mem == d->mem)) { ok = 0; why = "a target of the pass"; }
    for (int k = 0; ok && k < g_ntr; k++) if (g_tr[k] == d || g_tr[k]->mem == d->mem) { ok = 0; why = "a draw read the destination"; }
    { static int lg = -1; if (lg < 0) lg = getenv("DM_GR_HOIST_LOG") != NULL; if (lg) NLOG("[gr] hoist: place %d: a copy %s%s%s", P.pidx, ok ? "before the pass" : "ends the pass", ok ? "" : ": ", why); }
    if (!ok) { g_hoist_no++; P.dsplit = 1; if (P.pidx >= 0 && P.pidx < TL_P && g_tl[P.pidx].dbad < 255) g_tl[P.pidx].dbad++; return 0; }
    g_hoisted_copies++; return 1;
}
// A colour target the pass's first draw covers whole is not loaded (DM_GR_LOADSKIP=1, opt-in; 2: cleared to magenta instead, a PC test of the rule on the goldens).
//   Decided at the begin from that draw itself (passes begin at their first draw): filled triangles, 3 to 6 vertices, one instance, not indirect, no tessellation
//   or geometry, no culling, viewport and scissor over the whole target, no depth / stencil test, no blend, logic op or alpha to coverage, every channel written,
//   no discard in the fragment shader, one sample. Not proven: a vertex shader can still place those vertices inside the target (hence opt-in).
//   The target is cleared to zero rather than left undefined (DONT_CARE): on a tiler a clear reads no memory either, and a first draw the renderer leaves out
//   (its pipeline still being made, nr_shader.c async) then shows black for that frame, not whatever the memory held.
//   (Note: quality_tier.h sets DM_GR_LOADSKIP=1 on every tier since 12-07; this rule replaced the learnt one on 12-08.)
static uint8_t ld_cover(void) {
    const gr_draw_state *S = NX.S; const p_draw *dw = NX.dw; const p_draw_idx *di = NX.di; if (!S || (!dw && !di)) return 0;
    int prim = dw ? dw->prim : di->prim, cnt = dw ? dw->count : di->count, inst = dw ? dw->instances : di->instances; if (!inst) inst = 1;
    if ((dw ? dw->ind || dw->mdi_cnt : di->ind || di->mdi_cnt) || cnt < 3 || cnt > 6 || inst != 1 || P.samples > 1 || !tri_prim(prim)) return 0;
    if (S->poly.mode != NVN_POLYGON_MODE_FILL || S->poly.cull != NVN_FACE_NONE || S->rast_discard || S->ms.a2c || S->color.logic_op != NVN_LOGIC_OP_COPY || S->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) return 0;   // (an alpha test may drop fragments, as a discard)
    if ((P.hd && S->ds.dt) || (P.hs && S->ds.st)) return 0;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g); if (!pr || vertex_side_extra(pr) || fs_kills(pr->sh[1])) return 0;
    if (S->nvp < 1) return 0;
    float vx = S->vp[0][0], vy = S->vp[0][1], vw = S->vp[0][2], vh = S->vp[0][3]; if (P.scaled) { vx *= P.scx; vw *= P.scx; vy *= P.scy; vh *= P.scy; }
    float x0 = vw < 0 ? vx + vw : vx, x1 = vw < 0 ? vx : vx + vw, y0 = vh < 0 ? vy + vh : vy, y1 = vh < 0 ? vy : vy + vh;
    if (x0 > 0 || y0 > 0 || x1 < (float)P.w || y1 < (float)P.h) return 0;
    VkRect2D sc = scissor_rect(S); if (sc.offset.x > 0 || sc.offset.y > 0 || sc.offset.x + (int64_t)sc.extent.width < (int64_t)P.w || sc.offset.y + (int64_t)sc.extent.height < (int64_t)P.h) return 0;
    nr_shader *fs = pr->sh[1]; uint8_t cov = 0;
    for (int i = 0; i < P.ncolor && i < 8; i++) { if (!P.ax[i] || (S->color.blend_en >> i & 1)) continue;
        uint32_t m = S->chmask.mask >> (4 * i) & 0xf, need = fmt_chans(P.cfmt[i]); if (fs && fs->color_known && !(fs->color_mask >> i & 1)) m = 0;
        if ((m & need) == need) cov |= (uint8_t)(1u << i); }
    return cov;
}
static uint32_t fmt_bytes(uint32_t f) {   // (bytes per pixel of an attachment format, for the traffic count; depth + stencil as stored together)
    if (f >= 9 && f <= 15) return 1; if (f >= 16 && f <= 22) return 2; if (f >= 37 && f <= 69) return 4; if (f >= 70 && f <= 76) return 2; if (f >= 77 && f <= 83) return 4;
    if (f >= 91 && f <= 97) return 8; if (f >= 98 && f <= 100) return 4; if (f >= 101 && f <= 103) return 8; if (f >= 107 && f <= 109) return 16;
    switch (f) { case 2: case 3: case 4: case 5: case 6: case 7: case 8: return 2; case 122: case 123: return 4; case 124: return 2; case 125: case 126: return 4; case 127: return 1;
        case 128: return 3; case 129: return 4; case 130: return 5; default: return 4; }
}
uint64_t nr_present_count(void);   // (nr_api.c)
// ---------- Small buffer copies held back (DM_GR_COPYHOLD=0: made at once, as before; 12-23). Sword / Shield copies 144 bytes of constants before each of ~108
//   reflection-cube draws a frame, all into the same place, each copy between two full barriers. With no pass open such a copy waits here instead, and a newer one
//   into the same bytes replaces it: nothing on the GPU ran in between, so nobody could have read the older one. Whatever records GPU work next (a pass, a dispatch,
//   another kind of copy, the submission's end) has them made first, in one group, between one pair of barriers. The draw memo below reads a draw's constants here ----------
static struct { uint64_t d, s, n; } g_ch[64]; static int g_nch; static uint64_t g_ch_taken, g_ch_made;
static int copyhold_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_COPYHOLD"); v = !(e && !strcmp(e, "0")); } return v; }
static int ovl(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return a < b + m && b < a + n; }
// where the GPU's own buffer writes went lately: the CPU's view of those bytes may be old, so the memo does not trust it there
enum { GW_N = 512, GW_LIVE = 8 }; static struct { uint64_t a, n, f; } g_gw[GW_N]; static int g_ngw; static uint64_t g_gw_lost;   // (f: the frame of the last write; trusted again GW_LIVE frames later; lost: a frame with more places than fit)
static void gw_note(uint64_t a, uint64_t n) {
    uint64_t f = nr_present_count() + 1; int spare = -1;
    for (int i = 0; i < g_ngw; i++) { if (g_gw[i].a == a && g_gw[i].n == n) { g_gw[i].f = f; return; } if (f - g_gw[i].f > GW_LIVE) spare = i; }
    if (spare < 0) { if (g_ngw >= GW_N) { g_gw_lost = f; return; } spare = g_ngw++; }
    g_gw[spare].a = a; g_gw[spare].n = n; g_gw[spare].f = f;
}
static int gw_hit(uint64_t a, uint64_t n) {
    uint64_t f = nr_present_count() + 1; if (g_gw_lost && f - g_gw_lost <= GW_LIVE) return 1;
    for (int i = 0; i < g_ngw; i++) if (f - g_gw[i].f <= GW_LIVE && ovl(a, n, g_gw[i].a, g_gw[i].n)) return 1;
    return 0;
}
static void ch_flush(void) {
    if (!g_nch) return; VkCommandBuffer cb = PRI(); int m = g_nch; g_nch = 0; if (!cb) return;
    nr_barrier_all(cb);
    for (int k = 0; k < m; k++) { VkBuffer sb, db; VkDeviceSize so, dO, sl, dl; gw_note(g_ch[k].d, g_ch[k].n);
        if (nr_pool_buf(g_ch[k].s, &sb, &so, &sl) && nr_pool_buf(g_ch[k].d, &db, &dO, &dl)) { VkBufferCopy c = { so, dO, g_ch[k].n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); g_ch_made++; } }
    nr_barrier_all(cb);
}
static int ch_take(uint64_t dst, uint64_t src, uint64_t n) {
    if (!copyhold_on() || P.open || n > 65536 || ovl(dst, n, src, n)) return 0;
    VkBuffer b; VkDeviceSize o, l; if (!nr_pool_buf(src, &b, &o, &l) || l < n || !nr_pool_buf(dst, &b, &o, &l) || l < n) return 0;
    int at = -1;
    for (int k = 0; k < g_nch; k++) {
        if (g_ch[k].d == dst && g_ch[k].n == n) { at = k; continue; }
        if (ovl(src, n, g_ch[k].d, g_ch[k].n) || ovl(dst, n, g_ch[k].s, g_ch[k].n) || ovl(dst, n, g_ch[k].d, g_ch[k].n)) return 0; }   // (order matters between them: made in order)
    if (at >= 0 && (ovl(src, n, g_ch[at].d, g_ch[at].n) || ovl(dst, n, g_ch[at].s, g_ch[at].n))) return 0;
    if (at < 0) { if (g_nch >= 64) return 0; at = g_nch++; }
    g_ch[at].d = dst; g_ch[at].s = src; g_ch[at].n = n; g_ch_taken++; return 1;
}

// ---------- The draw memo (DM_GR_MEMO=0: off, =1: count only; 12-23). Sword / Shield re-blends its two reflection cubes from two of the game's cube files every
//   frame: six faces by eight levels by two cubes, a pass, a full-screen draw and a copy each, 108 of its 162 passes (S26+), though the light they are blended for
//   mostly stands still. The older engine left out the repeats (DM_VK_PASS_MEMO, S25+: 80-104 of 137, GPU 17.5 -> 16.0-16.7 ms); this is that for gr, exact:
//   a draw into one colour subresource, alone in its pass, is remembered with every byte it depends on (compared whole, not hashed): program, state, constants, vertices
//   and indices, samplers, and which content each texture holds (nr_img.wgen, nup). The same draw again, with nothing else having written that image since, would write
//   the same pixels, so neither it nor its pass is recorded. Only draws whose every input is known: textures filled by the CPU, no storage, no blending, no
//   resolution scale, no indirect counts. Where all of an image's draws changed for 4 frames in a row (a light that flickers), it is left alone for 8, 16, 32, then 64
//   frames ----------
enum { MM_N = 512, MM_BYTES = 1024, MM_IMGS = 16 };
typedef struct { nr_img *x; uint64_t wgen; uint32_t lvl, lay, n; uint8_t ok, b[MM_BYTES]; } mm_ent;
typedef struct { nr_img *x; uint64_t f, rest; uint32_t hit, miss; uint8_t bad, back; } mm_img;
static mm_ent *g_mm; static mm_img g_mi[MM_IMGS]; static mm_ent g_mm_new;   // (g_mm_new: the draw being looked at)
static mm_ent *g_mm_cur;     // the open pass's remembered draw
static int g_mm_cand;        // the pass about to begin is a memo candidate's: 1 resting or not wanted, 2 its draw is to be remembered
static uint64_t g_mm_hit, g_mm_miss, g_mm_rest, g_mm_no[12];
static int memo_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_MEMO"); v = e && *e ? atoi(e) : 2; if (v == 1) NLOG("[gr] draw memo: counting only (DM_GR_MEMO=1)"); } return v; }
void gr_vk_memo_touch(void);
void gr_vk_memo_touch(void) { if (g_mm_cur) { g_mm_cur->ok = 0; g_mm_cur = NULL; } }   // (something else draws into the open pass)
static int mm_put(const void *p, size_t n) { if (g_mm_new.n + n > MM_BYTES) return 0; memcpy(g_mm_new.b + g_mm_new.n, p, n); g_mm_new.n += (uint32_t)n; return 1; }
// [a, a + n) as the draw will read it: a held copy's source where one covers it, else the game's memory where no GPU write went lately
static int mm_mem(uint64_t a, uint64_t n) {
    if (!a || g_mm_new.n + n > MM_BYTES) return 0; VkBuffer b; VkDeviceSize o, l; if (!nr_pool_buf(a, &b, &o, &l) || l < n) return 0;
    uint64_t end = a + n;
    while (a < end) { uint64_t e = end, s = a; int held = 0;
        for (int k = 0; k < g_nch; k++) { if (a >= g_ch[k].d && a < g_ch[k].d + g_ch[k].n) { s = g_ch[k].s + (a - g_ch[k].d); if (g_ch[k].d + g_ch[k].n < e) e = g_ch[k].d + g_ch[k].n; held = 1; break; }
            if (g_ch[k].d > a && g_ch[k].d < e) e = g_ch[k].d; }
        if (gw_hit(s, e - a)) return 0;   // (a held copy whose source the GPU wrote, or memory it wrote)
        (void)held; if (!mm_put((const void *)(uintptr_t)s, (size_t)(e - a))) return 0; a = e; }
    return 1;
}
static mm_ent *mm_slot(nr_img *x, uint32_t lvl, uint32_t lay, int make) {
    if (!g_mm) { if (!make || !(g_mm = calloc(MM_N, sizeof *g_mm))) return NULL; }
    uint32_t h = (uint32_t)(((uintptr_t)x >> 4) * 2654435761u ^ (lvl * 97 + lay * 13)) % MM_N;
    for (int i = 0; i < 16; i++) { mm_ent *e = &g_mm[(h + (uint32_t)i) % MM_N]; if (e->x == x && e->lvl == lvl && e->lay == lay) return e; }
    if (!make) return NULL;
    for (int i = 0; i < 16; i++) { mm_ent *e = &g_mm[(h + (uint32_t)i) % MM_N]; if (!e->x || !e->ok) { e->x = x; e->lvl = lvl; e->lay = lay; e->ok = 0; return e; } }
    mm_ent *e = &g_mm[h]; e->x = x; e->lvl = lvl; e->lay = lay; e->ok = 0; return e;
}
static int mm_resting(nr_img *x, mm_img **out) {   // (and the image's count for the frame before closed)
    uint64_t f = nr_present_count() + 1; mm_img *m = NULL, *old = &g_mi[0];
    for (int i = 0; i < MM_IMGS; i++) { if (g_mi[i].x == x) { m = &g_mi[i]; break; } if (g_mi[i].f < old->f) old = &g_mi[i]; }
    if (!m) { m = old; memset(m, 0, sizeof *m); m->x = x; m->f = f; }
    if (m->f != f) { if (m->hit) m->bad = m->back = 0; else if (m->miss && ++m->bad >= 4) { m->bad = 2; /* 2, not 3: a rest forgets the draws, so the first frame back can only miss and the second can hit; with 3 that miss began the next rest, for good (t_memo_rest.c) */ if (m->back < 4) m->back++; m->rest = f + (4u << m->back); }
        m->f = f; m->hit = m->miss = 0; }
    *out = m; return f < m->rest;
}
static uint64_t mm_state(const gr_draw_state *S) {   // (every piece of fixed state a draw like these can depend on)
    int ok = mm_put(S->bst, 5 * sizeof S->bst[0]) && mm_put(&S->blend[0], sizeof S->blend[0]) && mm_put(&S->color, sizeof S->color) && mm_put(&S->chmask, sizeof S->chmask) && mm_put(&S->ms, sizeof S->ms)
        && mm_put(&S->poly, sizeof S->poly) && mm_put(&S->ds, sizeof S->ds) && mm_put(&S->nattr, 4) && mm_put(&S->nstream, 4) && mm_put(&S->depth_clamp, 4) && mm_put(&S->alpha_ref, 4)
        && mm_put(S->vp[0], sizeof S->vp[0]) && mm_put(S->dr[0], sizeof S->dr[0]) && mm_put(S->sc[0], sizeof S->sc[0]) && mm_put(&S->nvp, 4) && mm_put(&S->nsc, 4) && mm_put(&S->po, sizeof S->po);
    int na = S->nattr < 0 ? 0 : S->nattr > 16 ? 16 : S->nattr, ns = S->nstream < 0 ? 0 : S->nstream > 16 ? 16 : S->nstream;
    return ok && mm_put(S->attr, (size_t)na * 4) && mm_put(S->stream, (size_t)ns * sizeof S->stream[0]);
}
// Before a draw's pass begins (no pass open, no clear waiting): 1 = left out, its target already holds what it would write
int gr_vk_memo(const p_set_rt *rt, const gr_draw_state *S, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di);
int gr_vk_memo(const p_set_rt *rt, const gr_draw_state *S, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di) {
    g_mm_cand = 0; int mode = memo_mode(); if (!mode || P.open || g_nr_cap == 2 || rt->n < 1 || !rt->color[0] || rt->depth) return 0;
    for (int i = 1; i < rt->n && i < 8; i++) if (rt->color[i]) return 0;
    const tex_t *t = rt->color[0]; const view_t *v = rt->has_cview[0] ? &rt->cview[0] : NULL; if (t->d.width > 256 || t->d.height > 256) return 0;
#define MNO(k) do { g_mm_no[k]++; return 0; } while (0)
    nr_img *x = nr_img_for(t); if (!x || !x->img || x->is3d || x->samples > 1 || x->scaled || x->half || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) MNO(0);
    uint32_t nl = v && v->set_layers ? (v->nlayers ? v->nlayers : 1) : x->layers, lvl = v && v->set_levels ? v->base_level : 0, lay = v && v->set_layers ? v->min_layer : 0; if (nl != 1 || lvl >= x->levels || lay >= x->layers) MNO(1);
    if ((S->color.blend_en & 1) || S->color.logic_op != NVN_LOGIC_OP_COPY || S->tf_on || S->rast_discard) MNO(2);
    int cnt = dw ? dw->count : di->count, inst = dw ? dw->instances : di->instances; if (cnt < 3 || cnt > 64 || inst > 1 || (dw ? dw->ind || dw->mdi_cnt : di->ind || di->mdi_cnt)) MNO(3);
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g); if (!pr || !pr->sh[0] || !pr->sh[1] || pr->sh[2] || pr->sh[3] || pr->sh[4]) MNO(4);
    for (int st = 0; st < 2; st++) for (int i = 0; i < pr->sh[st]->nres; i++) { const spv_res *r = &pr->sh[st]->res[i]; const nr_how *h = &pr->sh[st]->how[i];
        if (r->kind == SPV_RES_UBO ? !(h->what == NW_SUPPORT || h->what == NW_C1 || (h->what == NW_CBUF && h->reg < 16)) : !(r->kind == SPV_RES_TEX && h->what == NW_TEX && h->skind != NS_UBO)) MNO(5); }
    // from here on this kind of draw is a candidate: its pass takes no place in the stores-left-out table (a place that comes and goes would shift the others')
    g_mm_cand = 1; mm_img *mi; if (mm_resting(x, &mi)) { g_mm_rest++; return 0; }
    mm_ent *n = &g_mm_new; n->n = 0; mi->miss++;
    uint32_t f = v && v->set_format ? v->format : t->d.format, cw[8] = { f, dw ? 0u : 1u, (uint32_t)(dw ? dw->prim : di->prim), (uint32_t)cnt, (uint32_t)(dw ? dw->first : di->base_vertex), (uint32_t)(dw ? dw->base_instance : di->base_instance), dw ? 0u : (uint32_t)di->itype, 0 };
    if (!mm_put(cw, sizeof cw) || !mm_state(S)) MNO(6);
    uint32_t lo = 0xffffffffu, hi = 0;
    if (dw) { if (dw->first < 0) MNO(7); lo = (uint32_t)dw->first; hi = lo + (uint32_t)cnt - 1; }
    else { uint32_t w = di->itype == NVN_INDEX_TYPE_UNSIGNED_BYTE ? 1 : di->itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? 2 : 4, at = n->n; if (!mm_mem(di->ibuf, (uint64_t)cnt * w)) MNO(7);
           for (int i = 0; i < cnt; i++) { uint32_t q = 0; memcpy(&q, n->b + at + (uint32_t)i * w, w); if (q == (w == 1 ? 0xffu : w == 2 ? 0xffffu : 0xffffffffu)) continue; if (q < lo) lo = q; if (q > hi) hi = q; }
           if (hi < lo || di->base_vertex < 0) MNO(7); lo += (uint32_t)di->base_vertex; hi += (uint32_t)di->base_vertex; }
    uint32_t used = 0; for (int i = 0; i < S->nattr && i < 16; i++) { va_st a; memcpy(&a, &S->attr[i], 4); if (a.stream < 16) used |= 1u << a.stream; }
    for (int q = 0; q < 16; q++) if (used >> q & 1) { uint32_t sd = q < S->nstream ? S->stream[q].stride : 0; if (sd > 256 || (q < S->nstream && S->stream[q].divisor)) MNO(7);
        if (!mm_mem(B->vbuf[q] + (uint64_t)lo * sd, sd ? (uint64_t)(hi - lo + 1) * sd : 16)) MNO(7); }
    for (int st = 0; st < 2; st++) for (int i = 0; i < pr->sh[st]->nres; i++) { const spv_res *r = &pr->sh[st]->res[i]; const nr_how *h = &pr->sh[st]->how[i];
        if (r->kind == SPV_RES_UBO) { if (h->what != NW_CBUF) continue; uint64_t z = B->ubo[st][h->reg].size; if (!B->ubo[st][h->reg].addr) { if (!mm_put(&z, 8)) MNO(6); continue; }
            if (!z || !mm_mem(B->ubo[st][h->reg].addr, z)) MNO(8); continue; }
        uint64_t th = h->reg < GR_NTEX ? B->tex[st][h->reg] : 0; int tid = (int)(th & 0xfffff), sid = (int)(th >> 20 & 0xfff); if (h->skind == NS_SEP) sid = h->sreg < 128 ? (int)(B->samp[st][h->sreg] >> 20) : 0; else if (h->skind == NS_ID) sid = h->sreg;
        VkSampler smp = VK_NULL_HANDLE; VkImageView vw = nr_tex_view(tid, r, 0, &smp, sid); nr_img *y = nr_tex_img(tid);   // (as the draw will: uploads what the CPU wrote since)
        if (!y || !vw || y == x || y->gpu || !y->uploaded || y->scaled || y->pre) MNO(9);
        samp_par sp; memset(&sp, 0, sizeof sp); if (!nr_samp_params(sid, &sp)) MNO(9);
        uint64_t c[5] = { (uint64_t)(uintptr_t)y, y->wgen, y->nup, (uint64_t)vw, (uint64_t)smp }; if (!mm_put(c, sizeof c) || !mm_put(&sp, sizeof sp)) MNO(6); }
#undef MNO
    mm_ent *e = mm_slot(x, lvl, lay, 1); if (!e) return 0;
    if (e->ok && e->wgen == x->wgen && e->n == n->n && !memcmp(e->b, n->b, n->n)) { g_mm_hit++; mi->hit++; mi->miss--; if (mode >= 2) { g_mm_cand = 0; return 1; } }
    else g_mm_miss++;
    g_mm_cand = 2; n->x = x; n->lvl = lvl; n->lay = lay; return 0;
}
void gr_vk_memo_drawn(int ok);
void gr_vk_memo_drawn(int ok) {   // (that draw was recorded, in the pass begun for it: ok 0 = it was not, a pipeline still being made for one)
    int c = g_mm_cand; g_mm_cand = 0; if (c != 2 || !P.open || P.lay_on || P.ax[0] != g_mm_new.x) return;
    mm_ent *e = mm_slot(g_mm_new.x, g_mm_new.lvl, g_mm_new.lay, 1); if (!e) return;
    e->ok = 0; if (!ok) return;
    memcpy(e->b, g_mm_new.b, g_mm_new.n); e->n = g_mm_new.n; e->wgen = g_mm_new.x->wgen; e->ok = 1; g_mm_cur = e;
}
static void mm_att(nr_img *x, uint32_t lvl, uint32_t lay, uint32_t nl) {   // (an attachment of the pass beginning: a candidate's own subresource alone, or the whole image's records)
    if (g_mm_cand && nl == 1) { x->gpu = x->uploaded = 1; mm_ent *e = mm_slot(x, lvl, lay, 0); if (e) e->ok = 0; }
    else nr_img_gpu_write(x);
}
static void mm_log(void) {
    static uint64_t last, f0, h0, m0, r0, t0, d0; static int said; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, f = nr_present_count();
    static int st = -1; if (st < 0) st = getenv("DM_GR_STATS") != NULL;
    if (!st && last && now - last < 10000000000ull) return;
    if (last && f > f0 && (g_mm_hit + g_mm_miss + g_mm_rest) > (h0 + m0 + r0)) { double k = 1.0 / (double)(f - f0); const uint64_t *q = g_mm_no;
        NLOG("[gr] draw memo: a frame %.1f draws left out with their passes, %.1f changed, %.1f resting; small copies %.1f, made %.1f (not taken so far: target %llu, view %llu, blend %llu, draw %llu, program %llu, inputs %llu, size %llu, vertices %llu, constants %llu, textures %llu)",
             (double)(g_mm_hit - h0) * k, (double)(g_mm_miss - m0) * k, (double)(g_mm_rest - r0) * k, (double)(g_ch_taken - t0) * k, (double)(g_ch_made - d0) * k,
             (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3], (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7], (unsigned long long)q[8], (unsigned long long)q[9]); said = 1; }
    (void)said; last = now; f0 = f; h0 = g_mm_hit; m0 = g_mm_miss; r0 = g_mm_rest; t0 = g_ch_taken; d0 = g_ch_made;
}
static VkImageView att_view(const tex_t *t, const view_t *v, int has_v, nr_img **xo, uint32_t *w, uint32_t *h, uint32_t *layers, uint32_t *fmt) {
    nr_img *x = nr_img_for(t); *xo = x; if (!x || !x->img) return VK_NULL_HANDLE;
    nr_img_ready(x, t);
    uint32_t lvl = has_v && v->set_levels ? v->base_level : 0, lay = has_v && v->set_layers ? v->min_layer : 0, nl = has_v && v->set_layers && v->nlayers ? v->nlayers : 1;
    if (x->is3d) { uint32_t dz = (x->depth >> lvl) ? x->depth >> lvl : 1; if (!(has_v && v->set_layers)) { lay = 0; nl = dz; } if (lay >= dz) lay = 0; if (lay + nl > dz) nl = dz - lay; }
    NR_LSPLIT_VIEW(lay, nl);   // (a layered pass drawn in groups: this group's layers, nr_layer_cap)   // (a 3D target: its slices as layers, all of them unless the view picks some, as nr_exec.c's att_view (ba082e55); before, one slice: Scarlet's 32x32x32 light volume got 1 of 32)
    mm_att(x, lvl, lay, nl);
    VkFormat f = nr_vkfmt(has_v && v->set_format ? v->format : t->d.format, NULL); if (!f || (x->aspect != VK_IMAGE_ASPECT_COLOR_BIT)) f = x->fmt;
    *w = x->w >> lvl; *h = x->h >> lvl; if (!*w) *w = 1; if (!*h) *h = 1; *layers = nl; *fmt = (uint32_t)f;
    return nr_view_get(x, (VkImageViewType)((nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D) | (x->is3d ? NR_VT_SLICES : 0)), f, lvl, 1, lay, nl, NULL, x->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : x->aspect);
}
static VkClearColorValue clear_color(uint32_t fmt, const float rgba[4]) {
    VkClearColorValue c; int k = nr_fmt_is_int((VkFormat)fmt);
    for (int i = 0; i < 4; i++) { if (k == 1) c.uint32[i] = (uint32_t)rgba[i]; else if (k == 2) c.int32[i] = (int32_t)rgba[i]; else c.float32[i] = rgba[i]; }
    return c;
}
// ---------- Narrow barriers between passes (nr_exec.c's, DM_NR_NARROW_BARRIER=1; off by default until measured on phones): a pass that only draws leaves a
// barrier due instead of a full one; the next pass begins with one from the drawing stages to its fragment side only, so its vertex work can overlap the
// previous pass's fragment work. A full one instead where a vertex-side stage samples an image drawn since the last full barrier (gr_vk_narrow_check), where a
// pass's shaders write storage, and before everything outside passes (each of those begins with nr_barrier_all already) and at the submission's end ----------
static int g_gbar;   // 0 none due, 1 a full one, 2 a narrow one will do
static uint32_t g_gfull = 1;   // full barriers recorded here (nr_img.att_gen)
static int gnarrow_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_NARROW_BARRIER"); v = e && atoi(e) > 0; if (v) NLOG("[gr] barriers: narrow between passes that only draw (DM_NR_NARROW_BARRIER)"); } return v; }
static void gbar_full(VkCommandBuffer cb) { g_gbar = 0; g_gfull++; nr_barrier_all(cb); }
static void gbar_narrow(VkCommandBuffer cb) {
    g_gbar = 0; g_gnarrow++;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                         VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT };
    VkPipelineStageFlags src = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (N.geom) src |= VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT; if (N.tess) src |= VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
    VkPipelineStageFlags dst = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    nrv.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
static int res_tid_gr(gr_vk_cb *c, const gr_bindings *B, int st, const spv_res *r, const nr_how *h);
static int gprog_stw(nr_prog *pr) {   // a graphics stage writes storage (cached in pr->stw as nr_exec.c's prog_stw: 0 unknown, 1 no, 2 yes)
    if (!pr->stw) { pr->stw = 1; for (int st = 0; st < 5; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
        for (int i = 0; i < sh->nres; i++) if ((sh->res[i].kind == SPV_RES_SSBO && sh->how[i].rw) || sh->res[i].kind == SPV_RES_IMG || sh->res[i].kind == SPV_RES_IBUF) pr->stw = 2; } }
    return pr->stw == 2;
}
// gr_exec.c draw_in: whether the draw's program writes storage in a graphics stage (unknown program: yes)
int gr_vk_writes_storage(const gr_draw_state *S) { const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g); return !pr || gprog_stw(pr); }
// before a draw (gr_exec.c draw_in): 1 when its vertex side samples an image drawn since the last full barrier: the open pass must end, and a full barrier comes next
int gr_vk_narrow_check(const gr_draw_state *S, const gr_bindings *B) {
    if (!gnarrow_on() || !(g_gbar == 2 || (P.open && P.narrow))) return 0;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = nr_prog_get(g); if (!pr) return 0;
    static const int VST[4] = { 0, 2, 3, 4 }; static gr_vk_cb scratch;
    for (int q = 0; q < 4; q++) { nr_shader *sh = pr->sh[VST[q]]; if (!sh) continue;
        for (int i = 0; i < sh->nres; i++) { const spv_res *r = &sh->res[i]; if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
            int tid = res_tid_gr(&scratch, B, VST[q], r, &sh->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
            if (x && x->att_gen == g_gfull) { g_gbreak++; return 1; } } }
    return 0;
}
static void gbar_due_out(void) { if (g_gbar && PRI()) gbar_full(PRI()); }   // (the submission's end: what is due, as a full one)
void gr_vk_want_full(void) { if (gnarrow_on()) g_gbar = 1; }   // (after gr_vk_narrow_check said so and the pass ended)
static void dc_forget(void);   // (the draw state cache, below gr_vk_draw)
static uint64_t g_gr_draws, g_pass_draws0;   // (draws recorded, for the pass timings' counts)
static int pass_begin_(const p_set_rt *rt, const p_clear_color *clears, int nclear, const p_clear_ds *cds);
static void gsplit_run(void); static void gsplit_mark(void); static uint32_t vrs_pass(void);   // (DM_GR_SPLIT, DM_GR_VRS: below gr_vk_pass_end)
int gr_vk_pass_begin(const p_set_rt *rt, const p_clear_color *clears, int nclear, const p_clear_ds *cds) { gsplit_run(); if (!P.open) { ch_flush(); g_mm_cur = NULL; } int r = pass_begin_(rt, clears, nclear, cds); memset(&NX, 0, sizeof NX); return r; }   // (the op hint is for this begin only)
static int half_drop_ds(void);   // (DM_GR_HALF, below)
// ---------- Layered passes (DM_GR_LAYERED=1, opt-in; 12-08): a pass into one layer of a layered colour image (a cube map's face, an array's layer), nothing else bound
//   and no clear at its begin, is begun on all the image's layers at that level; the game setting another layer of the same image and level keeps it open
//   (gr_vk_layer_next), and each draw writes its layer through its vertex shader's gl_Layer variant (nr_shader.c spv_layer_out, a specialization constant: the
//   pipeline key's pad_[1]). Sword / Shield's reflection cubes: 108 passes of one draw each a frame (6 faces x 8 levels x 2 cubes, + 2 one-level cubes); Mali model
//   (mali_model.py, its per-pass costs ASSUMED) 2.2 ms of a G615-class frame, almost all fixed per-pass costs. Needs shaderOutputLayer (N.out_layer: Mali G615 /
//   G720 / G925 and most Adreno; not G57 / G52) and inline recording. Loads stay loads (a clear would wipe the layers not drawn); the tile levers leave such passes
//   alone. Images of at most 8 layers (a cube): every layer is loaded and stored, so a pass that draws one layer of a large array would move them all. A draw
//   whose shaders cannot take the variant (gr_vk_guard) ends the pass, and the next one begins on its one layer as before. With DM_GR_CBFWD=1 (Shield copies each
//   face's constants between faces): 158 -> 68 passes a frame, model 22.6 -> 20.8 ms (G615 class); picture identical, all faces on layer 0 (=2, a test): 0.95 % ----------
static int layered_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_LAYERED"); v = e && atoi(e) > 0 ? atoi(e) : 0; if (v) NLOG("[gr] DM_GR_LAYERED: passes into one layer of a layered image drawn on all its layers, the layer per draw (%s)", N.out_layer ? "this GPU can" : "NOT on this GPU: no shaderOutputLayer"); } return v; }
static uint64_t g_lay_passes, g_lay_merged;
static int lay_view_one(const p_set_rt *rt, nr_img *x, uint32_t *layer, uint32_t *lvl) {   // (slot 0 alone, a view of one layer of x; no depth)
    if (!rt || !rt->color[0] || rt->depth || !rt->has_cview[0] || !rt->cview[0].set_layers || rt->cview[0].nlayers > 1) return 0;
    for (int i = 1; i < rt->n && i < 8; i++) if (rt->color[i]) return 0;
    if (!x || x->layers < 2 || x->layers > 8 || x->is3d || x->samples > 1 || rt->cview[0].min_layer >= x->layers) return 0;
    *layer = rt->cview[0].min_layer; *lvl = rt->cview[0].set_levels ? rt->cview[0].base_level : 0; return 1;
}
int gr_vk_layer_next(const p_set_rt *rt) {
    static int lg = -1; if (lg < 0) lg = getenv("DM_GR_LAYERED_LOG") != NULL;
#define LNO(why) do { if (lg) NLOG("[gr] DM_GR_LAYERED: the open layered pass ends: %s", why); return 0; } while (0)
    if (!P.open || !P.lay_on) return 0;
    if (P.defer) LNO("deferred (DM_GR_HOIST)");
    if (!rt || !rt->color[0] || rt->color[0]->mem != P.rtmem[0]) LNO("another image");
    nr_img *x = nr_img_for(rt->color[0]); uint32_t l, lv; if (x != P.ax[0]) LNO("another nr_img"); if (!lay_view_one(rt, x, &l, &lv)) LNO("not one layer alone"); if (lv != P.lay_lvl) LNO("another level");
    VkFormat f = nr_vkfmt(rt->cview[0].set_format ? rt->cview[0].format : rt->color[0]->d.format, NULL); if (f && (uint32_t)f != P.cfmt[0]) LNO("another format");
#undef LNO
    P.lay = l; g_lay_merged++; return 1;
}
static p_set_rt g_pass_rt; static int g_pass_rt_ok;   // (the open pass's targets: gr_lsplit begins it again on them)
static uint16_t op_samples(const gr_draw_state *S, const gr_bindings *B) {   // the pass's slots whose image a draw samples (gr_vk_hazard's rule); unknown program: all
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL; nr_prog *pr = B ? nr_prog_get(g) : NULL; if (!pr) return 0x1ff;
    static gr_vk_cb scratch; uint16_t m = 0;
    for (int st = 0; st < 5; st++) { nr_shader *s = pr->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) { const spv_res *r = &s->res[i]; if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
            int tid = res_tid_gr(&scratch, B, st, r, &s->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL; if (!x) continue;
            for (int k = 0; k < 9; k++) if (P.ax[k] && (P.ax[k] == x || P.ax[k]->mem == x->mem)) m |= (uint16_t)(1u << k); } }
    return m;
}
static int pass_begin_(const p_set_rt *rt, const p_clear_color *clears, int nclear, const p_clear_ds *cds) {
    if (P.open || !PRI()) return P.open;
    if (rt) { g_pass_rt = *rt; g_pass_rt_ok = 1; } else g_pass_rt_ok = 0;
    P.lay_on = 0; int lay_block = g_lay_block; g_lay_block = 0;
    P.stw = 0; P.anystw = 0; P.narrow = g_gbar == 2; if (g_gbar == 2) gbar_narrow(PRI()); else if (g_gbar == 1) gbar_full(PRI());
    memset(P.cfmt, 0, sizeof P.cfmt); P.dfmt = 0; P.ncolor = 0; P.hd = P.hs = 0; P.w = P.h = 0xffffffffu; P.layers = 0xffffffffu; P.samples = 1; memset(P.ax, 0, sizeof P.ax);
    memset(P.rtmem, 0, sizeof P.rtmem); for (int i = 0; rt && i < rt->n && i < 8; i++) P.rtmem[i] = rt->color[i] ? rt->color[i]->mem : NULL; P.rtmem[8] = rt && rt->depth ? rt->depth->mem : NULL;
    P.again = g_again.on && !memcmp(g_again.mem, P.rtmem, sizeof P.rtmem); g_again.on = 0;   // (a restart: this place again, not a new one)
    { extern int gr_rt_is_shadow(const p_set_rt *rt) __attribute__((weak));   // (a shadow map: no place in the table; drawn every other frame (gr_exec.c shadow_skip), it would shift every later pass's place)
      P.pidx = P.again ? g_again.pidx : g_mm_cand ? -1 : gr_rt_is_shadow && gr_rt_is_shadow(rt) ? -1 : nr_st_pass_next(); } memset(P.skip, 0, sizeof P.skip);   // (stores left out: nr_exec.c's table, this pass's place in the frame)
    VkRenderingAttachmentInfo ca[8], da, sa; memset(ca, 0, sizeof ca);
    for (int i = 0; rt && i < rt->n && i < 8; i++) {
        ca[i] = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        if (!rt->color[i]) continue;
        nr_img *x; uint32_t w, h, l, f; VkImageView v = att_view(rt->color[i], &rt->cview[i], rt->has_cview[i], &x, &w, &h, &l, &f);
        if (!v || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        P.ncolor = i + 1; ca[i].imageView = v; P.cfmt[i] = f; P.samples = x->samples; P.ax[i] = x; x->sgsr_ok = 0;   /* (drawn into: its SGSR twin is old, as nr_exec.c pass_begin; 12-09: left set, Scarlet's 3D froze after the first resolution step while the HUD moved) */ P.aw[i] = w; P.ah[i] = h; P.al[i] = l;   // (the count ends at the last real target, as the pipelines': nr_exec.c)
        for (int k = 0; k < nclear; k++) if (clears[k].index == i) { ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[i].clearValue.color = clear_color(f, clears[k].rgba); }
        if (nr_st_skip_at(P.pidx, i, x, f)) { ca[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; P.skip[i] = 1; }   // (nothing reads what this pass leaves in it: on a tiler, not written back)
        if (w < P.w) P.w = w; if (h < P.h) P.h = h; if (l < P.layers) P.layers = l;
    }
    { uint32_t l, lv; if (layered_on() && N.out_layer && !lay_block && g_mm_cand != 2 && gr_vk_inline() && !nclear && !(cds && (cds->depth_mask || cds->stencil_mask)) && P.ncolor == 1 && P.ax[0] && P.al[0] == 1 && lay_view_one(rt, P.ax[0], &l, &lv)) {
        VkImageView v = nr_view_get(P.ax[0], VK_IMAGE_VIEW_TYPE_2D_ARRAY, (VkFormat)P.cfmt[0], lv, 1, 0, P.ax[0]->layers, NULL, VK_IMAGE_ASPECT_COLOR_BIT);
        if (v) { ca[0].imageView = v; ca[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE; P.skip[0] = 0; P.al[0] = P.layers = P.ax[0]->layers;
                 P.lay = l; P.lay_lvl = lv; P.lay_on = 1; g_lay_passes++; nr_img_touch(P.ax[0]);
                 if (g_lay_passes == 1 || g_lay_passes % 3000 == 0) NLOG("[gr] DM_GR_LAYERED: %llu layered passes, %llu layers taken into an open one, %llu ended for a draw that cannot be layered", (unsigned long long)g_lay_passes, (unsigned long long)g_lay_merged, (unsigned long long)g_lay_broken); } } }
    VkImageView dv = VK_NULL_HANDLE;
    if (rt && rt->depth) { nr_img *x; uint32_t w, h, l, f; dv = att_view(rt->depth, &rt->dview, rt->has_dview, &x, &w, &h, &l, &f);
        int cs = -1; for (int k = 0; k < 8; k++) if (P.ax[k]) { cs = P.ax[k]->scaled; break; }
        if (dv && P.ax[0] && P.ax[0]->half && x && !x->half && half_drop_ds()) { dv = VK_NULL_HANDLE; static uint64_t n; if (!n++) NLOG("[gr] DM_GR_HALF: the half-size pass drawn without its full-size depth / stencil target (their tests left out)"); }
        if (dv && cs == 0 && x && x->scaled && nr_res_on()) { dv = VK_NULL_HANDLE; static uint64_t n; if (!n++) NLOG("[gr] resolution scale: a pass with full-size colour targets over the scaled depth target: drawn without that depth (the HUD stays sharp)"); }
        if (dv && !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) { x->sgsr_ok = 0; P.ax[8] = x; P.aw[8] = w; P.ah[8] = h; P.al[8] = l; P.dfmt = (uint32_t)x->fmt; P.hd = (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0; P.hs = (x->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0; P.samples = x->samples;
            if (w < P.w) P.w = w; if (h < P.h) P.h = h; if (l < P.layers) P.layers = l; } else dv = VK_NULL_HANDLE; }
    P.scx = P.scy = 1; P.scaled = 0;
    for (int k = 0, seen = 0; k < 9; k++) { nr_img *x = P.ax[k]; if (!x) continue;
        if (!seen) { P.scx = nr_img_sx(x); P.scy = nr_img_sy(x); P.scaled = x->scaled; seen = 1; }
        else if (x->scaled != P.scaled && !P.ax[0]->half) NRED_ONCE(214, "[gr] resolution scale: a pass draws into scaled and unscaled targets together (slot %d)", k); }
    if (P.w == 0xffffffffu) { P.w = P.h = 1; NRED_ONCE(201, "DM_GR=2: a pass with no attachments: drawn 1x1"); }
    if (P.layers == 0xffffffffu || !P.layers) P.layers = 1;
    da = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    sa = da;
    if (cds && cds->depth_mask) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil = (VkClearDepthStencilValue){ cds->depth, (uint32_t)cds->stencil }; }
    if (cds && cds->stencil_mask) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil = (VkClearDepthStencilValue){ cds->depth, (uint32_t)cds->stencil }; }
    if (P.ax[8] && ((P.hd && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) || (P.hs && sa.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD))) nr_img_read(P.ax[8]);
    P.dsw = (P.hd && da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) || (P.hs && sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR); P.dsr = 0;   // (gr_vk_hazard: depth / stencil written in this pass, sampled in it)
    if (P.ax[8] && nr_st_skip_at(P.pidx, 8, P.ax[8], P.dfmt)) { da.storeOp = sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; P.skip[8] = 1; }
    // loads left out where the first draw covers the target (ld_cover; DM_GR_LOADSKIP)
    if (ldskip_mode() && !P.lay_on) { uint8_t cov = ld_cover();
        for (int i = 0; i < P.ncolor; i++) if ((cov >> i & 1) && ca[i].imageView && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) { g_ld_skipped++;
            { static int lg = -1; if (lg < 0) lg = getenv("DM_GR_LOADSKIP_LOG") != NULL; if (lg) NLOG("[gr] load left out: pass %d slot %d %ux%u fmt %u", P.pidx, i, P.aw[i], P.ah[i], P.cfmt[i]); }
            ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[i].clearValue.color = clear_color(P.cfmt[i], ldskip_mode() == 2 ? (const float[4]){ 1, 0, 1, 1 } : (const float[4]){ 0, 0, 0, 0 }); } }
    for (int i = 0; i < P.ncolor; i++) if (P.ax[i] && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) nr_img_read(P.ax[i]);   // (loaded: what drew it before is needed)
    // tile levers (store NONE, render area): from this place's table and the op beginning the pass, unless a restart could lose depth
    P.none_m = 0; P.ln_m = 0; P.wr_m = 0; P.shrunk = 0; memset(P.u, 0, sizeof P.u); P.ar[0] = P.ar[1] = 0; P.ar[2] = (int32_t)P.w; P.ar[3] = (int32_t)P.h;
    { uint16_t lw = 0; int clr = 0;   // (what the begin itself writes: cleared or not-loaded targets)
      for (int i = 0; i < P.ncolor; i++) if (P.ax[i] && ca[i].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD) { lw |= (uint16_t)(1u << i); clr |= ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR; }
      if (P.ax[8] && ((P.hd && da.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD) || (P.hs && sa.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD))) { lw |= 1u << 8; clr |= (P.hd && da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) || (P.hs && sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR); }
      P.wr_m = lw;
      P.defer = 0; P.dsplit = 0; P.hbad = 0; g_nhr = 0; g_ntr = 0; g_trbad = 0;
      if (P.pidx >= 0 && P.pidx < TL_P && !P.lay_on && hoist_on()) { __typeof__(g_tl[0]) *t = &g_tl[P.pidx];   // (dispatches before the pass: deferred where one split it the frame before)
        if (t->w == P.w && t->h == P.h && !memcmp(t->mem, P.rtmem, sizeof t->mem) && t->disp && t->dbad < 4) { P.defer = 1; g_deferred++; } }
      if (P.pidx >= 0 && P.pidx < TL_P && !P.lay_on && (store_none_on() || area_on())) { __typeof__(g_tl[0]) *t = &g_tl[P.pidx];
        int same = t->w == P.w && t->h == P.h && !memcmp(t->mem, P.rtmem, sizeof t->mem);
        uint16_t nw = 0; int32_t nr_[4] = { 0, 0, 0, 0 }; if (NX.S) op_effect(NX.S, NX.dw, NX.di, NX.cc, NX.cds, &nw, nr_);
        __typeof__(g_tl[0]) tt; if (tile_test() && !P.again) { tt = *t; tt.wrote = 0; tt.full = 0; tt.seen = 2; memcpy(tt.u, nr_, 16); if (rect_empty(tt.u) || tile_test() == 2) { memset(tt.u, 0, 16); tt.u[2] = tt.u[3] = 1; } if (tile_test() == 2) { nw = 0; memset(nr_, 0, 16); } t = &tt; same = 1; }
        if (same && t->seen >= 2 && P.ax[8] && P.skip[8]) g_tl_unsafe++;
        else if (same && t->seen >= 2) {
            if (store_none_on()) {
                for (int i = 0; i < P.ncolor; i++) if (P.ax[i] && !((t->wrote | lw | nw) >> i & 1) && ca[i].storeOp == VK_ATTACHMENT_STORE_OP_STORE) { ca[i].storeOp = VK_ATTACHMENT_STORE_OP_NONE; P.none_m |= (uint16_t)(1u << i); }
                if (P.ax[8] && !((t->wrote | lw | nw) >> 8 & 1) && da.storeOp == VK_ATTACHMENT_STORE_OP_STORE) { da.storeOp = sa.storeOp = VK_ATTACHMENT_STORE_OP_NONE; P.none_m |= 1u << 8; }
                if (P.none_m) g_tl_none++;
                if (P.none_m && NX.S && load_none_on()) {   // (not read either: not loaded. Begun for no known op (NX.S 0): loaded)
                    uint16_t sm = NX.dw || NX.di ? op_samples(NX.S, g_opB) : 0; if (sm >> 8 & 1) P.wr_m |= TL_TEST;
                    for (int i = 0; i < P.ncolor; i++) if ((P.none_m & ~sm) >> i & 1) { ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT; P.ln_m |= (uint16_t)(1u << i); }
                    if (((P.none_m & ~sm) >> 8 & 1) && !((t->wrote | nw) & TL_TEST) && !memchr(P.skip, 1, 8)) {   // (skip: a test's restart would lose the colour of a slot not stored)
                        da.loadOp = sa.loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT; P.ln_m |= 1u << 8; }
                    if (P.ln_m) g_tl_lnone++; } }
            if (area_on() && !clr && !t->full && !rect_empty(t->u)) { int32_t u[4]; memcpy(u, t->u, 16); rect_join(u, nr_);
                if (u[0] < 0) u[0] = 0; if (u[1] < 0) u[1] = 0; if (u[2] > (int32_t)P.w) u[2] = (int32_t)P.w; if (u[3] > (int32_t)P.h) u[3] = (int32_t)P.h;
                if (!rect_empty(u) && (uint64_t)(u[2] - u[0]) * (uint64_t)(u[3] - u[1]) < (uint64_t)P.w * P.h) { memcpy(P.ar, u, 16); P.shrunk = 1; g_tl_area++; } } } } }
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = gr_vk_inline() && !P.defer ? 0 : VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
                           .renderArea = { { P.ar[0], P.ar[1] }, { (uint32_t)(P.ar[2] - P.ar[0]), (uint32_t)(P.ar[3] - P.ar[1]) } },
                           .layerCount = P.layers, .colorAttachmentCount = (uint32_t)P.ncolor, .pColorAttachments = ca, .pDepthAttachment = P.hd ? &da : NULL, .pStencilAttachment = P.hs ? &sa : NULL };
    {   // (DM_GR_STATS: the attachment traffic a tiler has for this pass, over its render area)
      uint64_t px = (uint64_t)ri.renderArea.extent.width * ri.renderArea.extent.height * P.layers * (P.samples ? P.samples : 1); TB.passes++; TB.px += px; TB.pxfull += (uint64_t)P.w * P.h * P.layers * (P.samples ? P.samples : 1);
      for (int i = 0; i < P.ncolor; i++) if (P.ax[i]) { uint64_t b = px * fmt_bytes(P.cfmt[i]); if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) { TB.ld += b; TB.ldn++; } if (ca[i].storeOp == VK_ATTACHMENT_STORE_OP_STORE) { TB.st += b; TB.stn++; } }
      if (P.ax[8]) { uint64_t b = px * fmt_bytes(P.dfmt); if ((P.hd && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) || (P.hs && sa.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD)) { TB.ld += b; TB.ldn++; }
                     if (da.storeOp == VK_ATTACHMENT_STORE_OP_STORE) { TB.st += b; TB.stn++; } } }
    P.rp = nr_rp_on();   // (render passes: the pipelines were made for them, so a pass that cannot begin draws nothing)
    { P.vrs = vrs_pass(); P.vrs_pri = 0; if (P.vrs > 1 && !P.defer) { nr_vrs_set(PRI(), P.vrs); P.vrs_pri = 1; } }   // (DM_GR_VRS: set before the pass begins; its secondaries set their own)
    nr_pass_ts_begin(PRI(), P.w, P.h, P.cfmt[0], P.dfmt); g_pass_draws0 = g_gr_draws;   // (DM_NR_PASSGPU=1: each pass's GPU time, nr_core.c)
    if (P.defer) {   // (DM_GR_HOIST: begun at its end, gr_vk_pass_end; its contents into secondaries meanwhile)
        memcpy(DP.ca, ca, sizeof ca); DP.da = da; DP.sa = sa; DP.ri = ri; DP.ri.pColorAttachments = DP.ca; DP.ri.pDepthAttachment = P.hd ? &DP.da : NULL; DP.ri.pStencilAttachment = P.hs ? &DP.sa : NULL; DP.nsec = 0;
        P.open = 1; dc_forget(); return 1; }
    if (P.rp && !nr_rp_begin_fb(PRI(), &ri, P.cfmt, P.dfmt, P.samples, P.ax, P.aw, P.ah, P.al, gr_vk_inline() ? VK_SUBPASS_CONTENTS_INLINE : VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS, P.w, P.h)) { NRED_ONCE(202, "DM_GR=2: a render pass could not begin: its draws left out"); nr_pass_ts_end(PRI(), 0); if (P.vrs_pri) { nr_vrs_set(PRI(), 1); P.vrs_pri = 0; } P.vrs = 0; return 0; }
    if (!P.rp) nrv.vkCmdBeginRendering(PRI(), &ri);
    static int lp = -1; if (lp < 0) lp = getenv("DM_NR_LOGPASS") != NULL;   // (read once: getenv per pass and draw was 2.4 % of the CPU, S25+ profile)
    if (lp) NLOG("pass %ux%u x%u: colour %u %u %u %u, depth %u; target0 %p; targets %p %p %p %p n %d; place %d%s, store NONE %#x, load NONE %#x, area %d,%d-%d,%d", P.w, P.h, P.layers, P.cfmt[0], P.cfmt[1], P.cfmt[2], P.cfmt[3], P.dfmt, rt && rt->n && rt->color[0] ? (const void *)rt->color[0]->mem : NULL, rt && rt->n > 0 && rt->color[0] ? (const void *)rt->color[0]->mem : NULL, rt && rt->n > 1 && rt->color[1] ? (const void *)rt->color[1]->mem : NULL, rt && rt->n > 2 && rt->color[2] ? (const void *)rt->color[2]->mem : NULL, rt && rt->n > 3 && rt->color[3] ? (const void *)rt->color[3]->mem : NULL, rt ? rt->n : -1,
        P.pidx, P.again ? " (again)" : "", P.none_m, P.ln_m, P.ar[0], P.ar[1], P.ar[2], P.ar[3]);
    P.open = 1; dc_forget();
    return 1;
}
void gr_vk_pass_end(void) { if (!P.open) return; g_mm_cur = NULL; dc_forget();
    if (P.defer) {   // (the deferred pass: begun now, after the dispatches recorded while it was open, its secondaries run in it)
        int ok = 1; if (P.rp) ok = nr_rp_begin_fb(PRI(), &DP.ri, P.cfmt, P.dfmt, P.samples, P.ax, P.aw, P.ah, P.al, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS, P.w, P.h); else nrv.vkCmdBeginRendering(PRI(), &DP.ri);
        if (!ok) NRED_ONCE(217, "DM_GR=2: a deferred render pass could not begin: its draws left out");
        else { for (int i = 0; i < DP.nsec; i++) p_vkCmdExecuteCommands(PRI(), 1, &DP.sec[i]->cb); }
        DP.nsec = 0; if (!ok) goto ended; }
    if (P.rp) nr_rp_end(PRI()); else nrv.vkCmdEndRendering(PRI());
    ended: if (P.vrs_pri) { nr_vrs_set(PRI(), 1); P.vrs_pri = 0; } P.vrs = 0;   // (the primary back to 1x1 for whatever it records next)
    nr_pass_ts_end(PRI(), (uint32_t)(g_gr_draws - g_pass_draws0)); nr_report_flush(PRI());   // (nr_report_flush: the timestamps of the counter reports recorded in it)
    if (gnarrow_on() && !P.stw) { g_gbar = 2; for (int k = 0; k < 9; k++) if (P.ax[k]) P.ax[k]->att_gen = g_gfull; } else gbar_full(PRI());
    fw_flush(PRI());   // (DM_GR_CBFWD: the copies taken while it was open)
    P.open = 0;
    if (g_nr_cap == 2) nr_cap_pass(PRI(), P.ax, P.cfmt, P.dfmt, P.aw, P.w, P.h, (uint32_t)(g_gr_draws - g_pass_draws0), "gr");   // (frame capture: this pass's pictures, nr_exec.c)
    if (P.pidx >= 0 && P.pidx < TL_P && (store_none_on() || area_on() || hoist_on())) { __typeof__(g_tl[0]) *t = &g_tl[P.pidx];   // (the tile levers' table: what this place drew)
        if (t->w != P.w || t->h != P.h || memcmp(t->mem, P.rtmem, sizeof t->mem)) { memset(t, 0, sizeof *t); memcpy(t->mem, P.rtmem, sizeof t->mem); t->w = P.w; t->h = P.h; }
        else if (!P.again && t->seen < 60000) t->seen++;
        t->wrote |= P.wr_m; rect_join(t->u, P.u); if (P.dsplit) t->disp = 1; }
    P.defer = 0; nr_mw_pass_end(P.ax, P.cfmt, (uint32_t)(g_gr_draws - g_pass_draws0));   // (nr_mali.c: the white-screen check, Q_MALI_WHITE_CHECK)
    for (int k = 0; k < 9; k++) if (P.ax[k] && !(P.none_m >> k & 1)) nr_st_wrote(P.pidx, k, P.ax[k], k == 8 ? P.dfmt : P.cfmt[k], P.skip[k]);
    gsplit_mark(); }   // (what this pass drew, for the stores left out; a target left as it was (store NONE) still holds what its last writer stored)
// ---------- The frame in parts (DM_GR_SPLIT=<draws>, 100; 0: one submission a frame, as before; 12-22). gr recorded the game's whole submission into one command
//   buffer and committed it at the frame's end (gr_exec.c submit_locked -> gr_vk_frame_end), so the GPU sat idle for the 2.3-2.9 ms gr took to record Shield's frame
//   (S26+ log 12-19: 280 draws, 86 passes a frame), and Adreno's clock governor saw that gap every frame. Now once a pass has ended with that many draws recorded
//   since the last part, the next pass begins in a new command buffer and what came before goes to the GPU at once (nr_core.c nr_sub_split, as nr_exec.c has done
//   since the native renderer began: DM_NR_SPLIT). Only between passes, never at the frame's end (the commit follows there anyway). Order and barriers are unchanged:
//   one queue, the parts in order, a barrier in a later part covers the earlier ones (submission order). The GPU time per frame is the sum of the parts' timestamp
//   pairs (nr_core.c). The same idea as Peanuts Native's DM_VK_CHUNK (150 draws), done in the native renderer.
//   On Mali too since 12-31: its GPU waited for the whole frame's recording as the others had, longer where the CPU is slower, nr_exec.c has sent it parts all along, and
//   Arm's guide asks for submissions during the frame. Its time comes from fences, one for each part now (nr_fence_time.h). Still in one where each uniform buffer is a
//   copy of the game's memory taken while recording (DM_VK_UBO_SNAPSHOT, a Mali-G615's older driver): constants the game copies on the GPU (Shield's reflection cubes)
//   would be in it or not by how far the parts before have got, from frame to frame
static uint64_t g_gsplit_at, g_gsplits; static int g_gsplit_due;
static long gsplit_every(void) {
    static long v = -2; if (v != -2) return v;
    const char *e = getenv("DM_GR_SPLIT"); v = e && *e ? atol(e) : nr_ubo_snap_on() ? 0 : 100; if (v < 0) v = 0;
    if (v) NLOG("[gr] the frame goes to the GPU in parts: a new part at a pass's begin once %ld draws are in the one before (DM_GR_SPLIT; 0: one submission a frame)", v);
    else NLOG("[gr] the frame goes to the GPU in one submission (%s)", e && *e ? "DM_GR_SPLIT=0" : "the default with DM_VK_UBO_SNAPSHOT; DM_GR_SPLIT=100 as elsewhere");
    return v;
}
static void gsplit_frame(void) {
    g_gsplit_at = g_gr_draws; g_gsplit_due = 0;
    static uint64_t f, s0; if (gsplit_every() && ++f % 1800 == 0) { NLOG("[gr] parts: %.1f a frame over the last 1800 frames", (double)(g_gsplits - s0) / 1800 + 1); s0 = g_gsplits; }
}
static void gsplit_mark(void) { long n = gsplit_every(); if (n > 0 && g_gr_draws - g_gsplit_at >= (uint64_t)n) g_gsplit_due = 1; }
static void gsplit_run(void) {
    if (!g_gsplit_due || P.open || !g_nr_sub || g_nr_mt) return;   // (DM_NR_MT: its own cuts, nr_mt.c)
    g_gsplit_due = 0; g_gsplit_at = g_gr_draws; dc_forget(); nr_sub_split(); g_gsplits++;
}

// ---------- Fragment shading rate by pass (DM_GR_VRS; VK_KHR_fragment_shading_rate's pipeline rate, nr_core.c N.vrs; 12-22). A 2x2 fragment runs the fragment shader
//   once for four pixels. Used on the passes whose picture is soft anyway: Sword / Shield's YEBIS bloom and depth-of-field chain, colour-only passes into float
//   targets (RGBA16F, R11G11B10F, R16G16F, R16F) at half the frame's size or less in both directions, at least 600 pixels wide (the 960x540 levels; the 480x270 and
//   smaller ones cost too little to matter and their texels already cover several screen pixels). Never a pass with depth or stencil, multisampling or layers.
//   DM_GR_VRS: "" Auto = 2x2 on those passes while the phone is hot or on battery saver (android_main.c dm_heat_level; before the resolution steps down),
//   "lighter" = always, "0" = never (and from the next start the device and pipelines are made without it). The first two switch while playing (gr_vk_vrs_live).
//   DM_GR_VRS_PASSES="<w>x<h>:<colour fmt>:<depth fmt>,..." (VkFormat numbers as DM_NR_PASSGPU=1 logs them, the attachments' own size) replaces the rule with a list.
//   Peanuts Native has the same idea (DM_VK_VRS, its pass shapes per game; none for Shield); this is the native renderer's own, on gr's passes ----------
static _Atomic int g_vrs_mode = -1;   // 0 off, 1 Auto (hot / saver), 2 always
extern _Atomic int dm_heat_level __attribute__((weak));   // (android_main.c heat_fps_hold: 0 normal, 1 hot, 2 battery saver)
static uint32_t g_vfw, g_vfh, g_vfw_n, g_vfh_n;   // (the frame's largest pass: the previous frame's, and this one's so far)
static uint64_t g_vrs_n, g_vrs_coarse;
static struct { uint32_t w, h, cf, df; } g_vlist[16]; static int g_nvlist = -1;
static int vrs_mode_of(const char *v) { return v && !strcmp(v, "0") ? 0 : v && (!strcmp(v, "lighter") || !strcmp(v, "2")) ? 2 : 1; }
static void vrs_frame(void) {
    if (!N.vrs) return;
    if (atomic_load(&g_vrs_mode) < 0) { atomic_store(&g_vrs_mode, vrs_mode_of(getenv("DM_GR_VRS")));
        NLOG("[gr] shading rate: %s", atomic_load(&g_vrs_mode) == 2 ? "2x2 on the bloom / blur passes (DM_GR_VRS=lighter)" : atomic_load(&g_vrs_mode) ? "2x2 on the bloom / blur passes while the phone is hot or on battery saver (DM_GR_VRS Auto)" : "every pixel (DM_GR_VRS=0)"); }
    if (g_nvlist < 0) { g_nvlist = 0; const char *e = getenv("DM_GR_VRS_PASSES");
        for (const char *q = e; q && *q && g_nvlist < 16;) { unsigned w, h, cf = 0, df = 0; if (sscanf(q, "%ux%u:%u:%u", &w, &h, &cf, &df) >= 2) { g_vlist[g_nvlist].w = w; g_vlist[g_nvlist].h = h; g_vlist[g_nvlist].cf = cf; g_vlist[g_nvlist].df = df; g_nvlist++; }
            q = strchr(q, ','); if (q) q++; }
        if (g_nvlist) NLOG("[gr] shading rate: the passes of DM_GR_VRS_PASSES (%d), not the bloom / blur rule", g_nvlist); }
    if (g_vfw_n) { g_vfw = g_vfw_n; g_vfh = g_vfh_n; } g_vfw_n = g_vfh_n = 0;
    static uint64_t f, n0, c0; if (++f % 1800 == 0 && g_vrs_coarse != c0) { NLOG("[gr] shading rate: %llu of %llu passes at 2x2 over the last 1800 frames", (unsigned long long)(g_vrs_coarse - c0), (unsigned long long)(g_vrs_n - n0)); n0 = g_vrs_n; c0 = g_vrs_coarse; }
}
static int vrs_float(uint32_t f) { return f == VK_FORMAT_R16G16B16A16_SFLOAT || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_R16G16_SFLOAT || f == VK_FORMAT_R16_SFLOAT; }
static uint32_t vrs_pass(void) {
    if (!N.vrs) return 0;
    if (P.w != 0xffffffffu && P.ncolor && P.ax[0] && P.layers <= 1 && P.w > g_vfw_n) { g_vfw_n = P.w; g_vfh_n = P.h; }   // (colour passes only: a shadow map is depth alone and may be larger)
    g_vrs_n++;
    int m = atomic_load(&g_vrs_mode); if (m <= 0) return 1;
    if (m == 1 && !(&dm_heat_level && atomic_load(&dm_heat_level) >= 1)) return 1;
    if (P.samples > 1 || P.layers > 1 || P.w == 0xffffffffu || !P.ncolor) return 1;
    int ok = 0;
    if (g_nvlist > 0) { for (int i = 0; i < g_nvlist && !ok; i++) ok = g_vlist[i].w == P.w && g_vlist[i].h == P.h && (!g_vlist[i].cf || g_vlist[i].cf == P.cfmt[0]) && g_vlist[i].df == (P.ax[8] ? P.dfmt : 0); }
    else { if (P.ax[8] || P.hd || P.hs || !g_vfw || P.w * 2 > g_vfw || P.h * 2 > g_vfh || P.w < 600) return 1;
        { uint64_t a = (uint64_t)P.w * g_vfh, b = (uint64_t)P.h * g_vfw; if (a * 10 > b * 11 || b * 10 > a * 11) return 1; }   // (the screen's shape, within 10 %: the bloom / blur levels are; a square table is not)
        ok = 1; for (int i = 0; i < P.ncolor; i++) if (P.ax[i] && !vrs_float(P.cfmt[i])) ok = 0; }
    if (!ok) return 1;
    g_vrs_coarse++; return 2;
}
// android_main.c (menu, DM_GR_VRS): 1 when it took effect now; 0 when the device was made without the shading rate (from the next start)
int gr_vk_vrs_live(const char *v);
int gr_vk_vrs_live(const char *v) { if (!N.vrs) return 0; atomic_store(&g_vrs_mode, vrs_mode_of(v)); NLOG("[gr] shading rate: %s, set while playing", vrs_mode_of(v) == 2 ? "lighter" : vrs_mode_of(v) ? "Auto" : "every pixel"); return 1; }
// gr_exec.c: a barrier while the pass is open (DM_GR_BARKEEP): 1 when the pass may stay open over it, the barrier then due at its end. Inside a pass the GPU keeps
//   draw order for attachment writes, depth / stencil tests and blending; what a barrier between draws is still for is a later draw reading what an earlier one
//   wrote other than through the attachments: as a texture (gr_vk_hazard ends the pass for any read of the open pass's own targets) or as storage (a pass in
//   which a draw writes storage is not kept open)
int gr_vk_barrier_keeps(void);
int gr_vk_barrier_keeps(void) { return P.open && !P.anystw && gr_vk_inline(); }
// DM_GR_STATS: this submission's attachment traffic (gr_vk_frame_end)
static void tb_log(void) {
    if (!TB.passes) return;
    NLOG("[gr] tile: %llu passes; attachment loads %llu (%.1f MB), stores %llu (%.1f MB), together %.1f MB; render area %.1f of %.1f Mpx; store NONE in %llu passes, area smaller in %llu, restarts %llu + %llu, left alone (depth not stored) %llu; loads left out %llu; deferred %llu, dispatches before the pass %llu, not %llu; load NONE in %llu passes, restarts %llu; support blocks %llu, bound again %llu (totals)",
         (unsigned long long)TB.passes, (unsigned long long)TB.ldn, TB.ld / 1e6, (unsigned long long)TB.stn, TB.st / 1e6, (TB.ld + TB.st) / 1e6, TB.px / 1e6, TB.pxfull / 1e6,
         (unsigned long long)g_tl_none, (unsigned long long)g_tl_area, (unsigned long long)g_tl_rw, (unsigned long long)g_tl_ra, (unsigned long long)g_tl_unsafe, (unsigned long long)g_ld_skipped, (unsigned long long)g_deferred, (unsigned long long)g_hoisted, (unsigned long long)g_hoist_no, (unsigned long long)g_tl_lnone, (unsigned long long)g_tl_rt, (unsigned long long)g_sup_made, (unsigned long long)g_sup_kept);
    memset(&TB, 0, sizeof TB);
}
void gr_vk_report_counter(const void *rec) { uint64_t t, ad; memcpy(&t, rec, 8); memcpy(&ad, (const uint8_t *)rec + 8, 8); if (!PRI()) return; nr_report_counter((void *)(uintptr_t)ad, (uint32_t)t, P.open); }
// ---------- Inline mode (the default without kept secondaries, DM_GR_CACHE / DM_GR_NVN_CACHE): passes take their draws inline, recorded straight into the
//   submission's primary; no secondary is begun, reset or executed per pass. On the S25+ (Scarlet field, 140 passes and their clears a frame) the secondaries'
//   driver work (begin, implicit reset, vkResetCommandPool, its callocs and locks) was ~15 % of the replay thread. The gr_vk_cb stays, for its scratch memory and
//   descriptor sets, with cb = the primary. DM_GR_INLINE=0: secondaries as before ----------
int gr_vk_inline(void);
int gr_vk_inline(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_INLINE"); v = !(e && !strcmp(e, "0")) && !getenv("DM_GR_CACHE") && !getenv("DM_GR_NVN_CACHE");
    NLOG("[gr] passes: %s", v ? "draws recorded inline into the primary (DM_GR_INLINE=0: a secondary per pass)" : "a secondary per pass"); } return v; }
static uint32_t g_c_epoch;   // (each pass's gr_vk_cb: its sets are its own, so wg_draw's set table holds the current one's only)
gr_vk_cb *gr_vk_secondary_begin(void) {
    if (!P.open || !g_pool) return NULL;
    dc_forget(); g_c_epoch++;
    if (gr_vk_inline() && !P.defer) { gr_vk_cb *c = g_ncbs_free ? g_cbs_free[--g_ncbs_free] : calloc(1, sizeof *c); if (!c) return NULL;
        c->cb = PRI(); c->prim = 1; gr_vk_live++; return c; }
    gr_vk_cb *c = g_ncbs_free ? g_cbs_free[--g_ncbs_free] : calloc(1, sizeof *c); if (!c) return NULL;
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1 };
    if (g_ncb_free) c->cb = g_cb_free[--g_ncb_free];
    else if (nrv.vkAllocateCommandBuffers(N.dev, &ai, &c->cb) != VK_SUCCESS) { if (g_ncbs_free < CB_KEEP) g_cbs_free[g_ncbs_free++] = c; else { free(c->sets); free(c); } return NULL; }
    gr_vk_live++; c->prim = 0;   // (a wrapper of the inline mode's, reused: a real secondary now)
    VkFormat cf[8]; for (int i = 0; i < 8; i++) cf[i] = (VkFormat)P.cfmt[i];
    VkCommandBufferInheritanceRenderingInfo ir = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO, .colorAttachmentCount = (uint32_t)P.ncolor, .pColorAttachmentFormats = cf,
        .depthAttachmentFormat = P.hd ? (VkFormat)P.dfmt : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = P.hs ? (VkFormat)P.dfmt : VK_FORMAT_UNDEFINED,
        .rasterizationSamples = (VkSampleCountFlagBits)(P.samples ? P.samples : 1) };
    VkCommandBufferInheritanceInfo ii = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &ir };
    if (P.rp) {   // (a render pass: the secondary inherits its compatible pass, nr_rp.c; the colour formats of empty slots 0 as there)
        uint32_t kc[8] = { 0 }; for (int i = 0; i < P.ncolor; i++) kc[i] = P.ax[i] ? P.cfmt[i] : 0;
        ii.pNext = NULL; ii.subpass = 0; ii.renderPass = nr_rp_compat(kc, (uint32_t)P.ncolor, P.ax[8] ? P.dfmt : 0, P.samples); }
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT, .pInheritanceInfo = &ii };
    nrv.vkBeginCommandBuffer(c->cb, &bi); nr_vrs_set(c->cb, P.vrs > 1 ? P.vrs : 1);   // (a secondary inherits no dynamic state: the pass's rate, DM_GR_VRS)
    return c;
}
void gr_vk_secondary_end(gr_vk_cb *c) { if (c && !c->prim) nrv.vkEndCommandBuffer(c->cb); }
void gr_vk_execute(gr_vk_cb *c) { if (c && !c->prim && P.open) { if (P.defer) { if (DP.nsec < 256) DP.sec[DP.nsec++] = c; else NRED_ONCE(216, "[gr] a deferred pass with more than 256 secondaries: some left out"); dc_forget(); return; } p_vkCmdExecuteCommands(PRI(), 1, &c->cb); dc_forget(); } }   // (a deferred pass: run at its end, DM_GR_HOIST)   // (the primary's state is undefined after it)
void gr_vk_secondary_free(gr_vk_cb *c) { if (!c) return; c->fence = g_nr_sub ? g_frame_fence : nr_last_fence(); c->next = g_dead; g_dead = c; gr_vk_dead_n++; }

// ---------- Descriptors (nr_exec.c's stage_writes, on gr's bindings and the secondary's own sets and memory) ----------
static VkBuffer g_gsup_b; static VkDeviceSize g_gsup_o;   // (resolution scale: the draw's own support buffer, gr_sup below; 0: the shared one)
// ---------- Small buffer copies inside a pass (DM_GR_CBFWD=1, opt-in; 12-08): Vulkan has no copy inside a render pass, so the game's copy between two draws into
//   the same targets ended the pass (a store, barriers, the copy, a load). Sword / Shield copies each reflection-cube face's 144 bytes of constants into the
//   fragment stage's uniform 0 before drawing it (108 passes a frame, 3 full barriers each). Taken instead, while the open pass's draws write no storage: the copy
//   is remembered (at most 64 KB, source and destination in the game's pools, not overlapping each other or a remembered copy's source), later draws whose
//   uniform lies inside its destination read its source there (fw_map: descriptors and the CPU's reads of uniforms), and the copies are made at the pass's end
//   (fw_flush), so memory holds what the game left. A draw that reads a remembered destination any other way (storage, vertex / index / indirect / texel
//   buffers, a uniform partly inside it, an address read from a uniform) ends the pass first (gr_vk_hazard, gr_vk_guard): the copies are made, as before ----------
static struct { uint64_t d, s, n; } g_fw[64]; static int g_nfw; static uint64_t g_fw_taken, g_fw_broke;
static int fwd_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_CBFWD"); v = e && atoi(e) > 0 && gr_vk_inline(); if (v) NLOG("[gr] DM_GR_CBFWD: small buffer copies inside a pass taken, made at its end (later draws read their source)"); } return v; }
static uint64_t fw_map(uint64_t a, uint64_t n) { if (!n) n = 1; for (int k = g_nfw - 1; k >= 0; k--) if (a >= g_fw[k].d && a + n <= g_fw[k].d + g_fw[k].n) return g_fw[k].s + (a - g_fw[k].d); return a; }
static int fw_hits(uint64_t a, uint64_t n) { if (!a || !g_nfw) return 0; if (!n) n = 1; for (int k = 0; k < g_nfw; k++) if (a < g_fw[k].d + g_fw[k].n && g_fw[k].d < a + n) return 1; return 0; }
static void hr_add(uint64_t a, uint64_t n);
int gr_vk_copy_fwd(uint64_t dst, uint64_t src, uint64_t n) {
    if (!fwd_on() || !P.open || P.anystw || !n || n > 65536 || g_nfw >= 64) return 0;
    if (dst < src + n && src < dst + n) return 0;
    for (int k = 0; k < g_nfw; k++) if ((src < g_fw[k].d + g_fw[k].n && g_fw[k].d < src + n) || (dst < g_fw[k].s + g_fw[k].n && g_fw[k].s < dst + n)) return 0;   // (chains: made in order)
    VkBuffer b; VkDeviceSize o, l; if (!nr_pool_buf(src, &b, &o, &l) || l < n || !nr_pool_buf(dst, &b, &o, &l) || l < n) return 0;
    int k = 0; for (; k < g_nfw; k++) if (dst < g_fw[k].d + g_fw[k].n && g_fw[k].d < dst + n) { if (g_fw[k].d != dst || g_fw[k].n != n) return 0; break; }   // (the same destination again: its newest source)
    if (k == g_nfw) { g_fw[k].d = dst; g_fw[k].n = n; g_nfw++; }
    g_fw[k].s = src; g_fw_taken++;
    if (P.defer) { hr_add(src, n); hr_add(dst, n); }   // (DM_GR_HOIST: a dispatch put before the pass must not write what these draws read)
    if (g_fw_taken == 1 || g_fw_taken % 5000 == 0) NLOG("[gr] DM_GR_CBFWD: %llu copies taken inside passes, %llu passes ended for a draw reading one another way", (unsigned long long)g_fw_taken, (unsigned long long)g_fw_broke);
    return 1;
}
static void fw_flush(VkCommandBuffer cb) {   // (after the pass: the copies, in order, between two full barriers)
    if (!g_nfw) return;
    if (copyhold_on() && !g_nch) { for (int k = 0; k < g_nfw; k++) { g_ch[k].d = g_fw[k].d; g_ch[k].s = g_fw[k].s; g_ch[k].n = g_fw[k].n; } g_nch = g_nfw; g_nfw = 0; return; }   // (held on, as copies outside a pass are: ch_flush makes them before the next GPU work)
    for (int k = 0; k < g_nfw; k++) gw_note(g_fw[k].d, g_fw[k].n);
    nr_barrier_all(cb);
    for (int k = 0; k < g_nfw; k++) { VkBuffer sb, db; VkDeviceSize so, dO, sl, dl;
        if (nr_pool_buf(g_fw[k].s, &sb, &so, &sl) && nr_pool_buf(g_fw[k].d, &db, &dO, &dl)) { VkBufferCopy c = { so, dO, g_fw[k].n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); } }
    nr_barrier_all(cb); g_nfw = 0;
}
static int fw_draw_breaks(nr_prog *pr, const gr_bindings *B) {   // (a draw that reads a remembered destination other than through a uniform inside it)
    if (!g_nfw) return 0;
    for (int st = 0; st < 5; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
        for (int q = 0; q < 16; q++) { uint64_t a = B->ubo[st][q].addr, z = B->ubo[st][q].size; if (fw_hits(a, z) && fw_map(a, z) == a) return 1; if (fw_hits(B->ssbo[st][q].addr, B->ssbo[st][q].size)) return 1; }
        for (int i = 0; i < sh->nres; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];
            if ((r->kind == SPV_RES_UBO || r->kind == SPV_RES_SSBO) && h->what == NW_SBUFU) return 1;
            if (r->kind == SPV_RES_TBUF || r->kind == SPV_RES_IBUF) { int tid = r->kind == SPV_RES_TBUF ? (h->reg < GR_NTEX ? (int)(B->tex[st][h->reg] & 0xfffff) : 0) : (h->reg < 32 ? (int)(B->img[st][h->reg] & 0xfffff) : 0);
                nr_img *x = tid ? nr_tex_img(tid) : NULL; if (!x || !x->mem || fw_hits((uint64_t)(uintptr_t)x->mem, (uint64_t)x->w * 16 + 65536)) return 1; } } }
    for (int q = 0; q < 16; q++) if (fw_hits(B->vbuf[q], B->vbuf_size[q] ? B->vbuf_size[q] : (1u << 20))) return 1;
    return 0;
}
static uint32_t ubo_word(gr_vk_cb *c, const gr_bindings *B, int st, int reg, int off) {
    if (st < 0 || st >= 6 || reg < 0 || reg >= 16) return 0;
    const gr_buf *u = &B->ubo[st][reg]; uint32_t h = 0; uint64_t ua = g_nfw ? fw_map(u->addr, u->size) : u->addr;   // (DM_GR_CBFWD: a taken copy's source)
    if (ua && (uint64_t)off + 4 <= u->size) memcpy(&h, (const void *)(uintptr_t)(ua + off), 4);
    c->volatile_ = 1;   // (read from the game's memory now: its next frame may hold another value)
    return h;
}
static uint32_t g_draw_binst, g_dispatch_dim[3]; static int g_logdraw; static uint64_t g_ndraw;
// The last draws recorded, written by the crash handler (host/crash.c gr_crash_note) when the driver crashes in one: what it was given
typedef struct { uint64_t n; const char *vs, *fs; int prim, count, inst, base_vertex, itype, quads, nattr; uint32_t vbm, nsets; VkBuffer ib; VkDeviceSize io; uint64_t ibuf; uint32_t attrbind; int stage; } gr_ring_ent;
static gr_ring_ent g_ring[32]; static unsigned g_ringi;
void gr_crash_note(void);
void gr_crash_note(void) {
    char b[400];
    for (unsigned k = 0; k < 32; k++) { const gr_ring_ent *e = &g_ring[(g_ringi + k) & 31]; if (!e->n) continue;
        int m = snprintf(b, sizeof b, "[gr] crash: draw %llu stage %d vs %.16s fs %.16s prim %d count %d inst %d basev %d itype %d quads %d attrs %d (bindings %#x) vbufs %#x ib %#llx+%llu (game %#llx) sets %u\n",
            (unsigned long long)e->n, e->stage, e->vs ? e->vs : "-", e->fs ? e->fs : "-", e->prim, e->count, e->inst, e->base_vertex, e->itype, e->quads, e->nattr, e->attrbind, e->vbm,
            (unsigned long long)(uintptr_t)e->ib, (unsigned long long)e->io, (unsigned long long)e->ibuf, e->nsets);
        if (m > 0 && write(2, b, (size_t)(m < (int)sizeof b ? m : (int)sizeof b - 1)) < 0) {} }
}   // (DM_NR_LOGDRAW: the same lines as nr_exec.c logs, to compare a draw between the two)
// A draw's / dispatch's writes, all stages together (WG), then written into its set or, for a program whose set 0 is pushed (pr->push, VK_KHR_push_descriptor:
//   native-renderer's few-descriptor programs, whose layouts cannot have sets allocated), pushed into the command buffer at once (wg_commit)
enum { WGMAX = 320 };
static struct { VkWriteDescriptorSet w[WGMAX]; VkDescriptorBufferInfo bi[WGMAX]; VkDescriptorImageInfo ii[WGMAX]; VkBufferView bv[WGMAX]; uint32_t n; } WG;
static void wg_commit(VkCommandBuffer cb, VkPipelineBindPoint bp, nr_prog *pr, VkDescriptorSet set) {
    uint32_t offs[64]; int nd = 0;
    if (pr->dyn && (nd = nr_dyn_fix(pr, WG.w, WG.n, offs)) < 0) { NRED_ONCE(215, "DM_GR=2: a program's uniform buffers do not match its dynamic layout: left out"); WG.n = 0; return; }
    if (pr->push) { if (WG.n) nrv.vkCmdPushDescriptorSetKHR(cb, bp, pr->pl, 0, WG.n, WG.w); }
    else { if (WG.n) nrv.vkUpdateDescriptorSets(N.dev, WG.n, WG.w, 0, NULL); nrv.vkCmdBindDescriptorSets(cb, bp, pr->pl, 0, 1, &set, (uint32_t)nd, offs); }
    WG.n = 0;
}
// ---------- A draw whose shaders write a storage buffer at an offset the device cannot bind (64-byte alignment on stock Adreno): before, bound to zeros under gr (the
//   shader's writes lost; Scarlet's vertex shader 1b845b5814a3a1bc writes vp_s0). As nr_exec.c gfx_bounce_prepare / _finish: before the draw, outside any pass, each one is
//   copied on the GPU to an aligned arena slot that stage_writes binds; after the draw the pass ends and the slots are copied back. DM_NR_BOUNCE=0: zeros, as before ----------
typedef struct { int st, i; VkBuffer pb; VkDeviceSize po; VkBuffer ab; VkDeviceSize ao, n; int rw; } gr_gbounce;
static gr_gbounce g_gb[8]; static int g_ngb; static uint64_t g_ngbounced;
// compute's misaligned storage buffers (nr_exec.c's bounce, st 5): copied to an aligned arena slot before the dispatch, the written ones copied back after it
typedef struct { VkBuffer pb; VkDeviceSize po; VkBuffer ab; VkDeviceSize ao, n; int back; } gr_cbounce;
static gr_cbounce g_cb_[16]; static int g_ncb_;
static int gb_find(int st, int i, VkBuffer *b, VkDeviceSize *o, VkDeviceSize *n) {
    for (int k = 0; k < g_ngb; k++) if (g_gb[k].st == st && g_gb[k].i == i) { *b = g_gb[k].ab; *o = g_gb[k].ao; *n = g_gb[k].n; return 1; }
    return 0;
}
static uint32_t ubo_word(gr_vk_cb *c, const gr_bindings *B, int st, int reg, int off);
// dry: the count of storage buffers the draw writes at a misaligned offset (the caller ends the pass first when there are any); else copied in, outside the pass
int gr_vk_bounce_prepare(const gr_draw_state *S, const gr_bindings *B, int dry) {
    g_opB = B;
    if (!dry) { g_ngb = 0; ch_flush(); }
    static int on = -1; if (on < 0) { const char *x = getenv("DM_NR_BOUNCE"); on = !(x && !strcmp(x, "0")); } if (!on) return 0;
    VkDeviceSize al = N.props.limits.minStorageBufferOffsetAlignment;
    { static long ta = -1; if (ta < 0) { const char *x = getenv("DM_NR_TEST_SSBO_ALIGN"); ta = x ? atol(x) : 0; } if (ta > 0 && (VkDeviceSize)ta > al) al = (VkDeviceSize)ta; }
    if (al <= 1) return 0;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL;
    nr_prog *pr = nr_prog_get(g); if (!pr) return 0;
    static gr_vk_cb scratch; int cnt = 0;
    static int ro = -1; if (ro < 0) { const char *x = getenv("DM_GR_RO_BOUNCE"); ro = !(x && *x == '0'); }   // (read-only too: a CPU snapshot at record time misses what the GPU wrote earlier in the frame, Z-A's dark platform; =0 the snapshot)
    if (!dry && (P.open || !PRI())) return 0;
    for (int st = 0; st < 5; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
        for (int i = 0; i < sh->nres && cnt < 8; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];
            if (r->kind != SPV_RES_SSBO || (!h->rw && !ro)) continue;
            uint64_t addr = 0, size = 0;
            if (h->what == NW_SSBO && h->reg < 16) { addr = B->ssbo[st][h->reg].addr; size = B->ssbo[st][h->reg].size; }
            else if (h->what == NW_SBUFU) { uint32_t lo = ubo_word(&scratch, B, st, h->reg, h->off), hi = ubo_word(&scratch, B, st, h->reg, h->off + 4); addr = (uint64_t)hi << 32 | lo; }
            VkBuffer pb; VkDeviceSize po, left; if (!addr || !nr_pool_buf(addr, &pb, &po, &left) || po % al == 0) continue;
            VkDeviceSize m = size && size < left ? size : (left < (1u << 20) ? left : 1u << 20); m = (m + 3) & ~(VkDeviceSize)3; if (!m) continue;
            if (dry) { cnt++; continue; }
            if (!g_ngb) nr_barrier_all(PRI());
            VkBuffer ab; VkDeviceSize ao; if (!nr_arena(m, al, &ab, &ao)) continue;
            VkBufferCopy cp = { po, ao, m }; nrv.vkCmdCopyBuffer(PRI(), pb, ab, 1, &cp);
            g_gb[g_ngb++] = (gr_gbounce){ st, i, pb, po, ab, ao, m, h->rw }; cnt++;
            if (!h->rw) { NRED_ONCE(261, "DM_GR=2: a draw reads a storage buffer at a misaligned offset (%llu, the device wants %llu): through an aligned copy made on the GPU", (unsigned long long)po, (unsigned long long)al); continue; }
            NRED_ONCE(213, "DM_GR=2: a draw writes a storage buffer at a misaligned offset (%llu, the device wants %llu): through an aligned copy, written back after the draw", (unsigned long long)po, (unsigned long long)al); } }
    if (!dry && g_ngb) nr_barrier_all(PRI());
    return cnt;
}
void gr_vk_bounce_finish(void) {   // (the caller ended the pass: the slots copied back)
    if (!g_ngb || !PRI() || P.open) { g_ngb = 0; return; }
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    for (int k = 0; k < g_ngb; k++) { if (!g_gb[k].rw) continue; VkBufferCopy cp = { g_gb[k].ao, g_gb[k].po, g_gb[k].n }; nrv.vkCmdCopyBuffer(cb, g_gb[k].ab, g_gb[k].pb, 1, &cp); g_ngbounced++; }
    nr_barrier_all(cb); g_ngb = 0;
}
static void stage_writes(gr_vk_cb *c, const gr_bindings *B, nr_shader *s, int st, VkDescriptorSet set) {
    if (!s || !s->nres) return;
    VkWriteDescriptorSet *w = WG.w; VkDescriptorBufferInfo *bi = WG.bi; VkDescriptorImageInfo *ii = WG.ii; VkBufferView *bv = WG.bv; uint32_t nw = WG.n;
    static const VkDescriptorType DT[9] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE };
    for (int i = 0; i < s->nres && nw < WGMAX; i++) {
        const spv_res *r = &s->res[i]; const nr_how *h = &s->how[i];
        w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = r->binding + s->shift, .descriptorCount = 1, .descriptorType = DT[r->kind < 9 ? r->kind : 1] };
        switch (r->kind) {
        case SPV_RES_UBO: case SPV_RES_SSBO: {
            VkBuffer b = N.zero_buf; VkDeviceSize o = 0, n = 65536;
            if (h->what == NW_SUPPORT) { b = N.support_buf; if (g_gsup_b) { b = g_gsup_b; o = g_gsup_o; n = 192 + 73 * 16; } }   // (resolution scale: gr_sup)
            else if (h->what == NW_C1) { b = s->c1buf; o = s->c1off; n = s->c1len; }
            else if (h->what == NW_DRV0 || h->what == NW_DRV2) {
                uint8_t *d = cb_arena(c, 0xA00, 256, &b, &o); n = 0xA00; if (!d) { b = N.zero_buf; o = 0; break; }
                memset(d, 0, 0xA00);
                if (h->what == NW_DRV0) {
                    int base = DM_GAME_NVN_SSBO_BASE(st);
                    if (base >= 0) for (int q = 0; q < 16; q++) { uint64_t a = B->ssbo[st][q].addr; uint32_t sz = (uint32_t)B->ssbo[st][q].size; memcpy(d + base + 16 * q, &a, 8); memcpy(d + base + 16 * q + 8, &sz, 4); }
                    if (st != 5) { const float mp = 2047.0f; memcpy(d + 0x610, &mp, 4); memcpy(d + 0x644, &g_draw_binst, 4); }
                    else { memcpy(d + 0x200, g_dispatch_dim, 12);
                           for (int q = 0; q < 16; q++) { uint64_t a = B->ubo[5][q].addr; uint32_t sz = (uint32_t)B->ubo[5][q].size; memcpy(d + 0x210 + 16 * q, &a, 8); memcpy(d + 0x210 + 16 * q + 8, &sz, 4); } }
                } else {
                    for (int q = 0; q < DM_GAME_NVN_TEX_SLOTS && q < GR_NTEX; q++) { uint32_t th = (uint32_t)B->tex[st][q]; memcpy(d + DM_GAME_NVN_TEX_BASE + 8 * q, &th, 4); }
                    for (int q = 0; q < DM_GAME_NVN_IMG_SLOTS && q < 32; q++) { uint32_t ih = (uint32_t)B->img[st][q]; memcpy(d + DM_GAME_NVN_IMG_BASE + 8 * q, &ih, 4); }
                    for (int q = 0; q < 128; q++) { uint32_t sh = (uint32_t)B->samp[st][q]; memcpy(d + DM_GAME_NVN_SAMP_BASE + 8 * q, &sh, 4); }
                }
            } else {
                uint64_t addr = 0, size = 0;
                if ((h->what == NW_CBUF || h->what == NW_UBOP) && h->reg < 16) { addr = B->ubo[st][h->reg].addr; size = B->ubo[st][h->reg].size; if (g_nfw) addr = fw_map(addr, size); }   // (DM_GR_CBFWD)
                else if (h->what == NW_SSBO && h->reg < 16) { addr = B->ssbo[st][h->reg].addr; size = B->ssbo[st][h->reg].size; }
                else if (h->what == NW_SBUFU) { uint32_t lo = ubo_word(c, B, st, h->reg, h->off), hi = ubo_word(c, B, st, h->reg, h->off + 4); addr = (uint64_t)hi << 32 | lo; }
                VkBuffer pb; VkDeviceSize po, left;
                if (addr && nr_pool_buf(addr, &pb, &po, &left)) {
                    VkDeviceSize cap = r->kind == SPV_RES_UBO ? N.props.limits.maxUniformBufferRange : N.props.limits.maxStorageBufferRange, want = left;
                    if (r->kind == SPV_RES_UBO && want > 65536) want = 65536; if (want > cap) want = cap;
                    VkDeviceSize al = r->kind == SPV_RES_UBO ? N.props.limits.minUniformBufferOffsetAlignment : N.props.limits.minStorageBufferOffsetAlignment;
                    { static long ta = -1; if (ta < 0) { const char *x = getenv("DM_NR_TEST_SSBO_ALIGN"); ta = x ? atol(x) : 0; } if (ta > 0 && r->kind == SPV_RES_SSBO && (VkDeviceSize)ta > al) al = (VkDeviceSize)ta; }   // (test: a phone's storage alignment on the PC, as nr_exec.c)
                    if (r->kind == SPV_RES_UBO && nr_ubo_snap_on()) {   // DM_VK_UBO_SNAPSHOT (vk_quirks.h Q_G615_SAFE, nr_exec.c): a copy now, the bound size + 4 KB, at most 64 KB; this frame only
                        VkDeviceSize m = size ? size + 4096 : 65536; if (m > want) m = want; if (m > 65536) m = 65536;
                        uint8_t *dd = cb_arena(c, m, al, &b, &o); if (dd) { memcpy(dd, (const void *)(uintptr_t)addr, m); n = m; } else { b = N.zero_buf; o = 0; n = 65536; }
                        c->volatile_ = 1; }
                    else if (!al || po % al == 0) { b = pb; o = po; n = want; }
                    else if (st < 5 && r->kind == SPV_RES_SSBO && g_ngb && gb_find(st, i, &b, &o, &n)) { c->volatile_ = 1; }   // (gr_vk_bounce_prepare copied it to an aligned slot before the pass)
                    else if (st == 5 && r->kind == SPV_RES_SSBO && g_ncb_ < 16 && PRI()) {   // compute (outside any pass, on the primary): an aligned slot, copied in on the GPU now, back after the dispatch if written (nr_exec.c)
                        VkDeviceSize m = size && size < want ? size : (want < (1u << 20) ? want : 1u << 20); if (m > (64u << 20)) m = 64u << 20; m = (m + 3) & ~(VkDeviceSize)3;
                        if (nr_arena(m, al, &b, &o)) { n = m; VkBufferCopy cp = { po, o, m }; nrv.vkCmdCopyBuffer(PRI(), pb, b, 1, &cp); g_cb_[g_ncb_++] = (gr_cbounce){ pb, po, b, o, m, h->rw };
                            NRED_ONCE(214, "DM_GR=2: a compute storage buffer at a misaligned offset (%llu, the device wants %llu): through an aligned copy%s", (unsigned long long)po, (unsigned long long)al, h->rw ? ", written back" : ""); }
                        else { b = N.zero_buf; o = 0; n = 65536; } }
                    else if (r->kind == SPV_RES_UBO || !h->rw) {   // misaligned: a snapshot of the memory now (so this secondary is good for this frame only)
                        VkDeviceSize m = r->kind == SPV_RES_UBO ? want : (size && size < want ? size : want); if (m > (1u << 20)) m = 1u << 20;
                        uint8_t *dd = cb_arena(c, m, al, &b, &o); if (dd) { memcpy(dd, (const void *)(uintptr_t)addr, m); n = m; } else { b = N.zero_buf; o = 0; n = 65536; }
                        c->volatile_ = 1;
                    }
                }
                (void)size;
            }
            if (r->kind == SPV_RES_UBO && n > N.props.limits.maxUniformBufferRange) n = N.props.limits.maxUniformBufferRange;
            { static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL; if (dl) NLOG("   buf st %d b %u kind %d what %d zero %d o %llu n %llu", st, r->binding, r->kind, h->what, b == N.zero_buf, (unsigned long long)o, (unsigned long long)n); }
            bi[nw] = (VkDescriptorBufferInfo){ b, o, n ? n : 16 }; w[nw].pBufferInfo = &bi[nw]; nw++; break;
        }
        case SPV_RES_TEX: case SPV_RES_SIMG: case SPV_RES_IMG: {
            int storage = r->kind == SPV_RES_IMG; int tid = 0, sid = 0;
            if (h->what == NW_TEX) { uint64_t th = h->reg < GR_NTEX ? B->tex[st][h->reg] : 0; tid = (int)(th & 0xfffff); sid = (int)(th >> 20 & 0xfff); }
            else if (h->what == NW_TEXU) { uint32_t th = ubo_word(c, B, st, h->reg, h->off); tid = (int)(th & 0xfffff); sid = (int)(th >> 20); }
            else if (h->what == NW_IMG) tid = h->reg < 32 ? (int)(B->img[st][h->reg] & 0xfffff) : 0;
            if (h->skind == NS_SEP) sid = h->sreg < 128 ? (int)(B->samp[st][h->sreg] >> 20) : 0;
            else if (h->skind == NS_UBO) sid = (int)(ubo_word(c, B, st, h->sreg, h->soff) >> 20);
            else if (h->skind == NS_ID) sid = h->sreg;
            VkSampler smp = VK_NULL_HANDLE;
            cb_id(c, 0, tid); cb_id(c, 1, sid);
            VkImageView v = nr_tex_view(tid, r, storage, &smp, sid);
            if (g_logdraw) { tex_t tt; view_t vv; int hv = 0; int ok = tid && nr_treg(tid, &tt, &vv, &hv);
                NLOG("   st %d %s: tid %d (%p) sid %d %s fmt %#x %ux%u target %d%s view fmt %#x, shader dim %d arr %d depth %d class %d", st, r->name, tid, ok ? (const void *)tt.mem : NULL, sid, v ? "view" : "DUMMY", ok ? tt.d.format : 0, ok ? tt.d.width : 0, ok ? tt.d.height : 0, ok ? tt.d.target : -1,
                     ok && hv && vv.set_format ? "(view format set)" : "", ok && hv ? vv.format : 0, r->dim, r->arrayed, r->depth, r->sclass); }
            if (!v) v = nr_dummy_view(r, storage);
            if (!storage && !smp) smp = nr_dummy_samp();
            { static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL; if (dl) NLOG("   tex st %d b %u tid %d sid %d v %d s %d", st, r->binding, tid, sid, v != VK_NULL_HANDLE, smp != VK_NULL_HANDLE); }
            ii[nw] = (VkDescriptorImageInfo){ storage ? VK_NULL_HANDLE : smp, v, VK_IMAGE_LAYOUT_GENERAL }; w[nw].pImageInfo = &ii[nw]; nw++; break;
        }
        case SPV_RES_SAMP: ii[nw] = (VkDescriptorImageInfo){ nr_dummy_samp(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL }; w[nw].pImageInfo = &ii[nw]; nw++; break;
        case SPV_RES_TBUF: case SPV_RES_IBUF: {
            int tid = r->kind == SPV_RES_IBUF ? (h->reg < 32 ? (int)(B->img[st][h->reg] & 0xfffff) : 0) : (h->reg < GR_NTEX ? (int)(B->tex[st][h->reg] & 0xfffff) : 0);
            cb_id(c, 0, tid); bv[nw] = nr_tex_bview(tid, r->sclass); w[nw].pTexelBufferView = &bv[nw]; nw++; break;
        }
        }
    }
    WG.n = nw;
}

// ---------- Resolution scale: each draw's / dispatch's support buffer with its render scales (nr_exec.c sup_prepare on gr's bindings: RenderScale[0] the pass's,
// then the fragment (or compute) stage's textures and images at 1 + their place, the vertex stage's after the fragment stage's count, frag_scale_count at byte 176).
// In the secondary's own memory (cb_arena), since a secondary can outlive the frame; with any scale but 1 the secondary is marked volatile (DM_NR_RES_SCALE=auto
// remakes images). g_gsup_b 0: the shared support buffer, all 1 ----------
static int res_tid_gr(gr_vk_cb *c, const gr_bindings *B, int st, const spv_res *r, const nr_how *h) {   // (the texture id a binding reads: stage_writes's own rule)
    if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) return 0;
    if (h->what == NW_TEX) return h->reg < GR_NTEX ? (int)(B->tex[st][h->reg] & 0xfffff) : 0;
    if (h->what == NW_TEXU) return (int)(ubo_word(c, B, st, h->reg, h->off) & 0xfffff);
    if (h->what == NW_IMG) return h->reg < 32 ? (int)(B->img[st][h->reg] & 0xfffff) : 0;
    return 0;
}
static int gprog_sup(nr_prog *pr) {   // some stage binds the support buffer (cached in pr->sup: 0 unknown, 1 no, 2 yes)
    if (!pr->sup) { pr->sup = 1; for (int st = 0; st < 6; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue; for (int i = 0; i < sh->nres; i++) if (sh->how[i].what == NW_SUPPORT) pr->sup = 2; } }
    return pr->sup == 2;
}
// Draws with the same scales share one block: 64 kept, each good for its gr_vk_cb (whose memory it is in) since the last one was begun (g_c_epoch). A dispatch's
//   gr_vk_cb is a one-off that does not move g_c_epoch: always a block of its own
static void gr_sup(gr_vk_cb *c, const gr_bindings *B, nr_prog *pr, int compute) {
    g_gsup_b = VK_NULL_HANDLE; if (!c || !nr_res_on()) return;
    float rs[73]; for (int i = 0; i < 73; i++) rs[i] = 1.0f; int any = 0;
    if (!compute && P.scaled) { rs[0] = P.scx; any = 1; }
    int nfrag = !compute && pr->sh[1] ? pr->sh[1]->nsidx : 0;
    for (int st = compute ? 5 : 0; st < (compute ? 6 : 2); st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue; int base = st == 0 ? nfrag : 0;
        for (int i = 0; i < sh->nres; i++) { int k = sh->sidx[i]; if (k < 0 || 1 + base + k >= 73) continue;
            int tid = res_tid_gr(c, B, st, &sh->res[i], &sh->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
            if (x && x->scaled) c->volatile_ = 1;   // (read through its SGSR twin too: a kept secondary would hold the twin's view while nothing upscales into it any more)
            if (x && x->scaled && !(g_nr_sgsr_bind && x->sgsr_ok && x->twin_img && sh->res[i].kind != SPV_RES_IMG)) { rs[1 + base + k] = nr_img_sx(x); any = 1;
                if (st == 1 && P.scaled && x->w == P.w && x->h == P.h && sh->res[i].kind != SPV_RES_IMG && nr_pixel_exact()) { rs[0] = nr_px_scale(P.scx); rs[1 + base + k] = -rs[0]; } } } }   // (nr.h)
    if (!any) return;
    c->volatile_ = 1; if (!gprog_sup(pr)) return;   // (nothing would bind it)
    static struct { const gr_vk_cb *c; uint32_t epoch; int nfrag; float rs[73]; VkBuffer b; VkDeviceSize o; } T[64];
    uint32_t h = (uint32_t)nfrag; for (int i = 0; i < 73; i++) { uint32_t u; memcpy(&u, &rs[i], 4); h = (h ^ u) * 16777619u; h ^= h >> 15; } __typeof__(T[0]) *e = &T[h & 63];
    if (!compute && e->c == c && e->epoch == g_c_epoch && e->nfrag == nfrag && !memcmp(e->rs, rs, sizeof rs)) { g_gsup_b = e->b; g_gsup_o = e->o; g_sup_kept++; return; }
    uint8_t *m = cb_arena(c, 192 + 73 * 16, 256, &g_gsup_b, &g_gsup_o); if (!m) { g_gsup_b = VK_NULL_HANDLE; return; }
    memset(m, 0, 192 + 73 * 16); int32_t fc = nfrag; memcpy(m + 176, &fc, 4);
    for (int i = 0; i < 73; i++) memcpy(m + 192 + 16 * i, &rs[i], 4);
    g_sup_made++; if (!compute) { e->c = c; e->epoch = g_c_epoch; e->nfrag = nfrag; memcpy(e->rs, rs, sizeof rs); e->b = g_gsup_b; e->o = g_gsup_o; }
}

// ---------- DM_NR_SGSR on the game renderer (nr_sgsr.c; nr_exec.c sgsr_prepare's rule): before a draw into full-size targets, each scaled image its fragment
// stage samples (one level, colour, one sample) is upscaled into its twin once per content (sgsr_ok, cleared when it is drawn into or overwritten), outside
// any pass, and the draw reads the twin at scale 1 (g_nr_sgsr_bind around its bindings: nr_tex_view, gr_sup). dry: only count those still to upscale (the
// caller ends the pass first when there are any). Kept secondaries (DM_GR_CACHE) are left as before ----------
static int sgsr_pass_full(const p_set_rt *rt) {
    if (!nr_sgsr_on || !nr_sgsr_up || !nr_sgsr_on() || !nr_res_on() || !rt) return 0;
    nr_img *t0 = NULL; for (int i = 0; i < rt->n && i < 8 && !t0; i++) if (rt->color[i]) t0 = nr_img_for(rt->color[i]);
    return t0 && !t0->scaled;
}
int gr_vk_sgsr(const p_set_rt *rt, const gr_draw_state *S, const gr_bindings *B, int dry) {
    if (!sgsr_pass_full(rt)) return 0;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL;
    nr_prog *pr = nr_prog_get(g); nr_shader *fs = pr ? pr->sh[1] : NULL; if (!fs) return 0;
    static gr_vk_cb scratch; int n = 0;
    for (int i = 0; i < fs->nres; i++) { const spv_res *r = &fs->res[i]; if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG) continue;
        int tid = res_tid_gr(&scratch, B, 1, r, &fs->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
        if (!x || !x->scaled || x->drop || x->half || x->sgsr_ok || x->levels != 1 || x->samples > 1 || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        if (nr_sgsr_takes && !nr_sgsr_takes(x)) continue;   // (a format the upscale leaves alone: no pass ended for it; before 12-10 every draw sampling one ended its pass)
        if (dry) { n++; continue; }
        if (!PRI() || P.open) return n;
        nr_img *tw = nr_sgsr_up(PRI(), x); if (!tw) continue;
        x->twin_img = tw; x->sgsr_ok = 1; n++; }
    return n;
}
// ---------- A draw that samples an image the open pass draws into (nr_exec.c pass_hazard's rule, DM_NR_HAZARD: unset ends the pass first, log only logs, 0 off).
//   Scarlet's field lighting reads targets of the pass it draws in; without the pass ending (its stores, a barrier, the next pass loading them) the read saw
//   nothing written yet on the S25+ and the 3D world came out black under gr while the native renderer drew it. 1: the caller ends the pass before the draw ----------
static uint64_t g_hazards;
// A draw that samples the open pass's own depth / stencil target and writes neither, in a pass where nothing has written them (loaded, not cleared, no draw or clear
//   wrote them): the pass stays open (Vulkan: a feedback loop is valid while no command of the pass writes that subresource, VUID-vkCmdDraw-None-06538 / 06539; the
//   targets are GENERAL; memory holds what the last pass stored). Once one has, a later draw or clear that writes them ends the pass first. Scarlet's decals
//   (fs bcb66d87: texelFetch of depth and stencil at gl_FragCoord) ended a pass each, 26 of 29 hazard ends in the field. DM_GR_DSREAD=0: always ends, as before
static int dsread_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_DSREAD"); v = !(e && !strcmp(e, "0")); } return v; }
static int draw_writes_ds(const gr_draw_state *S) {
    if (P.hd && S->ds.dt && S->ds.dw) return 1;
    if (P.hs && S->ds.st) { const unsigned op[2][3] = { { S->ds.fail_f, S->ds.zfail_f, S->ds.zpass_f }, { S->ds.fail_b, S->ds.zfail_b, S->ds.zpass_b } };
        for (int f = 0; f < 2; f++) if (S->st_wmask[f] & 0xff) for (int j = 0; j < 3; j++) if (op[f][j] != NVN_STENCIL_OP_KEEP) return 1; }
    return 0;
}
void gr_vk_ds_wrote(const gr_draw_state *S) { if (P.open && draw_writes_ds(S)) P.dsw = 1; }   // (gr_vk_draw: after the draw is in)
int gr_vk_ds_sampled(void) { return P.open && P.dsr; }   // (gr_exec.c: a depth / stencil clear must end the pass first)
// A draw whose vertex side (vertex / tessellation / geometry; not fragment) writes storage, after other draws in the open pass with no game barrier between: on the
//   Switch the earlier draws' vertex fetches finish before a later draw's vertex-stage writes; in a Vulkan pass the draws' vertex stages may overlap, so the writer can
//   change what an earlier draw still reads (Xenoblade X's foliage, seedds/nxnative e110976e7; Scarlet's vertex shader 1b845b5814a3a1bc writes storage). The pass ends
//   first; its end's barrier orders them. DM_NR_VWAR=0: left as before
static uint64_t g_gr_vwar;
static int vwar_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_VWAR"); v = !(e && !strcmp(e, "0")); } return v; }
static int vside_writes(nr_prog *pr) {
    static const int VS[4] = { 0, 2, 3, 4 };
    for (int q = 0; q < 4; q++) { nr_shader *s = pr->sh[VS[q]]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) if ((s->res[i].kind == SPV_RES_SSBO && s->how[i].rw) || s->res[i].kind == SPV_RES_IMG || s->res[i].kind == SPV_RES_IBUF) return 1; }
    return 0;
}
uint64_t g_gr_dsread_kept;
int gr_vk_hazard(const gr_draw_state *S, const gr_bindings *B) {
    int m = hazard_mode(); if (!P.open || !m) return 0;
    if (P.dsr && draw_writes_ds(S) && m == 2) return 1;   // (the pass samples its depth / stencil: this draw writes them, so it ends first)
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL;
    nr_prog *pr = nr_prog_get(g); if (!pr) return 0;
    if (g_nfw && fw_draw_breaks(pr, B)) { g_fw_broke++; return 1; }   // (DM_GR_CBFWD: it reads a taken copy's destination another way: the copies are made first)
    if (m == 2 && vwar_on() && g_gr_draws > g_pass_draws0 && vside_writes(pr)) { if (!g_gr_vwar++) NLOG("[gr] a draw writes storage from its vertex side after other draws in the open pass: the pass ends first (DM_NR_VWAR=0 leaves it)"); P.stw = 1; return 1; }   // (stw: a full barrier at its end, narrow ones leave the vertex stages out)
    static gr_vk_cb scratch; int dsr = 0;
    for (int st = 0; st < 5; st++) { nr_shader *s = pr->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) { const spv_res *r = &s->res[i];
            if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
            int tid = res_tid_gr(&scratch, B, st, r, &s->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL; if (!x) continue;
            for (int k = 0; k < 9; k++) if (P.ax[k] && (P.ax[k] == x || P.ax[k]->mem == x->mem)) {
                if (k == 8 && m == 2 && dsread_on() && !P.dsw && !draw_writes_ds(S)) { dsr = 1; continue; }   // (read only: the pass stays open, above)
                { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGPASS") != NULL; if (lg) NLOG("[gr] hazard %llu: slot %d, %s", (unsigned long long)g_hazards + 1, k, r->name); }
                if (!g_hazards++) NLOG("[gr] a draw reads an image the open pass draws into (slot %d, %s): %s", k, r->name, m == 2 ? "the pass ends first" : "left as it is (DM_NR_HAZARD=log)");
                return m == 2; } } }
    if (dsr && (P.ln_m >> 8 & 1)) {   // (begun without loading it: undefined inside this pass, sampled too. Begun again at its place, loaded)
        g_tl[P.pidx].wrote |= TL_TEST; g_tl_rt++; g_again.on = 1; g_again.pidx = P.pidx; memcpy(g_again.mem, P.rtmem, sizeof g_again.mem); return 1; }
    if (dsr) { P.dsr = 1; g_gr_dsread_kept++; }
    return 0;
}

// ---------- Draws (nr_exec.c's draw, into the secondary) ----------
static VkPrimitiveTopology topo_of(int prim) {
    switch (prim) { case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST; case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case NVN_DRAW_PRIMITIVE_LINE_LOOP: case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY; case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
        case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY; case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
        case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; }
}
static VkFormat vfmt_for(int nvn_fmt, int cls) {
    int fc; VkFormat f = (VkFormat)nvn_vfmt_to_vk(nvn_fmt, &fc);
    if (!f) return VK_FORMAT_UNDEFINED;
    int fi = f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT ? (int)(f - VK_FORMAT_R32_UINT) : -1;
    if (fi >= 0) { int base = fi / 3 * 3, kind = fi % 3, want = cls == 0 ? 2 : cls == 1 ? 0 : 1; if (kind != want) return (VkFormat)(VK_FORMAT_R32_UINT + base + want); return f; }
    if (cls == fc) return f;
    static const VkFormat U[] = { VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT };
    static const VkFormat I[] = { VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT };
    for (int i = 0; i < 8; i++) if (U[i] == f || I[i] == f) { if (cls == 1) return U[i]; if (cls == 2) return I[i]; return f; }
    return f;
}
static VkCompareOp cmp_of(int nvn) { return nvn >= 1 && nvn <= 8 ? (VkCompareOp)(nvn - 1) : VK_COMPARE_OP_ALWAYS; }
static VkStencilOp sop_of(int nvn) { return nvn >= 1 && nvn <= 8 ? (VkStencilOp)(nvn - 1) : VK_STENCIL_OP_KEEP; }
static VkRect2D scissor_rect(const gr_draw_state *S) {
    VkRect2D sc = { { 0, 0 }, { P.w, P.h } };
    if (S->nsc > 0) { long x0 = S->sc[0][0] < 0 ? 0 : S->sc[0][0], y0 = S->sc[0][1] < 0 ? 0 : S->sc[0][1], x1 = (long)S->sc[0][0] + S->sc[0][2], y1 = (long)S->sc[0][1] + S->sc[0][3];
        if (P.scaled) { x0 = (long)(x0 * P.scx); y0 = (long)(y0 * P.scy); x1 = (long)(x1 * P.scx + 0.999f); y1 = (long)(y1 * P.scy + 0.999f); }   // (resolution scale: whole pixels that cover the game's rectangle)
        if (x1 > (long)P.w) x1 = P.w; if (y1 > (long)P.h) y1 = P.h;
        if (x1 <= x0 || y1 <= y0) return (VkRect2D){ { 0, 0 }, { 0, 0 } };
        sc = (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }; }
    return sc;
}
// ---------- Redundant state left out (DM_GR_DEDUP=0: every draw sets all, as before): a draw re-set the pipeline, viewport, scissor, depth bias, blend constants,
//   six stencil values, each vertex buffer and the index buffer, ~15 driver calls a draw, most the same as the draw before (Scarlet ~1375 draws a frame; the
//   Adreno driver was 48 % of the replay thread, S25+ profile). What the last draw set is kept for the command buffer it went into and forgotten at every pass
//   begin / end and secondary begun (gr_vk.c's other work and nr's own pipelines bind only outside gr's passes; nr_shader.c's pipelines all have the 7 states dynamic) ----------
static struct { VkCommandBuffer cb; uint32_t gen; VkPipeline pipe; VkViewport v; VkRect2D sc; float bias[3], bc[4]; uint32_t st[6]; int st_ok, v_ok, sc_ok, bb_ok;
                VkBuffer vb[17]; VkDeviceSize vo[17]; uint32_t vb_ok; VkBuffer ib; VkDeviceSize io; int it; uint64_t skipped, sent; } DC;
static int dedup_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_DEDUP"); v = !(e && !strcmp(e, "0")); } return v; }
// A draw's descriptors (WG) the same as the draw before's, with the same layout, in the same command buffer: not pushed again, or the set the last draw bound kept
//   (no set allocated, written or bound). Most of Scarlet's draws push the same few buffers and textures as the one before; push descriptors were the Adreno
//   driver's own largest named entry in the S25+ profile, and its allocations under them a large part of libc's 18 %. Forgotten with DC (pass begin / end, secondary)
typedef struct { uint32_t b, t; uint64_t x, y, z; } wg_key;
static struct { int ok, push, nd; VkPipelineLayout pl; VkDescriptorSet set; uint32_t n, offs[64]; wg_key k[2][WGMAX]; int cur; uint64_t skipped, sent, rebound, cached; } WM;
static void dc_forget(void) { DC.cb = VK_NULL_HANDLE; WM.ok = 0; }
static void dc_take(VkCommandBuffer cb) {   // (a new command buffer or pass: nothing known)
    if (DC.cb == cb && DC.gen == g_nr_cbgen && dedup_on()) return;
    uint64_t sk = DC.skipped, se = DC.sent; memset(&DC, 0, sizeof DC); DC.skipped = sk; DC.sent = se; DC.cb = cb; DC.gen = g_nr_cbgen; WM.ok = 0;
}
// the draw's writes (made with no set) committed: 1 bound, 0 no set could be had
static int wg_draw(gr_vk_cb *c, VkCommandBuffer cb, nr_prog *pr) {
    int nk = WM.cur ^ 1; wg_key *k = WM.k[nk]; uint32_t n = WG.n, offs[64]; int nd = 0;
    if (pr->dyn && (nd = nr_dyn_fix(pr, WG.w, n, offs)) < 0) { NRED_ONCE(215, "DM_GR=2: a program's uniform buffers do not match its dynamic layout: left out"); WG.n = 0; return 0; }
    for (uint32_t i = 0; i < n; i++) { const VkWriteDescriptorSet *w = &WG.w[i]; wg_key e = { w->dstBinding, (uint32_t)w->descriptorType, 0, 0, 0 };
        if (w->pBufferInfo) { e.x = (uint64_t)(uintptr_t)w->pBufferInfo->buffer; e.y = w->pBufferInfo->offset; e.z = w->pBufferInfo->range; }
        else if (w->pImageInfo) { e.x = (uint64_t)(uintptr_t)w->pImageInfo->sampler; e.y = (uint64_t)(uintptr_t)w->pImageInfo->imageView; e.z = (uint64_t)w->pImageInfo->imageLayout; }
        else if (w->pTexelBufferView) e.x = (uint64_t)(uintptr_t)*w->pTexelBufferView;
        k[i] = e; }
    WG.n = 0;
    if (WM.ok && dedup_on() && WM.pl == pr->pl && WM.push == pr->push && WM.n == n && !memcmp(WM.k[WM.cur], k, n * sizeof *k)) {
        if (nd && (WM.nd != nd || memcmp(WM.offs, offs, (size_t)nd * 4))) {   // (the same descriptors, other offsets: the set bound again with them)
            nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->pl, 0, 1, &WM.set, (uint32_t)nd, offs); memcpy(WM.offs, offs, (size_t)nd * 4); WM.nd = nd; WM.rebound++; DC.sent++; }
        else { WM.skipped++; DC.skipped++; }
        return 1; }
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!pr->push) {   // (a set this pass made already with these descriptors: bound again, not made; DM_GR_DEDUP=0: always made)
        static struct { uint64_t h; uint32_t epoch, n; VkDescriptorSetLayout dsl; VkDescriptorSet set; } T[1024];
        uint64_t h = 1469598103934665603ull ^ (uint64_t)(uintptr_t)pr->dsl; const uint64_t *q = (const uint64_t *)k;
        for (size_t i = 0; i < n * sizeof *k / 8; i++) { h = (h ^ q[i]) * 1099511628211ull; h ^= h >> 29; }
        unsigned t = (unsigned)(h ^ h >> 32) & 1023;
        if (dedup_on() && T[t].set && T[t].epoch == g_c_epoch && T[t].h == h && T[t].n == n && T[t].dsl == pr->dsl) { set = T[t].set; WM.cached++; }
        else { if (!(set = cb_set(c, pr->dsl))) { WM.ok = 0; return 0; } for (uint32_t i = 0; i < n; i++) WG.w[i].dstSet = set;
               if (n) nrv.vkUpdateDescriptorSets(N.dev, n, WG.w, 0, NULL); T[t].h = h; T[t].epoch = g_c_epoch; T[t].n = n; T[t].dsl = pr->dsl; T[t].set = set; }
        nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->pl, 0, 1, &set, (uint32_t)nd, offs); }
    else if (n) nrv.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->pl, 0, n, WG.w);
    WM.cur = nk; WM.n = n; WM.pl = pr->pl; WM.push = pr->push; WM.set = set; WM.ok = 1; WM.nd = nd; if (nd) memcpy(WM.offs, offs, (size_t)nd * 4); WM.sent++; DC.sent++;
    return 1;
}
uint64_t gr_vk_desc_skipped(void); uint64_t gr_vk_desc_skipped(void) { return WM.skipped; }
uint64_t gr_vk_desc_sent(void); uint64_t gr_vk_desc_sent(void) { return WM.sent; }
uint64_t gr_vk_desc_rebound(void); uint64_t gr_vk_desc_rebound(void) { return WM.rebound; }
uint64_t gr_vk_desc_cached(void); uint64_t gr_vk_desc_cached(void) { return WM.cached; }
uint64_t gr_vk_dedup_skipped(void); uint64_t gr_vk_dedup_skipped(void) { return DC.skipped; }
uint64_t gr_vk_dedup_sent(void); uint64_t gr_vk_dedup_sent(void) { return DC.sent; }
static long g_dn, g_why_lo = -2, g_why_hi;   // (DM_GR_DRAWWHY=lo-hi, diagnosis: for those draws (counted from 1), the gr_vk.c line that left each out)
#define GRET0 do { if (g_why_lo >= 0 && g_dn >= g_why_lo && g_dn <= g_why_hi) NLOG("[gr] draw %ld left out at gr_vk.c:%d", g_dn, __LINE__); return 0; } while (0)
// ---------- DM_GR_HALF: a costly full-screen pass drawn at half the resolution (both directions), its target kept so (nr_img_half) and read at that scale by the
//   passes after it (render-scale support: normalized reads filtered up, texel fetches at half the coordinates). Which: a draw whose fragment shader is listed
//   (the game's shader key, or nr_mm.c / mali_model.py's name for it: FNV-1a of its SPIR-V), into one colour target, covering it, that neither tests nor writes depth / stencil (the
//   depth target stays full size and bound: only the pass's area halves). The shaders find their pixel as gl_FragCoord / RenderScale[0], so they read the
//   full-size G-buffer at the right place. DM_GR_HALF=1: the list below; =<hex>,<hex>: those; 0 / unset: off. It changes the picture (softer edges in what
//   that target holds): mid / low tier only (quality_tier.h). Never upscaled by SGSR (gr_vk_sgsr): a mask filtered up as it is read. Legends: Arceus 1.1.1's field shadow mask, key 3be95ee5087724c5 (nr_mm.c 56a43cdc80299aae; R8, ~50 taps; Mali
//   model: 11.4 ms of a G615-class frame, 50 ms on a G57-class one at 2560x1440: its top pass, load/store bound) ----------
static const uint64_t HALF_LIST[] = { 0x3be95ee5087724c5ull };
static int half_drop_ds(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_HALF_DS"); v = !(e && !strcmp(e, "0")); } return v; }   // (1: the half pass without depth / stencil, their tests left out)
static uint64_t g_half_fs[16]; static int g_nhalf_fs = -1; static uint64_t g_half_marked, g_half_refused;
static int half_on(void) {
    if (g_nhalf_fs >= 0) return g_nhalf_fs > 0;
    g_nhalf_fs = 0; const char *e = getenv("DM_GR_HALF"); if (!e || !*e || !strcmp(e, "0")) return 0;
    if (!strcmp(e, "1")) for (size_t i = 0; i < sizeof HALF_LIST / sizeof *HALF_LIST; i++) g_half_fs[g_nhalf_fs++] = HALF_LIST[i];
    else for (const char *q = e; *q && g_nhalf_fs < 16; ) { char *end; unsigned long long v = strtoull(q, &end, 16); if (end == q) break; g_half_fs[g_nhalf_fs++] = v; q = *end == ',' ? end + 1 : end; }
    NLOG("[gr] half-resolution passes: %d fragment shader%s listed (DM_GR_HALF)", g_nhalf_fs, g_nhalf_fs == 1 ? "" : "s");
    return g_nhalf_fs > 0;
}
static void half_check(nr_prog *pr, const gr_draw_state *S) {
    nr_shader *fs = pr->sh[1]; if (!fs) return;
    uint64_t key = 0; for (int i = 0; i < 8; i++) key = key << 8 | fs->key[i];   // (fs->hex's value)
    int hit = 0; for (int i = 0; i < g_nhalf_fs && !hit; i++) hit = g_half_fs[i] == key || (fs->fnv && g_half_fs[i] == fs->fnv); if (!hit) return;
    nr_img *x = P.ax[0]; if (x && x->half) return;
    const char *why = !x || P.ncolor != 1 || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) ? "not one colour target" :
        S->nvp > 0 && (S->vp[0][0] > 0.5f || S->vp[0][1] > 0.5f || S->vp[0][2] < (float)x->lw - 0.5f || S->vp[0][3] < (float)x->lh - 0.5f) ? "does not cover its target" :
        ((P.hd && S->ds.dt) || (P.hs && S->ds.st)) && !half_drop_ds() ? "tests depth / stencil" : draw_writes_ds(S) ? "writes depth / stencil" : x->samples > 1 ? "multisampled" : NULL;
    if (why) { if (g_half_refused++ < 4) NLOG("[gr] DM_GR_HALF: fs %s (%016llx) %s: left at full size (depth test %d write %d func %d, stencil %d func %d/%d ref %#x mask %#x wmask %#x, vp %.0fx%.0f)", fs->hex, (unsigned long long)fs->fnv, why,
            (int)S->ds.dt, (int)S->ds.dw, (int)S->ds.df, (int)S->ds.st, (int)S->ds.sf_f, (int)S->ds.sf_b, S->st_ref[0], S->st_vmask[0], S->st_wmask[0], S->nvp > 0 ? S->vp[0][2] : -1.f, S->nvp > 0 ? S->vp[0][3] : -1.f); return; }
    nr_img_half(x); g_half_marked++;
    NLOG("[gr] DM_GR_HALF: fs %s (%016llx)'s %ux%u target (format %d) at half the scale from the next frame", fs->hex, (unsigned long long)fs->fnv, x->lw, x->lh, x->fmt);
}
// ---------- The pipeline by the game's own state (DM_GR_PKMEMO=0: the full key made for every draw, as before; 12-23). A draw's pipeline was found by filling the
//   720-byte key (formats, blend, stencil, 32 vertex attributes translated one by one), comparing it whole with the last one and, where the state had changed, hashing
//   it. Now the state it is made from is compared as the game set it: 256 places, each what one pipeline was found with. Whatever the key reads is in ps_in or a
//   pointer to it; a place is asked again every 32 frames so the pipeline cap (nr_shader.c) still sees what is in use, and none outlives a pipeline destroyed ----------
typedef struct { nr_prog *pr; uint32_t cfmt[8], dfmt; uint8_t samples, prim, hd, hs, lay, dz, oll, pad; int32_t depth_clamp, nattr, nstream; uint32_t aref; } ps_in;
enum { PS_A = offsetof(gr_draw_state, blend), PS_AN = offsetof(gr_draw_state, st_vmask) - PS_A, PS_N = 256 };
typedef struct { VkPipeline pipe; uint32_t gen, vbm, ab; int na; uint64_t f; ps_in in; uint8_t st[PS_AN]; uint32_t attr[16]; vs_st stream[16]; } ps_ent;
static ps_ent *g_psm; static uint64_t g_ps_hit, g_ps_miss;
static int pkmemo_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_PKMEMO"); v = !(e && !strcmp(e, "0")) && !getenv("DM_NR_LOGDRAW") && !getenv("DM_DYNLOG") && !getenv("DM_NR_ALPHA_FORCE"); if (v && !(g_psm = calloc(PS_N, sizeof *g_psm))) v = 0; } return v; }
static ps_ent *ps_find(nr_prog *pr, const gr_draw_state *S, int prim, ps_in *in, int *hit) {
    memset(in, 0, sizeof *in); in->pr = pr; memcpy(in->cfmt, P.cfmt, sizeof in->cfmt); in->dfmt = P.dfmt; in->samples = (uint8_t)P.samples; in->prim = (uint8_t)prim; in->hd = (uint8_t)P.hd; in->hs = (uint8_t)P.hs;
    in->lay = P.lay_on ? (uint8_t)(layered_on() == 2 ? 1 : P.lay + 1) : 0; in->dz = (uint8_t)N.depth_zero; in->oll = (uint8_t)N.origin_ll; in->pad = (uint8_t)g_nr_lsplit; in->depth_clamp = S->depth_clamp;
    in->nattr = S->nattr < 0 ? 0 : S->nattr > 16 ? 16 : S->nattr; in->nstream = S->nstream; memcpy(&in->aref, &S->alpha_ref, 4);
    uint64_t h = (uint64_t)(uintptr_t)pr >> 4, w; const uint8_t *a = (const uint8_t *)S + PS_A;
    for (size_t i = 0; i + 8 <= sizeof *in; i += 8) { memcpy(&w, (const uint8_t *)in + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
    for (size_t i = 0; i + 8 <= PS_AN; i += 8) { memcpy(&w, a + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
    h = (h ^ (S->stream[0].stride | (uint64_t)S->attr[0] << 32)) * 0x9E3779B97F4A7C15ull;
    ps_ent *e = &g_psm[h >> 56]; uint64_t f = nr_present_count();
    *hit = e->pipe && e->gen == nr_pso_gen() && f - e->f < 32 && !memcmp(&e->in, in, sizeof *in) && !memcmp(e->st, a, PS_AN) && !memcmp(e->attr, S->attr, (size_t)in->nattr * 4) && !memcmp(e->stream, S->stream, sizeof e->stream);
    if (*hit) g_ps_hit++; else g_ps_miss++;
    return e;
}
// A draw whose shaders pick the layer (nr_shader lbias) into an open pass of more layers than nr_layer_cap() (Arm's own driver drops the layers past 8): the pass
//   ended, the draw made once a group of layers in a pass of its own (loading, storing), and the whole pass begun again (loading) for what the game draws next. Inline
//   recording only (the frame's primary: a secondary's pass is not this file's to end)
int gr_vk_draw(gr_vk_cb *c, const gr_draw_state *S, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di);
static int gr_lsplit(gr_vk_cb *c, const gr_draw_state *S, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di) {
    p_set_rt rt = g_pass_rt; uint32_t n = P.layers; int r = 0;
    gr_vk_pass_end();
    for (uint32_t g = 0; g * (uint32_t)nr_layer_cap() < n; g++) { g_nr_lsplit = g + 1; if (pass_begin_(&rt, NULL, 0, NULL)) { r |= gr_vk_draw(c, S, B, dw, di); gr_vk_pass_end(); gbar_full(PRI()); } }   // (a barrier after each group: its slices stored before the next pass on the image loads; without, Arm's driver hung the GPU now and then, Lumiose 12-15)
    g_nr_lsplit = 0; pass_begin_(&rt, NULL, 0, NULL);
    { static int said; if (!said++) NLOG("[gr] layered passes: a draw into %u layers drawn %d layers at a time", n, nr_layer_cap()); }
    return r;
}
int gr_vk_draw(gr_vk_cb *c, const gr_draw_state *S, const gr_bindings *B, const p_draw *dw, const p_draw_idx *di) {
    gr_vk_memo_touch(); g_dn++; if (g_why_lo == -2) { const char *e = getenv("DM_GR_DRAWWHY"); g_why_lo = -1; if (e) { g_why_lo = atol(e); const char *d = strchr(e, '-'); g_why_hi = d ? atol(d + 1) : g_why_lo; } }
    if (!c) GRET0;
    { static long mx = -2; static long n; if (mx == -2) { const char *e = getenv("DM_NR_DRAWMAX"); mx = e ? atol(e) : -1; } if (mx >= 0 && n++ >= mx) GRET0; }   // (diagnosis, as nr_exec.c: draws after the first N left out)
    g_draw_binst = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i;
    // an indirect-count multi-draw (nr_exec.c draw's rule): where the GPU can read the count (vkCmdDraw*IndirectCount) the group's first record makes all its draws
    //   with the count the GPU wrote, the others are left out; else the count read now (DM_NR_MDI_CPU=1 forces that). Before, always read now: Scarlet's culling writes
    //   the count earlier in the same submission, so gr saw a stale one and left the field's geometry out (black world on the S25+, missing terrain in the PC replay)
    int mgroup = 0; uint32_t mmax = 0, mstride = 0;
    if (mdi) { uint32_t pd = dw ? (uint32_t)dw->pad : (uint32_t)di->pad; mmax = pd & 0xffffu; mstride = pd >> 16;
        static int cpu = -1; if (cpu < 0) cpu = getenv("DM_NR_MDI_CPU") != NULL;
        if (!cpu && N.mdic && nrv.vkCmdDrawIndirectCount && nrv.vkCmdDrawIndexedIndirectCount && mmax && mstride >= (dw ? 16u : 20u) && !(mstride & 3) && !(mdi & 3)) { if (mdi_i) GRET0; mgroup = 1; }
        else { uint32_t n = 0; memcpy(&n, (const void *)(uintptr_t)mdi, 4); c->volatile_ = 1; if ((uint32_t)mdi_i >= n) GRET0; } }
    if (S->rast_discard) GRET0;   // (a capture goes through gr_vk_tf_draw, outside the pass: gr_exec.c draw_in; discard without capturing changes nothing)
    if (S->poly.cull == NVN_FACE_FRONT_AND_BACK) GRET0;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL;   // (a compute program left bound does not join a draw: nr_exec.c cur_prog)
    nr_prog *pr = nr_prog_get(g); if (!pr || !pr->sh[0]) { NRED_ONCE(203, "DM_GR=2: a draw without a vertex shader"); GRET0; }
    if (!g_nr_lsplit && nr_layer_cap() && pr->sh[0]->lbias && !pr->sh[2] && !pr->sh[3] && !pr->sh[4] && P.open && !P.lay_on && P.layers > (uint32_t)nr_layer_cap()) {
        if (c->prim && !P.defer && g_pass_rt_ok) return gr_lsplit(c, S, B, dw, di);
        NRED_ONCE(308, "[gr] layered passes: a draw into %u layers recorded where its pass cannot be split (secondary or deferred): drawn in one, layers past %d may stay empty", P.layers, nr_layer_cap()); }
    { static int al = -1; if (al < 0) al = getenv("DM_GR_ALPHALOG") != NULL;   // (diagnosis: the kinds of draw under an NVN alpha test, each (function, reference, pixel shader) once, 256 at most)
      if (al && S->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) { static struct { const void *fs; uint32_t f, r; } seen[256]; static int ns; uint32_t rb; memcpy(&rb, &S->alpha_ref, 4); int k = 0;
        while (k < ns && !(seen[k].fs == (const void *)pr->sh[1] && seen[k].f == S->color.alpha_func && seen[k].r == rb)) k++;
        if (k == ns && ns < 256) { seen[ns].fs = pr->sh[1]; seen[ns].f = S->color.alpha_func; seen[ns++].r = rb;
            NLOG("[gr] alpha test: function %u reference %g, fs %s, blend %#x, alpha to coverage %d, depth test %d write %d, targets %u %u %u %u (kind %d)", (unsigned)S->color.alpha_func, (double)S->alpha_ref, pr->sh[1] ? pr->sh[1]->hex : "-", (unsigned)S->color.blend_en, S->ms.a2c, S->ds.dt, S->ds.dw, P.cfmt[0], P.cfmt[1], P.cfmt[2], P.cfmt[3], ns); } } }
    if (gprog_stw(pr)) { P.anystw = 1; if (gnarrow_on()) P.stw = 1; }
    if (P.defer) hoist_note_draw(pr, B, dw, di);
    if (half_on()) half_check(pr, S);   // (its shaders write storage: a full barrier after this pass; no barrier kept inside it, gr_vk_barrier_keeps)
    int prim = dw ? dw->prim : di->prim;
    nr_pkey k; VkPipeline pipe = VK_NULL_HANDLE; uint32_t vbm = 0, ab = 0; int na = 0, kpoly = S->poly.mode == NVN_POLYGON_MODE_LINE ? 1 : S->poly.mode == NVN_POLYGON_MODE_POINT ? 2 : 0;
    ps_in pin; int phit = 0; ps_ent *pe = pkmemo_on() ? ps_find(pr, S, prim, &pin, &phit) : NULL;
    int quads = prim == NVN_DRAW_PRIMITIVE_QUADS || prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP;
    if (phit) { pipe = pe->pipe; vbm = pe->vbm; ab = pe->ab; na = pe->na; }
    else {
    memset(&k, 0, sizeof k); k.prog = pr;
    memcpy(k.cfmt, P.cfmt, sizeof k.cfmt); k.dfmt = P.dfmt; k.samples = (uint8_t)P.samples;
    k.topo = (uint8_t)(quads ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : topo_of(prim));
    k.poly = (uint8_t)kpoly;
    k.cull = (uint8_t)(S->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : S->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
    int ccw = S->poly.front == NVN_FRONT_FACE_CCW; if (N.origin_ll) ccw = !ccw;
    k.front = (uint8_t)(ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    k.clamp = (uint8_t)!!S->depth_clamp; k.depth_zero = (uint8_t)N.depth_zero; k.a2c = S->ms.a2c;
    k.logic_en = S->color.logic_op != NVN_LOGIC_OP_COPY; k.logic_op = (uint8_t)S->color.logic_op; k.chmask = S->chmask.mask;
    if (S->color.alpha_func >= NVN_ALPHA_FUNC_NEVER && S->color.alpha_func < NVN_ALPHA_FUNC_ALWAYS && pr->sh[1] && nr_alpha_test_on()) {   // (NVN's alpha test: the function into the pipeline's pixel shader variant, the reference its specialization constant; nr_spv_alpha.h)
        k.pad_[2] = (uint8_t)S->color.alpha_func; if (S->color.alpha_func != NVN_ALPHA_FUNC_NEVER) { float r = S->alpha_ref; if (r == 0) r = 0; memcpy(&k.aref, &r, 4); } }
    { static int ff = -1; static float fr; if (ff < 0) { const char *e = getenv("DM_NR_ALPHA_FORCE"); ff = 0; if (e) sscanf(e, "%d,%f", &ff, &fr); }   // (a test: DM_NR_ALPHA_FORCE=<function 1-7>,<reference> puts every draw under that alpha test)
      if (ff >= 1 && ff <= 7 && pr->sh[1]) { k.pad_[2] = (uint8_t)ff; memcpy(&k.aref, &fr, 4); } }
    if (P.lay_on) k.pad_[1] = (uint8_t)(layered_on() == 2 ? 1 : P.lay + 1);
    if (g_nr_lsplit) k.pad_[1] = (uint8_t)(0x80 | (g_nr_lsplit - 1));   // (a layered pass's group: the shaders' layer less its first, nr_layer_cap)   // (DM_GR_LAYERED: the layer this draw writes, its vertex shader's specialization; =2, a test: all on the first layer)
    for (int i = 0; i < 8; i++) if (k.cfmt[i] && (S->color.blend_en >> i & 1)) { k.blend_en |= (uint8_t)(1u << i); memcpy(&k.blend[i], &S->blend[i], sizeof S->blend[i]); }   // (only what the pipeline uses, nr_exec.c's rule: old blend values in targets that do not blend made one pipeline many keys)
    k.dt = (uint8_t)(P.hd && S->ds.dt); k.dw = (uint8_t)(k.dt && S->ds.dw); k.dcmp = (uint8_t)(k.dt ? cmp_of(S->ds.df) : VK_COMPARE_OP_ALWAYS);
    k.st = (uint8_t)(P.hs && S->ds.st);
    if (k.st) { int f[2][4] = { { S->ds.fail_f, S->ds.zpass_f, S->ds.zfail_f, S->ds.sf_f }, { S->ds.fail_b, S->ds.zpass_b, S->ds.zfail_b, S->ds.sf_b } };
        for (int fc = 0; fc < 2; fc++) { for (int j = 0; j < 3; j++) k.sop[fc][j] = (uint8_t)sop_of(f[fc][j]); k.sop[fc][3] = (uint8_t)cmp_of(f[fc][3]); } }
    else for (int fc = 0; fc < 2; fc++) k.sop[fc][3] = VK_COMPARE_OP_ALWAYS;
    nr_shader *vs = pr->sh[0];
    for (int i = 0; i < vs->nin; i++) {
        uint32_t loc = vs->in[i].location; if (loc >= 32) continue;
        k.attr[loc].used = 1;
        if ((int)loc < S->nattr && loc < 16) { va_st a; memcpy(&a, &S->attr[loc], 4);
            VkFormat f = a.fmt ? vfmt_for((int)a.fmt, vs->in[i].sclass) : VK_FORMAT_UNDEFINED;
            if (f && a.stream < 16) { k.attr[loc].fmt = f; k.attr[loc].off = a.offset; k.attr[loc].bind = (uint8_t)a.stream; k.attr[loc].inst = S->stream[a.stream].divisor != 0; k.attr[loc].div = S->stream[a.stream].divisor;
                                      k.stride[a.stream] = S->stream[a.stream].stride; vbm |= 1u << a.stream; continue; } }
        k.attr[loc].fmt = vs->in[i].sclass == 1 ? VK_FORMAT_R32G32B32A32_UINT : vs->in[i].sclass == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT; k.attr[loc].bind = 16; vbm |= 1u << 16;
    }
    pipe = nr_pso_get(&k); if (!pipe) GRET0;
    for (int l = 0; l < 32; l++) if (k.attr[l].used) { na++; if (k.attr[l].bind < 32) ab |= 1u << k.attr[l].bind; }
    if (pe) { pe->pipe = pipe; pe->gen = nr_pso_gen(); pe->vbm = vbm; pe->ab = ab; pe->na = na; pe->f = nr_present_count(); pe->in = pin; memcpy(pe->st, (const uint8_t *)S + PS_A, PS_AN); memcpy(pe->attr, S->attr, sizeof pe->attr); memcpy(pe->stream, S->stream, sizeof pe->stream); }
    }
    { static int on = -1; if (on < 0) on = getenv("DM_NR_LOGDRAW") != NULL; g_logdraw = on; }
    if (g_logdraw) for (int l = 0; l < 32; l++) if (k.attr[l].used) NLOG("   attr %d: vk fmt %u bind %u off %u inst %u div %u stride %u", l, k.attr[l].fmt, k.attr[l].bind, k.attr[l].off, k.attr[l].inst, k.attr[l].div, k.attr[l].bind < 16 ? k.stride[k.attr[l].bind] : 0);
    if (g_logdraw) NLOG("draw %llu: vs %s fs %s prim %d count %d, blend %#x mask %#x, depth %d/%d/%d", (unsigned long long)g_ndraw, pr->sh[0]->hex, pr->sh[1] ? pr->sh[1]->hex : "-", prim,
        dw ? dw->count : di->count, k.blend_en, k.chmask & 0xfff, k.dt, k.dw, k.dcmp);
    g_ndraw++;
    { static int mp = -1; if (mp < 0) mp = getenv("DM_GR_MAPS") != NULL;   // (inside a long submission too: a load's ran out of mappings between submissions' samples)
      if (mp && !(g_ndraw % 1000)) { extern int gr_maps_report(int) __attribute__((weak)); int t = gr_maps_report ? gr_maps_report(3000) : 0; if (t > 30000) NLOG("[gr]   (at draw %llu, %d descriptor sets in this secondary)", (unsigned long long)g_ndraw, c->nsets); } }
    gr_ring_ent *re = &g_ring[g_ringi++ & 31];
    {
      *re = (gr_ring_ent){ .n = g_ndraw, .vs = pr->sh[0]->hex, .fs = pr->sh[1] ? pr->sh[1]->hex : NULL, .prim = dw ? dw->prim : di->prim, .count = dw ? dw->count : di->count,
          .inst = dw ? dw->instances : di->instances, .base_vertex = di ? di->base_vertex : dw->first, .itype = di ? di->itype : -1, .nattr = na, .attrbind = ab, .vbm = vbm,
          .nsets = (uint32_t)c->nsets, .ibuf = di ? di->ibuf : 0, .stage = 1 }; }
    VkCommandBuffer cb = c->cb; dc_take(cb);
    if (DC.pipe != pipe) { nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); DC.pipe = pipe; DC.sent++; } else DC.skipped++;
    g_nr_sgsr_bind = !P.scaled && nr_sgsr_on && nr_sgsr_on() && nr_res_on();   // (DM_NR_SGSR: scaled images read through their upscaled twins, gr_vk_sgsr)
    gr_sup(c, B, pr, 0);
    WG.n = 0; for (int st = 0; st < 5; st++) stage_writes(c, B, pr->sh[st], st, VK_NULL_HANDLE); g_gsup_b = VK_NULL_HANDLE; g_nr_sgsr_bind = 0;   // (the set, when one is needed: wg_draw)
    if (!wg_draw(c, cb, pr)) { NRED_ONCE(209, "DM_GR=2: no descriptor set for a draw: left out"); GRET0; }
    float vx = 0, vy = 0, vw = (float)P.w, vh = (float)P.h; if (S->nvp > 0) { vx = S->vp[0][0]; vy = S->vp[0][1]; vw = S->vp[0][2]; vh = S->vp[0][3]; if (P.scaled) { vx *= P.scx; vw *= P.scx; vy *= P.scy; vh *= P.scy; } }
    float dn = S->dr[0][0], df = S->dr[0][1];   // (the depth range as set, with or without a viewport: nr_exec.c; 0..1 until the game sets one)
    VkViewport v = { vx, vy, vw, vh, dn < 0 ? 0 : dn > 1 ? 1 : dn, df < 0 ? 0 : df > 1 ? 1 : df };
    if (!N.origin_ll) { v.y = vy + vh; v.height = -vh; }   // NVN's upper-left origin: NDC +1 on the first row (nr_exec.c)
    VkRect2D sc = scissor_rect(S); if (!sc.extent.width || !sc.extent.height) GRET0;
    if (!DC.v_ok || memcmp(&DC.v, &v, sizeof v)) { nrv.vkCmdSetViewport(cb, 0, 1, &v); DC.v = v; DC.v_ok = 1; DC.sent++; } else DC.skipped++;
    if (!DC.sc_ok || memcmp(&DC.sc, &sc, sizeof sc)) { nrv.vkCmdSetScissor(cb, 0, 1, &sc); DC.sc = sc; DC.sc_ok = 1; DC.sent++; } else DC.skipped++;
    int bias_on = S->poly.offset_en & (kpoly == 1 ? 2 : kpoly == 2 ? 1 : 4);
    float bias[3] = { bias_on ? S->po.units : 0, bias_on ? S->po.clamp : 0, bias_on ? S->po.factor : 0 };
    if (!DC.bb_ok || memcmp(DC.bias, bias, sizeof bias)) { nrv.vkCmdSetDepthBias(cb, bias[0], bias[1], bias[2]); memcpy(DC.bias, bias, sizeof bias); DC.sent++; } else DC.skipped++;
    if (!DC.bb_ok || memcmp(DC.bc, S->blend_color, sizeof DC.bc)) { nrv.vkCmdSetBlendConstants(cb, S->blend_color); memcpy(DC.bc, S->blend_color, sizeof DC.bc); DC.sent++; } else DC.skipped++;
    DC.bb_ok = 1;
    if (nr_fmt_stencil((VkFormat)P.dfmt)) {   // (only with a stencil target, as nr_exec.c: setting them without one is invalid, VUID 08608)
        uint32_t st[6] = { S->st_vmask[0], S->st_vmask[1], S->st_wmask[0], S->st_wmask[1], S->st_ref[0], S->st_ref[1] };
        if (!DC.st_ok || memcmp(DC.st, st, sizeof st)) {
            nrv.vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_BIT, st[0]); nrv.vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_BACK_BIT, st[1]);
            nrv.vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_BIT, st[2]); nrv.vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_BACK_BIT, st[3]);
            nrv.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_BIT, st[4]); nrv.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_BACK_BIT, st[5]);
            memcpy(DC.st, st, sizeof st); DC.st_ok = 1; DC.sent += 6; } else DC.skipped += 6; }
    static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL;
    if (dl) { NLOG("   dyn vp %g %g %g %g dr %g %g sc %d %d %u %u bias %d %g %g %g st %x/%x %x/%x %u/%u bc %g %g %g %g sop %u %u %u %u / %u %u %u %u dt %u dw %u dcmp %u st %u", v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth, sc.offset.x, sc.offset.y, sc.extent.width, sc.extent.height, bias_on, S->po.units, S->po.clamp, S->po.factor, S->st_vmask[0], S->st_vmask[1], S->st_wmask[0], S->st_wmask[1], S->st_ref[0], S->st_ref[1], S->blend_color[0], S->blend_color[1], S->blend_color[2], S->blend_color[3], k.sop[0][0], k.sop[0][1], k.sop[0][2], k.sop[0][3], k.sop[1][0], k.sop[1][1], k.sop[1][2], k.sop[1][3], k.dt, k.dw, k.dcmp, k.st);
      for (int s2 = 0; s2 < 2; s2++) for (int q = 0; q < 16; q++) if (B->ubo[s2][q].addr) NLOG("   ubo %d %d %#llx %llu", s2, q, (unsigned long long)B->ubo[s2][q].addr, (unsigned long long)B->ubo[s2][q].size);
      for (int q = 0; q < 16; q++) if (B->vbuf[q]) NLOG("   vb %d %#llx", q, (unsigned long long)B->vbuf[q]); }
    re->stage = 2;
    { VkBuffer vbs[17]; VkDeviceSize vos[17]; uint32_t run0 = 0, nrun = 0;   // (changed bindings only, consecutive ones in one call)
      for (uint32_t b = 0; b <= 17; b++) {
        int want = b <= 16 && (vbm >> b & 1), chg = 0; VkBuffer vb = N.zero_buf; VkDeviceSize vo = 0, left;
        if (want) { if (b < 16 && B->vbuf[b] && !nr_pool_buf(B->vbuf[b], &vb, &vo, &left)) { vb = N.zero_buf; vo = 0; }
            chg = !(DC.vb_ok >> b & 1) || DC.vb[b] != vb || DC.vo[b] != vo; if (!chg) DC.skipped++; }
        if (chg && nrun && run0 + nrun == b) { vbs[nrun] = vb; vos[nrun] = vo; nrun++; }
        else { if (nrun) { nrv.vkCmdBindVertexBuffers(cb, run0, nrun, vbs, vos); DC.sent++; nrun = 0; }
               if (chg) { run0 = b; vbs[0] = vb; vos[0] = vo; nrun = 1; } }
        if (chg) { DC.vb[b] = vb; DC.vo[b] = vo; DC.vb_ok |= 1u << b; } } }
    uint32_t inst = (uint32_t)(dw ? dw->instances : di->instances); if (!inst) inst = 1;
    cw_draw(pr, B);
    if (dw) {
        if (dw->ind) { VkBuffer ib; VkDeviceSize io, il; if (!nr_pool_buf(dw->ind, &ib, &io, &il) || quads) GRET0;
            if (mgroup) { VkBuffer cbf; VkDeviceSize co, cl; uint32_t mx = nr_ind_fit(il, mmax, mstride, 16); if (!mx || !nr_pool_buf(mdi, &cbf, &co, &cl) || !nr_ind_fit(cl, 1, 4, 4)) GRET0; nrv.vkCmdDrawIndirectCount(cb, ib, io, cbf, co, mx, mstride); }
            else { if (!nr_ind_fit(il, 1, 16, 16)) GRET0; nrv.vkCmdDrawIndirect(cb, ib, io, 1, 16); } }   // (nr_ind_fit, nr_core.c: the records the GPU may read lie inside the pool, DM_NR_IND_BOUND)
        else if (quads) {
            uint32_t nq = (uint32_t)dw->count / 4; if (!nq) GRET0;
            VkBuffer ib; VkDeviceSize io; uint32_t *ix = cb_arena(c, (VkDeviceSize)nq * 24, 4, &ib, &io); if (!ix) GRET0;
            for (uint32_t q = 0; q < nq; q++) { uint32_t b0 = q * 4; ix[q * 6] = b0; ix[q * 6 + 1] = b0 + 1; ix[q * 6 + 2] = b0 + 2; ix[q * 6 + 3] = b0; ix[q * 6 + 4] = b0 + 2; ix[q * 6 + 5] = b0 + 3; }
            re->ib = ib; re->io = io; re->quads = 1; re->stage = 3;
            if (DC.ib != ib || DC.io != io || DC.it != (int)VK_INDEX_TYPE_UINT32) { nrv.vkCmdBindIndexBuffer(cb, ib, io, VK_INDEX_TYPE_UINT32); DC.ib = ib; DC.io = io; DC.it = VK_INDEX_TYPE_UINT32; DC.sent++; } else DC.skipped++;
            re->stage = 4;
            nrv.vkCmdDrawIndexed(cb, nq * 6, inst, 0, dw->first, (uint32_t)dw->base_instance);
        } else nrv.vkCmdDraw(cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, (uint32_t)dw->base_instance);
    } else {
        VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == NVN_INDEX_TYPE_UNSIGNED_INT ? VK_INDEX_TYPE_UINT32 : di->itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT8_EXT;
        VkDeviceSize ibl; if (!nr_pool_buf(di->ibuf, &ib, &io, &ibl)) GRET0;
        uint32_t count = nr_idx_fit(ibl, (uint32_t)di->count, it == VK_INDEX_TYPE_UINT32 ? 4 : it == VK_INDEX_TYPE_UINT16 ? 2 : 1);   // (no index read past the pool's end, by the GPU or below)
        if (quads || (it == VK_INDEX_TYPE_UINT8_EXT && !N.u8_index)) {   // indices read now and rewritten (so this secondary is good for this frame only)
            if (di->ind) GRET0;
            int bpi = it == VK_INDEX_TYPE_UINT32 ? 4 : it == VK_INDEX_TYPE_UINT16 ? 2 : 1; const uint8_t *src = (const uint8_t *)(uintptr_t)di->ibuf;
            uint32_t n = quads ? count / 4 * 6 : count; uint32_t *ix = cb_arena(c, (VkDeviceSize)n * 4 + 4, 4, &ib, &io); if (!ix) GRET0;
            #define IDX(i) (bpi == 4 ? ((const uint32_t *)src)[i] : bpi == 2 ? ((const uint16_t *)src)[i] : src[i])
            if (quads) for (uint32_t q = 0; q < count / 4; q++) { uint32_t a = IDX(q * 4), b = IDX(q * 4 + 1), cc = IDX(q * 4 + 2), d = IDX(q * 4 + 3); ix[q * 6] = a; ix[q * 6 + 1] = b; ix[q * 6 + 2] = cc; ix[q * 6 + 3] = a; ix[q * 6 + 4] = cc; ix[q * 6 + 5] = d; }
            // 8-bit 0xff becomes 0xffffffff only where the pipeline restarts primitives (strips and fans), as nr_exec.c: in a list it is vertex 255, and widened
            //   to the restart value it read vertex base_vertex - 1 (a triangle stretched across the screen on GPUs without VK_EXT_index_type_uint8)
            else { const int rs = k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
                   for (uint32_t i = 0; i < n; i++) ix[i] = rs && IDX(i) == 0xff ? 0xffffffffu : IDX(i); }
            #undef IDX
            it = VK_INDEX_TYPE_UINT32; count = n; c->volatile_ = 1;
        }
        re->ib = ib; re->io = io; re->quads = quads; re->itype = it; re->stage = 3;
        if (DC.ib != ib || DC.io != io || DC.it != (int)it) { nrv.vkCmdBindIndexBuffer(cb, ib, io, it); DC.ib = ib; DC.io = io; DC.it = (int)it; DC.sent++; } else DC.skipped++;
        re->stage = 4;
        if (di->ind) { VkBuffer ab; VkDeviceSize ao, al; if (!nr_pool_buf(di->ind, &ab, &ao, &al)) GRET0;
            if (mgroup) { VkBuffer cbf; VkDeviceSize co, cl; uint32_t mx = nr_ind_fit(al, mmax, mstride, 20); if (!mx || !nr_pool_buf(mdi, &cbf, &co, &cl) || !nr_ind_fit(cl, 1, 4, 4)) GRET0; nrv.vkCmdDrawIndexedIndirectCount(cb, ab, ao, cbf, co, mx, mstride); }
            else { if (!nr_ind_fit(al, 1, 20, 20)) GRET0; nrv.vkCmdDrawIndexedIndirect(cb, ab, ao, 1, 20); } }
        else nrv.vkCmdDrawIndexed(cb, count, inst, 0, di->base_vertex, (uint32_t)di->base_instance);
    }
    if ((P.ln_m >> 8 & 1) && ((P.hd && S->ds.dt) || (P.hs && S->ds.st))) NRED_ONCE(309, "[gr] a draw tests depth / stencil in a pass begun without loading it (DM_GR_LOAD_NONE)");
    gr_vk_ds_wrote(S); g_gr_draws++;
    return 1;
}
void gr_vk_clear(gr_vk_cb *c, const gr_draw_state *S, const p_clear_color *cc, const p_clear_ds *cd) {
    if (!c) return; gr_vk_memo_touch();
    VkRect2D rc = scissor_rect(S); if (!rc.extent.width || !rc.extent.height) return;
    VkClearAttachment a; memset(&a, 0, sizeof a);
    if (cc) { if (cc->index < 0 || cc->index >= P.ncolor || !P.cfmt[cc->index]) return; a.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; a.colorAttachment = (uint32_t)cc->index; a.clearValue.color = clear_color(P.cfmt[cc->index], cc->rgba); }
    else if (cd) { VkImageAspectFlags asp = (cd->depth_mask && P.hd ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (cd->stencil_mask && P.hs ? VK_IMAGE_ASPECT_STENCIL_BIT : 0); if (!asp) return;
        a.aspectMask = asp; a.clearValue.depthStencil = (VkClearDepthStencilValue){ cd->depth, (uint32_t)cd->stencil }; P.dsw = 1; }
    else return;
    VkClearRect cr = { rc, P.lay_on ? P.lay : 0, P.lay_on ? 1 : P.layers };   // (DM_GR_LAYERED: the layer the game set)
    nrv.vkCmdClearAttachments(c->cb, 1, &a, 1, &cr);
}

// ---------- Outside passes (nr_exec.c's, on the frame's primary) ----------
static gr_vk_cb g_prim_owner;   // (one-off memory for work recorded straight into the primary: freed with the frame)
void gr_vk_dispatch(const gr_draw_state *S, const gr_bindings *B, const p_dispatch *d) {
    const prog_t *cp = S->bst[5]; if (!cp || !PRI()) return; if (!P.open) ch_flush();   // (a pass open: none are held)
    const prog_t *only[6] = { NULL, NULL, NULL, NULL, NULL, cp };
    nr_prog *pr = nr_prog_get(only); if (!pr || !pr->sh[5]) return;
    VkPipeline p = nr_cpso_get(pr); if (!p) return;
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    g_dispatch_dim[0] = (uint32_t)d->x; g_dispatch_dim[1] = (uint32_t)d->y; g_dispatch_dim[2] = (uint32_t)d->z;
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    VkDescriptorSet set = pr->push ? VK_NULL_HANDLE : nr_desc_alloc(pr->dsl); if (!set && !pr->push) return;   // (the primary's own sets: per submission, as the native renderer's)
    gr_vk_cb *tmp = calloc(1, sizeof *tmp); if (!tmp) return;
    g_ncb_ = 0; WG.n = 0; gr_sup(tmp, B, pr, 1); stage_writes(tmp, B, pr->sh[5], 5, set); g_gsup_b = VK_NULL_HANDLE;
    if (g_ncb_) nr_barrier_all(cb);   // (the copies in before the dispatch reads them)
    gr_vk_secondary_free(tmp);   // (its scratch memory goes once this submission is done)
    wg_commit(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pr, set);
    int ts = nr_comp_ts_begin(cb, d->ind ? 0 : (uint32_t)d->x, d->ind ? 0 : (uint32_t)d->y, d->ind ? 0 : (uint32_t)d->z, (uint32_t)strtoul(pr->sh[5]->hex, NULL, 16));   // (DM_NR_PASSGPU=1)
    if (d->ind) { VkBuffer b; VkDeviceSize o, l; if (nr_pool_buf(d->ind, &b, &o, &l) && nr_ind_fit(l, 1, 12, 12)) nrv.vkCmdDispatchIndirect(cb, b, o); }
    else if (d->x > 0 && d->y > 0 && d->z > 0) nrv.vkCmdDispatch(cb, (uint32_t)d->x, (uint32_t)d->y, (uint32_t)d->z);
    nr_barrier_all(cb); if (ts) nr_pass_ts_end(cb, 0);
    for (int i = 0; i < g_ncb_; i++) if (g_cb_[i].back) { VkBufferCopy cp = { g_cb_[i].ao, g_cb_[i].po, g_cb_[i].n }; nrv.vkCmdCopyBuffer(cb, g_cb_[i].ab, g_cb_[i].pb, 1, &cp); }
    if (g_ncb_) { nr_barrier_all(cb); g_ncb_ = 0; }
    (void)g_prim_owner;
}
// The compute route (nr_tfc.c, as nr_exec.c tfc_capture): the capture as one dispatch of the vertex shader's compute variant on the primary, outside any pass (gr_exec.c
// ended it), between full barriers; its program is the vertex stage's alone (nr_prog_of_vs: the bound fragment shader takes no part, and its resources would count
// against compute's limits), the vertex streams bound as storage buffers. 0: not taken (a stream too many, a format or variant it cannot do): the vertex route
static int tfc_capture(const gr_bindings *B, const p_draw *dw, nr_shader *vs, const nr_pkey *k, const VkBuffer *tb, const VkDeviceSize *to, const VkDeviceSize *tr, const uint32_t *pc5) {
    nr_tfc_fetch f; if (!nr_tfc_prep(k, &f)) return 0;
    nr_prog *pr = nr_prog_of_vs(vs); if (!pr || !pr->tf) return 0;
    VkPipeline p = nr_tfc_pso(pr, &f); if (!p) return 0;
    VkDescriptorSet set = pr->push ? VK_NULL_HANDLE : nr_desc_alloc(pr->dsl); if (!set && !pr->push) return 0;
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    uint32_t pc[16] = { 0 }; memcpy(pc, pc5, 5 * sizeof *pc); pc[5] = (uint32_t)dw->count; pc[6] = (uint32_t)dw->base_instance;
    WG.n = 0;
    gr_vk_cb *tmp = calloc(1, sizeof *tmp);
    if (tmp) { stage_writes(tmp, B, vs, 0, set); gr_vk_secondary_free(tmp); }   // (its scratch memory goes once this submission is done)
    for (int b = 0; b < 4; b++) if (tb[b] && WG.n < WGMAX) { uint32_t nw = WG.n++; WG.bi[nw] = (VkDescriptorBufferInfo){ tb[b], to[b], tr[b] };
        WG.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = NR_TF_BIND + (uint32_t)b, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WG.bi[nw] }; }
    for (int s = 0; s < f.nslot && WG.n < WGMAX; s++) { uint32_t nw = WG.n++; nr_tfc_vb(B->vbuf[f.stream[s]], &WG.bi[nw], &pc[7 + s]);
        WG.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = NR_TFC_VB + (uint32_t)s, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WG.bi[nw] }; }
    wg_commit(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pr, set);
    nrv.vkCmdPushConstants(cb, pr->pl, pr->pcst, 0, sizeof pc, pc);
    nrv.vkCmdDispatch(cb, ((uint32_t)dw->count + NR_TFC_LOCAL - 1) / NR_TFC_LOCAL, 1, 1);
    nr_barrier_all(cb);
    { static _Atomic int once; if (!once++) NLOG("DM_GR=2: first transform feedback capture as compute (vertex %s, %d vertices)", vs->hex, dw->count); }
    return 1;
}
// ---------- Transform feedback (nr_exec.c's tf_draw on gr's state): a draw with rasterizer discard while capturing (Legends: Arceus skins its characters so). As a
// dispatch of the vertex shader's compute variant (tfc_capture, the default); else the vertex shader's capture variant stores its outputs into the bound buffers, in an
// empty pass of its own on the primary (or as points, nr_tfp.c); each buffer's write position moves on ----------
void gr_vk_tf_draw(gr_draw_state *S, const gr_bindings *B, const p_draw *dw) {
    if (!PRI()) return; ch_flush();
    if (!dw || dw->ind || dw->mdi_cnt || dw->instances > 1 || dw->prim == NVN_DRAW_PRIMITIVE_TRIANGLE_FAN || dw->prim == NVN_DRAW_PRIMITIVE_QUADS) {
        NRED_ONCE(210, "DM_GR=2: a transform feedback draw that is indexed, indirect, instanced or a fan / quad list: not captured"); return; }
    if (dw->count <= 0) return;
    const prog_t *g[6]; memcpy(g, S->bst, sizeof g); g[5] = NULL;
    nr_prog *pr = nr_prog_get(g); if (!pr || !pr->sh[0] || !pr->tf) { NRED_ONCE(211, "DM_GR=2: transform feedback with a vertex shader that has no capture variant: not captured"); return; }
    nr_shader *vs = pr->sh[0];
    int tn = 0;
    VkBuffer tb[4] = {0}; VkDeviceSize to[4] = {0}, tr[4] = {0}; uint32_t pc[5] = { (uint32_t)dw->first, 0, 0, 0, 0 };
    VkDeviceSize al = N.props.limits.minStorageBufferOffsetAlignment ? N.props.limits.minStorageBufferOffsetAlignment : 256;
    for (int b = 0; b < 4; b++) { if (!vs->tf_stride[b]) continue;
        uint64_t n = (uint64_t)dw->count * vs->tf_stride[b], at = S->tf[b].addr + S->tf_off[b]; VkDeviceSize o;
        if (!S->tf[b].addr || S->tf_off[b] + n > S->tf[b].size || !nr_pool_buf(at, &tb[b], &o, NULL)) { NRED_ONCE(212, "DM_GR=2: a transform feedback buffer unbound, too small or in no memory pool: not captured"); return; }
        to[b] = o & ~(al - 1); tr[b] = o - to[b] + n; pc[1 + b] = (uint32_t)((o - to[b]) / 4); }
    nr_pkey k; memset(&k, 0, sizeof k); k.prog = pr; k.tfcap = 1; k.discard = 1; k.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; k.samples = 1; k.depth_zero = (uint8_t)N.depth_zero;
    k.cull = VK_CULL_MODE_NONE; k.dcmp = VK_COMPARE_OP_ALWAYS; k.sop[0][3] = k.sop[1][3] = VK_COMPARE_OP_ALWAYS; uint32_t vbm = 0;
    for (int i = 0; i < vs->nin; i++) {
        uint32_t loc = vs->in[i].location; if (loc >= 32) continue;
        k.attr[loc].used = 1;
        if ((int)loc < S->nattr && loc < 16) { va_st a; memcpy(&a, &S->attr[loc], 4);
            VkFormat f = a.fmt ? vfmt_for((int)a.fmt, vs->in[i].sclass) : VK_FORMAT_UNDEFINED;
            if (f && a.stream < 16) { k.attr[loc].fmt = f; k.attr[loc].off = a.offset; k.attr[loc].bind = (uint8_t)a.stream; k.attr[loc].inst = S->stream[a.stream].divisor != 0; k.attr[loc].div = S->stream[a.stream].divisor;
                                      k.stride[a.stream] = S->stream[a.stream].stride; vbm |= 1u << a.stream; continue; } }
        k.attr[loc].fmt = vs->in[i].sclass == 1 ? VK_FORMAT_R32G32B32A32_UINT : vs->in[i].sclass == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT; k.attr[loc].bind = 16; vbm |= 1u << 16;
    }
    if (nr_tfc_on() && tfc_capture(B, dw, vs, &k, tb, to, tr, pc)) { for (int b = 0; b < 4; b++) if (tb[b]) S->tf_off[b] += (uint64_t)dw->count * vs->tf_stride[b]; return; }
    if (nr_tfp_on() && !(tn = nr_tfp_fit(vs, dw->count))) return;   // (as points, nr_tfp.c: into tn targets)
    if (tn) nr_tfp_key(&k, tn);
    VkPipeline pipe = nr_pso_get(&k); if (!pipe) return;
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 1, 1 } }, .layerCount = 1 };
    nr_img *nx[9] = { 0 }; uint32_t nz[9] = { 0 }; uint32_t ncf[8] = { 0 }, rows = 0, tbase[4] = { pc[1], pc[2], pc[3], pc[4] };
    int tfrp = !tn && nr_rp_on();   // (nr_rp.c: no attachments)
    if (tn) { if (!nr_tfp_begin(cb, tn, dw->count, &rows)) return; pc[1] = rows; pc[2] = pc[3] = pc[4] = 0; }   // (the point variant's push constants: { first, rows })
    else if (tfrp && !nr_rp_begin(cb, &ri, ncf, 0, 1, nx, nz, nz, nz, VK_SUBPASS_CONTENTS_INLINE)) { NRED_ONCE(213, "DM_GR=2: a capture's render pass could not begin: left out"); return; }
    else if (!tfrp) nrv.vkCmdBeginRendering(cb, &ri);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkDescriptorSet set = pr->push ? VK_NULL_HANDLE : nr_desc_alloc(pr->dsl);
    if (set || pr->push) {
        WG.n = 0;
        gr_vk_cb *tmp = calloc(1, sizeof *tmp);
        if (tmp) { stage_writes(tmp, B, vs, 0, set); gr_vk_secondary_free(tmp); }   // (its scratch memory goes once this submission is done)
        for (int b = 0; b < 4; b++) if (tb[b] && WG.n < WGMAX) { uint32_t nw = WG.n++; WG.bi[nw] = (VkDescriptorBufferInfo){ tb[b], to[b], tr[b] };
            WG.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = NR_TF_BIND + (uint32_t)b, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WG.bi[nw] }; }
        wg_commit(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr, set);
    }
    nrv.vkCmdPushConstants(cb, pr->pl, pr->pcst, 0, sizeof pc, pc);
    if (!tn) { VkViewport v = { 0, 0, 1, 1, 0, 1 }; VkRect2D sc = { { 0, 0 }, { 1, 1 } }; nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc); }   // (points: nr_tfp_begin set them)
    nrv.vkCmdSetDepthBias(cb, 0, 0, 0); float bc[4] = {0}; nrv.vkCmdSetBlendConstants(cb, bc);
    for (uint32_t b = 0; b <= 16; b++) { if (!(vbm >> b & 1)) continue;
        VkBuffer vb = N.zero_buf; VkDeviceSize vo = 0;
        if (b < 16 && B->vbuf[b] && !nr_pool_buf(B->vbuf[b], &vb, &vo, NULL)) { vb = N.zero_buf; vo = 0; }
        nrv.vkCmdBindVertexBuffers(cb, b, 1, &vb, &vo); }
    nrv.vkCmdDraw(cb, (uint32_t)dw->count, 1, (uint32_t)dw->first, (uint32_t)dw->base_instance);
    if (tn) nr_tfp_end(cb, tn, dw->count, vs, tb, to, tr, tbase); else if (tfrp) nr_rp_end(cb); else nrv.vkCmdEndRendering(cb);
    nr_barrier_all(cb);
    for (int b = 0; b < 4; b++) if (tb[b]) S->tf_off[b] += (uint64_t)dw->count * vs->tf_stride[b];
}
void gr_vk_copy_buffer(uint64_t dst, uint64_t src, uint64_t n) {
    VkBuffer sb, db; VkDeviceSize so, dO, sl, dl; if (!n || !PRI()) return;
    if (ch_take(dst, src, n)) return; ch_flush(); gw_note(dst, n);
    if (!nr_pool_buf(src, &sb, &so, &sl) || !nr_pool_buf(dst, &db, &dO, &dl)) { memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n); return; }
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    VkBufferCopy c = { so, dO, n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); nr_barrier_all(cb);
}
void gr_vk_update_buffer(uint64_t dst, uint64_t n, const void *data) {
    VkBuffer db; VkDeviceSize dO, dl; if (!n || !PRI()) return; ch_flush(); gw_note(dst, n);
    nr_ubo_snap_wrote(dst, n, data);   // (DM_VK_UBO_SNAPSHOT: in the game's memory now too, for the copies later draws take)
    if (!nr_pool_buf(dst, &db, &dO, &dl)) { memcpy((void *)(uintptr_t)dst, data, n); return; }
    VkCommandBuffer cb = PRI(); nr_barrier_all(cb);
    if (dO % 4 == 0 && n % 4 == 0) { for (uint64_t o = 0; o < n; o += 65536) nrv.vkCmdUpdateBuffer(cb, db, dO + o, n - o < 65536 ? n - o : 65536, (const uint8_t *)data + o); }
    else { VkBuffer sb; VkDeviceSize so; uint8_t *m = nr_arena(n, 16, &sb, &so); if (!m) return; memcpy(m, data, n); VkBufferCopy c = { so, dO, n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); }
    nr_barrier_all(cb);
}
// Copies and texture clears: nr_exec.c's own (nr_exec_copy_*), so the resolution scale's twins and scaled regions, the BC conversions and the image state
//   (read / overwritten, SGSR's) are the records' exactly. Before, gr had copies of them that knew none of that
void gr_vk_copy_b2t(const p_copy_b2t *c, const p_copy_stride *row_s, const p_copy_stride *img_s, int to_buffer) {
    if (!PRI()) return; ch_flush();
    nr_exec_copy_b2t(c, row_s ? row_s->stride : 0, img_s ? img_s->stride : 0, to_buffer);
}
void gr_vk_copy_t2t(const p_copy_t2t *c) { if (PRI()) { if (!P.open) ch_flush(); nr_exec_copy_t2t(c); } }
void gr_vk_clear_tex(const p_clear_tex *c) {
    static int lp2 = -1; if (lp2 < 0) lp2 = getenv("DM_NR_LOGPASS") != NULL;
    if (lp2) NLOG("clear texture %p fmt %#x %ux%u", c->tex ? (const void *)c->tex->mem : NULL, c->tex ? c->tex->d.format : 0, c->tex ? c->tex->d.width : 0, c->tex ? c->tex->d.height : 0);
    if (PRI()) { ch_flush(); nr_exec_clear_tex(c); }
}
void gr_vk_barrier(uint32_t bits) { (void)bits; if (PRI() && !g_nch) nr_barrier_all(PRI()); }   // (copies held: the barriers around them, when they are made, cover this one)
void gr_vk_timestamp(uint64_t addr) { nr_cpu_write_at_end((void *)(uintptr_t)addr, 2, 0); }   // (a counter report: 16 bytes, value 0 and the time, as nr_exec.c's)
// CPU-visible records, as nr_exec.c's op() handles them
void gr_vk_nvn_op(const op_hdr *h, const void *a) {
    if (!P.open) ch_flush();
    switch (h->op) {
    case OP_SIGNAL_EVENT: { uint64_t pv; uint32_t mode, v; memcpy(&pv, a, 8); memcpy(&mode, (const uint8_t *)a + 8, 4); memcpy(&v, (const uint8_t *)a + 12, 4);
        nr_cpu_write_at_end((void *)(uintptr_t)pv, mode == NVN_EVENT_SIGNAL_MODE_ADD ? 1 : 0, v); break; }
    case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8); nr_cpu_write_at_end((void *)(uintptr_t)ad, 2, 0); break; }
    case OP_RESET_COUNTER: break;
    case OP_FENCE_SYNC: { sync_t *s; memcpy(&s, a, 8); if (s) { s->fence = nr_next_fence(); s->fenced = 1; } break; }
    case OP_CLEAR_BUF: { const p_clear_buf *c = a; VkBuffer b; VkDeviceSize o2, l; if (!c->size || !PRI() || !nr_pool_buf(c->addr, &b, &o2, &l)) break;
        nr_barrier_all(PRI()); nrv.vkCmdFillBuffer(PRI(), b, o2, (c->size + 3) & ~3ull, c->value); nr_barrier_all(PRI()); break; }
    case OP_RENDER_COND: NRED_ONCE(205, "DM_GR=2: conditional rendering: everything drawn"); break;
    default: NRED_ONCE(206, "DM_GR=2: NVN record %u not handled in the game renderer", h->op); break;
    }
}
