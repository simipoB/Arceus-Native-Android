// The game renderer for Scarlet / Violet 4.0.0, part four: the rest of nn::gfx 13.3.13's object functions (ShaderImpl::Initialize with its online-compile path) and
//   Game Freak's resource helpers outside the engine renderer, whose NVN calls are object functions or nvnBufferMap. Each NVN call through NVNCALL (DM_GR=2: the
//   host's NVN directly; else the game's own pointer / direct slot). Read from the instructions (capstone over main.bin; Ghidra scarlet_main.elf where address = main
//   + 0x100000); every address here is a MAIN offset, Violet's words are the same (checked: every function here, whole). Out-of-line game and libc++ helpers stay
//   GR_FN calls. Where a function keeps its locals in one stack frame that it hands to other functions, the frame is a byte array F with the game's offsets (SP(o)).
#include "gr.h"
#include <string.h>

#define U8(p, o) (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U16(p, o) (*(uint16_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define RO(off) ((const uint8_t *)(g_gr_main + (off)))
typedef void (*vp_t)(void *); typedef void (*vpi_t)(void *, int32_t);
static void *pali_memcpy(void *d, const void *s, int64_t n) { return GR_FN(0x343c210, void *(*)(void *, const void *, int64_t))(d, s, n); }   // (the game's memcpy)
static void *pali_malloc(uint64_t n) { return GR_FN(0x2b7d830, void *(*)(uint64_t))(n); }

// nn::gfx's pointer variables
enum {
    PI_PROG_INIT = 0x46ff8a0, PI_PROG_SET = 0x46ff8b8, PI_PROG_SET_EXT = 0x46ff8c0, PI_DEV_GET_INT = 0x46ff638,
    PI_PB_DEVICE = 0x46ff8d8, PI_PB_DEFAULTS = 0x46ff8e0, PI_PB_FLAGS = 0x46ff8f0, PI_PB_STORAGE = 0x46ff8e8, PI_POOL_INIT = 0x46ff918, PI_POOL_BUF_ADDR = 0x46ff948,
};

