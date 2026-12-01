// The game renderer for Scarlet / Violet 4.0.0, round 3 (gr_api_pal_eng.c / eng2.c have rounds 1 and 2): the engine renderer's NVN state object caches
//   (main+0xb54a28 polygon, +0xb553f0 multisample, +0xb55d98 colour, +0xb56c7c depth-stencil, +0xb58538 channel mask) and the view constants upload main+0x2629848.
//   Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000: every number here is a MAIN offset), not the decompile; the words are the same
//   in Violet's main. Every NVN call is NVNCALL with the SDK direct table slot the game read through its GOT (main+0x46e1xxx).
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

#define U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define PX_V(obj, off, T) ((T)((*(void *const *const *)(void *)(obj))[(off) / 8]))
#define MAINP(off) ((void *)(g_gr_main + (off)))
typedef unsigned __int128 px_u128;
typedef struct { uint64_t a, b; } px_pair;   // a 16-byte value returned in x0 / x1

// ---------- helpers (copies: the other files' are static) ----------
#define PX_THREAD()  GR_FN(0x343c290, uint64_t (*)(void))()
#define PX_WAIT(e)   GR_FN(0x343e5d0, void (*)(void *))(e)
#define PX_SIGNAL(e) GR_FN(0x343e5e0, void (*)(void *))(e)
#define PX_ABORT()   GR_FN(0x343c640, void (*)(void))()
// the thread's allocator scope: the TLS slot main+0x4765a30 (made once under the guard main+0x4765a38); 16 allocators, the count at +0x80
static uint8_t *palx_tls(void) {
    uint8_t *guard = g_gr_main + 0x4765a38;
    if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int (*)(void *))(guard)) {
        GR_FN(0xf538c0, void (*)(void *, void *))(g_gr_main + 0x4765a30, g_gr_main + 0x27bf190);
        GR_FN(0x190, int (*)(void *, void *, void *))(*(void **)(g_gr_main + 0x46d3900), g_gr_main + 0x4765a30, g_gr_main + 0x4383000);
        GR_FN(0x343cf20, void (*)(void *))(guard);
    }
    return GR_FN(0x343da20, uint8_t *(*)(uint32_t))(U32(g_gr_main, 0x4765a30));
}
static void palx_push(uint8_t *t, void *a) { uint64_t n = U64(t, 0x80); if (n >= 16) PX_ABORT(); ((void **)t)[n] = a; U64(t, 0x80) = U64(t, 0x80) + 1; }
static void palx_pop(uint8_t *t) { U64(t, 0x80) = U64(t, 0x80) - 1; }
// the table's lock {owner thread; readers} (+0x40) with its LightEvent (+0x50): shared (readers + 1 while no other thread owns it) and alone (owner = this
//   thread when both are 0)
static void palx_shared_lock(px_u128 *lk, void *ev) {
    uint64_t me = PX_THREAD(); px_u128 cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) {
        uint64_t owner = (uint64_t)cur;
        if (owner && owner != me) { PX_WAIT(ev); cur = __atomic_load_n(lk, __ATOMIC_RELAXED); continue; }
        px_u128 want = ((px_u128)((uint64_t)(cur >> 64) + 1) << 64) | owner;
        if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
}
static void palx_shared_unlock(px_u128 *lk, void *ev) {
    px_u128 cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) { px_u128 want = ((px_u128)((uint64_t)(cur >> 64) - 1) << 64) | (uint64_t)cur; if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break; }
    PX_SIGNAL(ev);
}
static void palx_lock(px_u128 *lk, void *ev) {
    uint64_t me = PX_THREAD();
    for (;;) { px_u128 z = 0; if (__atomic_compare_exchange_n(lk, &z, (px_u128)me, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) return; PX_WAIT(ev); }
}
static void palx_unlock(px_u128 *lk, void *ev) {
    px_u128 cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) { px_u128 want = cur & ~(px_u128)~0ull; if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break; }
    PX_SIGNAL(ev);
}
static void palx_free(void *a, void *p, uint64_t size, uint64_t align) {
    if ((PX_V(a, 0xf8, uint32_t (*)(void *))(a) & 1) && I32(GR_FN(0xb4e600, uint8_t *(*)(void))(), 0x12c8) >= 1)
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
    else PX_V(a, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
}

// ---------- the state object caches: one skeleton (the five are the same compiled code but for the state's own calls) ----------
// T: a vector of owned states (+0 begin, +8 end, +0x10 capacity, +0x18 its allocator, +0x20 its maximum; 32-byte elements {state; allocator, size, alignment}),
//   +0x40 its lock. (T, &allocator, description) -> {1, index}. Under the shared lock the first state whose values equal the description's is taken. Else a new
//   state (size / alignment from the allocator's vt+0x10; in the allocator's scope: SetDefaults and its "set" flag byte) has the description's values set, and
//   under the lock alone is pushed (the type's emplace function, or inline for the depth-stencil one; past the capacity a new storage: elements moved backwards
//   in the vector allocator's scope, the old ones destroyed by the type's deleter, the old storage freed); its index is the last. What is left of the new holder
//   is released by the deleter
typedef struct {
    uint64_t size, align; uint32_t flag;
    uint64_t emplace, del;   // main offsets (emplace 0: inline)
    int (*match)(void *st, const uint8_t *d);
    void (*defaults)(void *st);
    void (*set)(void *st, const uint8_t *d);
} palx_kind;
static px_pair palx_state_cache(uint8_t *T, void *const *A, const uint8_t *d, const palx_kind *k) {
    px_u128 *lk = (px_u128 *)(void *)(T + 0x40); void *ev = T + 0x50;
    palx_shared_lock(lk, ev);
    int found = 0; uint64_t idx = 0;
    { uint32_t i = 0; for (uint8_t *e = PTR(T, 0), *end = PTR(T, 8); e != end; e += 0x20, i++) if (k->match(PTR(e, 0), d)) { found = 1; idx = i; break; } }
    palx_shared_unlock(lk, ev);
    if (found) return (px_pair){ 1, idx };
    void *a = *A; uint64_t U[4];
    uint8_t *st = PX_V(a, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a, k->size, k->align);
    if (!st) memset(U, 0, sizeof U);
    else {
        uint8_t *t = palx_tls(); palx_push(t, a);
        k->defaults(st); st[k->flag] = 1;
        U[0] = (uint64_t)(uintptr_t)st; U[1] = (uint64_t)(uintptr_t)a; U[2] = k->size; U[3] = k->align;
        palx_pop(t);
    }
    k->set(st, d);
    palx_lock(lk, ev);
    void (*del)(void *, void *) = GR_FN(k->del, void (*)(void *, void *));
    uint8_t *end = PTR(T, 8);
    if (end < PTR(T, 0x10)) {
        if (k->emplace) GR_FN(k->emplace, void (*)(uint8_t *, uint64_t *))(T, U);
        else {
            void *va = PTR(T, 0x18); uint8_t *t = palx_tls();
            if (t) palx_push(t, va);
            U64(end, 0) = U[0]; U[0] = 0; U64(end, 8) = U[1]; U64(end, 0x10) = U[2]; U64(end, 0x18) = U[3];
            if (t) palx_pop(t);
            PTR(T, 8) = end + 0x20;
        }
    } else {
        uint8_t *beg = PTR(T, 0); uint64_t sz = (uint64_t)((int64_t)(end - beg) >> 5), need = sz + 1;
        uint64_t ms = U64(T, 0x20) < 0x7fffffffffffffffull ? U64(T, 0x20) : 0x7fffffffffffffffull;
        if (ms < need) GR_FN(0x343ce90, void (*)(void *))(T);
        int64_t capb = PTR(T, 0x10) - beg; uint64_t capn = (uint64_t)(capb >> 5), dbl = (uint64_t)(capb >> 4);
        uint64_t nc = capn < (ms >> 1) ? (dbl < need ? need : dbl) : ms;
        uint8_t *nb = NULL;
        if (nc) { void *va = PTR(T, 0x18); nb = PX_V(va, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(va, nc << 5, 8);
                  if (!nb) { void *vb = PTR(T, 0x18); PX_V(vb, 0xe8, void (*)(void *))(vb); } }
        uint8_t *ins = nb + 32 * sz;
        { void *va = PTR(T, 0x18); uint8_t *t = palx_tls(); if (t) palx_push(t, va);
          uint64_t u0 = U[0]; U[0] = 0; U64(ins, 0x10) = U[2]; U64(ins, 0x18) = U[3]; U64(ins, 0) = u0; U64(ins, 8) = U[1];
          if (t) palx_pop(t); }
        uint8_t *ob = PTR(T, 0), *src = PTR(T, 8), *dst = ins;
        while (src != ob) {   // (moved from the end backwards: the source's state word cleared)
            void *va = PTR(T, 0x18); uint8_t *t = palx_tls(); if (t) palx_push(t, va);
            uint64_t w0 = U64(src, -0x20); U64(src, -0x20) = 0; U64(dst, -0x20) = w0;
            U64(dst, -0x10) = U64(src, -0x10); U64(dst, -8) = U64(src, -8); U64(dst, -0x18) = U64(src, -0x18);
            src -= 0x20; dst -= 0x20;
            if (t) palx_pop(t);
        }
        uint8_t *obeg = PTR(T, 0), *oend = PTR(T, 8), *ocap = PTR(T, 0x10);
        PTR(T, 0x10) = nb + 32 * nc; PTR(T, 0) = dst; PTR(T, 8) = ins + 0x20;
        for (uint8_t *p = oend; p != obeg; ) { p -= 0x20; void *x = PTR(p, 0); PTR(p, 0) = NULL; if (x) del(p + 8, x); }
        if (obeg) palx_free(PTR(T, 0x18), obeg, (uint64_t)(ocap - obeg), 8);
    }
    idx = (uint64_t)((int64_t)(PTR(T, 8) - PTR(T, 0)) >> 5) - 1;
    palx_unlock(lk, ev);
    void *left = (void *)(uintptr_t)U[0]; U[0] = 0;
    if (left) del(&U[1], left);
    return (px_pair){ 1, idx };
}
static int palx_b(uint32_t r) { return (r & 0xff) != 0; }   // an NVNboolean as the game compares it

// main+0xb54a28: polygon (8 bytes, alignment 4; set flag +5). Description {front face; cull face; mode (1 -> 0, 2 -> 1, else 2); offset enables}
static uint32_t palx_poly_mode(uint32_t m) { return m == 2 ? 1 : (uint32_t)(m != 1) << 1; }
static int palx_poly_match(void *st, const uint8_t *d) {
    if (I32(d, 4) != NVNCALL(0x475d438, nvnPolygonStateGetCullFace, int32_t (*)(void *))(st)) return 0;
    if (I32(d, 0) != NVNCALL(0x475d440, nvnPolygonStateGetFrontFace, int32_t (*)(void *))(st)) return 0;
    if ((int32_t)palx_poly_mode(U32(d, 8)) != NVNCALL(0x475d448, nvnPolygonStateGetPolygonMode, int32_t (*)(void *))(st)) return 0;
    return I32(d, 0xc) == NVNCALL(0x475d450, nvnPolygonStateGetPolygonOffsetEnables, int32_t (*)(void *))(st);
}
static void palx_poly_defaults(void *st) { NVNCALL(0x475d410, nvnPolygonStateSetDefaults, void (*)(void *))(st); }
static void palx_poly_set(void *st, const uint8_t *d) {
    NVNCALL(0x475d418, nvnPolygonStateSetCullFace, void (*)(void *, int32_t))(st, I32(d, 4));
    NVNCALL(0x475d420, nvnPolygonStateSetFrontFace, void (*)(void *, int32_t))(st, I32(d, 0));
    NVNCALL(0x475d428, nvnPolygonStateSetPolygonMode, void (*)(void *, int32_t))(st, (int32_t)palx_poly_mode(U32(d, 8)));
    NVNCALL(0x475d430, nvnPolygonStateSetPolygonOffsetEnables, void (*)(void *, int32_t))(st, I32(d, 0xc));
}
static const palx_kind k_poly = { 8, 4, 5, 0xb552f4, 0xb58184, palx_poly_match, palx_poly_defaults, palx_poly_set };
px_pair palx_polygon_state(uint8_t *T, void *const *A, const uint8_t *d) { return palx_state_cache(T, A, d, &k_poly); }

// main+0xb553f0: multisample (0x20 bytes, alignment 8; set flag +0x19). Description {enable; alpha to coverage; dither (bytes 0..2); samples +4; raster samples +8;
//   coverage modulation +0xc; coverage to colour +0x10 (byte), its output +0x14; sample locations +0x18, grid +0x19 (bytes)}: one with sample locations never matches
static int palx_ms_match(void *st, const uint8_t *d) {
    if (d[0x18]) return 0;
    if (d[0] != palx_b(NVNCALL(0x475d380, nvnMultisampleStateGetMultisampleEnable, uint32_t (*)(void *))(st))) return 0;
    if (d[1] != palx_b(NVNCALL(0x475d390, nvnMultisampleStateGetAlphaToCoverageEnable, uint32_t (*)(void *))(st))) return 0;
    if (d[2] != palx_b(NVNCALL(0x475d398, nvnMultisampleStateGetAlphaToCoverageDither, uint32_t (*)(void *))(st))) return 0;
    if (I32(d, 4) != NVNCALL(0x475d388, nvnMultisampleStateGetSamples, int32_t (*)(void *))(st)) return 0;
    if (I32(d, 8) != NVNCALL(0x475d3a8, nvnMultisampleStateGetRasterSamples, int32_t (*)(void *))(st)) return 0;
    if (I32(d, 0xc) != NVNCALL(0x475d3b8, nvnMultisampleStateGetCoverageModulationMode, int32_t (*)(void *))(st)) return 0;
    if (d[0x10] != palx_b(NVNCALL(0x475d3c8, nvnMultisampleStateGetCoverageToColorEnable, uint32_t (*)(void *))(st))) return 0;
    return I32(d, 0x14) == NVNCALL(0x475d3d8, nvnMultisampleStateGetCoverageToColorOutput, int32_t (*)(void *))(st);
}
static void palx_ms_defaults(void *st) { NVNCALL(0x475d358, nvnMultisampleStateSetDefaults, void (*)(void *))(st); }
static void palx_ms_set(void *st, const uint8_t *d) {
    NVNCALL(0x475d360, nvnMultisampleStateSetMultisampleEnable, void (*)(void *, uint32_t))(st, d[0]);
    NVNCALL(0x475d370, nvnMultisampleStateSetAlphaToCoverageEnable, void (*)(void *, uint32_t))(st, d[1]);
    NVNCALL(0x475d378, nvnMultisampleStateSetAlphaToCoverageDither, void (*)(void *, uint32_t))(st, d[2]);
    NVNCALL(0x475d368, nvnMultisampleStateSetSamples, void (*)(void *, int32_t))(st, I32(d, 4));
    NVNCALL(0x475d3a0, nvnMultisampleStateSetRasterSamples, void (*)(void *, int32_t))(st, I32(d, 8));
    NVNCALL(0x475d3b0, nvnMultisampleStateSetCoverageModulationMode, void (*)(void *, int32_t))(st, I32(d, 0xc));
    NVNCALL(0x475d3c0, nvnMultisampleStateSetCoverageToColorEnable, void (*)(void *, uint32_t))(st, d[0x10]);
    NVNCALL(0x475d3d0, nvnMultisampleStateSetCoverageToColorOutput, void (*)(void *, int32_t))(st, I32(d, 0x14));
    NVNCALL(0x475d3e0, nvnMultisampleStateSetSampleLocationsEnable, void (*)(void *, uint32_t))(st, d[0x18]);
    NVNCALL(0x475d3f8, nvnMultisampleStateSetSampleLocationsGridEnable, void (*)(void *, uint32_t))(st, d[0x19]);
}
static const palx_kind k_ms = { 0x20, 8, 0x19, 0xb577d4, 0xb57a1c, palx_ms_match, palx_ms_defaults, palx_ms_set };
px_pair palx_multisample_state(uint8_t *T, void *const *A, const uint8_t *d) { return palx_state_cache(T, A, d, &k_ms); }

// main+0xb55d98: colour (8 bytes, alignment 4; set flag +5). Description {blend enable 0..7 (bytes); alpha test +8; logic op +0xc}
static int palx_color_match(void *st, const uint8_t *d) {
    for (int i = 0; i < 8; i++) if (d[i] != palx_b(NVNCALL(0x475d328, nvnColorStateGetBlendEnable, uint32_t (*)(void *, int32_t))(st, i))) return 0;
    if (I32(d, 8) != NVNCALL(0x475d338, nvnColorStateGetAlphaTest, int32_t (*)(void *))(st)) return 0;
    return I32(d, 0xc) == NVNCALL(0x475d330, nvnColorStateGetLogicOp, int32_t (*)(void *))(st);
}
static void palx_color_defaults(void *st) { NVNCALL(0x475d308, nvnColorStateSetDefaults, void (*)(void *))(st); }
static void palx_color_set(void *st, const uint8_t *d) {
    for (int i = 0; i < 8; i++) NVNCALL(0x475d310, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, uint32_t))(st, i, d[i]);
    NVNCALL(0x475d318, nvnColorStateSetLogicOp, void (*)(void *, int32_t))(st, I32(d, 0xc));
    NVNCALL(0x475d320, nvnColorStateSetAlphaTest, void (*)(void *, int32_t))(st, I32(d, 8));
}
static const palx_kind k_color = { 8, 4, 5, 0xb56764, 0xb57dd0, palx_color_match, palx_color_defaults, palx_color_set };
px_pair palx_color_state(uint8_t *T, void *const *A, const uint8_t *d) { return palx_state_cache(T, A, d, &k_color); }

// main+0xb56c7c: depth-stencil (0x10 bytes, alignment 8; set flag +9; pushed inline). Description {depth test; depth write (bytes); depth func +4; stencil test
//   +8 (byte); front func +0xc, front ops +0x10..+0x18; back func +0x1c, back ops +0x20..+0x28}
static int palx_ds_match(void *st, const uint8_t *d) {
    if (d[0] != palx_b(NVNCALL(0x475d490, nvnDepthStencilStateGetDepthTestEnable, uint32_t (*)(void *))(st))) return 0;
    if (d[1] != palx_b(NVNCALL(0x475d498, nvnDepthStencilStateGetDepthWriteEnable, uint32_t (*)(void *))(st))) return 0;
    if (I32(d, 4) != NVNCALL(0x475d4a0, nvnDepthStencilStateGetDepthFunc, int32_t (*)(void *))(st)) return 0;
    if (d[8] != palx_b(NVNCALL(0x475d4a8, nvnDepthStencilStateGetStencilTestEnable, uint32_t (*)(void *))(st))) return 0;
    if (I32(d, 0xc) != NVNCALL(0x475d4b0, nvnDepthStencilStateGetStencilFunc, int32_t (*)(void *, int32_t))(st, 1)) return 0;
    if (I32(d, 0x1c) != NVNCALL(0x475d4b0, nvnDepthStencilStateGetStencilFunc, int32_t (*)(void *, int32_t))(st, 2)) return 0;
    for (int f = 1; f <= 2; f++) {
        int32_t o[3] = { 0, 0, 0 };
        NVNCALL(0x475d4b8, nvnDepthStencilStateGetStencilOp, void (*)(void *, int32_t, int32_t *, int32_t *, int32_t *))(st, f, &o[0], &o[1], &o[2]);
        const uint8_t *e = d + (f == 1 ? 0x10 : 0x20);
        if (I32(e, 0) != o[0] || I32(e, 4) != o[1] || I32(e, 8) != o[2]) return 0;
    }
    return 1;
}
static void palx_ds_defaults(void *st) { NVNCALL(0x475d458, nvnDepthStencilStateSetDefaults, void (*)(void *))(st); }
static void palx_ds_set(void *st, const uint8_t *d) {
    NVNCALL(0x475d460, nvnDepthStencilStateSetDepthTestEnable, void (*)(void *, uint32_t))(st, d[0]);
    NVNCALL(0x475d468, nvnDepthStencilStateSetDepthWriteEnable, void (*)(void *, uint32_t))(st, d[1]);
    NVNCALL(0x475d470, nvnDepthStencilStateSetDepthFunc, void (*)(void *, int32_t))(st, I32(d, 4));
    NVNCALL(0x475d478, nvnDepthStencilStateSetStencilTestEnable, void (*)(void *, uint32_t))(st, d[8]);
    void (*fn)(void *, int32_t, int32_t) = NVNCALL(0x475d480, nvnDepthStencilStateSetStencilFunc, void (*)(void *, int32_t, int32_t));
    void (*op)(void *, int32_t, int32_t, int32_t, int32_t) = NVNCALL(0x475d488, nvnDepthStencilStateSetStencilOp, void (*)(void *, int32_t, int32_t, int32_t, int32_t));
    fn(st, 1, I32(d, 0xc)); op(st, 1, I32(d, 0x10), I32(d, 0x14), I32(d, 0x18));
    fn(st, 2, I32(d, 0x1c)); op(st, 2, I32(d, 0x20), I32(d, 0x24), I32(d, 0x28));
}
static const palx_kind k_ds = { 0x10, 8, 9, 0, 0xb59688, palx_ds_match, palx_ds_defaults, palx_ds_set };
px_pair palx_depth_stencil_state(uint8_t *T, void *const *A, const uint8_t *d) { return palx_state_cache(T, A, d, &k_ds); }

// main+0xb58538: channel mask (8 bytes, alignment 4; set flag +5). Description: 8 targets x {r, g, b, a} (bytes)
static int palx_chmask_match(void *st, const uint8_t *d) {
    for (int i = 0; i < 8; i++) {
        uint8_t m[4] = { 0, 0, 0, 0 };
        NVNCALL(0x475d350, nvnChannelMaskStateGetChannelMask, void (*)(void *, int32_t, uint8_t *, uint8_t *, uint8_t *, uint8_t *))(st, i, &m[0], &m[1], &m[2], &m[3]);
        for (int c = 0; c < 4; c++) if (d[4 * i + c] != (m[c] != 0)) return 0;
    }
    return 1;
}
static void palx_chmask_defaults(void *st) { NVNCALL(0x475d340, nvnChannelMaskStateSetDefaults, void (*)(void *))(st); }
static void palx_chmask_set(void *st, const uint8_t *d) {
    for (int i = 0; i < 8; i++)
        NVNCALL(0x475d348, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, uint32_t, uint32_t, uint32_t, uint32_t))(st, i, d[4 * i], d[4 * i + 1], d[4 * i + 2], d[4 * i + 3]);
}
static const palx_kind k_chmask = { 8, 4, 5, 0xb59c58, 0xb59ea4, palx_chmask_match, palx_chmask_defaults, palx_chmask_set };
px_pair palx_channel_mask_state(uint8_t *T, void *const *A, const uint8_t *d) { return palx_state_cache(T, A, d, &k_chmask); }

