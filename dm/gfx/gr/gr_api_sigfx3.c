// The game renderer for Sword / Shield 1.3.2, part 3: the last of the game's code that calls NVN itself, as host code (gr_api_sigfx.c / gr_api_sigfx2.c have
//   SiGfx, the rest of nn::gfx 7.3.2's NVN backend and gfl): nn::gfx's shader initialize with its online GLSLC compile path (main+0x18a3270), the nn / nns
//   helpers past the backend (main+0x18b0000..0x18f0000), and the few functions elsewhere (main+0x422a90.., +0x43b340.., +0x69d3c0..) that call NVN. Found by a
//   scan of all of main's code for loads of the NVN pointer variables' GOT entries outside hooked functions (the resolver main+0x189e990 only stores them).
//   Each does exactly what the game's did, read from the ARM64 instructions, with every NVN call made through NVNCALL_GOT (main+got: the GOT entry the game's
//   ADRP / LDR reads; DM_GR=2 the host's implementation, else the game's pointer).
//
// Sword: code below main+0x189c000 is the same words at the same offsets (SG_FN, shift 0); from main+0x189c000 on it is 0x90 earlier in Sword (GR_FN).
#include "gr.h"
#include "gr_cl.h"
#include <stdint.h>
#include <string.h>

#define AT(T, p, o) (*(T *)((uint8_t *)(p) + (o)))
#define VT(obj, off, type) ((type)(*(void *const *)(*(uint8_t *const *)(obj) + (off))))   // a virtual function: the object's vptr + off
#define SG_FN(off, type) ((type)(void *)(g_gr_main + (off)))                              // a function below main+0x189c000 (the same offset in Sword)
#define SIG3_STR(sh, sw) ((const char *)(g_gr_main + (g_gr_game == 2 ? (sw) : (sh))))     // a string of the game's (its address differs in Sword)
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);                                // (gr_rec.c: NULL unless this command buffer records into a gr list)


// ---------- nn::gfx 7.3.2 ShaderImpl<NvnApi>::Initialize (main+0x18a3270, 0x90 earlier in Sword) ----------
// The game's helpers it calls (all in the nn block, GR_FN; main+0x860 / +0xce0 / +0x1c0 are PLT stubs below it, the same in Sword):
#define SIG3A_STAGE_CODE(info, s) GR_FN(0x18a3120, uint8_t *(*)(const uint8_t *, int32_t))(info, s)   // the info's code for a stage (*(info + table 0x20888b0[s])), NULL: none
#define SIG3A_NVN_STAGE(s)        GR_FN(0x18a2340, int32_t (*)(int32_t))(s)                              // nn::gfx stage → NVN stage
#define SIG3A_GLSLC()             GR_FN(0x18a2b80, uint8_t *(*)(void))()                                 // the GLSLC interface (a table of functions, a guarded static)
#define SIG3A_MEMCPY(d, s, n)     GR_FN(0x18fde50, void *(*)(void *, const void *, uint64_t))(d, s, n)
#define SIG3A_STR_ASSIGN(str, p, n) GR_FN(0x18fed60, void *(*)(void *, const char *, uint64_t))(str, p, n)   // libc++ std::string::assign(const char *, size_t)
#define SIG3A_NEW(n)              SG_FN(0x860, void *(*)(uint64_t))(n)
#define SIG3A_DELETE(p)           SG_FN(0xce0, void (*)(void *))(p)
#define SIG3A_MUTEX               ((void *)(g_gr_main + 0x2984040))                                    // the GLSLC mutex (a function-local static; guard main+0x2984038)
typedef struct { uint8_t b[0x38]; } sig3a_version;                                                      // GLSLC GetVersion's result, returned through x8 (game: sp+0x10..0x48)
// a libc++ std::string's characters (short: bit 0 of byte 0 clear, data at +1; long: the pointer at +0x10)
static const char *sig3a_cstr(const uint8_t *s) { return (s[0] & 1) ? AT(const char *, s, 0x10) : (const char *)(s + 1); }
// the six std::strings at frame+0x90 (0x18 bytes each): the long ones' buffers freed, 5 down to 0, as the game's epilogue chain does
static void sig3a_strings_free(uint8_t *f) {
    for (int k = 5; k >= 0; k--) { uint8_t *s = f + 0x90 + 0x18 * k; if (s[0] & 1) SIG3A_DELETE(AT(void *, s, 0x10)); }
}

