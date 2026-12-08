// The game renderer's own NVN-shaped functions: what its ported code (gr_api_*.c, NVNCALL / NVNCALL_GOT) calls under DM_GR=2, so that the game renderer stops
//   depending on the NVN layer (dm/gfx/nvn/hle_nvn.c) family by family (the user's call, 2026-12-05: "remove hle_nvn now").
// gr_impl(name) is what GR_HLE resolves through: the game renderer's own implementation when it has one, else hle_nvn.c's (hle_nvn_impl), and each name
//   served by hle_nvn.c is logged once ("[gr] still from the NVN layer: ...") with a running count, so a run's log lists exactly what is left to move.
// Moved so far:
//   - the functions that only read or write the object they are given: state objects, builders, views, getters (gr_nvn_pure.inc, generated verbatim
//     from hle_nvn.c by gr_nvn_gen.py: the same code, so nothing to compare), and all command recording, descriptor pools, textures, programs, pools
//   - the frame driver (2026-12-07): queue submission, the game's fences and sync waits, the window, acquire and present with their pacing. Not copied: it moved
//     out of hle_nvn.c into dm/gfx/nvn/nvn_frame.c, which both renderers call and which lists those functions in this table itself (its NVN_FRAME entries)
#include "../../host/hle.h"
#include "../nvn/nvn_protos.h"
#include "../nvn/nvn_obj.h"
#include "../../host/dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// The definitions' shape, as hle_nvn.c's NVN(): checked against the NVN prototypes at compile time, listed in a section of their own
typedef struct { const char *name; void *fn; } gr_own_fn;
#define GRN(name, ret, ...)                                                                       \
    static ret g_##name(__VA_ARGS__);                                                             \
    static const NVNT_##name gchk_##name __attribute__((unused)) = g_##name;                      \
    __attribute__((used, section(DM_SECT("grnvn")))) static const gr_own_fn ge_##name = {#name, (void *)g_##name}; \
    static ret g_##name(__VA_ARGS__)
#define GRN_NOPROTO(name, ret, ...)                                                               \
    static ret g_##name(__VA_ARGS__);                                                             \
    __attribute__((used, section(DM_SECT("grnvn")))) static const gr_own_fn ge_##name = {#name, (void *)g_##name}; \
    static ret g_##name(__VA_ARGS__)

