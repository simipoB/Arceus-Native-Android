// Index reordering for the vertex cache (DM_VK_IDX_OPT=1; off by default). Included by nvn_vk.c above draw_.
//
// Sword / Shield store their meshes' triangles in an order that makes the GPU shade many vertices again: on the Turffield field frame 1.37-1.44 vertex shader runs a
//   triangle, the Pokémon models in the Pokédex 1.06-1.24 (meshoptimizer's analysis of the indices the game draws; new-renderer/meshopt/idx_acmr.cpp). The same
//   triangles in meshoptimizer's order (meshopt_optimizeVertexCache) run 11-19 % fewer vertex shaders in the field and 30-42 % fewer on the Pokémon. On a phone GPU
//   the vertex work is done twice (binning, then drawing), so it counts more than on a PC.
// How: a direct triangle-list draw (16- or 32-bit indices) whose indices stayed the same for IO_WATCH presents gets a reordered copy of them in a buffer of ours,
//   made by a worker thread; until then, and whenever anything is in doubt, the game's own indices are drawn as before. The copy is dropped as soon as the game's
//   indices may have changed: the CPU wrote their pages (nvn_dirty), the GPU wrote there (a copy, fill or update: io_gpu_write), or a content check every IO_RECHECK
//   presents finds other bytes (anything else). Only draws whose result does not depend on the order of their triangles use it: no blending, no logic op, no
//   stencil writes, no transform feedback. (Depth ties between overlapping triangles of one mesh could resolve the other way; golden-frame checks show none.)
// Off where the CPU write tracking is off (DM_NO_DIRTY, the Android emulator). DM_VK_IDX_OPT_NOW=1 (a test switch, the golden player never presents): made at
//   once on the recording thread. "[idxopt]" line every 300 presents.
#include "../../third_party/meshoptimizer/meshoptimizer.h"