// main+0x18a3270: Initialize(device, info) → 0 success, 1 unsupported code type, 3 failure. this: +0 initialized, +1 flags (from info+0, bit 2 cleared on
//   success), +4 the stage bits (0x1f, 0x20 for a compute shader), +8 → +0x10 the NVNprogram, +0xd0 the ext control (info+0x78), +0xd8 the compiled-code object.
//   info: +0 flags (bit 0 separable / no stage bits, bit 1 SetShadersExt), +1 code type (0 binary, 2 source), per-stage code through main+0x18a3120.
//   Binary: the stages' NVNshaderData (16 bytes) → SetShaders; with bit 1, 0x18-byte entries {+0, +8, +0x30 of the stage's code} with the control's sections
//   copied into the code (memcpy by the offsets / sizes the control holds) → SetShadersExt. Source: GLSLC (under its mutex): its version checked against the
//   device's GLSLC binary version range (integers 0x2e..0x31), a compile object (frame+0x120) with the sources as std::strings, compiled; the output copied
//   into a 0x190-byte object (+0 its NVNmemoryPool, +0x100 the storage allocation, +0x108 the storage page, +0x110 the output copy, +0x118 + 16i the shader
//   data, +0x178 count, +0x180 the scratch size, +0x188 the reflection section) whose GPU code goes into a pool (flags 0x61) and SetShaders
int32_t sig3_nn_shader_init(uint8_t *o, const uint8_t *dev, const uint8_t *info) {
    __attribute__((aligned(16))) uint8_t f[0x2c0];   // (the game's frame: sp+0 .. sp+0x2c0, the same offsets)
    int32_t r;
    AT(uint8_t *, o, 8) = o + 0x10;
    o[1] = info[0];
    NVNCALL_GOT(0x2614c08, nvnProgramInitialize, uint8_t (*)(void *, void *))(o + 0x10, AT(void *, dev, 0));
    uint8_t type = info[1];
    if (type == 0) {
        if (!(info[0] & 2)) {
            int32_t n = 0;
            for (int32_t s = 0; s < 6; s++) { const uint8_t *p = SIG3A_STAGE_CODE(info, s); if (p) { memcpy(f + 0x120 + 16 * n, p, 16); n++; } }
            if (!(NVNCALL_GOT(0x2614c10, nvnProgramSetShaders, uint8_t (*)(void *, int32_t, const void *))(AT(void *, o, 8), n, f + 0x120) & 0xff)) return 3;
            goto done;
        }
        int32_t n = 0;
        for (int32_t s = 0; s < 6; s++) {
            const uint8_t *p = SIG3A_STAGE_CODE(info, s);
            if (!p) continue;
            uint8_t *e = f + 0x120 + (int64_t)n * 0x18;
            AT(uint64_t, e, 0) = AT(uint64_t, p, 0); AT(uint64_t, e, 8) = AT(uint64_t, p, 8); AT(uint64_t, e, 0x10) = AT(uint64_t, p, 0x30);
            const uint8_t *x = AT(const uint8_t *, p, 0x20);
            int32_t n1 = n + 1;
            if (x) {
                const uint8_t *c = AT(const uint8_t *, x, 0); uint8_t *d = AT(uint8_t *, p, 8);
                SIG3A_MEMCPY(d, c, (int64_t)AT(int32_t, c, 0x14));
                if (AT(void *, x, 8)) SIG3A_MEMCPY(d + (int64_t)AT(int32_t, c, 0x14), AT(void *, x, 8), (int64_t)AT(int32_t, c, 0x18));
                if (AT(void *, x, 0x20)) SIG3A_MEMCPY(d + (int64_t)AT(int32_t, c, 0x20), AT(void *, x, 0x20), (int64_t)AT(int32_t, c, 0x1c));
                if (AT(void *, x, 0x10)) SIG3A_MEMCPY(d + (int64_t)AT(int32_t, c, 0x6f0), AT(void *, x, 0x10), (int64_t)AT(int32_t, c, 0x6f4));
                if (AT(void *, x, 0x18)) SIG3A_MEMCPY(d + (int64_t)AT(int32_t, c, 0x7c8), AT(void *, x, 0x18), (int64_t)AT(int32_t, c, 0x7cc));
                if (AT(void *, x, 0x28)) SIG3A_MEMCPY(d + (int64_t)AT(int32_t, c, 0x7e8), AT(void *, x, 0x28), (int64_t)AT(int32_t, c, 0x7ec));
            }
            n = n1;
        }
        if (!(NVNCALL_GOT(0x2631590, nvnProgramSetShadersExt, uint8_t (*)(void *, int32_t, const void *))(AT(void *, o, 8), n, f + 0x120) & 0xff)) return 3;
        if (!(info[0] & 2)) goto done;
        AT(uint64_t, o, 0xd0) = AT(uint64_t, info, 0x78);
        if (!(info[0] & 1)) goto stages;
        goto ok;
    }
    if (type != 2) return 1;
    // ---- source: GLSLC, under its mutex (a function-local static: initialized once, destroyed at exit) ----
    {
        uint8_t *guard = g_gr_main + 0x2984038;
        if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x18fdc70, int (*)(void *))(guard)) {
            GR_FN(0x18fdda0, void (*)(void *, int, int))(SIG3A_MUTEX, 0, 0);
            SG_FN(0x1c0, int (*)(void *, void *, void *))(AT(void *, g_gr_main, 0x2615f18), SIG3A_MUTEX, g_gr_main + 0x24db000);   // __cxa_atexit(its destructor, mutex, __dso_handle)
            GR_FN(0x18fdc80, void (*)(void *))(guard);
        }
    }
    GR_FN(0x18fe030, void (*)(void *))(SIG3A_MUTEX);
    {
        uint8_t *g = SIG3A_GLSLC();
        if (!(GR_FN(0x18a5f40, uint32_t (*)(void *))(g) & 1)) { g = SIG3A_GLSLC(); GR_FN(0x18a5e70, uint32_t (*)(void *))(g); }   // (its functions looked up once)
        g = SIG3A_GLSLC();
        *(sig3a_version *)(f + 0x10) = ((sig3a_version (*)(void *))AT(void *, g, 0x28))(g);   // GetVersion
    }
    {
        void (*gi)(void *, int32_t, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *));
        gi(AT(void *, dev, 0), 0x2f, (int32_t *)(f + 0xc));
        gi(AT(void *, dev, 0), 0x2e, (int32_t *)(f + 8));
        gi(AT(void *, dev, 0), 0x31, (int32_t *)(f + 4));
        gi(AT(void *, dev, 0), 0x30, (int32_t *)(f + 0));
    }
    r = 3;
    if (AT(int32_t, f, 0x18) < AT(int32_t, f, 0xc) || AT(int32_t, f, 0x18) > AT(int32_t, f, 8) ||
        AT(int32_t, f, 0x1c) < AT(int32_t, f, 4) || AT(int32_t, f, 0x1c) > AT(int32_t, f, 0)) goto unlock;
    {
        uint8_t *g = SIG3A_GLSLC();
        if (!(((uint32_t (*)(void *))AT(void *, g, 0x10))(f + 0x120) & 0xff) || AT(int32_t, f, 0x1f8) != 1) {   // the compile object's Initialize, its status
            r = 3; GR_FN(0x18fe040, void (*)(void *))(SIG3A_MUTEX); return r;
        }
    }
    {
        uint64_t x9 = AT(uint64_t, f, 0x140) & ~0x1ffffull; x9 |= info[0] & 1; uint64_t x8 = x9 | 0x2214;
        AT(uint64_t, f, 0x140) = x8;
        uint32_t one = GR_FN(0x18a5f50, uint32_t (*)(void))();
        x8 = AT(uint64_t, f, 0x140);
        memset(f + 0x110, 0, 16); AT(uint32_t, f, 0x150) = 0; AT(uint32_t, f, 0x180) = 0;
        x8 &= ~0x60000ull;
        memset(f + 0x100, 0, 16);
        x8 = (x8 & ~(1ull << 17)) | ((uint64_t)(one & 1) << 17);
        memset(f + 0xf0, 0, 16); AT(uint64_t, f, 0x178) = 0; AT(uint64_t, f, 0x138) = 0; f[0x1d8] = 0;
        memset(f + 0xc0, 0, 16);
        AT(uint64_t, f, 0x140) = x8; AT(uint64_t, f, 0x148) = 0;
        AT(uint8_t *, f, 0x1c8) = f + 0x60; AT(uint8_t *, f, 0x1d0) = f + 0x48;
        memset(f + 0xe0, 0, 16); memset(f + 0xd0, 0, 16); memset(f + 0xb0, 0, 16); memset(f + 0xa0, 0, 16); memset(f + 0x90, 0, 16);
    }
    for (int32_t s = 0; s < 6; s++) {   // each stage's source as a std::string; sources (frame+0x60) and NVN stages (frame+0x48) for the compile object
        const uint8_t *p = SIG3A_STAGE_CODE(info, s);
        if (!p) continue;
        uint8_t i = f[0x1d8]; uint8_t *str = f + 0x90 + i * 0x18;
        SIG3A_STR_ASSIGN(str, AT(const char *, p, 8), AT(uint32_t, p, 0));
        i = f[0x1d8];
        AT(const char *, f, 0x60 + 8 * i) = sig3a_cstr(f + 0x90 + i * 0x18);
        int32_t st = SIG3A_NVN_STAGE(s);
        i = f[0x1d8];
        AT(int32_t, f, 0x48 + 4 * i) = st;
        f[0x1d8] = i + 1;
    }
    {
        uint8_t *g = SIG3A_GLSLC();
        uint32_t ok = ((uint32_t (*)(void *))AT(void *, g, 0x20))(f + 0x120);   // Compile
        r = 3;
        if (!(ok & 0xff)) goto cleanup;
        uint8_t *res = AT(uint8_t *, f, 0x120);
        const uint8_t *status = AT(const uint8_t *, res, 0);
        if (status[0xd]) goto cleanup;
        if (!status[0xc]) { r = 3; goto cleanup; }
        uint8_t *obj = SIG3A_NEW(0x190);
        AT(uint8_t *, o, 0xd8) = obj;
        AT(uint64_t, obj, 0x108) = 0; AT(uint64_t, obj, 0x110) = 0;
        const uint8_t *out = AT(const uint8_t *, res, 8);
        uint8_t *cp = SIG3A_NEW(AT(uint32_t, out, 0x44));
        AT(uint8_t *, obj, 0x110) = cp;
        if (!cp) { r = 3; goto cleanup; }
        SIG3A_MEMCPY(cp, out, AT(uint32_t, out, 0x44));
        uint8_t *const ptrs = f + 0x258, *const sizes = f + 0x288;
        AT(uint32_t, obj, 0x178) = 0;
        memset(f + 0x258, 0, 0x60);
        AT(uint64_t, obj, 0x180) = 0;
        int32_t n = 0; uint64_t total = 0;
        if (AT(int32_t, cp, 0x4c) >= 1) {
            uint8_t *x23 = cp;
            for (int64_t k = 0; k < (int64_t)AT(int32_t, x23, 0x4c); k++) {
                uint8_t *e = x23 + k * 0x90;
                int32_t t = AT(int32_t, e, 0x98);
                if (t == 3) AT(uint8_t *, obj, 0x188) = e + 0x90;   // (the reflection section's header)
                else if (t == 0) {                                     // GPU code: its data and control within the output
                    uint64_t sz = AT(uint32_t, e, 0xc8);
                    uint8_t *base = x23 + AT(uint32_t, e, 0x94);
                    AT(uint64_t, sizes, 8 * (int64_t)n) = sz; total += sz;
                    AT(uint8_t *, ptrs, 8 * (int64_t)n) = base + AT(uint32_t, e, 0xc4);
                    AT(uint8_t *, obj, 0x120 + 16 * (int64_t)n) = base + AT(uint32_t, e, 0xc0);
                    n++; AT(int32_t, obj, 0x178) = n;
                    uint64_t sc = AT(uint32_t, e, 0xd0), cur = AT(uint64_t, obj, 0x180);
                    x23 = AT(uint8_t *, obj, 0x110);
                    total = (total + 0xff) & ~0xffull;
                    AT(uint64_t, obj, 0x180) = cur < sc ? sc : cur;   // (the largest scratch need)
                }
            }
        }
        uint64_t size = (total + 0x13ff) & ~0xfffull;
        uint8_t *st = SIG3A_NEW(size + 0x1000);
        AT(uint8_t *, obj, 0x100) = st;
        if (!st) { r = 3; goto cleanup; }
        uint8_t *w = (uint8_t *)(((uintptr_t)st + 0xfff) & ~(uintptr_t)0xfff);
        AT(uint8_t *, obj, 0x108) = w;
        if (n >= 1)
            for (int64_t j = 0; j < (int64_t)AT(int32_t, obj, 0x178); j++) {
                uint64_t sz = AT(uint64_t, sizes, 8 * j);
                SIG3A_MEMCPY(w, AT(void *, ptrs, 8 * j), sz);
                w = (uint8_t *)(((uintptr_t)w + sz + 0xff) & ~(uintptr_t)0xff);
            }
        uint8_t *b = f + 0x218;   // (the NVNmemoryPoolBuilder: game x29-0xf8)
        NVNCALL_GOT(0x2614af8, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
        NVNCALL_GOT(0x2614af0, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(b);
        NVNCALL_GOT(0x2614b00, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(b, 0x61);
        NVNCALL_GOT(0x2614b08, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(b, AT(void *, obj, 0x108), size);
        NVNCALL_GOT(0x2614b10, nvnMemoryPoolInitialize, uint8_t (*)(void *, const void *))(obj, b);
        uint64_t addr = NVNCALL_GOT(0x2614c30, nvnMemoryPoolGetBufferAddress, uint64_t (*)(const void *))(obj);
        if (AT(int32_t, obj, 0x178) >= 1) {
            uint64_t off = 0; uint8_t *d = obj + 0x118;
            for (int64_t j = 0; j < (int64_t)AT(int32_t, obj, 0x178); j++) {
                AT(uint64_t, d, 0) = off + addr; d += 0x10;
                off = (AT(uint64_t, sizes, 8 * j) + (off | 0xff)) & ~0xffull;
            }
        }
        r = 0;
    }
cleanup:
    sig3a_strings_free(f);
    {
        uint8_t *g = SIG3A_GLSLC();
        ((void (*)(void *))AT(void *, g, 0x18))(f + 0x120);   // the compile object's Finalize
    }
    if (!r) {
        uint8_t *obj = AT(uint8_t *, o, 0xd8);
        uint32_t s = NVNCALL_GOT(0x2614c10, nvnProgramSetShaders, uint8_t (*)(void *, int32_t, const void *))(AT(void *, o, 8), AT(int32_t, obj, 0x178), obj + 0x118);
        r = (s & 0xff) == 1 ? 0 : 3;
    }
unlock:
    GR_FN(0x18fe040, void (*)(void *))(SIG3A_MUTEX);
    if (r) return r;
done:
    if (info[0] & 1) goto ok;
stages:
    AT(int32_t, o, 4) = SIG3A_STAGE_CODE(info, 5) ? 0x20 : 0x1f;
ok:
    o[1] &= 0xfb;
    o[0] = 1;
    return 0;
}

// ---------- Silicon Studio's YEBIS post-effect middleware (main+0x417000..0x440000: "YEBIS_draft/src/GPU/GPUPostEffect.cpp") and gfl's YEBIS bindings
//   (main+0x69d3c0..): the functions that call NVN themselves. YEBIS keeps its own NVN pointer variables (GOT main+0x2613a30.., next to SiGfx's) and its globals
//   through GOT words (main+0x2613970..0x2613a68: read at run time, relocated in both builds). All shift 0 in Sword ----------
#define SIG3B_GOTV(g) (*(void *const *)(void *)(g_gr_main + (g)))                 // a GOT word's value (the address of the game's variable or function)
#define SIG3B_I32(g) (*(const int32_t *)SIG3B_GOTV(g))                           // the int variable a GOT word points at
#define SIG3B_PTR(g) (*(void *const *)SIG3B_GOTV(g))                             // the pointer variable a GOT word points at
#define SIG3B_LOG SG_FN(0x417ae0, void (*)(const char *, ...))                   // YEBIS's printf-style log
#define SIG3B_ALLOC(sz) SG_FN(0x4b9a50, void *(*)(void *, uint64_t, const char *, int32_t, void *))(SIG3B_PTR(0x2613988), sz, SIG3_STR(0x1c14053, 0x1c13ffb), 0x1b8, NULL)   // ("GPUMemoryAllocator.h")
#define SIG3B_FREE(p) SG_FN(0x4b9b10, void (*)(void *, void *))(SIG3B_PTR(0x2613988), p)
#define SIG3B_CTX() SG_FN(0x418ed0, uint8_t *(*)(void))()                         // the current post-effect context (*main+0x265c0e0)
#define SIG3B_LOGON(g2) (SIG3B_I32(0x2613970) && SIG3B_I32(g2))                    // (log enabled and verbose / errors on)
#define SIG3B_FMT_ERR SIG3_STR(0x1c17181, 0x1c17137)                              // ".../GPUPostEffect.cpp(%d) : PPFX ERROR: "
#define SIG3B_FMT_LOG SIG3_STR(0x1c2468d, 0x1c24643)                              // ".../GPUPostEffect.cpp(%d) : PPFX: "

// a std::list<int> of free descriptor indices (sentinel at l: +0 prev (last), +8 next (first); size at l + 0x10; nodes {prev, next, int index} of 0x18 bytes)
static void sig3b_list_clear(uint8_t *l) {   // (libc++ clear: the nodes unlinked as a chain, the size zeroed, then each freed)
    if (!AT(uint64_t, l, 0x10)) return;
    uint8_t *first = AT(uint8_t *, l, 8), *last = AT(uint8_t *, l, 0);
    AT(void *, AT(uint8_t *, first, 0), 8) = AT(void *, last, 8);
    AT(void *, AT(uint8_t *, last, 8), 0) = AT(void *, first, 0);
    AT(uint64_t, l, 0x10) = 0;
    for (uint8_t *n = first; n != l; ) { uint8_t *nx = AT(uint8_t *, n, 8); SIG3B_FREE(n); n = nx; }
}
static void sig3b_list_push_back(uint8_t *l, int32_t idx) {
    uint8_t *n = SIG3B_ALLOC(0x18);
    AT(int32_t, n, 0x10) = idx; AT(void *, n, 0) = NULL; AT(void *, n, 8) = l;
    uint8_t *last = AT(uint8_t *, l, 0);
    AT(void *, n, 0) = last; AT(void *, last, 8) = n; AT(void *, l, 0) = n; AT(uint64_t, l, 0x10) += 1;
}
// the front node taken off the list (its index returned); the caller has checked the size
static int32_t sig3b_list_pop_front(uint8_t *l) {
    uint8_t *n = AT(uint8_t *, l, 8);
    int32_t idx = AT(int32_t, n, 0x10);
    AT(void *, AT(uint8_t *, n, 0), 8) = AT(void *, n, 8);
    AT(void *, AT(uint8_t *, n, 8), 0) = AT(void *, n, 0);
    AT(uint64_t, l, 0x10) -= 1;
    SIG3B_FREE(n);
    return idx;
}

// main+0x43b340: YEBIS's default texture-handle callback (CPostEffect::DefaultRegisterTextureHandleCallback_Nvn): a free index from the context's list
//   (+0x1210, size +0x1220) gets the texture and view registered in YEBIS's texture pool (*main+0x265c9d0); -1 with no context or no index left (logged)
int32_t sig3_yebis_register_texture(void *tex, void *view) {
    uint8_t *c = SIG3B_CTX();
    if (!c) return -1;
    if (!AT(uint64_t, c, 0x1220)) {
        if (SIG3B_LOGON(0x2613980)) { SIG3B_LOG(SIG3B_FMT_ERR, 0xa5d3); SIG3B_LOG(SIG3_STR(0x1c1dc2d, 0x1c1dbe3)); }
        return -1;
    }
    int32_t idx = sig3b_list_pop_front(c + 0x1210);
    NVNCALL_GOT(0x2613ac8, nvnTexturePoolRegisterTexture, void (*)(void *, int32_t, void *, void *))(SIG3B_PTR(0x2613a28), idx, tex, view);
    return idx;
}
// main+0x43b4a0: the sampler-handle callback (DefaultRegisterSamplerHandleCallback_Nvn): the list +0x1228 (size +0x1238), YEBIS's sampler pool (*main+0x265c9d8)
int32_t sig3_yebis_register_sampler(void *smp) {
    uint8_t *c = SIG3B_CTX();
    if (!c) return -1;
    if (!AT(uint64_t, c, 0x1238)) {
        if (SIG3B_LOGON(0x2613980)) { SIG3B_LOG(SIG3B_FMT_ERR, 0xa5eb); SIG3B_LOG(SIG3_STR(0x1bf8e75, 0x1bf8e35)); }
        return -1;
    }
    int32_t idx = sig3b_list_pop_front(c + 0x1228);
    NVNCALL_GOT(0x2613ad0, nvnSamplerPoolRegisterSampler, void (*)(void *, int32_t, void *))(SIG3B_PTR(0x2613a50), idx, smp);
    return idx;
}

// main+0x43b640: YEBIS's SiGfx texture for an NVN texture (and view): looked up in the context's std::map keyed (texture, view) (+0x11d0 begin, +0x11d8 root /
//   end node, +0x11e0 size; nodes {left, right, parent, color, +0x20 texture, +0x28 view, +0x30 the SiGfx texture, +0x38 a view made here}). Not there: with no
//   view, one is made (0x28 bytes from the global allocator, with the texture's levels / format / target / depth-stencil mode / depth as layers); the device
//   (dev, or the context's +0x18 → +0x30) wraps them (vt+0x28 → vt+0x188(2, 0, 0, 0) → vt+0x160(tex, view)); kept in the map when the wrap succeeds (released
//   (vt+0x18) and NULL when not). NULL for no texture
void *sig3_yebis_wrap_texture(uint8_t *c, void *tex, void *view, void *dev) {
    typedef void *(*alloc_t)(void *, int32_t, int32_t, const char *, int32_t);
    if (!tex) return NULL;
    uint8_t *end = c + 0x11d8, *n = AT(uint8_t *, c, 0x11d8);
    if (n) {   // lower_bound (texture, view)
        uint8_t *lb = end;
        while (n) {
            uintptr_t k1 = AT(uintptr_t, n, 0x20);
            if (k1 < (uintptr_t)tex || (k1 == (uintptr_t)tex && AT(uintptr_t, n, 0x28) < (uintptr_t)view)) n = AT(uint8_t *, n, 8);
            else { lb = n; n = AT(uint8_t *, n, 0); }
        }
        if (lb != end) {
            uintptr_t k1 = AT(uintptr_t, lb, 0x20);
            if (k1 < (uintptr_t)tex || (k1 == (uintptr_t)tex && AT(uintptr_t, lb, 0x28) <= (uintptr_t)view)) return AT(void *, lb, 0x30);
        }
    }
    if (!dev) dev = AT(void *, AT(uint8_t *, c, 0x18), 0x30);
    void *own = NULL;
    if (!view) {
        void *o = SG_FN(0x4cbff0, void *(*)(void))();
        void *a = VT(o, 0x30, void *(*)(void *))(o);
        void *v = VT(a, 0x38, alloc_t)(a, 0x28, -1, SIG3_STR(0x1bee9ce, 0x1bee98d), 0xa538);
        if (!v) return NULL;
        NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(v);
        int32_t lv = NVNCALL_GOT(0x2613ae0, nvnTextureGetLevels, int32_t (*)(const void *))(tex);
        NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(v, 0, lv);
        int32_t f = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(const void *))(tex);
        NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(v, f);
        int32_t t = NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(const void *))(tex);
        NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, t);
        int32_t m = NVNCALL_GOT(0x2613b10, nvnTextureGetDepthStencilMode, int32_t (*)(const void *))(tex);
        NVNCALL_GOT(0x2613b18, nvnTextureViewSetDepthStencilMode, void (*)(void *, int32_t))(v, m);
        int32_t d = NVNCALL_GOT(0x2613b20, nvnTextureGetDepth, int32_t (*)(const void *))(tex);
        NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(v, 0, d);
        own = v; view = v;
    }
    void *d0 = VT(dev, 0x28, void *(*)(void *))(dev);
    void *f = VT(d0, 0x188, void *(*)(void *, int32_t, void *, int32_t, void *))(d0, 2, NULL, 0, NULL);
    if (!(VT(f, 0x160, uint32_t (*)(void *, void *, void *))(f, tex, view) & 1)) {
        if (f) VT(f, 0x18, void (*)(void *))(f);
        return NULL;
    }
    // the insertion point (an equal key already there: kept as it is, the new object returned and not stored, as the game does)
    uint8_t **slot = (uint8_t **)end, *parent = end;
    n = AT(uint8_t *, c, 0x11d8);
    while (n) {
        uintptr_t k1 = AT(uintptr_t, n, 0x20), k2 = AT(uintptr_t, n, 0x28);
        if (k1 > (uintptr_t)tex || (k1 == (uintptr_t)tex && k2 > (uintptr_t)view)) { parent = n; slot = (uint8_t **)n; n = AT(uint8_t *, n, 0); }
        else if (k1 < (uintptr_t)tex || k2 < (uintptr_t)view) { parent = n; slot = (uint8_t **)(n + 8); n = AT(uint8_t *, n, 8); }
        else { parent = n; break; }
    }
    if (*slot) return f;
    uint8_t *node = SIG3B_ALLOC(0x40);
    AT(void *, node, 0x20) = tex; AT(void *, node, 0x28) = view; AT(void *, node, 0x10) = parent;
    AT(void *, node, 0x30) = f; AT(void *, node, 0x38) = own; AT(void *, node, 0) = NULL; AT(void *, node, 8) = NULL;
    *slot = node;
    uint8_t *bl = AT(uint8_t *, AT(uint8_t *, c, 0x11d0), 0);
    if (bl) AT(uint8_t *, c, 0x11d0) = bl;
    SG_FN(0x6f9610, void (*)(void *, void *))(AT(void *, c, 0x11d8), *slot);   // (libc++ __tree_balance_after_insert)
    AT(uint64_t, c, 0x11e0) += 1;
    return f;
}