// ======================================================================= ShaderImpl::Initialize ===============================================================
// main+0xda1db8 ShaderImpl::Initialize(o, device object (*dev the NVNdevice), info {+0 flags (bit 0 separable / no fragment-count, bit 1 extended binaries), +1 code
//   type (0 binary, 2 source), +0x78 the reflection, stages through main+0x7f1b9c(info, stage 0..5)}): o+8 -> the NVNprogram at o+0x10 (initialised), o+1 the flags.
//   Binary: SetShaders with the stages' {data, control} (extended: SetShadersExt with 24-byte entries, the stages' optional parts copied into their memory first, and
//   o+0xd0 = info+0x78 with bit 1). Source (2): under the game's compile mutex (main+0x47006f8, made once behind its guard byte main+0x47006f0), GLSLC through its
//   interface (main+0x7f1b38: +0x10 init, +0x18 finalize, +0x20 compile, +0x28 version; main+0x7f2a68 / +0x7f29b4 load it), its version checked against
//   DeviceGetInteger 0x2f / 0x2e / 0x31 / 0x30, options set, the stages' sources as libc++ strings, compiled; the output (+0xc ok, +0xd error) copied (+0x44 bytes) into a
//   0x190-byte block at o+0xd8 (+0x110 the copy, +0x100 the pool memory, +0x108 its 4 KiB-aligned start, +0x118.. the {data address, control} per stage, +0x178 the count,
//   +0x180 the largest scratch need, +0x188 the reflection section), the code sections packed 256-aligned into a pool (flags 0x61) at the block's start, then SetShaders.
//   Returns 0, 1 (an unknown code type) or 3 (failure); on success o+4 = 0x20 with a compute stage else 0x1f unless flag bit 0, o+1 bit 2 cleared, o+0 = 1
#define SP(o) (F + (o))
typedef struct { uint8_t b[0x38]; } pali_ver_t;   // (GLSLC's version record, through X8: 20 bytes used)
uint32_t pali_shader_init(uint8_t *o, void *const *dev, const uint8_t *info) {
    uint8_t F[0x2c0] __attribute__((aligned(16)));
    memset(F, 0, sizeof F);
    typedef const uint8_t *(*stage_t)(const uint8_t *, int32_t);
    PTR(o, 8) = o + 0x10; U8(o, 1) = info[0];
    NVNCALL(PI_PROG_INIT, nvnProgramInitialize, uint32_t (*)(void *, void *))(o + 0x10, dev[0]);
    uint32_t ret;
    uint8_t mode = info[1];
    if (mode == 0) {
        if (!(info[0] & 2)) {
            int32_t n = 0;
            for (int32_t s = 0; s < 6; s++) { const uint8_t *r = GR_FN(0x7f1b9c, stage_t)(info, s); if (r) { memcpy(SP(0x120) + 16 * (uint64_t)(uint32_t)n, r, 16); n++; } }
            uint32_t ok = NVNCALL(PI_PROG_SET, nvnProgramSetShaders, uint32_t (*)(void *, int32_t, const void *))(PTR(o, 8), n, SP(0x120));
            if (!(ok & 0xff)) return 3;
            goto tail;
        }
        int32_t n = 0;
        for (int32_t s = 0; s < 6; s++) {
            const uint8_t *r = GR_FN(0x7f1b9c, stage_t)(info, s);
            if (!r) continue;
            uint8_t *e = SP(0x120) + (int64_t)n * 0x18;
            U64(e, 0) = U64(r, 0); U64(e, 8) = U64(r, 8); U64(e, 0x10) = U64(r, 0x30);
            const uint8_t *x = PTR(r, 0x20); n++;
            if (!x) continue;
            const uint8_t *h = PTR(x, 0); uint8_t *d = PTR(r, 8);
            pali_memcpy(d, h, (int64_t)I32(h, 0x14));
            if (PTR(x, 8)) pali_memcpy(d + (int64_t)I32(h, 0x14), PTR(x, 8), (int64_t)I32(h, 0x18));
            if (PTR(x, 0x20)) pali_memcpy(d + (int64_t)I32(h, 0x20), PTR(x, 0x20), (int64_t)I32(h, 0x1c));
            if (PTR(x, 0x10)) pali_memcpy(d + (int64_t)I32(h, 0x6f0), PTR(x, 0x10), (int64_t)I32(h, 0x6f4));
            if (PTR(x, 0x18)) pali_memcpy(d + (int64_t)I32(h, 0x7c8), PTR(x, 0x18), (int64_t)I32(h, 0x7cc));
            if (PTR(x, 0x28)) pali_memcpy(d + (int64_t)I32(h, 0x7e8), PTR(x, 0x28), (int64_t)I32(h, 0x7ec));
        }
        uint32_t ok = NVNCALL(PI_PROG_SET_EXT, nvnProgramSetShadersExt, uint32_t (*)(void *, int32_t, const void *))(PTR(o, 8), n, SP(0x120));
        if (!(ok & 0xff)) return 3;
        if (info[0] & 2) U64(o, 0xd0) = U64(info, 0x78);
        goto tail;
    }
    if (mode != 2) return 1;
    // the compile mutex, made once
    uint8_t *guard = (uint8_t *)(g_gr_main + 0x47006f0), *mtx = guard + 8;
    if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int32_t (*)(void *))(guard)) {
        GR_FN(0x343c300, void (*)(void *, int32_t, int32_t))(mtx, 0, 0);
        GR_FN(0x190, void (*)(void *, void *, void *))(*(void **)(void *)(g_gr_main + 0x46cc198), mtx, (void *)(g_gr_main + 0x4383000));
        GR_FN(0x343cf20, void (*)(void *))(guard);
    }
    GR_FN(0x343c340, void (*)(void *))(mtx);
    typedef uint8_t *(*iface_t)(void);
    uint32_t w22 = 3, w23 = 0;
    {
        uint8_t *I = GR_FN(0x7f1b38, iface_t)();
        if (!(GR_FN(0x7f2a68, uint32_t (*)(void *))(I) & 1)) { I = GR_FN(0x7f1b38, iface_t)(); GR_FN(0x7f29b4, void (*)(void *))(I); }
        I = GR_FN(0x7f1b38, iface_t)();
        pali_ver_t v = ((pali_ver_t (*)(void *))(void *)PTR(I, 0x28))(I);
        memcpy(SP(0x10), &v, sizeof v);
    }
    typedef void (*gi_t)(void *, int32_t, int32_t *);
    NVNCALL(PI_DEV_GET_INT, nvnDeviceGetInteger, gi_t)(dev[0], 0x2f, (int32_t *)SP(0xc));
    NVNCALL(PI_DEV_GET_INT, nvnDeviceGetInteger, gi_t)(dev[0], 0x2e, (int32_t *)SP(8));
    NVNCALL(PI_DEV_GET_INT, nvnDeviceGetInteger, gi_t)(dev[0], 0x31, (int32_t *)SP(4));
    NVNCALL(PI_DEV_GET_INT, nvnDeviceGetInteger, gi_t)(dev[0], 0x30, (int32_t *)SP(0));
    if (I32(F, 0x18) < I32(F, 0xc) || I32(F, 0x18) > I32(F, 8) || I32(F, 0x1c) < I32(F, 4) || I32(F, 0x1c) > I32(F, 0)) goto unlock;
    if (!(((uint32_t (*)(void *))(void *)PTR(GR_FN(0x7f1b38, iface_t)(), 0x10))(SP(0x120)) & 0xff)) goto unlock;
    if (I32(F, 0x1f8) != 1) goto unlock;
    {
        uint64_t x = (U64(F, 0x140) & ~0x1ffffull);
        x = (x & ~1ull) | (info[0] & 1); x |= 0x2214; U64(F, 0x140) = x;
        uint32_t r = GR_FN(0x7f2a80, uint32_t (*)(void))();
        x = U64(F, 0x140); x = (x & ~0x60000ull) | ((r & 1) ? 0x20000 : 0);
        U32(F, 0x150) = 0; U64(F, 0x178) = 0; memset(SP(0x100), 0, 0x20); U32(F, 0x180) = 0; U64(F, 0x138) = 0; U8(F, 0x1d8) = 0;
        U64(F, 0x140) = x; U64(F, 0x148) = 0; memset(SP(0x90), 0, 0x70);
        PTR(F, 0x1c8) = SP(0x60); PTR(F, 0x1d0) = SP(0x48);
    }
    for (int32_t s = 0; s < 6; s++) {   // the sources (libc++ strings at sp+0x90, 0x18 each), their data at sp+0x60, NVN stages (main+0x7f1398) at sp+0x48
        const uint8_t *r = GR_FN(0x7f1b9c, stage_t)(info, s);
        if (!r) continue;
        uint32_t k = U8(F, 0x1d8);
        GR_FN(0x343e5a0, void (*)(void *, const void *, uint64_t))(SP(0x90) + 0x18 * (uint64_t)k, PTR(r, 8), U32(r, 0));
        k = U8(F, 0x1d8); uint8_t *str = SP(0x90) + 0x18 * (uint64_t)k;
        ((uint64_t *)SP(0x60))[k] = (str[0] & 1) ? U64(str, 0x10) : (uint64_t)(uintptr_t)(str + 1);
        uint32_t st = GR_FN(0x7f1398, uint32_t (*)(int32_t))(s);
        k = U8(F, 0x1d8); ((uint32_t *)SP(0x48))[k] = st; U8(F, 0x1d8) = (uint8_t)(k + 1);
    }
    {
        uint32_t ok = ((uint32_t (*)(void *))(void *)PTR(GR_FN(0x7f1b38, iface_t)(), 0x20))(SP(0x120));
        w23 = 0; w22 = 3;
        if (!(ok & 0xff)) goto strings;
        uint8_t *R = PTR(F, 0x120), *res = PTR(R, 0);
        if (res[0xd]) goto strings;
        if (!res[0xc]) goto strings;
        uint8_t *blk = pali_malloc(0x190); PTR(o, 0xd8) = blk; U64(blk, 0x108) = 0; U64(blk, 0x110) = 0;
        uint8_t *out = PTR(R, 8);
        uint8_t *cp = pali_malloc(U32(out, 0x44)); PTR(blk, 0x110) = cp;
        if (!cp) goto strings;
        pali_memcpy(cp, out, U32(out, 0x44));
        int32_t ns = I32(cp, 0x4c);
        U32(blk, 0x178) = 0; memset(SP(0x258), 0, 0x60); U64(blk, 0x180) = 0;
        uint64_t *A = (uint64_t *)SP(0x288), *B = (uint64_t *)SP(0x258);   // (x29 - 0x38: sizes; x29 - 0x68: data)
        int32_t cnt = 0; uint64_t total = 0;
        if (ns >= 1) {
            for (int64_t i = 0; i < (int64_t)I32(cp, 0x4c); i++) {
                uint8_t *sec = cp + 0x90 * i; uint32_t t = U32(sec, 0x98);
                if (t == 3) { PTR(blk, 0x188) = sec + 0x90; continue; }
                if (t != 0) continue;
                uint32_t size = U32(sec, 0xc8); total += size; A[cnt] = size;
                uint8_t *base = cp + U32(sec, 0x94);
                B[cnt] = (uint64_t)(uintptr_t)(base + U32(sec, 0xc4));
                PTR(blk + 16 * (int64_t)cnt, 0x120) = base + U32(sec, 0xc0);
                cnt++; U32(blk, 0x178) = (uint32_t)cnt;
                uint64_t scr = U32(sec, 0xd0), cur = U64(blk, 0x180);
                cp = PTR(blk, 0x110);
                total = (total + 0xff) & ~0xffull;
                U64(blk, 0x180) = cur < scr ? scr : cur;
            }
        }
        uint64_t psz = (total + 0x13ff) & ~0xfffull;
        uint8_t *mem = pali_malloc(psz + 0x1000); PTR(blk, 0x100) = mem;
        if (!mem) { w23 = 0; w22 = 3; goto strings; }
        uint8_t *dst = (uint8_t *)(((uintptr_t)mem + 0xfff) & ~(uintptr_t)0xfff); PTR(blk, 0x108) = dst;
        if (cnt >= 1)
            for (int64_t k = 0; k < (int64_t)I32(blk, 0x178); k++) { uint64_t n = A[k]; pali_memcpy(dst, (const void *)(uintptr_t)B[k], (int64_t)n); dst = (uint8_t *)(((uintptr_t)dst + n + 0xff) & ~(uintptr_t)0xff); }
        uint8_t *pb = SP(0x218);   // (x29 - 0xa8: the NVNmemoryPoolBuilder)
        NVNCALL(PI_PB_DEVICE, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(pb, dev[0]);
        NVNCALL(PI_PB_DEFAULTS, nvnMemoryPoolBuilderSetDefaults, vp_t)(pb);
        NVNCALL(PI_PB_FLAGS, nvnMemoryPoolBuilderSetFlags, vpi_t)(pb, 0x61);
        NVNCALL(PI_PB_STORAGE, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(pb, PTR(blk, 0x108), psz);
        NVNCALL(PI_POOL_INIT, nvnMemoryPoolInitialize, uint32_t (*)(void *, const void *))(blk, pb);
        uint64_t ga = NVNCALL(PI_POOL_BUF_ADDR, nvnMemoryPoolGetBufferAddress, uint64_t (*)(void *))(blk);
        if (I32(blk, 0x178) >= 1) {
            uint64_t off = 0;
            for (int64_t k = 0; k < (int64_t)I32(blk, 0x178); k++) { U64(blk, 0x118 + 16 * k) = off + ga; off = ((off | 0xff) + A[k]) & ~0xffull; }
        }
        w22 = 0; w23 = 1;
    }
strings:
    for (int j = 5; j >= 0; j--) { uint8_t *str = SP(0x90) + 0x18 * j; if (str[0] & 1) GR_FN(0x177a200, void (*)(void *))(PTR(str, 0x10)); }
    ((void (*)(void *))(void *)PTR(GR_FN(0x7f1b38, iface_t)(), 0x18))(SP(0x120));
    if (w23) {
        uint8_t *blk = PTR(o, 0xd8);
        uint32_t ok = NVNCALL(PI_PROG_SET, nvnProgramSetShaders, uint32_t (*)(void *, int32_t, const void *))(PTR(o, 8), I32(blk, 0x178), blk + 0x118);
        w22 = (ok & 0xff) == 1 ? 0 : 3;
    }
unlock:
    GR_FN(0x343c360, void (*)(void *))(mtx);
    if (w22) return w22;
tail:
    if (!(info[0] & 1)) U32(o, 4) = GR_FN(0x7f1b9c, stage_t)(info, 5) ? 0x20 : 0x1f;
    U8(o, 1) &= 0xfb;
    ret = 0; U8(o, 0) = 1;
    return ret;
}
#undef SP

// ======================================================================= Game Freak's resource helpers ========================================================
// Game Freak's direct slots
enum {
    PIS_BUF_MAP = 0x475ce48, PIS_TIMESTAMP_NS = 0x475cac8, PIS_DEV_GET_INT = 0x475ca48, PIS_TPOOL_INIT = 0x475cd78, PIS_SPOOL_INIT = 0x475cdb8,
    PIS_VA_DEFAULTS = 0x475d4c0, PIS_VS_DEFAULTS = 0x475d4e8,
    PIS_SB_DEFAULTS = 0x475d158, PIS_SB_DEVICE = 0x475d150, PIS_SB_MINMAG = 0x475d160, PIS_SB_WRAP = 0x475d168, PIS_SB_LOD_CLAMP = 0x475d170, PIS_SB_LOD_BIAS = 0x475d178,
    PIS_SB_COMPARE = 0x475d180, PIS_SB_BORDER = 0x475d188, PIS_SB_ANISO = 0x475d1a0, PIS_SB_REDUCTION = 0x475d1a8, PIS_SB_LOD_SNAP = 0x475d1b0, PIS_SMP_INIT = 0x475d218,
    PIS_TEX_LEVELS = 0x475d0b0, PIS_TEX_SAMPLES = 0x475d0c0, PIS_TEX_TARGET = 0x475d090, PIS_TEX_FORMAT = 0x475d0b8, PIS_TEX_DSMODE = 0x475d0d0,
    PIS_TEX_STRIDE = 0x475d0d8, PIS_TEX_SWIZZLE = 0x475d0c8, PIS_TEX_FLAGS = 0x475d088,
};
typedef struct { uint64_t a, b, c, d; } pali_quad;   // (32-byte results through X8: an owner {object, allocator, size, alignment} or a block {pointer, owner, ...})

// The resource-reference buffer map Game Freak inlines everywhere: a reference r (+0x70 its owner, +0x30 its key) resolves through main+0xbcbbb0(*(owner + 0x110),
//   r + 0x30) to an entry {u8 valid; object}; a valid entry's object +0x20 is the NVNbuffer (none: the game's assert main+0x343cf90), mapped; NULL otherwise. The same
//   lookup again afterwards (pali_unmap) is what the game does when it is done
static uint8_t *pali_map(uint8_t *r) {
    const uint8_t *e = GR_FN(0xbcbbb0, const uint8_t *(*)(void *, void *))(PTR(PTR(r, 0x70), 0x110), r + 0x30);
    uint8_t *obj = PTR(e, 8);
    if (!e[0] || !obj) return NULL;
    void *nb = PTR(obj, 0x20);
    if (!nb) { GR_FN(0x343cf90, void (*)(const void *, const void *, const void *, int32_t))(RO(0x3afe5ff), RO(0x3b9a4a6), RO(0x3b651f4), 0x31); __builtin_unreachable(); }
    return NVNCALL(PIS_BUF_MAP, nvnBufferMap, uint8_t *(*)(void *))(nb);
}
static void *pali_unmap(uint8_t *r) { return GR_FN(0xbcbbb0, void *(*)(void *, void *))(PTR(PTR(r, 0x70), 0x110), r + 0x30); }
// a shared owner's release (count at +0x28: the last one calls its +0x10; already 0: the game's AbortImpl)
static void pali_release(uint8_t *x) {
    int32_t old = __atomic_fetch_sub((int32_t *)(void *)(x + 0x28), 1, __ATOMIC_ACQ_REL);
    if (old - 1 == 0) ((void (*)(void *))(*(void *const *const *)x)[2])(x);
    else if (old == 0) { GR_FN(0x343e5c0, void (*)(const void *, const void *, const void *, int32_t, const void *))(RO(0x3b62fd2), RO(0x3b4f8a8), RO(0x3af6f55), 0x58, RO(0x3b3adda)); __builtin_unreachable(); }
}
// the per-thread allocator stack's TLS slot (main+0x4765a30, made once behind its guard byte +0x4765a38: main+0xf538c0 with destructor main+0x27bf190, registered
//   with __cxa_atexit (main+0x190) through GOT main+0x46d3900)
static uint8_t *pali_alloc_stack(void) {
    uint8_t *g = (uint8_t *)(g_gr_main + 0x4765a38), *slot = (uint8_t *)(g_gr_main + 0x4765a30);
    if (!(__atomic_load_n(g, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int32_t (*)(void *))(g)) {
        GR_FN(0xf538c0, void (*)(void *, const void *))(slot, RO(0x27bf190));
        GR_FN(0x190, void (*)(void *, void *, void *))(*(void **)(void *)(g_gr_main + 0x46d3900), slot, (void *)(g_gr_main + 0x4383000));
        GR_FN(0x343cf20, void (*)(void *))(g);
    }
    return GR_FN(0x343da20, uint8_t *(*)(uint32_t))(U32(slot, 0));
}
// the current allocator as Game Freak inlines it: the top of the thread's allocator stack, else the thread's cached one (its TLS word at the static offset the game's
//   MOVZ / MOVK at main+0xb76a3c encode), else the default (main+0x4759430, set once from +0x4759418 behind guard +0x4759438), cached in that word
static void *pali_cur_alloc(void) {
    uint8_t *st = pali_alloc_stack();
    if (st) { uint64_t n = U64(st, 0x80); if (n && ((void **)st)[n - 1]) return ((void **)st)[n - 1]; }
    uint32_t hi = U32(g_gr_main, 0xb76a3c), lo = U32(g_gr_main, 0xb76a40);
    uint64_t off = ((uint64_t)((hi >> 5) & 0xffff) << (16 * ((hi >> 21) & 3))) | ((uint64_t)((lo >> 5) & 0xffff) << (16 * ((lo >> 21) & 3)));
    uint8_t *tp = (uint8_t *)__builtin_thread_pointer();
    void *a = *(void **)(tp + off);
    if (a) return a;
    uint8_t *g = (uint8_t *)(g_gr_main + 0x4759438);
    if (!(__atomic_load_n(g, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int32_t (*)(void *))(g)) {
        U64(g_gr_main, 0x4759430) = U64(g_gr_main, 0x4759418);
        GR_FN(0x343cf20, void (*)(void *))(g);
    }
    a = *(void **)(void *)(g_gr_main + 0x4759430);
    *(void **)(tp + off) = a;
    return a;
}
// main+0xb769fc / +0xb77208: a vector of NVNvertexAttribStates (4 bytes) / NVNvertexStreamStates (8 bytes) {begin, end, cap; +0x18 allocator, +0x20 max size, +0x28 0,
//   +0x30 0} sized to *count (growing by main+0xb7907c / +0xb79338, shrinking by moving the end), every element set to defaults; +0x39 = 1
static void pali_state_vector(uint8_t *o, const uint32_t *count, int stream) {
    U64(o, 8) = 0; U64(o, 0x10) = 0; U64(o, 0) = 0;
    void *a = pali_cur_alloc();
    U32(o, 0x30) = 0; PTR(o, 0x18) = a; U64(o, 0x20) = stream ? 0x1fffffffffffffffull : 0x3fffffffffffffffull; U64(o, 0x28) = 0;
    uint64_t n = *count, es = stream ? 8 : 4;
    uint64_t size = (uint64_t)((int64_t)(PTR(o, 8) - PTR(o, 0)) >> (stream ? 3 : 2));
    if (size < n) GR_FN(stream ? 0xb79338 : 0xb7907c, void (*)(uint8_t *, uint64_t))(o, n - size);
    else if (size > n) PTR(o, 8) = PTR(o, 0) + n * es;
    for (uint8_t *p = PTR(o, 0), *e = PTR(o, 8); p != e; p += es) {
        if (stream) NVNCALL(PIS_VS_DEFAULTS, nvnVertexStreamStateSetDefaults, vp_t)(p);
        else NVNCALL(PIS_VA_DEFAULTS, nvnVertexAttribStateSetDefaults, vp_t)(p);
    }
    U8(o, 0x39) = 1;
}
void pali_attrib_vector(uint8_t *o, void *unused, const uint32_t *count) { (void)unused; pali_state_vector(o, count, 0); }
void pali_stream_vector(uint8_t *o, void *unused, const uint32_t *count) { (void)unused; pali_state_vector(o, count, 1); }

// main+0xc07e98: a sampler object o {+0 the NVNsampler (0x40 bytes from the allocator's +0x10), +8 / +0x10 / +0x18 its deleter, +0x20 the description (0x45 bytes)}:
//   the allocator written at the stack's current top (not pushed: as the game does), the old sampler released (main+0x12ea610 on +8), nvnSamplerInitialize(the new
//   one, builder), the description copied
void pali_sampler_object_init(uint8_t *o, void *alloc, const void *builder, const void *desc) {
    uint8_t *s = ((uint8_t *(*)(void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[2])(alloc, 0x40, 8);
    void *da = alloc; uint64_t dsz = 0x40, dal = 8;
    if (s) {
        uint8_t *st = pali_alloc_stack(); uint64_t n = U64(st, 0x80);
        if (n >= 16) { GR_FN(0x343c640, void (*)(void))(); __builtin_unreachable(); }
        ((void **)st)[n] = alloc;
    } else { da = NULL; dsz = 0; dal = 0; }
    uint8_t *old = PTR(o, 0); PTR(o, 0) = s;
    if (old) { GR_FN(0x12ea610, void (*)(void *, void *))(o + 8, old); s = PTR(o, 0); }
    PTR(o, 8) = da; U64(o, 0x10) = dsz; U64(o, 0x18) = dal;
    NVNCALL(PIS_SMP_INIT, nvnSamplerInitialize, uint32_t (*)(void *, const void *))(s, builder);
    pali_memcpy(o + 0x20, desc, 0x45);
}
// main+0xc07cf8: a sampler from a description d (+0 / +4 / +8 min / mag / mip filters (1 point), +0xc reduction, +0x10 max anisotropy (1 when not above 0),
//   +0x14 / +0x18 LOD clamp, +0x1c LOD bias, +0x20 LOD snap, +0x24..+0x2c wrap, +0x30 border colour, +0x40 compare function, +0x44 compare enable) on ctx (+0 the
//   allocator, +0x10 the NVNdevice): the builder on the stack, the object from main+0x12e9970(allocator) (its owner through X8), then main+0xc07e98
pali_quad pali_sampler_make(uint8_t *ctx, const uint8_t *d) {
    uint64_t sb[8] __attribute__((aligned(16))); memset(sb, 0, sizeof sb);
    NVNCALL(PIS_SB_DEFAULTS, nvnSamplerBuilderSetDefaults, vp_t)(sb);
    NVNCALL(PIS_SB_DEVICE, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(sb, PTR(ctx, 0x10));
    int32_t mag = I32(d, 4), mip = I32(d, 8);
    int32_t a = mip == 1 ? 5 : 3, b = mip == 1 ? 4 : 2;
    NVNCALL(PIS_SB_MINMAG, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, int32_t, int32_t))(sb, I32(d, 0) == 1 ? a : b, mag == 1);
    NVNCALL(PIS_SB_WRAP, nvnSamplerBuilderSetWrapMode, void (*)(void *, int32_t, int32_t, int32_t))(sb, I32(d, 0x24), I32(d, 0x28), I32(d, 0x2c));
    NVNCALL(PIS_SB_LOD_CLAMP, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(sb, *(const float *)(d + 0x14), *(const float *)(d + 0x18));
    NVNCALL(PIS_SB_LOD_BIAS, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(sb, *(const float *)(d + 0x1c));
    NVNCALL(PIS_SB_COMPARE, nvnSamplerBuilderSetCompare, void (*)(void *, uint32_t, int32_t))(sb, d[0x44], I32(d, 0x40));
    NVNCALL(PIS_SB_BORDER, nvnSamplerBuilderSetBorderColor, void (*)(void *, const void *))(sb, d + 0x30);
    float an = *(const float *)(d + 0x10);
    NVNCALL(PIS_SB_ANISO, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(sb, an > 0.0f ? an : 1.0f);
    NVNCALL(PIS_SB_REDUCTION, nvnSamplerBuilderSetReductionFilter, vpi_t)(sb, I32(d, 0xc));
    NVNCALL(PIS_SB_LOD_SNAP, nvnSamplerBuilderSetLodSnap, void (*)(void *, float))(sb, *(const float *)(d + 0x20));
    pali_quad r = GR_FN(0x12e9970, pali_quad (*)(void *))(PTR(ctx, 0));
    if (r.a) GR_FN(0xc07e98, void (*)(void *, void *, const void *, const void *))((void *)(uintptr_t)r.a, PTR(ctx, 0), sb, d);
    return r;
}

// main+0xcd197c: the GPU timer readback of o (+0x90 its timer: +0 the device holder (its NVNdevice at +0x10), +0x10 the counter buffer reference): the mapped
//   counters (the reference resolved with *(owner + 0x110) - 2, as the game does) -> +0x18 the first value, +0x20 / +0x30 their times in ns (+0x28 the second value);
//   then o+0x130 = timer+0x30 - timer+0x20
void pali_gpu_timer_read(uint8_t *o) {
    uint8_t *t = PTR(o, 0x90), *r = PTR(t, 0x10); uint8_t *dh = PTR(t, 0);
    const uint8_t *e = GR_FN(0xbcbbb0, const uint8_t *(*)(void *, void *))(PTR(PTR(r, 0x70), 0x110) - 2, r + 0x30);
    uint8_t *obj = PTR(e, 8);
    if (e[0] && obj) {
        void *nb = PTR(obj, 0x20);
        if (!nb) { GR_FN(0x343cf90, void (*)(const void *, const void *, const void *, int32_t))(RO(0x3afe5ff), RO(0x3b9a4a6), RO(0x3b651f4), 0x31); __builtin_unreachable(); }
        uint8_t *p = NVNCALL(PIS_BUF_MAP, nvnBufferMap, uint8_t *(*)(void *))(nb);
        if (p) {
            U64(t, 0x18) = U64(p, 0);
            typedef uint64_t (*ts_t)(void *, const void *);
            U64(t, 0x20) = NVNCALL(PIS_TIMESTAMP_NS, nvnDeviceGetTimestampInNanoseconds, ts_t)(dh + 0x10, p);
            U64(t, 0x28) = U64(p, 0x10);
            U64(t, 0x30) = NVNCALL(PIS_TIMESTAMP_NS, nvnDeviceGetTimestampInNanoseconds, ts_t)(dh + 0x10, p + 0x10);
        }
    }
    t = PTR(o, 0x90);
    U64(o, 0x130) = U64(t, 0x30) - U64(t, 0x20);
}
// main+0xedfe2c / +0xee0a78: copy the mapped buffer of reference o into (*a)[+0x98 / +0xa0], *(a[1]) bytes; then the lookup again (returned, as the game's tail call)
static void *pali_copy_out(uint8_t *o, uint8_t *const *a, uint32_t off) {
    uint8_t *x = a[0]; const uint64_t *n = (const uint64_t *)a[1];
    uint8_t *p = pali_map(o);
    pali_memcpy(PTR(x, off), p, (int64_t)*n);
    return pali_unmap(o);
}
void *pali_copy_out_98(uint8_t *o, uint8_t *const *a) { return pali_copy_out(o, a, 0x98); }
void *pali_copy_out_a0(uint8_t *o, uint8_t *const *a) { return pali_copy_out(o, a, 0xa0); }
// main+0x183a4a8: main+0x183a580({x+0xa0, x+0x80, x+0x88 (32 bits), x+0x80 x 4}, the mapped buffer of reference o), x = *a; then the lookup again
void pali_fill_mapped(uint8_t *o, uint8_t *const *a) {
    uint8_t *p = pali_map(o); uint8_t *x = a[0];
    uint8_t L[0x18] __attribute__((aligned(8)));
    U64(L, 0) = U64(x, 0xa0); U32(L, 8) = U32(x, 0x80); U32(L, 0xc) = (uint32_t)U64(x, 0x88); U32(L, 0x10) = U32(x, 0x80) << 2;
    GR_FN(0x183a580, void (*)(void *, void *))(L, p);
    pali_unmap(o);
}
// main+0xd64be0: o+0x28 a pending count (atomic): when non-zero the mapped buffer of reference o+0x70 gets {count; then count x 16 bytes from o+0x30 at +0x10}, the
//   lookup again, the game's capture-holder clean-up (its +8 function main+0x2aaf814 on the captures {&count, o}), main+0xd65f54(*(o+0x68)+0xc8, count, 1, 1),
//   main+0xb4cf3c(o+0x68), o+0x28 = 0 (release)
void pali_flush_pending(uint8_t *o) {
    uint32_t cnt = __atomic_load_n((uint32_t *)(void *)(o + 0x28), __ATOMIC_ACQUIRE);
    if (!cnt) return;
    uint8_t *r = PTR(o, 0x70);
    uint8_t F[0x30] __attribute__((aligned(16)));
    PTR(F, 0) = (uint8_t *)RO(0x2aaf7ec); PTR(F, 8) = (uint8_t *)RO(0x2aaf814); PTR(F, 0x10) = (uint8_t *)RO(0x2aaf818); PTR(F, 0x18) = (uint8_t *)RO(0x2aaf824);
    PTR(F, 0x20) = (uint8_t *)&cnt; PTR(F, 0x28) = o;
    uint8_t *p = pali_map(r);
    *(uint32_t *)p = cnt;
    pali_memcpy(p + 0x10, PTR(o, 0x30), (int64_t)((uint64_t)*(const uint32_t *)PTR(F, 0x20) << 4));
    pali_unmap(r);
    void *fn = PTR(F, 8);
    if (fn) { memset(F, 0, 0x20); ((void (*)(void *))fn)(F + 0x20); }
    GR_FN(0xd65f54, void (*)(void *, uint32_t, int32_t, int32_t))(PTR(PTR(o, 0x68), 0xc8), __atomic_load_n((uint32_t *)(void *)(o + 0x28), __ATOMIC_ACQUIRE), 1, 1);
    GR_FN(0xb4cf3c, void (*)(void *))(PTR(o, 0x68));
    __atomic_store_n((uint32_t *)(void *)(o + 0x28), 0, __ATOMIC_RELEASE);
}
// main+0xe39328: for each 0x30-byte entry of *(o+0x10e8)+0x30.. whose +0x20 byte is set, 0x4000 bytes of the mapped buffer of reference (o+0x1078)[i] copied to
//   o+0x10b0 + i x 0x4000 (then the lookup again)
void pali_copy_pages(uint8_t *o) {
    uint8_t *h = *(uint8_t **)PTR(o, 0x10e8);
    if (PTR(h, 0x30) == PTR(h, 0x38)) return;
    for (uint64_t i = 0; ; ) {
        if (PTR(h, 0x30)[0x20 + 0x30 * i]) {
            uint8_t *r = ((uint8_t **)PTR(o, 0x1078))[i];
            uint8_t *p = pali_map(r);
            pali_memcpy(PTR(o, 0x10b0) + 0x4000 * i, p, 0x4000);
            pali_unmap(r);
        }
        h = *(uint8_t **)PTR(o, 0x10e8);
        i++;
        uint64_t n = (uint64_t)((int64_t)(PTR(h, 0x38) - PTR(h, 0x30)) >> 4) * 0xaaaaaaaaaaaaaaabull;
        if (!(i < n)) break;
    }
}
// main+0x2078018: o+0x80 x 16 bytes from o+0x88 into the mapped buffer of reference o; then the lookup again
void *pali_upload_16(uint8_t *o) {
    uint8_t *p = pali_map(o);
    pali_memcpy(p, PTR(o, 0x88), (int64_t)(U64(o, 0x80) << 4));
    return pali_unmap(o);
}
// main+0x2ab8f2c: (o, src, unused, s16 index[], s16 count): each of count 64-byte records from src into the mapped buffer of reference o+8 at index x 64 (negative
//   indices skipped); then the lookup again
void *pali_upload_indexed(uint8_t *o, const uint8_t *src, void *unused, const int16_t *idx, uint32_t count) {
    (void)unused; uint8_t *r = PTR(o, 8);
    uint8_t *p = pali_map(r);
    if ((int16_t)count >= 1)
        for (uint64_t k = count & 0xffff; k; k--, src += 0x40, idx++) { int16_t l = *idx; if (l >= 0) pali_memcpy(p + ((uint64_t)(uint16_t)l << 6), src, 0x40); }
    return pali_unmap(r);
}
// main+0x15875e8 / +0x158779c: a descriptor pool o for n (+ 0x1000 for textures) descriptors on ctx (+8 its memory source, +0x10 the NVNdevice): o+0x108 the reserved
//   count (query 0x11 / 0x12), the memory (descriptor size (0xf / 0x10) x count) from the source's +0x28 virtual (textures) / main+0x1587930(source, 0, size, descriptor
//   size) (samplers) as {+0x90 address; +0x98 its shared owner (the old one released), +0xa0 offset, +0xa8}; the NVN pool at o+0xb0 on the owner's +0x80 virtual's
//   memory pool; then the pool info (main+0x158773c / +0x1587960 on o+0x110)
static int32_t pali_get_int(void *dev, int32_t q) { int32_t v = 0; NVNCALL(PIS_DEV_GET_INT, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, q, &v); return v; }
void pali_texture_pool_init(uint8_t *o, uint8_t *ctx, int32_t n) {
    I32(o, 0x108) = pali_get_int(PTR(ctx, 0x10), 0x11);
    int32_t ds = pali_get_int(PTR(ctx, 0x10), 0xf);
    uint32_t cnt = (uint32_t)n + 0x1000;
    uint8_t *src = *(uint8_t **)PTR(ctx, 8);
    pali_quad m = ((pali_quad (*)(void *, uint32_t, int64_t))(*(void *const *const *)src)[5])(src, (uint32_t)ds * cnt, (int64_t)ds);
    uint8_t *old = PTR(o, 0x98); U64(o, 0x90) = m.a; U64(o, 0x98) = 0;
    if (old) pali_release(old);
    U64(o, 0x98) = m.b; U64(o, 0xa0) = m.c; U64(o, 0xa8) = m.d;
    uint8_t *own = PTR(o, 0x98); void *mp = own ? ((void *(*)(void *))(*(void *const *const *)own)[0x10])(own) : NULL;
    NVNCALL(PIS_TPOOL_INIT, nvnTexturePoolInitialize, uint32_t (*)(void *, void *, uint64_t, int32_t))(o + 0xb0, mp, U64(o, 0xa0), (int32_t)cnt);
    GR_FN(0x158773c, void (*)(void *, void *))(o + 0x110, o + 0xb0);
}
void pali_sampler_pool_init(uint8_t *o, uint8_t *ctx, int32_t n) {
    I32(o, 0x108) = pali_get_int(PTR(ctx, 0x10), 0x12);
    int32_t ds = pali_get_int(PTR(ctx, 0x10), 0x10);
    pali_quad m = GR_FN(0x1587930, pali_quad (*)(void *, int32_t, uint32_t, int64_t))(PTR(ctx, 8), 0, (uint32_t)ds * (uint32_t)n, (int64_t)ds);
    uint8_t *old = PTR(o, 0x98); U64(o, 0x90) = m.a; U64(o, 0x98) = 0;
    if (old) pali_release(old);
    U64(o, 0x98) = m.b; U64(o, 0xa0) = m.c; U64(o, 0xa8) = m.d;
    m.a = 0; m.b = 0; m.c = ~0ull; m.d = 0;
    GR_FN(0x15879bc, void (*)(void *))(&m);
    if (m.b) pali_release((uint8_t *)(uintptr_t)m.b);
    uint8_t *own = PTR(o, 0x98); void *mp = own ? ((void *(*)(void *))(*(void *const *const *)own)[0x10])(own) : NULL;
    NVNCALL(PIS_SPOOL_INIT, nvnSamplerPoolInitialize, uint32_t (*)(void *, void *, uint64_t, int32_t))(o + 0xb0, mp, U64(o, 0xa0), n);
    GR_FN(0x1587960, void (*)(void *, void *))(o + 0x110, o + 0xb0);
}
// main+0x15be980: a texture's description from its NVNtexture (o+0x40): out +0..+0x10 o+0x68..+0x78, +0x20 levels, +0x2c samples (main+0x15beaf0), +0x28 the
//   dimension (main+0x3c68640 for targets up to 10, else 2), +0x30 format, +0x44 depth-stencil mode, +0x18 stride (0: o+0x68 x main+0xb75660(format)), +0x34..+0x40
//   swizzle, +0x48 flags
void pali_texture_describe(uint8_t *o, uint8_t *out) {
    U64(out, 0) = U64(o, 0x68); U64(out, 8) = U64(o, 0x70); U64(out, 0x10) = U64(o, 0x78);
    typedef int32_t (*tq_t)(const void *);
    I32(out, 0x20) = NVNCALL(PIS_TEX_LEVELS, nvnTextureGetLevels, tq_t)(PTR(o, 0x40));
    int32_t s = NVNCALL(PIS_TEX_SAMPLES, nvnTextureGetSamples, tq_t)(PTR(o, 0x40));
    I32(out, 0x2c) = GR_FN(0x15beaf0, int32_t (*)(int32_t))(s);
    int32_t t = NVNCALL(PIS_TEX_TARGET, nvnTextureGetTarget, tq_t)(PTR(o, 0x40));
    I32(out, 0x28) = (uint32_t)t <= 0xa ? ((const int32_t *)RO(0x3c68640))[t] : 2;
    I32(out, 0x30) = NVNCALL(PIS_TEX_FORMAT, nvnTextureGetFormat, tq_t)(PTR(o, 0x40));
    I32(out, 0x44) = NVNCALL(PIS_TEX_DSMODE, nvnTextureGetDepthStencilMode, tq_t)(PTR(o, 0x40));
    uint64_t st = NVNCALL(PIS_TEX_STRIDE, nvnTextureGetStride, uint64_t (*)(const void *))(PTR(o, 0x40));
    U64(out, 0x18) = st;
    if (!st) { uint64_t w = U64(o, 0x68); uint32_t b = GR_FN(0xb75660, uint32_t (*)(int32_t))(I32(out, 0x30)); U64(out, 0x18) = w * b; }
    int32_t sw[4];
    NVNCALL(PIS_TEX_SWIZZLE, nvnTextureGetSwizzle, void (*)(const void *, int32_t *, int32_t *, int32_t *, int32_t *))(PTR(o, 0x40), &sw[0], &sw[1], &sw[2], &sw[3]);
    I32(out, 0x34) = sw[0]; I32(out, 0x38) = sw[1]; I32(out, 0x3c) = sw[2]; I32(out, 0x40) = sw[3];
    I32(out, 0x48) = NVNCALL(PIS_TEX_FLAGS, nvnTextureGetFlags, tq_t)(PTR(o, 0x40));
}

// main+0x107f060: a texture builder from Game Freak's description d (+0 / +8 / +0x10 width / height / depth (32 bits each), +0x18 stride, +0x20 levels, +0x28
//   dimension, +0x2c samples or array flag, +0x30 format, +0x34..+0x40 swizzle, +0x44 depth-stencil mode, +0x48 flags). The target by dimension (the game's jump table
//   main+0x3c68624: 0 -> 0, 1 -> 3, 2 -> 5 when +0x2c else 1, 3 -> 4 when +0x2c is 0 else 6, 4 -> 2, 5 -> 8, 6 -> 9, 7 -> 7, 8 -> 10, above -> 1); the size by dimension
//   (main+0x3c6862d: 0 1D, 1 / 5 / 6 / 7 2D, 2 2D then samples, 3 3D then samples, 4 3D); samples 2 / 4 / 8 / 16 for +0x2c = 1..4 (main+0x3c68635 / +0x3c68639)
enum { PIS_TB_FLAGS = 0x475ce98, PIS_TB_LEVELS = 0x475ced8, PIS_TB_FORMAT = 0x475cee0, PIS_TB_DSMODE = 0x475cef8, PIS_TB_STRIDE = 0x475cf30, PIS_TB_SWIZZLE = 0x475cef0,
       PIS_TB_TARGET = 0x475cea0, PIS_TB_SIZE2D = 0x475cec8, PIS_TB_SIZE3D = 0x475ced0, PIS_TB_SIZE1D = 0x475cec0, PIS_TB_SAMPLES = 0x475cee8,
       PIS_TB_DEFAULTS = 0x475ce90, PIS_TB_DEVICE = 0x475ce88, PIS_TB_ALIGN = 0x475cf08, PIS_TB_SIZE = 0x475cf00, PIS_TB_STORAGE = 0x475cf18,
       PIS_BB_DEFAULTS = 0x475ce00, PIS_BB_DEVICE = 0x475cdf8, PIS_BB_STORAGE = 0x475ce08 };
static void pali_tb_samples(void *b, int32_t s) {
    static const int32_t k[4] = { 2, 4, 8, 16 };
    if ((uint32_t)(s - 1) <= 3) NVNCALL(PIS_TB_SAMPLES, nvnTextureBuilderSetSamples, vpi_t)(b, k[s - 1]);
}
void pali_tex_builder(void *b, const uint8_t *d) {
    NVNCALL(PIS_TB_FLAGS, nvnTextureBuilderSetFlags, vpi_t)(b, I32(d, 0x48));
    NVNCALL(PIS_TB_LEVELS, nvnTextureBuilderSetLevels, vpi_t)(b, I32(d, 0x20));
    NVNCALL(PIS_TB_FORMAT, nvnTextureBuilderSetFormat, vpi_t)(b, I32(d, 0x30));
    NVNCALL(PIS_TB_DSMODE, nvnTextureBuilderSetDepthStencilMode, vpi_t)(b, I32(d, 0x44));
    NVNCALL(PIS_TB_STRIDE, nvnTextureBuilderSetStride, void (*)(void *, uint64_t))(b, U64(d, 0x18));
    NVNCALL(PIS_TB_SWIZZLE, nvnTextureBuilderSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(b, I32(d, 0x34), I32(d, 0x38), I32(d, 0x3c), I32(d, 0x40));
    int32_t dim = I32(d, 0x28), fl = I32(d, 0x2c), t;
    if (dim == 2) t = fl != 0 ? 5 : 1;
    else switch ((uint32_t)dim) {
        case 0: t = 0; break; case 1: t = 3; break; case 3: t = fl == 0 ? 4 : 6; break; case 4: t = 2; break;
        case 5: t = 8; break; case 6: t = 9; break; case 7: t = 7; break; case 8: t = 10; break; default: t = 1; break;
    }
    NVNCALL(PIS_TB_TARGET, nvnTextureBuilderSetTarget, vpi_t)(b, t);
    typedef void (*s1_t)(void *, int32_t); typedef void (*s2_t)(void *, int32_t, int32_t); typedef void (*s3_t)(void *, int32_t, int32_t, int32_t);
    dim = I32(d, 0x28);
    if (dim == 2) { NVNCALL(PIS_TB_SIZE2D, nvnTextureBuilderSetSize2D, s2_t)(b, I32(d, 0), I32(d, 8)); pali_tb_samples(b, I32(d, 0x2c)); return; }
    switch ((uint32_t)dim) {
        case 0: NVNCALL(PIS_TB_SIZE1D, nvnTextureBuilderSetSize1D, s1_t)(b, I32(d, 0)); return;
        case 1: case 5: case 6: case 7: NVNCALL(PIS_TB_SIZE2D, nvnTextureBuilderSetSize2D, s2_t)(b, I32(d, 0), I32(d, 8)); return;
        case 3: NVNCALL(PIS_TB_SIZE3D, nvnTextureBuilderSetSize3D, s3_t)(b, I32(d, 0), I32(d, 8), I32(d, 0x10)); pali_tb_samples(b, I32(d, 0x2c)); return;
        case 4: NVNCALL(PIS_TB_SIZE3D, nvnTextureBuilderSetSize3D, s3_t)(b, I32(d, 0), I32(d, 8), I32(d, 0x10)); return;
        default: return;
    }
}
// the memory block {address, shared owner, offset, ?} a memory source's +0x28 virtual gives (through X8), done with: the owner's +0x38 virtual on it, then the owner
//   released; the block reset to {0, 0, ~0, 0}
static void pali_mem_done(pali_quad *m) {
    if (!m->b) return;
    uint8_t *own = (uint8_t *)(uintptr_t)m->b;
    ((void (*)(void *, void *))(*(void *const *const *)own)[7])(own, m);
    uint8_t *old = (uint8_t *)(uintptr_t)m->b; m->a = 0; m->b = 0;
    if (old) pali_release(old);
    uint8_t *x = (uint8_t *)(uintptr_t)m->b; m->c = ~0ull; m->d = 0;
    if (x) pali_release(x);
}
static pali_quad pali_mem_get(uint8_t *ctx, uint32_t i, uint64_t size, uint64_t align) {
    if (i >= 4) { GR_FN(0x2616170, void (*)(void))(); __builtin_unreachable(); }
    uint8_t *src = ((uint8_t **)PTR(ctx, 8))[i];
    return ((pali_quad (*)(void *, uint64_t, uint64_t))(*(void *const *const *)src)[5])(src, size, align);
}
static void *pali_mem_pool(const pali_quad *m) { uint8_t *own = (uint8_t *)(uintptr_t)m->b; return own ? ((void *(*)(void *))(*(void *const *const *)own)[0x10])(own) : NULL; }
// main+0xc571f4: a buffer on ctx (+0 allocator, +8 the four memory sources, +0x10 the NVNdevice) from desc (+0 size, +8 alignment, +0xc format, +0x10 source): its
//   memory from the source, the builder's storage there, the object from main+0xc57400(allocator, block) (returned through X8), main+0xc57df4(it, allocator, builder),
//   for kinds 2 / 3 a texture view of it (main+0xc5833c(it, ctx, format, main+0xb75660(format), extra)); then the block done with
pali_quad pali_buffer_create(uint8_t *ctx, const uint8_t *desc, uint32_t kind, void *extra) {
    uint64_t bb[8] __attribute__((aligned(16))); memset(bb, 0, sizeof bb);
    NVNCALL(PIS_BB_DEFAULTS, nvnBufferBuilderSetDefaults, vp_t)(bb);
    NVNCALL(PIS_BB_DEVICE, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, PTR(ctx, 0x10));
    pali_quad m = pali_mem_get(ctx, U32(desc, 0x10), U64(desc, 0), U32(desc, 8));
    void *mp = pali_mem_pool(&m);
    NVNCALL(PIS_BB_STORAGE, nvnBufferBuilderSetStorage, void (*)(void *, void *, uint64_t, uint64_t))(bb, mp, m.c, U64(desc, 0));
    pali_quad r = GR_FN(0xc57400, pali_quad (*)(void *, pali_quad *))(PTR(ctx, 0), &m);
    GR_FN(0xc57df4, void (*)(void *, void *, void *))((void *)(uintptr_t)r.a, PTR(ctx, 0), bb);
    if ((kind & ~1u) == 2) {
        uint32_t f = U32(desc, 0xc);
        uint32_t bpp = GR_FN(0xb75660, uint32_t (*)(uint32_t))(f);
        GR_FN(0xc5833c, void (*)(void *, void *, uint64_t, uint32_t, void *))((void *)(uintptr_t)r.a, ctx, f, bpp, extra);
    }
    pali_mem_done(&m);
    return r;
}
// main+0x107ee18: a texture on ctx from Game Freak's description d (main+0x107f060; +0x24 alignment or 0 for the builder's, +0x48 flags (0x50: also main+0x107f914
//   on it), +0x4c source): the memory from the source for the builder's storage size, the object from main+0xc57400 (returned through X8), main+0x107f334(it,
//   allocator, builder, kind, 0); then the block done with
pali_quad pali_texture_create(uint8_t *ctx, const uint8_t *d, uint32_t kind) {
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PIS_TB_DEFAULTS, nvnTextureBuilderSetDefaults, vp_t)(tb);
    NVNCALL(PIS_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, PTR(ctx, 0x10));
    GR_FN(0x107f060, void (*)(void *, const uint8_t *))(tb, d);
    uint64_t al = U32(d, 0x24);
    if (!al) al = NVNCALL(PIS_TB_ALIGN, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(tb);
    uint32_t i = U32(d, 0x4c);
    uint64_t sz = NVNCALL(PIS_TB_SIZE, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(tb);
    pali_quad m = pali_mem_get(ctx, i, sz, al);
    void *mp = pali_mem_pool(&m);
    NVNCALL(PIS_TB_STORAGE, nvnTextureBuilderSetStorage, void (*)(void *, void *, uint64_t))(tb, mp, m.c);
    pali_quad r = GR_FN(0xc57400, pali_quad (*)(void *, pali_quad *))(PTR(ctx, 0), &m);
    GR_FN(0x107f334, void (*)(void *, void *, void *, uint32_t, void *))((void *)(uintptr_t)r.a, PTR(ctx, 0), tb, kind, NULL);
    if (d[0x48] & 0x50) GR_FN(0x107f914, void (*)(void *, void *))((void *)(uintptr_t)r.a, ctx);
    pali_mem_done(&m);
    return r;
}