enum { IO_N = 8192, IO_WATCH = 30, IO_RECHECK = 120, IO_PG = 16384, IO_MAXBYTES = 64 << 20 };
enum { IO_EMPTY, IO_WATCHING, IO_WORKING, IO_MADE, IO_LIVE, IO_NEVER };
typedef struct {
    uint64_t addr; uint32_t count; uint8_t itype, resets, stale; _Atomic uint8_t state;
    uint64_t hash, stamp, pgsum, seen, check_at;
    uint32_t *src, *opt;            // (the worker's input copy and output, both freed once the copy is in our buffer)
    VkBuffer buf; vmalloc_t a; uint32_t bytes;
} io_ent;
static io_ent g_io[IO_N];
static uint32_t g_io_pg[IO_PG];   // GPU writes per 64 KB page (hashed slot): an entry keeps their sum over its pages
static uint64_t g_io_bytes, g_io_binds, g_io_draws, g_io_drops, g_io_made, g_io_never, g_io_full;
static pthread_mutex_t g_io_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_io_cv = PTHREAD_COND_INITIALIZER;
static io_ent *g_io_q[1024]; static int g_io_qh, g_io_qt, g_io_thr;
static int io_on(void) {
    static int v = -1; if (v >= 0) return v;
    const char *e = getenv("DM_VK_IDX_OPT"); v = e && atoi(e) > 0;
    if (v && nvn_dirty_off()) { VLOG("index reordering: off (the CPU write tracking is off here, DM_NO_DIRTY / the emulator)"); v = 0; }
    if (v) VLOG("index reordering: triangle lists that stay the same are drawn with their triangles in vertex-cache order (DM_VK_IDX_OPT=1)");
    return v;
}
static int io_now(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_IDX_OPT_NOW"); v = e && atoi(e) > 0; } return v; }
static uint64_t io_hash(const void *p, size_t n) { const uint8_t *b = p; uint64_t h = 1469598103934665603ull; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h ^= w; h *= 1099511628211ull; h ^= h >> 29; }
    for (; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h; }
static uint32_t io_pgsum(uint64_t addr, uint64_t n) { uint32_t s = 0; for (uint64_t p = addr >> 16; p <= (addr + n - 1) >> 16; p++) s += g_io_pg[(p * 0x9E3779B97F4A7C15ull >> 40) % IO_PG]; return s; }
// a GPU write to the game's memory (wb_note's callers: buffer copies, fills, uniform updates, texture-to-buffer copies)
static void io_gpu_write(uint64_t addr, uint64_t n) {
    if (!n || !io_on()) return;
    uint64_t a = addr >> 16, b = (addr + n - 1) >> 16; if (b - a > IO_PG) b = a + IO_PG;
    for (uint64_t p = a; p <= b; p++) g_io_pg[(p * 0x9E3779B97F4A7C15ull >> 40) % IO_PG]++;
}
static int io_u64cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static int io_has_twins(const uint32_t *ix, uint32_t count) {   // two triangles over the same three vertices (a double-sided pair, a repeat): they meet at equal depth,
    // where the drawing order picks the pixel, so a mesh with any is left in its own order (a hash collision only leaves one more alone)
    uint32_t nt = count / 3; if (nt < 2) return 0;
    uint64_t *k = malloc((size_t)nt * 8); if (!k) return 1;
    for (uint32_t t = 0; t < nt; t++) { uint32_t a = ix[3 * t], b = ix[3 * t + 1], c = ix[3 * t + 2], s;
        if (a > b) { s = a; a = b; b = s; } if (b > c) { s = b; b = c; c = s; } if (a > b) { s = a; a = b; b = s; }
        uint64_t h = a * 0x9E3779B97F4A7C15ull; h ^= h >> 31; h += b; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 29; h += c; h *= 0x94D049BB133111EBull; k[t] = h ^ (h >> 32); }
    qsort(k, nt, 8, io_u64cmp); int tw = 0; for (uint32_t t = 1; t < nt && !tw; t++) tw = k[t] == k[t - 1];
    free(k); return tw;
}
static void io_make(io_ent *e) {   // (worker, or the recording thread with DM_VK_IDX_OPT_NOW): src -> opt
    uint32_t mx = 0; for (uint32_t i = 0; i < e->count; i++) if (e->src[i] > mx) mx = e->src[i];
    uint32_t *o = io_has_twins(e->src, e->count) ? NULL : malloc((size_t)e->count * 4);
    if (o && mx < 4000000u) meshopt_optimizeVertexCache(o, e->src, e->count, (size_t)mx + 1); else { free(o); o = NULL; }
    e->opt = o; atomic_store(&e->state, IO_MADE);
}
static void *io_worker(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&g_io_mu); while (g_io_qh == g_io_qt) pthread_cond_wait(&g_io_cv, &g_io_mu);
        io_ent *e = g_io_q[g_io_qh++ % 1024]; pthread_mutex_unlock(&g_io_mu);
        io_make(e);
    }
    return NULL;
}
static void io_drop(io_ent *e, uint64_t f) {   // the game's indices may have changed: our copy goes (after the GPU is done with it), watched again from now
    if (e->buf) { defer_add((dfr){ .kind = DF_BUFFER, .h.buf = e->buf, .a = e->a }); e->buf = VK_NULL_HANDLE; g_io_bytes -= e->bytes; e->bytes = 0; }
    if (atomic_load(&e->state) == IO_WORKING) { e->stale = 1; return; }   // (the worker's result is thrown away when it arrives)
    free(e->src); free(e->opt); e->src = e->opt = NULL; g_io_drops++;
    if (++e->resets > 3) { atomic_store(&e->state, IO_NEVER); g_io_never++; return; }   // (indices the game keeps rewriting: left alone)
    const void *m = (const void *)(uintptr_t)e->addr; size_t n = (size_t)e->count * (e->itype == 1 ? 2 : 4);
    e->hash = io_hash(m, n); e->stamp = nvn_dirty_now(); e->pgsum = io_pgsum(e->addr, n); e->seen = f; atomic_store(&e->state, IO_WATCHING);
}
// The draw's index buffer: ours (1, *b / *o set) or the game's (0)
static int io_get(const p_draw_idx *di, VkBuffer *b, VkDeviceSize *o) {
    uint64_t f = atomic_load(&g_present_n); g_io_draws++;
    { static uint64_t lf; if (f / 300 != lf / 300 || (io_now() && g_io_draws % 400 == 0)) { lf = f;
        VLOG("[idxopt] presents up to %llu: %llu draws, %llu with reordered indices; copies %llu made, %llu dropped, %llu left alone; %.1f MB%s", (unsigned long long)f,
             (unsigned long long)g_io_draws, (unsigned long long)g_io_binds, (unsigned long long)g_io_made, (unsigned long long)g_io_drops, (unsigned long long)g_io_never,
             g_io_bytes / 1048576.0, g_io_full ? " (full: no new copies)" : "");
        g_io_draws = g_io_binds = 0; } }
    if (di->itype != 1 && di->itype != 2) return 0;
    size_t isz = di->itype == 1 ? 2 : 4, n = (size_t)di->count * isz; const void *m = (const void *)(uintptr_t)di->ibuf;
    uint64_t k = (di->ibuf * 0x9E3779B97F4A7C15ull) ^ (uint64_t)di->count * 0x100000001b3ull ^ (uint64_t)di->itype;
    io_ent *e = NULL;
    for (int i = 0; i < 16; i++) { io_ent *c = &g_io[(k + (uint64_t)i) % IO_N];
        if (c->addr == di->ibuf && c->count == (uint32_t)di->count && c->itype == (uint8_t)di->itype && atomic_load(&c->state) != IO_EMPTY) { e = c; break; }
        if (atomic_load(&c->state) == IO_EMPTY) { e = c; break; } }
    if (!e) return 0;   // (the table's neighbourhood is full: drawn as before)
    if (atomic_load(&e->state) == IO_EMPTY) {
        if (!nvn_dirty_tracked(m, n)) return 0;   // (memory the tracking does not cover: no way to see it change)
        e->addr = di->ibuf; e->count = (uint32_t)di->count; e->itype = (uint8_t)di->itype; e->resets = 0; e->stale = 0; e->buf = VK_NULL_HANDLE; e->bytes = 0; e->src = e->opt = NULL;
        e->hash = io_hash(m, n); e->stamp = nvn_dirty_now(); e->pgsum = io_pgsum(di->ibuf, n); e->seen = f; atomic_store(&e->state, IO_WATCHING);
        if (!io_now()) return 0;
    }
    int st = atomic_load(&e->state);
    if (st == IO_NEVER) return 0;
    if (nvn_dirty_since(m, n, e->stamp) || io_pgsum(di->ibuf, n) != e->pgsum) { io_drop(e, f); return 0; }
    if (st == IO_WATCHING) {
        if (f - e->seen < IO_WATCH && !io_now()) return 0;
        uint64_t h = io_hash(m, n); if (h != e->hash) { e->hash = h; e->seen = f; e->stamp = nvn_dirty_now(); return 0; }
        if (g_io_bytes + n > IO_MAXBYTES) { g_io_full = 1; return 0; }
        e->src = malloc((size_t)e->count * 4); if (!e->src) return 0;
        for (uint32_t i = 0; i < e->count; i++) e->src[i] = isz == 2 ? ((const uint16_t *)m)[i] : ((const uint32_t *)m)[i];
        atomic_store(&e->state, IO_WORKING);
        if (io_now()) io_make(e);
        else { pthread_mutex_lock(&g_io_mu);
            if (!g_io_thr) { pthread_t t; if (!pthread_create(&t, NULL, io_worker, NULL)) { pthread_detach(t); g_io_thr = 1; } }
            if (g_io_thr && g_io_qt - g_io_qh < 1024) { g_io_q[g_io_qt++ % 1024] = e; pthread_cond_signal(&g_io_cv); pthread_mutex_unlock(&g_io_mu); return 0; }
            pthread_mutex_unlock(&g_io_mu); io_make(e); }
        st = atomic_load(&e->state);
    }
    if (st == IO_WORKING) return 0;
    if (st == IO_MADE) {
        if (e->stale || !e->opt) { int was = e->stale; e->stale = 0; free(e->src); free(e->opt); e->src = e->opt = NULL;
            if (was) { atomic_store(&e->state, IO_WATCHING); io_drop(e, f); } else { atomic_store(&e->state, IO_NEVER); g_io_never++; } return 0; }
        { static long lo = -2, hi; static unsigned long seq; if (lo == -2) { const char *b = getenv("DM_VK_IDX_OPT_BISECT"); lo = -1; if (b) sscanf(b, "%ld-%ld", &lo, &hi); }   // (test: only copies lo..hi-1)
          if (lo >= 0) { unsigned long s = seq++; if ((long)s < lo || (long)s >= hi) { free(e->src); free(e->opt); e->src = e->opt = NULL; atomic_store(&e->state, IO_NEVER); return 0; }
              if (hi - lo == 1) { VLOG("[idxopt] bisect: copy %lu = indices at %#llx, %u of them (%d-bit), base vertex %d", s, (unsigned long long)e->addr, e->count, isz * 8, di->base_vertex);
                  int st = S.attr[0].stream; VLOG("[idxopt] bisect: attribute 0 format %#x, stream %d, stride %u, depth test %d write %d func %d", S.attr[0].fmt, st,
                      st < S.nstream ? S.stream[st].stride : 0, S.ds.dt, S.ds.dw, S.ds.df); } } }
        void *map; e->buf = buf_make_c(n, &e->a, &map, VA_LONG); e->bytes = (uint32_t)n; g_io_bytes += n; g_io_made++;
        if (isz == 2) { uint16_t *d = map; for (uint32_t i = 0; i < e->count; i++) d[i] = (uint16_t)e->opt[i]; } else memcpy(map, e->opt, n);
        free(e->src); free(e->opt); e->src = e->opt = NULL;
        e->check_at = f + IO_RECHECK + (e->addr >> 8) % IO_RECHECK;   // (spread out: not every copy checked in the same frame)
        atomic_store(&e->state, IO_LIVE); st = IO_LIVE;
    }
    if (st != IO_LIVE) return 0;
    if (f >= e->check_at) { e->check_at = f + IO_RECHECK; if (io_hash(m, n) != e->hash) { io_drop(e, f); return 0; } }
    *b = e->buf; *o = 0; g_io_binds++;
    return 1;
}
// whether the draw's result is the same whatever order its triangles come in (the draw's own state: no blending, no logic op, no stencil writes)
static int io_order_free(void) {
    if (S.color.blend_en || S.color.logic_op != NVN_LOGIC_OP_COPY) return 0;
    // overlapping triangles resolve by depth only with a depth test that writes and orders (less / greater, or equal): without one the later triangle wins wherever two
    // overlap (Shield's trainer close-up: a roof edge changed, 6 pixels)
    if (!P.hd || !S.ds.dt || !S.ds.dw) return 0;
    { int c = S.ds.df ? S.ds.df - 1 : 7; if (c != VK_COMPARE_OP_LESS && c != VK_COMPARE_OP_LESS_OR_EQUAL && c != VK_COMPARE_OP_GREATER && c != VK_COMPARE_OP_GREATER_OR_EQUAL) return 0; }
    if (P.hs && S.ds.st && (S.st_wmask[0] || S.st_wmask[1]) && (S.ds.fail_f != NVN_STENCIL_OP_KEEP || S.ds.zpass_f != NVN_STENCIL_OP_KEEP || S.ds.zfail_f != NVN_STENCIL_OP_KEEP ||
        S.ds.fail_b != NVN_STENCIL_OP_KEEP || S.ds.zpass_b != NVN_STENCIL_OP_KEEP || S.ds.zfail_b != NVN_STENCIL_OP_KEEP)) return 0;
    return 1;
}