// main+0x422a90: CPostEffect::CreateInternalResource_SiGfx(out, desc): once (+0x1170). SiGfx is initialized for YEBIS (main+0x4bc810 with the log level,
//   +0x4cbdf0 on the allocator +0x1178, a kernel-settings block on the stack: main+0x4ecc70 / kernel vt+0xd0 / main+0x4ecd30), the NVN memory-pool storage
//   allocator +0x1208 made when YEBIS has a storage block (*main+0x265c9c0: 0x2c0 bytes, main+0x4bcb10, vt+0xa8(allocator, 0x200, block, size)), and a SiGfx
//   device (+0x11a0, kernel vt+0x40(8, 0); vt+0x280(0)) created on the desc's NVN device (desc+0x18) with YEBIS's descriptor callbacks: the texture / sampler
//   register and unregister functions from desc+0x20.. (both of a pair NULL: YEBIS's defaults main+0x43b340 / +0x43b420, +0x43b4a0 / +0x43b5b0, the free index
//   lists +0x1210 / +0x1228 refilled with *main+0x24fa2e8 indices from *main+0x24fa2e4 (negative: the pool's size less that count), and the NVN descriptor
//   sizes read), then a draw context (+0x11a8 = device vt+0xa8(1, 0, &0, 0), also *out) and a command list (+0x1198 = vt+0xb0(1, 0, 0)); +0x11c0 released.
//   Returns 0 on success (and when already made), 1 on failure
int32_t sig3_yebis_create_resources(uint8_t *c, void **out, uint8_t *desc) {
    typedef void *(*alloc_t)(void *, int32_t, int32_t, const char *, int32_t);
    typedef void (*rel_t)(void *);
    uint8_t *made = c + 0x1170;
    if (*made) return 0;
    int32_t lvl = SIG3B_I32(0x2613978);
    SG_FN(0x4bc810, void (*)(int64_t))(lvl ? (lvl == 1 ? 0 : 3) : -1);
    uint8_t *al = c + 0x1178;
    SG_FN(0x4cbdf0, void (*)(void *))(al);
    _Alignas(16) uint8_t ks[0x70];   // (the game's x29-0xc0 block)
    { void *o = SG_FN(0x4cbff0, void *(*)(void))(); void *a = VT(o, 0x30, void *(*)(void *))(o); SG_FN(0x4ecc70, void (*)(void *, void *))(ks, a); }
    AT(uint16_t, ks, 0x60) = 0;
    { void *o = SG_FN(0x4cbff0, void *(*)(void))(); VT(o, 0xd0, void (*)(void *, void *))(o, ks); }
    if (SIG3B_LOGON(0x2613978)) { SIG3B_LOG(SIG3B_FMT_LOG, 0xa330); SIG3B_LOG(SIG3_STR(0x1c33052, 0x1c33011)); }
    int32_t fail = 1;
    AT(void *, c, 0x1208) = NULL;
    if (SIG3B_PTR(0x2613a08)) {
        void *h = VT(al, 0x38, alloc_t)(al, 0x2c0, 0x10, SIG3_STR(0x1bee9ce, 0x1bee98d), 0xa337);
        SG_FN(0x4bcb10, void (*)(void *, void *))(h, NULL);
        AT(void *, c, 0x1208) = h;
        if (!(VT(h, 0xa8, uint32_t (*)(void *, void *, int32_t, void *, int64_t))(h, al, 0x200, SIG3B_PTR(0x2613a08), (int64_t)SIG3B_I32(0x2613a10)) & 1)) {
            SG_FN(0x4cbe80, void (*)(void))();
            if (SIG3B_LOGON(0x2613980)) { SIG3B_LOG(SIG3B_FMT_ERR, 0xa340); SIG3B_LOG(SIG3_STR(0x1c13ff3, 0x1c13f9b)); }
            SG_FN(0x4ecd30, void (*)(void *))(ks);
            return 1;
        }
    }
    { void *o = SG_FN(0x4cbff0, void *(*)(void))(); void *k = VT(o, 0x128, void *(*)(void *))(o); VT(k, 0x28, void (*)(void *, void *))(k, AT(void *, c, 0x1208)); }
    if (AT(void *, c, 0x11a0)) { VT(AT(void *, c, 0x11a0), 0x18, rel_t)(AT(void *, c, 0x11a0)); AT(void *, c, 0x11a0) = NULL; }
    { void *o = SG_FN(0x4cbff0, void *(*)(void))(); AT(void *, c, 0x11a0) = VT(o, 0x40, void *(*)(void *, int32_t, int32_t))(o, 8, 0); }
    void *dv = AT(void *, c, 0x11a0);
    if (!dv) goto fail_kernel;
    VT(dv, 0x280, void (*)(void *, int32_t))(dv, 0);
    {
        void *x4 = AT(void *, desc, 0x20), *x5 = AT(void *, desc, 0x28), *x6 = AT(void *, desc, 0x30), *x7 = AT(void *, desc, 0x38);
        void *x9 = AT(void *, desc, 0x40), *x10 = AT(void *, desc, 0x48), *x11 = AT(void *, desc, 0x50), *x12 = AT(void *, desc, 0x58);
        int32_t gi0 = 0, gi1 = 0;   // (the descriptor sizes, read and not used, as the game does)
        if (!x4 && !x6) {
            int32_t base = SIG3B_I32(0x2613a18), cnt = SIG3B_I32(0x2613a20);
            if (base < 0) base = NVNCALL_GOT(0x2613a30, nvnTexturePoolGetSize, int32_t (*)(const void *))(SIG3B_PTR(0x2613a28)) - cnt;
            NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(const void *, int32_t, int32_t *))(AT(void *, desc, 0x18), 0x11, &gi0);
            NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(const void *, int32_t, int32_t *))(AT(void *, desc, 0x18), 0x24, &gi1);
            sig3b_list_clear(c + 0x1210);
            for (; cnt >= 1; cnt--) sig3b_list_push_back(c + 0x1210, base++);
            x4 = SIG3B_GOTV(0x2613a40); x6 = SIG3B_GOTV(0x2613a48); x9 = NULL; x11 = NULL;
        }
        if (!x5 && !x7) {
            int32_t base = SIG3B_I32(0x2613a18), cnt = SIG3B_I32(0x2613a20);
            if (base < 0) base = NVNCALL_GOT(0x2613a58, nvnSamplerPoolGetSize, int32_t (*)(const void *))(SIG3B_PTR(0x2613a50)) - cnt;
            NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(const void *, int32_t, int32_t *))(AT(void *, desc, 0x18), 0x12, &gi0);
            NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(const void *, int32_t, int32_t *))(AT(void *, desc, 0x18), 0x25, &gi1);
            sig3b_list_clear(c + 0x1228);
            for (; cnt >= 1; cnt--) sig3b_list_push_back(c + 0x1228, base++);
            x5 = SIG3B_GOTV(0x2613a60); x7 = SIG3B_GOTV(0x2613a68); x10 = NULL; x12 = NULL;
        }
        // the device desc (the game's sp+0x50..+0x106; the bytes it leaves unwritten, +0x55..+0x57 and +0xb6.., are zero here)
        _Alignas(16) uint8_t s[0xb8]; memset(s, 0, sizeof s);
        AT(uint64_t, s, 0x00) = 0x1ffffffffull; AT(uint64_t, s, 0x08) = 0x0000000b00000001ull;
        AT(uint64_t, s, 0x10) = 0x0000c0000000c100ull; AT(uint64_t, s, 0x18) = 0x0000b2000000b300ull; AT(uint64_t, s, 0x20) = 0x0000b0000000b100ull;
        AT(uint64_t, s, 0x28) = 0x0000a0000000a100ull; AT(uint64_t, s, 0x30) = 0x0000920000009300ull; AT(uint32_t, s, 0x38) = 0x9100;
        AT(uint64_t, s, 0x58) = 0x100; AT(uint32_t, s, 0x60) = 4;
        AT(uint64_t, s, 0x6c) = 0x0000040000000020ull; AT(uint64_t, s, 0x74) = 0x0000010000000100ull; AT(uint64_t, s, 0x7c) = 0x0000010000000000ull;
        AT(uint64_t, s, 0x9c) = 0x400000; AT(uint32_t, s, 0xa4) = 0x80000; s[0xb4] = 1;
        void *nd = AT(void *, desc, 0x18);
        typedef uint32_t (*mk_t)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        if (!(VT(dv, 0x2c0, mk_t)(dv, s, nd, NULL, x4, x5, x6, x7, x9, x10, x11, x12) & 1)) goto fail_device;
    }
    if (SIG3B_LOGON(0x2613978)) { SIG3B_LOG(SIG3B_FMT_LOG, 0xa3c9); SIG3B_LOG(SIG3_STR(0x1c174b7, 0x1c1746d)); }
    if (AT(void *, c, 0x11a8)) { VT(AT(void *, c, 0x11a8), 0x18, rel_t)(AT(void *, c, 0x11a8)); AT(void *, c, 0x11a8) = NULL; }
    {
        uint16_t z = 0;
        void *d = AT(void *, c, 0x11a0);
        AT(void *, c, 0x11a8) = VT(d, 0xa8, void *(*)(void *, int32_t, int32_t, void *, void *))(d, 1, 0, &z, NULL);
    }
    if (!AT(void *, c, 0x11a8)) goto fail_device;
    *out = AT(void *, c, 0x11a8);
    if (SIG3B_LOGON(0x2613978)) { SIG3B_LOG(SIG3B_FMT_LOG, 0xa3da); SIG3B_LOG(SIG3_STR(0x1c1dbcd, 0x1c1db83)); }
    if (AT(void *, c, 0x1198)) { VT(AT(void *, c, 0x1198), 0x18, rel_t)(AT(void *, c, 0x1198)); AT(void *, c, 0x1198) = NULL; }
    { void *d = AT(void *, c, 0x11a0); AT(void *, c, 0x1198) = VT(d, 0xb0, void *(*)(void *, int32_t, int32_t, void *))(d, 1, 0, NULL); }
    if (!AT(void *, c, 0x1198)) goto fail_device;
    if (AT(void *, c, 0x11c0)) { VT(AT(void *, c, 0x11c0), 0x18, rel_t)(AT(void *, c, 0x11c0)); AT(void *, c, 0x11c0) = NULL; }
    if (SIG3B_LOGON(0x2613978)) { SIG3B_LOG(SIG3B_FMT_LOG, 0xa3e8); SIG3B_LOG(SIG3_STR(0x1be0828, 0x1be07e7)); }
    fail = 0; *made = 1;
    SG_FN(0x4ecd30, void (*)(void *))(ks);
    return fail;