// What the copies use, as hle_nvn.c defines it
#define B(x) ((x) & 0xff)
#define ST(T, x) ((T *)(x))
#define TB(b) ((tex_builder_t *)(b))
#define SB(b) (&((samp_builder_t *)(b))->p)
#define VW(v) ((view_t *)(v))
#define TX(t) ((tex_t *)(t))
#define CTX(t) ((const tex_t *)(t))
#define BF(b) ((const buf_t *)(b))
#define BB(b) ((buf_builder_t *)(b))
#define SP(s) (&((const samp_t *)(s))->p)
#define ONCE_LOG(...) do { static int once_; if (!once_++) LOG("[gr] " __VA_ARGS__); } while (0)
#define OLOG(...) do { } while (0)
#define NVN_WHERE() do { } while (0)
#define CB(c) ((cmd_t *)(c))
#define QB(b) ((queue_builder_t *)(b))
#define WB(b) ((win_builder_t *)(b))
void mtl_set_origin_lower_left(int on); void mtl_set_depth_zero(int on); void mtl_xv_window_tex(uint64_t serial);   // (the backend: dm/gfx/native/nr_shim.c)
void mtl_set_tex_pool_n(int n);
// Descriptor registrations go to the replay's ID tables through the frame driver's queue, in order with the submissions it carries (nvn_frame.c); serials,
//   rq_drain (a finalize waits for what is queued) from there too
#include "../nvn/nvn_frame.h"
#define rq_reg_tex nvn_rq_reg_tex
#define rq_reg_samp nvn_rq_reg_samp
// Textures and programs: the backend's objects (nvn_mtl.h, the native renderer's shim), serials from the frame driver's counter (one numbering for both, while
//   the game itself may still make NVN objects)
#include "../nvn/nvn_mtl.h"
#include "../tex/nvn_deswizzle.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CommonCrypto/CommonDigest.h>
void dm_guest_write_prepare(void *p, uint64_t n);
__attribute__((weak)) void gr_note_cpu_written(const tex_t *t);
// The CPU-filled texture tracking (hle_nvn.c ft_*: profiles tex_flush_upload / tex_dirty_upload, Tears of the Kingdom) is off for every game the game renderer runs
#if DM_GAME_TEX_FLUSH_UPLOAD || DM_GAME_TEX_DIRTY_UPLOAD
#error "the game renderer has no copy of the NVN layer's CPU-filled texture tracking (hle_nvn.c ft_*): move it before running this game's profile under DM_GR=2"
#endif
static void ft_add(const tex_t *t) { (void)t; }
static void ft_del(uint64_t serial) { (void)serial; }
static void ft_flush(const uint8_t *a, uint64_t n) { (void)a; (void)n; }
// Memory pools: the backend's table (the flags decide whether a pool gets GPU memory when made: nvn_vk.c's mtl_pool_add_ex; the native renderer has none) and the
//   dirty-page tracker. Sparse virtual pools (flags 0x200, MapVirtual: hle_nvn.c vpool_*) are not here: no game the game renderer runs maps one; said if one does
#include "../nvn/nvn_dirty.h"
void mtl_pool_flags(const void *mem, int flags) __attribute__((weak));
void mtl_pool_add_ex(const void *mem, uint64_t size, int flags) __attribute__((weak));
static uint8_t *vpool_reserve(const pool_t *o) { LOG("[RED] [gr] a sparse virtual memory pool (size %#llx): the game renderer has none, it gets no memory", (unsigned long long)o->size); return NULL; }
static void vpool_release(const pool_t *o) { (void)o; }
// GPU counter timestamps: DM_GPU_TS=614 reads them as the Switch GPU's own 614.4 MHz ticks (a test setting, hle_nvn.c dm_gpu_ts614), read here the same way
static int gr_gpu_ts614(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GPU_TS"); v = e && !strcmp(e, "614"); } return v; }
#define dm_gpu_ts614 gr_gpu_ts614
// Separate texture binds' first slot (as hle_nvn.c: 128 for a game whose profile has nvn_septex_base)
#ifdef DM_GAME_NVN_SEPTEX_BASE
#define SEPTEX_SLOT0 128
#else
#define SEPTEX_SLOT0 0
#endif

// ---------- command recording: into the game renderer's list for the command buffer (gr_rec.c), never the game's command memory ----------
// Every NVN command buffer records into a gr list of its own while gr_nvn_mode() (DM_GR=2; Sword / Shield unless DM_GR_SIGFX=0): gr_rec.c gr_nvn_begin / gr_nvn_end
//   / gr_nvn_call / gr_nvn_alloc. The records keep the NVN layer's format (nvn_obj.h op_hdr + payload), which gr_exec.c nvn_op runs.
uint8_t *gr_nvn_alloc(void *cb, uint32_t size); int gr_nvn_begin(void *cb); uint64_t gr_nvn_end(void *cb); int gr_nvn_call(void *cb, uint64_t handle);
static void put_hdr(uint8_t *p, uint32_t op, uint32_t size) { op_hdr h = {op, size}; memcpy(p, &h, sizeof h); }
// Room for one record. A command buffer gr has no list for (past gr_rec.c's 32768: said there) records into a scratch area that nothing runs, said here once
static uint8_t *cmd_alloc(cmd_t *o, uint32_t size) {
    size = (size + 7) & ~7u;
    uint8_t *g = gr_nvn_alloc(o, size); if (g) return g;
    static __thread uint8_t *scr; static __thread uint32_t nscr;
    if (size > nscr) { free(scr); nscr = size < 4096 ? 4096 : size; scr = malloc(nscr); if (!scr) abort(); }
    ONCE_LOG("[RED] a command buffer records outside a gr list (not begun, or no list for it): its records are left out");
    return scr;
}
GRN(nvnCommandBufferBeginRecording, void, NVNcommandBuffer *c) {
    cmd_t *o = CB(c);
    if (o->recording) LOG("[RED] [gr] BeginRecording re-entered");
    o->recording = 1; o->begin = NULL;
    if (!gr_nvn_begin(o)) ONCE_LOG("[RED] BeginRecording: no gr list for this command buffer");
}
GRN(nvnCommandBufferEndRecording, NVNcommandHandle, NVNcommandBuffer *c) {
    cmd_t *o = CB(c); uint64_t gl = gr_nvn_end(o); o->recording = 0;
    return (NVNcommandHandle)gl;
}
// A call of another recording: a gr list as a GRC_CALL (gr_nvn_call), else (an NVN handle) an NVN call record, as the NVN layer does
GRN(nvnCommandBufferCopyCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    for (int i = 0; i < n; i++) { if (gr_nvn_call(CB(c), (uint64_t)h[i])) continue; uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_CALL, 16); memcpy(p + 8, &h[i], 8); }
}
GRN(nvnCommandBufferCallCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) { g_nvnCommandBufferCopyCommands(c, n, h); }
// The game's command memory: lists are host memory, so it holds nothing. Kept as the NVN layer counts it (GetCommandMemoryUsed reads 0 while
//   begin is NULL, as it did under DM_GR=2 there)
GRN(nvnCommandBufferAddCommandMemory, void, NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    const pool_t *pl = (const pool_t *)p; cmd_t *o = CB(c);
    if (pl && pl->mem && n) { o->cur = pl->mem + off; o->end = pl->mem + off + n; }
    o->used = 0;
}
GRN(nvnCommandBufferAddControlMemory, void, NVNcommandBuffer *c, void *m, size_t n) { (void)c; (void)m; (void)n; }

