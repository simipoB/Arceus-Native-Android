// The game renderer for Scarlet / Violet 4.0.0, part five: Game Freak's resource objects outside the engine renderer (buffer / texture objects and their
//   deleters, the descriptor pools' registration caches, the vertex state caches, the memory pool allocator, the program deleter, the device's default sampler).
//   Each NVN call through NVNCALL with the SDK's direct slot (Game Freak's GOT main+0x46e1xxx points there). Read from the instructions (capstone over main.bin;
//   Ghidra scarlet_main.elf where address = main + 0x100000); every address is a MAIN offset, Violet's words are the same (checked: every function here, whole).
//   Out-of-line game and libc++ helpers stay GR_FN calls. The deferred-free scopes the game inlines (three calls of main+0xb4e600 and its depth counter +0x12c8 up,
//   then down with the flush when it reaches 0) are the game's own out-of-line copies main+0xb4e5a0 / +0xb4e70c (the same instructions; the scope record they
//   take is a local).
#include "gr.h"
#include <string.h>

#define U8(p, o) (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define RO(off) ((const uint8_t *)(g_gr_main + (off)))
#define VT(o, i) ((*(void *const *const *)(o))[(i)])
typedef void (*vp_t)(void *); typedef void (*vpi_t)(void *, int32_t);
typedef struct { uint64_t a, b, c, d; } palj_quad;   // (32-byte results through X8)
typedef struct { uint64_t a, b; } palj_pair;         // (X0, X1)

enum {
    PJ_BB_DEFAULTS = 0x475ce00, PJ_BB_DEVICE = 0x475cdf8, PJ_BB_STORAGE = 0x475ce08, PJ_BB_SIZE = 0x475ce28, PJ_BUF_INIT = 0x475ce30, PJ_BUF_FINI = 0x475ce40,
    PJ_TB_DEFAULTS = 0x475ce90, PJ_TB_DEVICE = 0x475ce88, PJ_TB_TARGET = 0x475cea0, PJ_TB_FORMAT = 0x475cee0, PJ_TB_WIDTH = 0x475cea8, PJ_TB_STORAGE = 0x475cf18,
    PJ_TB_ALIGN = 0x475cf08, PJ_TB_SIZE = 0x475cf00, PJ_TB_GET_W = 0x475cf60, PJ_TB_GET_H = 0x475cf68, PJ_TB_GET_D = 0x475cf70, PJ_TEX_INIT = 0x475d058,
    PJ_TEX_FINI = 0x475d068, PJ_TEX_STRIDE = 0x475d0d8, PJ_TEX_W = 0x475d098, PJ_TEX_H = 0x475d0a0, PJ_TEX_D = 0x475d0a8, PJ_TEX_STORAGE = 0x475d130,
    PJ_TPOOL_REG_TEX = 0x475cd90, PJ_TPOOL_REG_IMG = 0x475cd98, PJ_SPOOL_REG = 0x475cdd0, PJ_SMP_COMPARE = 0x475d280,
    PJ_PB_DEFAULTS = 0x475ccf0, PJ_PB_DEVICE = 0x475cce8, PJ_PB_FLAGS = 0x475cd00, PJ_PB_STORAGE = 0x475ccf8, PJ_POOL_INIT = 0x475cd28,
    PJ_DEV_GET_INT = 0x475ca48, PJ_PROG_FINI = 0x475ccb8,
    PJ_VA_GET_STREAM = 0x475d4e0, PJ_VA_GET_FORMAT = 0x475d4d8, PJ_VA_SET_FORMAT = 0x475d4c8, PJ_VA_SET_STREAM = 0x475d4d0,
    PJ_VS_GET_STRIDE = 0x475d500, PJ_VS_GET_DIVISOR = 0x475d508, PJ_VS_SET_STRIDE = 0x475d4f0, PJ_VS_SET_DIVISOR = 0x475d4f8,
};