// ---------- main+0x2629848: the view constants ----------
// (obj, w, h, d, points, M (v0..v3), N (v4..v7)): obj+0x38's buffer for the frame mapped (its entry taken as valid, as the game does): +0x00 M, +0x40 N,
//   +0x80 S x M with S the columns (100(w-1), 0, 0, 0), (0, 100(h-1), 0, 0), (0, 0, 100(d-1), 0), ((w-1)/2, (h-1)/2, (d-1)/2, 1) (each column a multiply then three
//   fused multiply-adds, as the game's NEON code), +0xc0 (w-1, h-1, d-1, 0) as floats, then from +0x100 the w x h x d points {x, y, z, 0} (16 bytes each, from
//   16-byte sources). The game's stack worker (main+0x2abed5c / +0x2abeedc / +0x2abeee0 / +0x2abeef4, its state the six pointers): its manager +0x2abeedc called
//   on the state at the end, its result returned
typedef float px_v4 __attribute__((vector_size(16)));
typedef struct { px_v4 c[4]; } px_m4;
static px_v4 palx_col(const px_v4 c[4], px_v4 b) {
    px_v4 v;
    for (int l = 0; l < 4; l++) {
        float x = c[0][l] * b[0];
        x = __builtin_fmaf(c[1][l], b[1], x); x = __builtin_fmaf(c[2][l], b[2], x); x = __builtin_fmaf(c[3][l], b[3], x);
        v[l] = x;
    }
    return v;
}
uint64_t palx_view_constants(const uint8_t *obj, uint32_t w, uint32_t h, uint32_t dd, const px_v4 *pts, px_m4 M, px_m4 N) {
    uint32_t vw = w, vh = h, vd = dd; const px_v4 *vp = pts; px_m4 m = M, n = N;
    uint64_t L[10] = { (uint64_t)(uintptr_t)MAINP(0x2abed5c), (uint64_t)(uintptr_t)MAINP(0x2abeedc), (uint64_t)(uintptr_t)MAINP(0x2abeee0), (uint64_t)(uintptr_t)MAINP(0x2abeef4),
                       (uint64_t)(uintptr_t)&m, (uint64_t)(uintptr_t)&n, (uint64_t)(uintptr_t)&vw, (uint64_t)(uintptr_t)&vh, (uint64_t)(uintptr_t)&vd, (uint64_t)(uintptr_t)&vp };
    const uint8_t *r = PTR(obj, 0x38);
    const uint8_t *e = GR_FN(0xbcbbb0, const uint8_t *(*)(uint64_t, const uint8_t *))(U64(PTR(r, 0x70), 0x110), r + 0x30);
    void *nb = PTR(PTR(e, 8), 0x20);
    if (!nb) GR_FN(0x343cf90, void (*)(const char *, const char *, const char *, int))((const char *)MAINP(0x3afe5ff), (const char *)MAINP(0x3b9a4a6), (const char *)MAINP(0x3b651f4), 0x31);
    px_v4 *p = NVNCALL(0x475ce48, nvnBufferMap, px_v4 *(*)(void *))(nb);
    for (int i = 0; i < 4; i++) p[i] = m.c[i];
    for (int i = 0; i < 4; i++) p[4 + i] = n.c[i];
    float s0 = (float)(uint32_t)(vw - 1), s1 = (float)(uint32_t)(vh - 1), s2 = (float)(uint32_t)(vd - 1);
    px_v4 S[4] = { { s0 * 100.0f, 0, 0, 0 }, { 0, s1 * 100.0f, 0, 0 }, { 0, 0, s2 * 100.0f, 0 }, { s0 * 0.5f, s1 * 0.5f, s2 * 0.5f, 1.0f } };
    px_v4 c2 = palx_col(S, m.c[2]), c0 = palx_col(S, m.c[0]), c1 = palx_col(S, m.c[1]), c3 = palx_col(S, m.c[3]);
    float *pf = (float *)p;
    pf[0x30] = s0; pf[0x31] = s1; pf[0x32] = s2;
    p[8] = c0; p[9] = c1; pf[0x33] = 0; p[10] = c2; p[11] = c3;
    for (uint64_t k = 0; k < (uint64_t)(uint32_t)(vh * vw * vd); k++) {
        px_v4 q = vp[k]; float *o = pf + 0x40 + 4 * k;
        o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; o[3] = 0;
    }
    uint64_t ret = (uint64_t)(uintptr_t)GR_FN(0xbcbbb0, const uint8_t *(*)(uint64_t, const uint8_t *))(U64(PTR(r, 0x70), 0x110), r + 0x30);
    uint64_t mgr = L[1];
    if (!mgr) return ret;
    L[0] = L[1] = L[2] = L[3] = 0;
    return ((uint64_t (*)(void *))(uintptr_t)mgr)(&L[4]);
}