fail_device:
    if (AT(void *, c, 0x11a0)) { VT(AT(void *, c, 0x11a0), 0x18, rel_t)(AT(void *, c, 0x11a0)); AT(void *, c, 0x11a0) = NULL; }
fail_kernel:
    SG_FN(0x4cbe80, void (*)(void))();
    SG_FN(0x4ecd30, void (*)(void *))(ks);
    return 1;
}

// ---------- gfl's YEBIS bindings (main+0x69d3c0..): o+0x50 the binding's state (+0x68 the YEBIS context, +0xa9 / +0xaa enables); t: gfl's texture
//   {+8 NVNtexture, +0x10 NVNtextureView}. Each passes the texture's width, height and format to a YEBIS setter; returns 1 when it returned 0 ----------
static void sig3b_tex_info(void *tex, int32_t *w, int32_t *h, int32_t *f) {
    *w = NVNCALL_GOT(0x2614c48, nvnTextureGetWidth, int32_t (*)(const void *))(tex);
    *h = NVNCALL_GOT(0x2614c50, nvnTextureGetHeight, int32_t (*)(const void *))(tex);
    *f = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(const void *))(tex);
}
// main+0x69d3c0: the input texture (main+0x418d00(ctx, tex, view, w, h, format))
int sig3_gfl_yebis_set_input(uint8_t *o, const uint8_t *t) {
    uint8_t *st = AT(uint8_t *, o, 0x50); void *tex = AT(void *, t, 8), *view = AT(void *, t, 0x10); int32_t w, h, f;
    sig3b_tex_info(tex, &w, &h, &f);
    return SG_FN(0x418d00, int32_t (*)(void *, void *, void *, int32_t, int32_t, int32_t))(AT(void *, st, 0x68), tex, view, w, h, f) == 0;
}
// main+0x69d460 / +0x69d540: an indexed texture (main+0x418e60 / +0x418df0(ctx, i, tex, view, w, h, format)), when enabled (+0xa9 / +0xaa); index 0 clears it
//   (format 0x25, the rest 0)
static int sig3b_set_indexed(uint8_t *o, uint32_t i, const uint8_t *t, uint32_t en, uint64_t fn) {
    uint8_t *st = AT(uint8_t *, o, 0x50);
    if (!st[en]) return 0;
    typedef int32_t (*set_t)(void *, uint32_t, void *, void *, int32_t, int32_t, int32_t);
    if (!i) return SG_FN(fn, set_t)(AT(void *, st, 0x68), 0, NULL, NULL, 0, 0, 0x25) == 0;
    void *tex = AT(void *, t, 8), *view = AT(void *, t, 0x10); int32_t w, h, f;
    sig3b_tex_info(tex, &w, &h, &f);
    return SG_FN(fn, set_t)(AT(void *, st, 0x68), i, tex, view, w, h, f) == 0;
}
int sig3_gfl_yebis_set_a(uint8_t *o, uint32_t i, const uint8_t *t) { return sig3b_set_indexed(o, i, t, 0xa9, 0x418e60); }
int sig3_gfl_yebis_set_b(uint8_t *o, uint32_t i, const uint8_t *t) { return sig3b_set_indexed(o, i, t, 0xaa, 0x418df0); }
// main+0x69d620: main+0x418d60(ctx, 0, tex, view, w, h, format, 0, 1.0f, 0.0f)
int sig3_gfl_yebis_set_c(uint8_t *o, const uint8_t *t) {
    uint8_t *st = AT(uint8_t *, o, 0x50); void *tex = AT(void *, t, 8), *view = AT(void *, t, 0x10); int32_t w, h, f;
    sig3b_tex_info(tex, &w, &h, &f);
    return SG_FN(0x418d60, int32_t (*)(void *, int32_t, void *, void *, int32_t, int32_t, int32_t, int32_t, float, float))(AT(void *, st, 0x68), 0, tex, view, w, h, f, 0, 1.0f, 0.0f) == 0;
}
// main+0x69d6d0: main+0x418c80(ctx, tex, view, w, h, format, 1, 0) (the output texture)
int sig3_gfl_yebis_set_output(uint8_t *o, const uint8_t *t) {
    uint8_t *st = AT(uint8_t *, o, 0x50); void *tex = AT(void *, t, 8), *view = AT(void *, t, 0x10); int32_t w, h, f;
    sig3b_tex_info(tex, &w, &h, &f);
    return SG_FN(0x418c80, int32_t (*)(void *, void *, void *, int32_t, int32_t, int32_t, int32_t, int32_t))(AT(void *, st, 0x68), tex, view, w, h, f, 1, 0) == 0;
}