// ---------- the game's helpers, as the game inlines them ----------
__attribute__((noreturn)) static void palj_abort(void) { GR_FN(0x343c640, void (*)(void))(); __builtin_unreachable(); }
__attribute__((noreturn)) static void palj_assert_shared(void) {
    GR_FN(0x343e5c0, void (*)(const void *, const void *, const void *, int32_t, const void *))(RO(0x3b62fd2), RO(0x3b4f8a8), RO(0x3af6f55), 0x58, RO(0x3b3adda));
    __builtin_unreachable();
}
static void palj_release(uint8_t *x) {   // a shared owner (count +0x28): the last one calls its +0x10; already 0: AbortImpl
    int32_t old = __atomic_fetch_sub((int32_t *)(void *)(x + 0x28), 1, __ATOMIC_ACQ_REL);
    if (old - 1 == 0) ((void (*)(void *))VT(x, 2))(x);
    else if (old == 0) palj_assert_shared();
}
static uint8_t *palj_alloc_stack(void) {   // the thread's allocator stack (TLS slot main+0x4765a30, made once behind guard +0x4765a38)
    uint8_t *g = (uint8_t *)(g_gr_main + 0x4765a38), *slot = (uint8_t *)(g_gr_main + 0x4765a30);
    if (!(__atomic_load_n(g, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int32_t (*)(void *))(g)) {
        GR_FN(0xf538c0, void (*)(void *, const void *))(slot, RO(0x27bf190));
        GR_FN(0x190, void (*)(void *, void *, void *))(*(void **)(void *)(g_gr_main + 0x46d3900), slot, (void *)(g_gr_main + 0x4383000));
        GR_FN(0x343cf20, void (*)(void *))(g);
    }
    return GR_FN(0x343da20, uint8_t *(*)(uint32_t))(U32(slot, 0));
}
static uint8_t *palj_push(void *a) { uint8_t *st = palj_alloc_stack(); uint64_t n = U64(st, 0x80); if (n >= 16) palj_abort(); ((void **)st)[n] = a; U64(st, 0x80) = U64(st, 0x80) + 1; return st; }
static void palj_pop(uint8_t *st) { U64(st, 0x80) = U64(st, 0x80) - 1; }
static void palj_top_set(void *a) { uint8_t *st = palj_alloc_stack(); uint64_t n = U64(st, 0x80); if (n >= 16) palj_abort(); ((void **)st)[n] = a; }   // (written, not pushed: as the game does)
static void palj_free(void *alloc, void *p, uint64_t size, uint64_t align) {   // the allocator's free: deferred (main+0xb48fe8) while its +0xf8 says so and a scope is open
    if ((((uint32_t (*)(void *))VT(alloc, 0xf8 / 8))(alloc) & 1) && *(const int32_t *)(GR_FN(0xb4e600, uint8_t *(*)(void))() + 0x12c8) >= 1) {
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    ((void (*)(void *, void *, uint64_t, uint64_t))VT(alloc, 3))(alloc, p, size, align);
}
static void palj_scope_begin(uint64_t *sc) { GR_FN(0xb4e5a0, void (*)(void *, void *))(sc, NULL); }
static void palj_scope_end(uint64_t *sc) { GR_FN(0xb4e70c, void (*)(void *))(sc); }
static void palj_free_scoped(void *alloc, void *p, uint64_t size, uint64_t align) { uint64_t sc[3]; palj_scope_begin(sc); palj_free(alloc, p, size, align); palj_scope_end(sc); }
// the {owner thread; readers} lock at b (waiters on b + 0x10), as the game's LDXP / LDAXP / STLXP loops
typedef unsigned __int128 palj_u128;
static void *palj_self(void) { return GR_FN(0x343c290, void *(*)(void))(); }
static palj_u128 palj_ld128(void *p) { palj_u128 e = 0; __atomic_compare_exchange_n((palj_u128 *)p, &e, e, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); return e; }
static void palj_rlock(uint8_t *b) {
    void *self = palj_self(); palj_u128 *p = (palj_u128 *)(void *)b; palj_u128 v = palj_ld128(p);
    for (;;) {
        uint64_t own = (uint64_t)v, n = (uint64_t)(v >> 64);
        if (own && own != (uint64_t)(uintptr_t)self) { GR_FN(0x343e5d0, vp_t)(b + 0x10); v = palj_ld128(p); continue; }
        if (__atomic_compare_exchange_n(p, &v, (palj_u128)own | ((palj_u128)(n + 1) << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
}
static void palj_runlock(uint8_t *b) {
    palj_u128 *p = (palj_u128 *)(void *)b; palj_u128 v = palj_ld128(p);
    for (;;) if (__atomic_compare_exchange_n(p, &v, (palj_u128)(uint64_t)v | ((palj_u128)((uint64_t)(v >> 64) - 1) << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    GR_FN(0x343e5e0, vp_t)(b + 0x10);
}
static void palj_xlock(uint8_t *b) {
    palj_u128 *p = (palj_u128 *)(void *)b; void *self = palj_self();
    for (;;) { palj_u128 z = 0; if (__atomic_compare_exchange_n(p, &z, (palj_u128)(uint64_t)(uintptr_t)self, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return; GR_FN(0x343e5d0, vp_t)(b + 0x10); }
}
static void palj_xunlock(uint8_t *b) {
    palj_u128 *p = (palj_u128 *)(void *)b; palj_u128 v = palj_ld128(p);
    for (;;) if (__atomic_compare_exchange_n(p, &v, (palj_u128)((uint64_t)(v >> 64)) << 64, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) break;
    GR_FN(0x343e5e0, vp_t)(b + 0x10);
}
// a memory block {address, shared owner, offset, ?}: the owner's +0x80 virtual's memory pool; done with: the owner's +0x38 virtual on it, the owner released, reset
static void *palj_block_pool(uint64_t owner) { uint8_t *o = (uint8_t *)(uintptr_t)owner; return o ? ((void *(*)(void *))VT(o, 0x10))(o) : NULL; }
static void palj_block_done(uint64_t *m) {
    if (!m[1]) return;
    uint8_t *own = (uint8_t *)(uintptr_t)m[1];
    ((void (*)(void *, void *))VT(own, 7))(own, m);
    uint8_t *old = (uint8_t *)(uintptr_t)m[1]; m[0] = 0; m[1] = 0;
    if (old) palj_release(old);
    uint8_t *x = (uint8_t *)(uintptr_t)m[1]; m[2] = ~0ull; m[3] = 0;
    if (x) palj_release(x);
}

// ======================================================================= GF's buffer / texture objects =======================================================
// An object o: +0 / +8 / +0x10 / +0x18 its memory block, +0x20 the NVNbuffer (+0x28 / +0x30 / +0x38 its deleter), +0x40 the NVNtexture (+0x48 / +0x50 / +0x58),
//   +0x60 extra, +0x68 / +0x70 / +0x78 width / height / depth, +0x80 the storage size, +0x88 / +0x8c descriptor IDs, +0x90 / +0x91 texture / image registered,
//   +0x92 owned
// main+0xc57df4: the buffer (0x30 bytes from the allocator) initialised from the builder: o+0x68 the builder's size, +0x70 = +0x78 = 1, +0x80 the size again
void palj_buffer_init(uint8_t *o, void *alloc, void *bb) {
    typedef uint64_t (*gs_t)(const void *);
    U64(o, 0x68) = NVNCALL(PJ_BB_SIZE, nvnBufferBuilderGetSize, gs_t)(bb); U64(o, 0x70) = 1; U64(o, 0x78) = 1;
    uint8_t *nb = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(alloc, 2))(alloc, 0x30, 8);
    void *da = alloc; uint64_t dsz = 0x30, dal = 8;
    if (nb) palj_top_set(alloc); else { da = NULL; dsz = 0; dal = 0; }
    uint8_t *old = PTR(o, 0x20); PTR(o, 0x20) = nb;
    if (old) palj_free_scoped(PTR(o, 0x28), old, U64(o, 0x30), U64(o, 0x38));
    PTR(o, 0x28) = da; U64(o, 0x30) = dsz; U64(o, 0x38) = dal;
    U64(o, 0x80) = NVNCALL(PJ_BB_SIZE, nvnBufferBuilderGetSize, gs_t)(bb);
    NVNCALL(PJ_BUF_INIT, nvnBufferInitialize, uint32_t (*)(void *, const void *))(PTR(o, 0x20), bb);
}
// main+0xc5833c: a buffer texture over the object's memory (o+0x68 divided by the element size bpp; target 10, format, width): the texture 0x80 bytes from
//   *ctx; +0x60 extra; +0x91 = 1
void palj_buffer_texture(uint8_t *o, uint8_t *ctx, uint64_t fmt, uint32_t bpp, void *extra) {
    U64(o, 0x68) = U64(o, 0x68) / (uint64_t)bpp;
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PJ_TB_DEFAULTS, nvnTextureBuilderSetDefaults, vp_t)(tb);
    NVNCALL(PJ_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, PTR(ctx, 0x10));
    NVNCALL(PJ_TB_TARGET, nvnTextureBuilderSetTarget, vpi_t)(tb, 0xa);
    NVNCALL(PJ_TB_FORMAT, nvnTextureBuilderSetFormat, vpi_t)(tb, (int32_t)fmt);
    NVNCALL(PJ_TB_WIDTH, nvnTextureBuilderSetWidth, vpi_t)(tb, I32(o, 0x68));
    NVNCALL(PJ_TB_STORAGE, nvnTextureBuilderSetStorage, void (*)(void *, void *, uint64_t))(tb, palj_block_pool(U64(o, 8)), U64(o, 0x10));
    void *alloc = PTR(ctx, 0);
    uint8_t *t = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(alloc, 2))(alloc, 0x80, 8);
    void *da = alloc; uint64_t dsz = 0x80, dal = 8;
    if (t) palj_top_set(alloc); else { da = NULL; dsz = 0; dal = 0; }
    uint8_t *old = PTR(o, 0x40); PTR(o, 0x40) = t;
    if (old) palj_free_scoped(PTR(o, 0x48), old, U64(o, 0x50), U64(o, 0x58));
    t = PTR(o, 0x40);
    PTR(o, 0x48) = da; U64(o, 0x50) = dsz; U64(o, 0x58) = dal; PTR(o, 0x60) = extra;
    NVNCALL(PJ_TEX_INIT, nvnTextureInitialize, uint32_t (*)(void *, const void *))(t, tb);
    U8(o, 0x91) = 1;
}
// main+0xc58900: the object's destructor: when owned (+0x92) TextureFinalize / BufferFinalize; texture and buffer freed by their deleters (not freed when not owned,
//   only forgotten); then its memory block done with
void palj_object_destroy(uint8_t *o) {
    if (U8(o, 0x92)) {
        if (PTR(o, 0x40)) NVNCALL(PJ_TEX_FINI, nvnTextureFinalize, vp_t)(PTR(o, 0x40));
        if (PTR(o, 0x20)) NVNCALL(PJ_BUF_FINI, nvnBufferFinalize, vp_t)(PTR(o, 0x20));
        uint8_t *t = PTR(o, 0x40); PTR(o, 0x40) = NULL;
        if (t) palj_free_scoped(PTR(o, 0x48), t, U64(o, 0x50), U64(o, 0x58));
    } else { PTR(o, 0x20) = NULL; PTR(o, 0x40) = NULL; }
    uint8_t *b = PTR(o, 0x20); PTR(o, 0x20) = NULL;
    if (b) palj_free_scoped(PTR(o, 0x28), b, U64(o, 0x30), U64(o, 0x38));
    palj_block_done((uint64_t *)(void *)o);
}
// main+0x107f334: the object's texture (0x80 bytes from alloc) from a texture builder: sizes from the builder (sign-extended), +0x60 extra, +0x80 the storage size;
//   kind 1 / 3: +0x90 = 1; kind 2 / 3: +0x91 = 1
void palj_texture_init(uint8_t *o, void *alloc, void *tb, uint32_t kind, void *extra) {
    typedef int32_t (*gi_t)(const void *);
    U64(o, 0x68) = (uint64_t)(int64_t)NVNCALL(PJ_TB_GET_W, nvnTextureBuilderGetWidth, gi_t)(tb);
    U64(o, 0x70) = (uint64_t)(int64_t)NVNCALL(PJ_TB_GET_H, nvnTextureBuilderGetHeight, gi_t)(tb);
    U64(o, 0x78) = (uint64_t)(int64_t)NVNCALL(PJ_TB_GET_D, nvnTextureBuilderGetDepth, gi_t)(tb);
    uint8_t *t = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(alloc, 2))(alloc, 0x80, 8);
    void *da = alloc; uint64_t dsz = 0x80, dal = 8;
    if (t) palj_top_set(alloc); else { da = NULL; dsz = 0; dal = 0; }
    uint8_t *old = PTR(o, 0x40); PTR(o, 0x40) = t;
    if (old) palj_free_scoped(PTR(o, 0x48), old, U64(o, 0x50), U64(o, 0x58));
    PTR(o, 0x48) = da; U64(o, 0x50) = dsz; U64(o, 0x58) = dal; PTR(o, 0x60) = extra;
    U64(o, 0x80) = NVNCALL(PJ_TB_SIZE, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(tb);
    NVNCALL(PJ_TEX_INIT, nvnTextureInitialize, uint32_t (*)(void *, const void *))(PTR(o, 0x40), tb);
    if ((kind & ~2u) == 1) U8(o, 0x90) = 1;
    if ((kind & ~1u) == 2) U8(o, 0x91) = 1;
}
// main+0x107f914: a buffer over the object's texture memory (stride x height x depth) on ctx (+0 allocator, +0x10 device): 0x30 bytes from the allocator
void palj_texture_buffer(uint8_t *o, uint8_t *ctx) {
    uint64_t bb[8] __attribute__((aligned(16))); memset(bb, 0, sizeof bb);
    NVNCALL(PJ_BB_DEFAULTS, nvnBufferBuilderSetDefaults, vp_t)(bb);
    NVNCALL(PJ_BB_DEVICE, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, PTR(ctx, 0x10));
    uint64_t st = NVNCALL(PJ_TEX_STRIDE, nvnTextureGetStride, uint64_t (*)(const void *))(PTR(o, 0x40));
    uint64_t size = U64(o, 0x70) * st * U64(o, 0x78);
    NVNCALL(PJ_BB_STORAGE, nvnBufferBuilderSetStorage, void (*)(void *, void *, uint64_t, uint64_t))(bb, palj_block_pool(U64(o, 8)), U64(o, 0x10), size);
    U64(o, 0x80) = size;
    void *alloc = PTR(ctx, 0);
    uint8_t *nb = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(alloc, 2))(alloc, 0x30, 8);
    void *da = alloc; uint64_t dsz = 0x30, dal = 8;
    if (nb) palj_top_set(alloc); else { da = NULL; dsz = 0; dal = 0; }
    uint8_t *old = PTR(o, 0x20); PTR(o, 0x20) = nb;
    if (old) palj_free_scoped(PTR(o, 0x28), old, U64(o, 0x30), U64(o, 0x38));
    nb = PTR(o, 0x20);
    PTR(o, 0x28) = da; U64(o, 0x30) = dsz; U64(o, 0x38) = dal;
    NVNCALL(PJ_BUF_INIT, nvnBufferInitialize, uint32_t (*)(void *, const void *))(nb, bb);
}
// main+0xdc1eb8: the object over an existing NVNtexture (not owned: +0x92 = 0): its sizes (sign-extended), the old texture freed, +0x60 extra, +0x80 the storage
//   size (32 bits, sign-extended, as the game reads it); kind flags as main+0x107f334. (main+0xdc1d4c, which makes the object and jumps here, makes no NVN call)
void palj_texture_wrap(uint8_t *o, void *tex, uint32_t kind, void *extra) {
    typedef int32_t (*gi_t)(const void *);
    U64(o, 0x68) = (uint64_t)(int64_t)NVNCALL(PJ_TEX_W, nvnTextureGetWidth, gi_t)(tex);
    U64(o, 0x70) = (uint64_t)(int64_t)NVNCALL(PJ_TEX_H, nvnTextureGetHeight, gi_t)(tex);
    int32_t d = NVNCALL(PJ_TEX_D, nvnTextureGetDepth, gi_t)(tex);
    uint8_t *old = PTR(o, 0x40);
    U64(o, 0x78) = (uint64_t)(int64_t)d; PTR(o, 0x40) = tex;
    if (old) palj_free_scoped(PTR(o, 0x48), old, U64(o, 0x50), U64(o, 0x58));
    PTR(o, 0x60) = extra; U8(o, 0x92) = 0;
    U64(o, 0x80) = (uint64_t)(int64_t)(int32_t)NVNCALL(PJ_TEX_STORAGE, nvnTextureGetStorageSize, uint64_t (*)(const void *))(tex);
    if ((kind & ~2u) == 1) U8(o, 0x90) = 1;
    if ((kind & ~1u) == 2) U8(o, 0x91) = 1;
}
// main+0x2ac72d8 / +0x2ac7530: as main+0xc571f4 / +0x107ee18 with the memory source's +0x30 virtual (an optional block {u8 has; block}; none: an empty result):
//   the object (main+0xc57400, through X8 into a local) moved to the result, the local destroyed (main+0x265320c), the block done with
typedef struct { uint8_t has, pad[7]; uint64_t m[4]; } palj_opt;
static palj_opt palj_opt_block(uint8_t *ctx, uint32_t i, uint64_t size, uint64_t align) {
    if (i >= 4) { GR_FN(0x2616170, void (*)(void))(); __builtin_unreachable(); }
    uint8_t *src = ((uint8_t **)PTR(ctx, 8))[i];
    return ((palj_opt (*)(void *, uint64_t, uint64_t))VT(src, 6))(src, size, align);
}
static palj_quad palj_opt_finish(palj_opt *ob, palj_quad *r) {
    palj_quad out = *r; r->a = 0;
    GR_FN(0x265320c, vp_t)(r);
    if (ob->has) { if (ob->m[1]) palj_block_done(ob->m); ob->has = 0; }
    return out;
}
palj_quad palj_buffer_create_opt(uint8_t *ctx, const uint8_t *desc, uint32_t kind, void *extra) {
    uint64_t bb[8] __attribute__((aligned(16))); memset(bb, 0, sizeof bb);
    NVNCALL(PJ_BB_DEFAULTS, nvnBufferBuilderSetDefaults, vp_t)(bb);
    NVNCALL(PJ_BB_DEVICE, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, PTR(ctx, 0x10));
    palj_opt ob = palj_opt_block(ctx, U32(desc, 0x10), U64(desc, 0), U32(desc, 8));
    if (!ob.has) return (palj_quad){ 0, 0, 0, 0 };
    NVNCALL(PJ_BB_STORAGE, nvnBufferBuilderSetStorage, void (*)(void *, void *, uint64_t, uint64_t))(bb, palj_block_pool(ob.m[1]), ob.m[2], U64(desc, 0));
    palj_quad r = GR_FN(0xc57400, palj_quad (*)(void *, void *))(PTR(ctx, 0), ob.m);
    GR_FN(0xc57df4, void (*)(void *, void *, void *))((void *)(uintptr_t)r.a, PTR(ctx, 0), bb);
    if ((kind & ~1u) == 2) {
        uint32_t f = U32(desc, 0xc); uint64_t obj = r.a;
        uint32_t bpp = GR_FN(0xb75660, uint32_t (*)(uint32_t))(f);
        GR_FN(0xc5833c, void (*)(void *, void *, uint64_t, uint32_t, void *))((void *)(uintptr_t)obj, ctx, f, bpp, extra);
    }
    return palj_opt_finish(&ob, &r);
}
palj_quad palj_texture_create_opt(uint8_t *ctx, const uint8_t *d, uint32_t kind) {
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PJ_TB_DEFAULTS, nvnTextureBuilderSetDefaults, vp_t)(tb);
    NVNCALL(PJ_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, PTR(ctx, 0x10));
    GR_FN(0x107f060, void (*)(void *, const uint8_t *))(tb, d);
    uint64_t al = U32(d, 0x24);
    if (!al) al = NVNCALL(PJ_TB_ALIGN, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(tb);
    uint32_t i = U32(d, 0x4c);
    uint64_t sz = NVNCALL(PJ_TB_SIZE, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(tb);
    palj_opt ob = palj_opt_block(ctx, i, sz, al);
    if (!ob.has) return (palj_quad){ 0, 0, 0, 0 };
    NVNCALL(PJ_TB_STORAGE, nvnTextureBuilderSetStorage, void (*)(void *, void *, uint64_t))(tb, palj_block_pool(ob.m[1]), ob.m[2]);
    palj_quad r = GR_FN(0xc57400, palj_quad (*)(void *, void *))(PTR(ctx, 0), ob.m);
    GR_FN(0x107f334, void (*)(void *, void *, void *, uint32_t, void *))((void *)(uintptr_t)r.a, PTR(ctx, 0), tb, kind, NULL);
    if (d[0x48] & 0x50) GR_FN(0x107f914, void (*)(void *, void *))((void *)(uintptr_t)r.a, ctx);
    return palj_opt_finish(&ob, &r);
}

// ======================================================================= descriptor pool registration ======================================================
// A pool P: +0 the last object, +8 its map (insert main+0xc575b4 / +0x12e9ac0 (P+8, P)), +0x38 its list, +0x70 the lock (waiters +0x80), +0xb0 the NVN pool,
//   +0xd0 / +0xd8 the free IDs (taken from the end), +0x108 the next ID
static uint32_t palj_take_id(uint8_t *P) {
    uint32_t *b = (uint32_t *)PTR(P, 0xd0), *e = (uint32_t *)PTR(P, 0xd8);
    if (b != e) { e--; PTR(P, 0xd8) = (uint8_t *)e; return *e; }
    uint32_t id = U32(P, 0x108); U32(P, 0x108) = id + 1; return id;
}
// the object (owner S from its creator) registered as texture (+0x90) and / or image (+0x91) with its NVNtexture +0x40 / view +0x60, IDs to +0x88 / +0x8c,
//   then put in P's map (an object it replaces destroyed: main+0xc58900 and its deleter, inside a deferred-free scope); returns {1, P+0}
static palj_pair palj_tex_register(uint8_t *P, palj_quad *S) {
    palj_xlock(P + 0x70);
    uint8_t *obj = (uint8_t *)(uintptr_t)S->a; void *tex = PTR(obj, 0x40), *view = PTR(obj, 0x60);
    typedef void (*reg_t)(void *, int32_t, const void *, const void *);
    if (U8(obj, 0x90)) { uint32_t id = palj_take_id(P); NVNCALL(PJ_TPOOL_REG_TEX, nvnTexturePoolRegisterTexture, reg_t)(P + 0xb0, (int32_t)id, tex, view); U32((uint8_t *)(uintptr_t)S->a, 0x88) = id; }
    if (U8(obj, 0x91)) { uint32_t id = palj_take_id(P); NVNCALL(PJ_TPOOL_REG_IMG, nvnTexturePoolRegisterImage, reg_t)(P + 0xb0, (int32_t)id, tex, view); U32((uint8_t *)(uintptr_t)S->a, 0x8c) = id; }
    PTR(P, 0) = obj;
    uint8_t *node = GR_FN(0xc575b4, uint8_t *(*)(void *, void *))(P + 8, P);
    uint64_t x = S->a; S->a = 0;
    uint8_t *old = PTR(node, 0); U64(node, 0) = x;
    if (old) {
        uint64_t sc[3]; palj_scope_begin(sc);
        GR_FN(0xc58900, vp_t)(old);
        palj_free(PTR(node, 8), old, U64(node, 0x10), U64(node, 0x18));
        palj_scope_end(sc);
    }
    U64(node, 8) = S->b; U64(node, 0x10) = S->c; U64(node, 0x18) = S->d;
    uint64_t r = U64(P, 0);
    palj_xunlock(P + 0x70);
    S->a = 0;
    return (palj_pair){ 1, r };
}
// main+0xc56874 / +0x107e498 / +0xdc13d4: an object from main+0xc571f4 / +0x107ee18 (ctx, desc, kind, extra) / main+0xdc1d4c (ctx, *texture, kind, extra) registered
palj_pair palj_register_buffer(uint8_t *P, void *ctx, void *desc, uint32_t kind, void *extra) {
    palj_quad S = GR_FN(0xc571f4, palj_quad (*)(void *, void *, uint32_t, void *))(ctx, desc, kind, extra);
    return palj_tex_register(P, &S);
}
palj_pair palj_register_texture(uint8_t *P, void *ctx, void *desc, uint32_t kind, void *extra) {
    palj_quad S = GR_FN(0x107ee18, palj_quad (*)(void *, void *, uint32_t, void *))(ctx, desc, kind, extra);
    return palj_tex_register(P, &S);
}
palj_pair palj_register_wrapped(uint8_t *P, void *ctx, void *const *texp, uint32_t kind, void *extra) {
    palj_quad S = GR_FN(0xdc1d4c, palj_quad (*)(void *, void *, uint32_t, void *))(ctx, *texp, kind, extra);
    return palj_tex_register(P, &S);
}
// main+0x2ac77b8 / +0x2ac7d10: the same from main+0x2ac72d8 / +0x2ac7530; no object: {0, ?} (the game returns whatever its caller left in X20 there: 0 here)
palj_pair palj_register_buffer_opt(uint8_t *P, void *ctx, void *desc, uint32_t kind, void *extra) {
    palj_quad S = GR_FN(0x2ac72d8, palj_quad (*)(void *, void *, uint32_t, void *))(ctx, desc, kind, extra);
    if (!S.a) return (palj_pair){ 0, 0 };
    return palj_tex_register(P, &S);
}
palj_pair palj_register_texture_opt(uint8_t *P, void *ctx, void *desc, uint32_t kind, void *extra) {
    palj_quad S = GR_FN(0x2ac7530, palj_quad (*)(void *, void *, uint32_t, void *))(ctx, desc, kind, extra);
    if (!S.a) return (palj_pair){ 0, 0 };
    return palj_tex_register(P, &S);
}
// the sampler object (owner S) registered in P (its NVNsampler at +0, its ID to +0x68), put in P's map (an object it replaces released: main+0x2653b38)
static palj_pair palj_smp_register(uint8_t *P, palj_quad *S) {
    palj_xlock(P + 0x70);
    void *smp = PTR((uint8_t *)(uintptr_t)S->a, 0);
    uint32_t id = palj_take_id(P);
    NVNCALL(PJ_SPOOL_REG, nvnSamplerPoolRegisterSampler, void (*)(void *, int32_t, const void *))(P + 0xb0, (int32_t)id, smp);
    uint8_t *obj = (uint8_t *)(uintptr_t)S->a;
    U32(obj, 0x68) = id; PTR(P, 0) = obj;
    uint8_t *node = GR_FN(0x12e9ac0, uint8_t *(*)(void *, void *))(P + 8, P);
    uint64_t x = S->a; S->a = 0;
    uint8_t *old = PTR(node, 0); U64(node, 0) = x;
    if (old) GR_FN(0x2653b38, void (*)(void *, void *))(node + 8, old);
    U64(node, 8) = S->b; U64(node, 0x10) = S->c; U64(node, 0x18) = S->d;
    uint64_t r = U64(P, 0);
    palj_xunlock(P + 0x70);
    return (palj_pair){ 1, r };
}
// main+0xc07784: a sampler for desc: an equal one in P's list (main+0xc07bc4) under the shared lock, else made by main+0xc07cf8(ctx, desc) and registered
palj_pair palj_sampler_get(uint8_t *P, void *ctx, const void *desc) {
    palj_rlock(P + 0x70);
    for (uint8_t *n = PTR(P, 0x38); n; n = PTR(n, 0))
        if (GR_FN(0xc07bc4, uint32_t (*)(void *, const void *))(PTR(n, 0x18), desc) & 1) { uint64_t r = U64(n, 0x10); palj_runlock(P + 0x70); return (palj_pair){ 1, r }; }
    palj_runlock(P + 0x70);
    palj_quad S = GR_FN(0xc07cf8, palj_quad (*)(void *, const void *))(ctx, desc);
    return palj_smp_register(P, &S);
}
// main+0x12e94e4: a sampler object for an existing NVNsampler (*smpp): an equal one (nvnSamplerCompare, unowned entries +0x6c = 0 with a sampler) in P's list,
//   else an object from main+0x12e9970(*ctx) holding it (its old one released: main+0x12ea610; +0x6c = 0) and registered
palj_pair palj_sampler_wrap(uint8_t *P, void *const *ctx, void *const *smpp) {
    palj_rlock(P + 0x70);
    for (uint8_t *n = PTR(P, 0x38); n; n = PTR(n, 0)) {
        uint8_t *e = PTR(n, 0x18);
        if (U8(e, 0x6c) || !PTR(e, 0)) continue;
        if (NVNCALL(PJ_SMP_COMPARE, nvnSamplerCompare, uint32_t (*)(const void *, const void *))(PTR(e, 0), *smpp) & 0xff) { uint64_t r = U64(n, 0x10); palj_runlock(P + 0x70); return (palj_pair){ 1, r }; }
    }
    palj_runlock(P + 0x70);
    void *smp = *smpp;
    palj_quad S = GR_FN(0x12e9970, palj_quad (*)(void *))(ctx[0]);
    uint8_t *obj = (uint8_t *)(uintptr_t)S.a; uint8_t *old = PTR(obj, 0); PTR(obj, 0) = smp;
    if (old) GR_FN(0x12ea610, void (*)(void *, void *))(obj + 8, old);
    U8(obj, 0x6c) = 0;
    return palj_smp_register(P, &S);
}

// ======================================================================= vertex state caches =======================================================================
// main+0xb7642c / +0xb76ba4: a cache T (+0 / +8 its 32-byte entries, each +0 a vector of NVNvertexAttribStates / StreamStates; +0x40 its lock, waiters +0x50) looked
//   up under the shared lock for n descriptions (attributes {u64 offset, u32 format, u32 stream} / streams {u64 stride, u32 divisor}, 16 bytes each): an entry of n
//   states equal one by one (stream index, then format and offset / stride, then divisor) gives {1, its index}; else a vector made (0x40 bytes from *ctx, on the
//   allocator stack: main+0xb769fc / +0xb77208(it, ctx, &n)), each state set (attributes with a format: SetFormat + SetStreamIndex; streams: SetStride +
//   SetDivisor), put in under the exclusive lock (main+0xb77408 / +0xb778e0(T, owner): its {X0, X1} returned), the owner's leftover released (main+0xb78cb0 /
//   +0xb788e4)
static palj_pair palj_state_cache(uint8_t *T, void *const *ctx, const uint8_t *d, uint32_t n, int stream) {
    palj_rlock(T + 0x40);
    uint8_t *b = PTR(T, 0), *e = PTR(T, 8); int found = 0; uint32_t idx = 0;
    for (uint32_t k = 0; b != e; b += 0x20, k++) {
        uint8_t *vec = PTR(b, 0); uint8_t *vb = PTR(vec, 0);
        if ((uint64_t)n != (uint64_t)((int64_t)(PTR(vec, 8) - vb) >> (stream ? 3 : 2))) continue;
        int ok = 1;
        for (uint32_t i = 0; i < n && ok; i++) {
            uint8_t *s = PTR(vec, 0) + (uint64_t)i * (stream ? 8 : 4); const uint8_t *di = d + 16 * (uint64_t)i;
            if (stream) {
                if (U64(di, 0) != NVNCALL(PJ_VS_GET_STRIDE, nvnVertexStreamStateGetStride, uint64_t (*)(const void *))(s)) { ok = 0; break; }
                if (U32(di, 8) != (uint32_t)NVNCALL(PJ_VS_GET_DIVISOR, nvnVertexStreamStateGetDivisor, int32_t (*)(const void *))(s)) ok = 0;
            } else {
                if (U32(di, 0xc) != (uint32_t)NVNCALL(PJ_VA_GET_STREAM, nvnVertexAttribStateGetStreamIndex, int32_t (*)(const void *))(s)) { ok = 0; break; }
                int32_t fmt = 0; int64_t off = 0;
                NVNCALL(PJ_VA_GET_FORMAT, nvnVertexAttribStateGetFormat, void (*)(const void *, int32_t *, int64_t *))(s, &fmt, &off);
                if (U32(di, 8) != (uint32_t)fmt || U64(di, 0) != (uint64_t)off) ok = 0;
            }
        }
        if (ok) { found = 1; idx = k; break; }
    }
    palj_runlock(T + 0x40);
    if (found) return (palj_pair){ 1, idx };
    void *a = ctx[0];
    uint8_t *v = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(a, 2))(a, 0x40, 8);
    uint8_t *st = palj_push(a);
    uint32_t cnt = n;
    GR_FN(stream ? 0xb77208 : 0xb769fc, void (*)(void *, void *const *, uint32_t *))(v, ctx, &cnt);
    uint64_t U[4] = { (uint64_t)(uintptr_t)v, (uint64_t)(uintptr_t)a, 0x40, 8 };
    palj_pop(st);
    uint8_t *p = PTR(v, 0); uint64_t bytes = (uint64_t)(PTR(v, 8) - p);
    for (uint64_t i = 0; i < bytes / (stream ? 8 : 4); i++, p += stream ? 8 : 4) {
        const uint8_t *di = d + 16 * i;
        if (stream) {
            NVNCALL(PJ_VS_SET_STRIDE, nvnVertexStreamStateSetStride, void (*)(void *, uint64_t))(p, U64(di, 0));
            NVNCALL(PJ_VS_SET_DIVISOR, nvnVertexStreamStateSetDivisor, vpi_t)(p, I32(di, 8));
        } else if (U32(di, 8)) {
            NVNCALL(PJ_VA_SET_FORMAT, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, uint64_t))(p, I32(di, 8), U64(di, 0));
            NVNCALL(PJ_VA_SET_STREAM, nvnVertexAttribStateSetStreamIndex, vpi_t)(p, I32(di, 0xc));
        }
    }
    palj_xlock(T + 0x40);
    palj_pair r = GR_FN(stream ? 0xb778e0 : 0xb77408, palj_pair (*)(void *, uint64_t *))(T, U);
    palj_xunlock(T + 0x40);
    uint64_t left = U[0]; U[0] = 0;
    if (left) GR_FN(stream ? 0xb788e4 : 0xb78cb0, void (*)(void *, uint64_t))(&U[1], left);
    return r;
}
palj_pair palj_attrib_cache(uint8_t *T, void *const *ctx, const uint8_t *attrs, uint32_t n) { return palj_state_cache(T, ctx, attrs, n, 0); }
palj_pair palj_stream_cache(uint8_t *T, void *const *ctx, const uint8_t *streams, uint32_t n) { return palj_state_cache(T, ctx, streams, n, 1); }

// ======================================================================= the rest =================================================================================
// main+0xea2ee8: a program's deleter (d: allocator, size, alignment): nvnProgramFinalize(+0) when +0x18, its +8 object's +0x20 virtual, freed; in a scope
void palj_program_delete(const uint64_t *d, uint8_t *p) {
    uint64_t sc[3]; palj_scope_begin(sc);
    if (U8(p, 0x18)) NVNCALL(PJ_PROG_FINI, nvnProgramFinalize, vp_t)(PTR(p, 0));
    uint8_t *x = PTR(p, 8);
    if (x) ((void (*)(void *))VT(x, 4))(x);
    palj_free((void *)(uintptr_t)d[0], p, d[1], d[2]);
    palj_scope_end(sc);
}
// main+0x1587e24: a memory pool allocator object (0x258 bytes from alloc, on the allocator stack; none: alloc's +0xe8 virtual then the game's assert): its vtables
//   (main+0x44dae00 first, then +0x44dacb0; the base's from GOT main+0x46d66f8), the current allocator, an event (main+0x343e6d0), two empty heaps (a local record
//   copied in and destroyed: main+0x1588374), lists; its memory (size & ~0xfff from *srcp's +0x10, alignment 0x1000; an old one freed) as an NVN pool (+0x158;
//   device *info, flags info+8), main+0x1588244(+0x40, size, 0); +0x18 = 0x80258, +8 alloc, +0x10 itself
uint8_t *palj_pool_allocator_create(void *alloc, void *const *srcp, const uint64_t *sizep, const uint8_t *info) {
    uint8_t *st = palj_push(alloc);
    uint8_t *o = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(alloc, 2))(alloc, 0x258, 8);
    if (!o) {
        ((void (*)(void *))VT(alloc, 0xe8 / 8))(alloc);
        GR_FN(0x343cf90, void (*)(const void *, const void *, const void *, int32_t))(RO(0x3b55cd8), RO(0x3b84380), RO(0x3b7ee59), 0x40); __builtin_unreachable();
    }
    void *src = srcp[0]; uint64_t size0 = *sizep;
    PTR(o, 0) = *(uint8_t **)(void *)(g_gr_main + 0x46d66f8) + 0x10;   // (the GOT entry's address + 0x10: a vtable's entries)
    U64(o, 0x10) = 0; U32(o, 0x18) = 0;
    uint8_t *s2 = palj_alloc_stack(); void *cur = NULL;
    if (s2) { uint64_t c = U64(s2, 0x80); if (c) cur = ((void **)s2)[c - 1]; }
    U32(o, 0x28) = 0; PTR(o, 0) = (uint8_t *)RO(0x44dae00); PTR(o, 8) = cur; PTR(o, 0x20) = (uint8_t *)RO(0x44daec8);
    PTR(o, 0x30) = (uint8_t *)RO(0x44daef8); U64(o, 0x38) = 0; U64(o, 0x40) = 0; U32(o, 0x54) = 1;
    GR_FN(0x343e6d0, void (*)(void *, int32_t, int32_t))(o + 0x48, 0, 1);
    uint8_t L[0x70] __attribute__((aligned(16))); memset(L, 0, sizeof L);
    U64(L, 0x20) = (uint64_t)(uintptr_t)src; U64(L, 0x28) = 0x38e38e38e38e38eull; U64(L, 0x50) = (uint64_t)(uintptr_t)src; U64(L, 0x58) = 0x38e38e38e38e38eull;
    U64(o, 0x58) = 0; U64(o, 0x60) = 0; U64(o, 0x68) = 0;
    memcpy(o + 0x70, L + 0x18, 0x28); memset(L, 0, 0x20); U64(o, 0x98) = 0;
    memcpy(o + 0xa0, L + 0x48, 0x28); memset(L + 0x40, 0, 0x10);
    GR_FN(0x1588374, vp_t)(L);
    U64(o, 0xd0) = 0; PTR(o, 0xd8) = o + 0xd8; U8(o, 0x130) = 0; PTR(o, 0xe0) = o + 0xd8; U64(o, 0xe8) = 0;
    PTR(o, 0x110) = o + 0x108; PTR(o, 0x118) = o + 0x108; PTR(o, 0) = (uint8_t *)RO(0x44dacb0);
    PTR(o, 0xf0) = o + 0xf0; PTR(o, 0xf8) = o + 0xf0; PTR(o, 0x20) = (uint8_t *)RO(0x44dad78); PTR(o, 0x30) = (uint8_t *)RO(0x44dada8);
    U64(o, 0x120) = 0; U64(o, 0x128) = 0; U64(o, 0x100) = 0; U64(o, 0x108) = 0; U64(o, 0x138) = 0; U64(o, 0x140) = 0; U64(o, 0x148) = 0; U64(o, 0x150) = 0;
    uint64_t pb[8] __attribute__((aligned(16))); memset(pb, 0, sizeof pb);
    NVNCALL(PJ_PB_DEFAULTS, nvnMemoryPoolBuilderSetDefaults, vp_t)(pb);
    NVNCALL(PJ_PB_DEVICE, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(pb, *(void *const *)info);
    NVNCALL(PJ_PB_FLAGS, nvnMemoryPoolBuilderSetFlags, vpi_t)(pb, I32(info, 8));
    uint64_t size = size0 & ~0xfffull;
    // the storage: the native renderer's own Vulkan memory where DM_NR_POOL_OWN=1 (gr.h gr_pool_own_alloc). Its only free is the destructor main+0x264c888, a host
    //   copy below (palj_pool_allocator_dtor): every entry of the object's three vtables reaches it (main+0x2ac6e90 / +0x2ac70d0 / +0x2ac70d8 / +0x2ac7124 /
    //   +0x2ac712c branch there, the only branches to it); none of the other virtuals reads +0x138..+0x150; the range allocator (+0x40) hands out offsets
    void *mem = gr_pool_own_alloc(size, "Paldea GF pool allocator");
    if (!mem) mem = ((void *(*)(void *, uint64_t, uint64_t))VT(src, 2))(src, size, 0x1000);
    uint8_t *old = PTR(o, 0x138); PTR(o, 0x138) = mem;
    if (old && !gr_pool_own_free(old)) palj_free(PTR(o, 0x140), old, U64(o, 0x148), U64(o, 0x150));
    PTR(o, 0x140) = src; U64(o, 0x148) = size; U64(o, 0x150) = 0x1000;
    NVNCALL(PJ_PB_STORAGE, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(pb, PTR(o, 0x138), size);
    NVNCALL(PJ_POOL_INIT, nvnMemoryPoolInitialize, uint32_t (*)(void *, const void *))(o + 0x158, pb);
    GR_FN(0x1588244, void (*)(void *, uint64_t, uint64_t))(o + 0x40, size, 0);
    U32(o, 0x18) = 0x80258; PTR(o, 8) = alloc; PTR(o, 0x10) = o;
    palj_pop(st);
    return o;
}
// main+0x264c888: the memory pool allocator object's destructor (read from the instructions): the final vtables (main+0x44dacb0, +0xc8 at +0x20, +0xf8 at +0x30);
//   nvnMemoryPoolFinalize(+0x158) (through GOT main+0x46e1968 -> the slot main+0x475cd38); the storage +0x138 taken (cleared) and freed with {+0x140 allocator,
//   +0x148 size, +0x150 align} (palj_free: the allocator's +0xf8 asks for deferral and a scope is open -> main+0xb48fe8, else its +0x18); the base vtables
//   (main+0x44dae00, +0xc8, +0xf8); tail call main+0x264c974(+0x40). A host copy only so storage from nr_pool_own_alloc goes back there, not to the allocator
uint64_t palj_pool_allocator_dtor(uint8_t *o) {
    const uint8_t *vt = RO(0x44dacb0); PTR(o, 0) = (uint8_t *)vt; PTR(o, 0x20) = (uint8_t *)vt + 0xc8; PTR(o, 0x30) = (uint8_t *)vt + 0xf8;
    NVNCALL(0x475cd38, nvnMemoryPoolFinalize, vp_t)(o + 0x158);
    uint8_t *p = PTR(o, 0x138); U64(o, 0x138) = 0;
    if (p && !gr_pool_own_free(p)) palj_free(PTR(o, 0x140), p, U64(o, 0x148), U64(o, 0x150));
    vt = RO(0x44dae00); PTR(o, 0) = (uint8_t *)vt; PTR(o, 0x20) = (uint8_t *)vt + 0xc8; PTR(o, 0x30) = (uint8_t *)vt + 0xf8;
    return GR_FN(0x264c974, uint64_t (*)(void *))(o + 0x40);
}
// main+0x1584fe4: the device's resource set-up on o (+8 its allocator, +0x10 the NVNdevice, +0x6098 the memory sources, +0x60a0..+0x6280 sixteen 0x20-byte pools,
//   +0x6160 the sampler pool): main+0x1587a5c(o, a), the pools through main+0x1585200 (their sixteen addresses, a capture of o+8), main+0x1585258(o, a), the
//   default sampler (point, LOD 0..1000, wrap 7, compare 8; main+0xc07784 on the sampler pool) -> +0x62a0 / +0x62a8; with a+0x18 a memory block of that size
//   (alignment: query 0x19) from the sources' +0x10 -> +0x62b0..+0x62c8 (the old owner released)
void palj_device_resources(uint8_t *o, uint8_t *a) {
    uint8_t F[0x100] __attribute__((aligned(16))); memset(F, 0, sizeof F);
    GR_FN(0x1587a5c, void (*)(void *, void *))(o, a);
    U64(F, 0xf8) = U64(o, 8);
    for (int i = 0; i < 16; i++) PTR(F, 0x78 + 8 * i) = o + 0x60a0 + 0x20 * i;
    PTR(F, 0x30) = F + 0xf8;
    GR_FN(0x1585200, void (*)(void *, void *))(F + 0x78, F + 0x30);
    GR_FN(0x1585258, void (*)(void *, void *))(o, a);
    U64(F, 0x30) = 0x100000001ull; U64(F, 0x38) = 0; U64(F, 0x40) = 0x3f800000ull; U64(F, 0x48) = 0x447a0000ull;
    U64(F, 0x50) = 0x700000000ull; U64(F, 0x58) = 0x700000007ull; U32(F, 0x70) = 8; U8(F, 0x74) = 0; U64(F, 0x60) = 0; U64(F, 0x68) = 0;
    U64(F, 8) = U64(o, 8); U64(F, 0x10) = U64(o, 0x6098); PTR(F, 0x18) = o + 0x10;
    palj_pair r = GR_FN(0xc07784, palj_pair (*)(void *, void *, void *))(PTR(o, 0x6160), F + 8, F + 0x30);
    U64(o, 0x62a0) = r.a; U64(o, 0x62a8) = r.b;
    if (!PTR(a, 0x18)) return;
    int32_t al = 0;
    NVNCALL(PJ_DEV_GET_INT, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(o + 0x10, 0x19, &al);
    uint8_t *src = PTR(PTR(o, 0x6098), 0x10);
    palj_quad m = ((palj_quad (*)(void *, uint64_t, int64_t))VT(src, 5))(src, U64(a, 0x18), (int64_t)al);
    U64(o, 0x62b0) = m.a;
    uint8_t *old = PTR(o, 0x62b8); U64(o, 0x62b8) = 0;
    if (old) palj_release(old);
    U64(o, 0x62b8) = m.b; U64(o, 0x62c0) = m.c; U64(o, 0x62c8) = m.d;
}