#include "gr_nvn_pure.inc"

// A program's stage key for the backend (hle_nvn.c prog_key asks here first): as prog_key, from this file's own key table; -1 when the game renderer did not set it
int gr_prog_key(const prog_t *p, unsigned st, uint8_t key[8]);
int gr_prog_key(const prog_t *p, unsigned st, uint8_t key[8]) {
    prog_keys_t *k = pk_get(p, 0); if (!k) return -1;
    if (st >= p->nstage) return 0;
    if (!(k->ok >> st & 1)) { keys_hash(&p->sd[st], 0, k->key[st]); k->ok |= (uint8_t)(1u << st); }
    memcpy(key, k->key[st], 8);
    return 1;
}

// (the NVN layer's DM_VK_TRACE_FS block left out: it reads the program table, which has not moved)
GRN(nvnCommandBufferBindProgram, void, NVNcommandBuffer *c, const NVNprogram *p, int stages) {
    *REC(c, OP_BIND_PROGRAM, p_bind_program) = (p_bind_program){(const prog_t *)p, stages};
}

// What the NVN layer serves as doing nothing (hle_nvn.c g_nops, and names it has no implementation of: hle_nvn_none), the game renderer's own
static uint64_t gr_none(void) { return 0; }
#define GR_NONE(name) __attribute__((used, section(DM_SECT("grnvn")))) static const gr_own_fn gn_##name = {#name, (void *)gr_none}
GR_NONE(nvnCommandBufferSetPatchSize); GR_NONE(nvnCommandBufferSetDepthBounds); GR_NONE(nvnCommandBufferWaitSync); GR_NONE(nvnCommandBufferSetShaderScratchMemory);
GR_NONE(nvnCommandBufferPushDebugGroupDynamic); GR_NONE(nvnCommandBufferPopDebugGroup); GR_NONE(nvnCommandBufferInsertDebugMarkerDynamic);
GR_NONE(nvnCommandBufferInsertDebugMarker); GR_NONE(nvnCommandBufferPushDebugGroup); GR_NONE(nvnCommandBufferPushDebugGroupStatic);
GR_NONE(nvnCommandBufferPopDebugGroupId); GR_NONE(nvnCommandBufferInsertDebugMarkerStatic); GR_NONE(nvnCommandBufferWaitEvent); GR_NONE(nvnWindowFinalize);
// (no implementation in the NVN layer either: it answers 0. Kept the same until a phone run says the game uses the answer)
GR_NONE(nvnWindowGetNativeWindow);
GR_NONE(nvnCommandBufferSetConservativeRasterDilate);   // (Scarlet / Violet, gr_api_pal_eng.c; Vulkan's conservative raster is an extension the backend does not use)
// (none in the NVN layer either. Sword / Shield's ClearShaderResources binds null handles with it (gr_api_sigfx.c sig_clear_textures); NVN would bind
//   descriptor 0 there, which nothing has done so far: left as it was until a phone run compares the two)
GR_NONE(nvnCommandBufferBindTextures);

// ---------- by name ----------
extern const gr_own_fn __start_grnvn[] __attribute__((weak)), __stop_grnvn[] __attribute__((weak));
void *hle_nvn_impl(const char *name);
static _Atomic int g_left;   // names served by hle_nvn.c so far
void *gr_impl(const char *name);
int gr_nvn_mode(void);
void *gr_impl(const char *name) {
    // (DM_GR_SIGFX=0, a test setting: Sword / Shield's NVN command buffers are left to the NVN layer, which records them into the game's command memory)
    if (!gr_nvn_mode() && !strncmp(name, "nvnCommandBuffer", 16)) return hle_nvn_impl(name);
    for (const gr_own_fn *e = __start_grnvn; e && e < __stop_grnvn; e++) if (!strcmp(e->name, name)) return e->fn;
    int n = atomic_fetch_add(&g_left, 1) + 1;
    LOG("[gr] still from the NVN layer: %s (%d names so far)", name, n);
    return hle_nvn_impl(name);
}
// how many of its own (the log's measure of progress)
int gr_own_count(void);
int gr_own_count(void) { int n = 0; for (const gr_own_fn *e = __start_grnvn; e && e < __stop_grnvn; e++) n++; return n; }