// ---------- Fork R3-3: nn::ui2d-side helpers past nn::gfx's backend (main+0x18b0000..0x18f0000, 0x90 earlier in Sword; every BL checked there at -0x90) ----------
// (Float arithmetic is kept one operation per statement, in the game's order, so the compiler does not fuse a multiply and an add the game did separately.)

// main+0x18b89c0: a capture pane's copy of the frame into its capture texture (ui2d capture: self+0x30 the pane (+0x30/+0x34/+0x38 translate, +0x50/+0x54 size,
//   +0x18 → +0x70 / +0x80 its global matrix's first two rows), self+0x18 → +0x18 the capture texture (nn::gfx TextureImpl: +8 NVNtexture); info: +0xe0 / +0xe4 the
//   frame's width / height, +0xd8 the frame's texture, +0x100 / +0x104 offset and +0x108 / +0x10c scale of the source (0 / 0: none), +0x18e bit 3 flip in y; cmd:
//   the nn::gfx command buffer object). The pane's rectangle is clipped to the frame; with flip (bit 3) it is a BlitImage (main+0x189d9c0, hooked grl_blit), else
//   NVN's CopyTextureToTexture with single-level views (flags 8)
void sig3_capture_copy(uint8_t *self, const uint8_t *info, uint8_t *cmd) {
    int32_t W = AT(int32_t, info, 0xe0), H = AT(int32_t, info, 0xe4);
    uint64_t dsub = 0;                                   // (the destination TextureSubresource: +0 mip level u16, +4 array index)
    GR_FN(0x189c330, void (*)(void *))(&dsub);
    uint8_t sreg[0x28], dreg[0x28];                      // (TextureCopyRegion: +0 x, +4 y, +8 z, +0xc width, +0x10 height, +0x14 depth, +0x18 its subresource (mip u16))
    memset(sreg, 0, sizeof sreg); memset(dreg, 0, sizeof dreg);
    GR_FN(0x189c340, void (*)(void *))(sreg);
    GR_FN(0x189c340, void (*)(void *))(dreg);
    const uint8_t *pane = AT(const uint8_t *, self, 0x30);
    float v0 = AT(float, pane, 0x30), v1 = AT(float, pane, 0x34), v2 = AT(float, pane, 0x38), v3 = 1.0f;
    const float *m = (const float *)(AT(const uint8_t *, pane, 0x18) + 0x70);
    float a0 = m[0] * v0, a1 = m[1] * v1, a2 = m[2] * v2, a3 = m[3] * v3;
    float b0 = v0 * m[4], b1 = v1 * m[5], b2 = v2 * m[6], b3 = v3 * m[7];
    float a01 = a0 + a1, a23 = a2 + a3, b01 = b0 + b1, b23 = b2 + b3;
    float X = a01 + a23, Y = b01 + b23;
    int32_t pw = (int32_t)AT(float, pane, 0x50), ph = (int32_t)AT(float, pane, 0x54);
    int32_t x0 = W / 2 - pw / 2 + (int32_t)X;
    int32_t y0 = H / 2 - (int32_t)Y - ph / 2;
    int32_t xs = x0 < 0 ? 0 : x0, wc = (x0 < 0 ? x0 : 0) + pw;
    int32_t ys = y0 < 0 ? 0 : y0, hc = (y0 < 0 ? y0 : 0) + ph;
    int32_t ww = (W < wc + xs ? W - (wc + xs) : 0) + wc;
    int32_t hh = (H < hc + ys ? H - (hc + ys) : 0) + hc;
    if (!(ys < H && xs < W && ww + xs >= 1 && hh + ys >= 1)) return;
    uint8_t fl = info[0x18e];
    float sx0 = AT(float, info, 0x108), sy0 = AT(float, info, 0x10c);
    int32_t yv = (fl & 8) ? H - (hh + ys) : ys;
    int32_t sx, sy, sw, sh;
    if (sx0 == 0.0f && sy0 == 0.0f) { sy = (H - hh) - yv; sx = xs; sw = ww; sh = hh; }
    else {
        float fx = sx0 / (float)W, fy = sy0 / (float)H;
        float t = fx * (float)xs; t = t + AT(float, info, 0x100); sx = (int32_t)t;
        float u = fy * (float)((H - hh) - yv); u = u + AT(float, info, 0x104); sy = (int32_t)u;
        sw = (int32_t)(fx * (float)ww); sh = (int32_t)(fy * (float)hh);
    }
    AT(int32_t, sreg, 0) = sx; AT(int32_t, sreg, 4) = sy; AT(int32_t, sreg, 0xc) = sw; AT(int32_t, sreg, 0x10) = sh;
    int32_t dx = x0 < 0 ? -x0 : 0, dy = y0 < 0 ? -y0 : 0;
    uint8_t *dst = AT(uint8_t *, AT(uint8_t *, self, 0x18), 0x18);
    uint8_t *src = AT(uint8_t *, (uint8_t *)info, 0xd8);
    if (fl & 8) {
        AT(int32_t, dreg, 0) = dx; AT(int32_t, dreg, 4) = dy; AT(int32_t, dreg, 0xc) = ww; AT(int32_t, dreg, 0x10) = hh;
        GR_FN(0x189d9c0, void (*)(void *, void *, const void *, void *, const void *, uint32_t))(cmd, dst, dreg, src, sreg, 0);
        return;
    }
    int32_t tgt = NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(const void *))(AT(void *, src, 8));
    int32_t nsr[6] = { AT(int32_t, sreg, 0), AT(int32_t, sreg, 4), AT(int32_t, sreg, 8), AT(int32_t, sreg, 0xc), AT(int32_t, sreg, 0x10), 1 };
    int32_t layer = (int32_t)(dsub >> 32), ndr[6];
    ndr[0] = dx;
    if (tgt == 3) { ndr[1] = layer; ndr[2] = 0; }                      // (1D array: the layer is y)
    else { ndr[1] = dy; ndr[2] = (tgt | 2) == 6 ? layer : 0; }          // (2D array / 2D multisample array: the layer is z)
    ndr[3] = ww; ndr[4] = hh; ndr[5] = 1;
    uint8_t sv[40], dv[40];                                             // (NVNtextureView: 40 bytes)
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(sv);
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(sv, AT(uint16_t, sreg, 0x18), 1);
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(dv);
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(dv, (uint16_t)dsub, 1);
    NVNCALL_GOT(0x2614990, nvnCommandBufferCopyTextureToTexture, void (*)(void *, const void *, const void *, const void *, const void *, const void *, const void *, int32_t))(
        AT(void *, cmd, 0xb8), AT(void *, src, 8), sv, nsr, AT(void *, dst, 8), dv, ndr, 8);
}

// The blend state of a ui2d material (self+0x40, an nn::gfx BlendStateImpl: +8 its NVNcolorState), set on the command buffer (main+0x189cf90, hooked grl_set_blend).
//   With the alpha compare flag (self+0x10 bit 9): the alpha test of the colour state for that bind is the material's (self+0x18 + an offset from flag bits 0..5: +0
//   function index into main+0x1c4d8a0 (NVN alpha funcs; the same address and words in Sword), +4 the reference), the reference set on the NVN command buffer, and
//   the colour state's alpha test put back to ALWAYS (8) after the bind
static void sig3c_blend(uint8_t *self, uint8_t *cmd) {
    uint32_t f = AT(uint32_t, self, 0x10);
    if (!(f & 0x200)) { GR_FN(0x189cf90, void (*)(void *, void *))(cmd, AT(void *, self, 0x40)); return; }
    uint64_t off = ((uint64_t)(f & 3) << 4) + (f & 0x30) + (uint64_t)((f >> 2) & 3) * 0x14;
    const uint8_t *e = AT(const uint8_t *, self, 0x18) + off;
    const int32_t *funcs = (const int32_t *)(void *)(g_gr_main + 0x1c4d8a0);
    NVNCALL_GOT(0x26318f0, nvnColorStateSetAlphaTest, void (*)(void *, int32_t))(AT(uint8_t *, self, 0x40) + 8, funcs[e[0]]);
    NVNCALL_GOT(0x2631b68, nvnCommandBufferSetAlphaRef, void (*)(void *, float))(AT(void *, cmd, 0xb8), AT(float, e, 4));
    GR_FN(0x189cf90, void (*)(void *, void *))(cmd, AT(void *, self, 0x40));
    NVNCALL_GOT(0x26318f0, nvnColorStateSetAlphaTest, void (*)(void *, int32_t))(AT(uint8_t *, self, 0x40) + 8, 8);
}
// main+0x18be680: a ui2d material's graphics setup (self: the material; cmd: the nn::gfx command buffer object; info: the draw info, +0xc8 → +0x10 / +0x30 the
//   constant buffer ring's addresses and index): the blend state (above), the vertex-stage constant buffer (slot from self+0x20 → +0x18 [self+0x4a], stage 0,
//   GPU address = the ring entry + self+0x30, size self+0x38 ? *(self+0x38) + 0x230 : 0x230) and, when self+0x38 has a second block (+0xc offset, +8 size), the
//   stage-3 one (slot from self+0x20 → +0x20 [self+0x4a]); then main+0x18be920 (the remaining constant buffers, no NVN of its own)
void sig3_material_setup(uint8_t *self, uint8_t *cmd, uint8_t *info) {
    sig3c_blend(self, cmd);
    typedef void (*cbuf_t)(void *, int32_t, int32_t, const void *, uint64_t);   // (main+0x189e310: SetConstantBuffer(slot, stage, GpuAddress *, size), hooked)
    uint64_t ga[2];
    const uint8_t *ri = AT(const uint8_t *, info, 0xc8);
    const uint64_t *re = (const uint64_t *)(AT(const uint8_t *, ri, 0x10) + (int64_t)AT(int32_t, ri, 0x30) * 16);
    ga[0] = re[0] + AT(uint32_t, self, 0x30); ga[1] = re[1];
    const uint8_t *x = AT(const uint8_t *, self, 0x38);
    uint64_t size = x ? (uint64_t)AT(uint32_t, x, 0) + 0x230 : 0x230;
    uint16_t idx = AT(uint16_t, self, 0x4a);
    GR_FN(0x189e310, cbuf_t)(cmd, AT(int32_t, AT(uint8_t *, AT(uint8_t *, self, 0x20), 0x18), 4 * idx), 0, ga, size);
    x = AT(const uint8_t *, self, 0x38);
    if (x && AT(uint32_t, x, 0xc)) {
        ri = AT(const uint8_t *, info, 0xc8);
        re = (const uint64_t *)(AT(const uint8_t *, ri, 0x10) + (int64_t)AT(int32_t, ri, 0x30) * 16);
        ga[0] = re[0] + AT(uint32_t, x, 0xc); ga[1] = re[1];
        GR_FN(0x189e310, cbuf_t)(cmd, AT(int32_t, AT(uint8_t *, AT(uint8_t *, self, 0x20), 0x20), 4 * AT(uint16_t, self, 0x4a)), 3, ga, AT(uint32_t, x, 8));
    }
    GR_FN(0x18be920, void (*)(void *, void *, void *))(self, cmd, info);
}
// main+0x18bea20: the same blend state setup alone (self: the material, cmd: the nn::gfx command buffer object)
void sig3_material_blend(uint8_t *self, uint8_t *cmd) { sig3c_blend(self, cmd); }

// main+0x18e6f40 (reached from main+0x18e6f10 by B, which first sets the global {0x20, main+0x20894c4} at *(main+0x2632040) and passes the object at
//   *(main+0x2632048)): a 32x32x32 colour lookup texture made from the 24-bit table main+0x20894c4 (each byte ^ 0x80, alpha 0xff; the same address and bytes in
//   Sword). self: the object (+0 an nn::gfx MemoryPoolImpl, +0x120 a TextureViewImpl, +0x168 a TextureImpl (+8 NVNtexture → +0x170), +0x240 the texture's
//   CPU address, +0x248 size 0x20000, +0x250 the pool memory, +0x258 the pool size), dev: the nn::gfx device, alloc: an allocator (vt+0x10 alloc(size, align),
//   vt+0x18 free). The texels go in with NVN's WriteTexels / FlushTexels
void sig3_lut_texture_init(uint8_t *self, void *dev, void *alloc) {
    uint8_t ti[0x40], mi[0x20], vi[0x40];
    memset(ti, 0, sizeof ti);
    GR_FN(0x189c290, void (*)(void *))(ti);                          // (TextureInfo SetDefault)
    AT(uint32_t, ti, 0x14) = 0x20; AT(uint32_t, ti, 0x18) = 0x20; AT(uint32_t, ti, 0x1c) = 0x20;
    ti[1] = 3; AT(uint32_t, ti, 0xc) = 0xb01; AT(uint32_t, ti, 0x10) = 0x20;
    memset(mi, 0, sizeof mi);
    GR_FN(0x189bfe0, void (*)(void *))(mi);                          // (MemoryPoolInfo SetDefault)
    AT(uint32_t, mi, 0) = 0x24;
    uint64_t toff = GR_FN(0x18a56d0, uint64_t (*)(void *, const void *))(dev, ti);
    uint64_t align = GR_FN(0x189e840, uint64_t (*)(void *, const void *))(dev, mi);
    AT(uint64_t, self, 0x248) = 0x20000;
    AT(uint64_t, self, 0x258) = toff + 0x20000;
    uint64_t g = GR_FN(0x189e850, uint64_t (*)(void *, const void *))(dev, mi);
    uint64_t size = (toff + g + 0x1ffff) & (0 - g);
    AT(uint64_t, self, 0x258) = size;
    void *mem = GR_FN(0x18e1830, void *(*)(uint64_t, uint64_t))(size, align);
    AT(void *, self, 0x250) = mem;
    AT(void *, mi, 8) = mem; AT(uint32_t, mi, 4) = (uint32_t)AT(uint64_t, self, 0x258);
    GR_FN(0x189e890, void (*)(void *, void *, void *))(self, dev, mi);
    AT(uint8_t *, self, 0x240) = AT(uint8_t *, self, 0x250) + toff;
    uint8_t *buf = VT(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, 0x20000, 0x80);
    const uint8_t *lut = g_gr_main + 0x20894c4;
    for (int z = 0; z < 32; z++)
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                const uint8_t *p = lut + z * 0xc00 + y * 0x60 + x * 3;
                uint32_t b2 = p[0] ^ 0x80u, b1 = p[1] ^ 0x80u, b0 = p[2] ^ 0x80u;
                AT(uint32_t, buf, z * 0x1000 + y * 0x80 + x * 4) = 0xff000000u | b2 << 16 | b1 << 8 | b0;
            }
    AT(uint16_t, ti, 6) = 1;
    GR_FN(0x18a57e0, void (*)(void *, void *, const void *, void *, uint64_t, uint64_t))(self + 0x168, dev, ti, self, toff, AT(uint64_t, self, 0x248));
    memset(vi, 0, sizeof vi);
    GR_FN(0x189c2c0, void (*)(void *))(vi);                          // (TextureViewInfo SetDefault)
    vi[0] = 2; AT(uint32_t, vi, 4) = 0xb01; AT(uint8_t *, vi, 0x30) = self + 0x168;
    GR_FN(0x18a5920, void (*)(void *, void *, const void *))(self + 0x120, dev, vi);
    int32_t region[6] = { 0, 0, 0, 0x20, 0x20, 0x20 };
    NVNCALL_GOT(0x2631770, nvnTextureWriteTexels, void (*)(const void *, const void *, const void *, const void *))(AT(void *, self, 0x170), NULL, region, buf);
    NVNCALL_GOT(0x2631790, nvnTextureFlushTexels, void (*)(const void *, const void *, const void *))(AT(void *, self, 0x170), NULL, region);
    VT(alloc, 0x18, void (*)(void *, void *))(alloc, buf);
}
