// The game renderer for Sword / Shield 1.3.2, part 2: the rest of the game's code that calls NVN, as host code (gr_api_sigfx.c has SiGfx's command recording):
//   SiGfx's (Silicon Studio, main+0x4f7000..0x564000) object creation and destruction, maps and flushes, state builders, its canvas (window / present) and its
//   compute path; Nintendo's nn::gfx 7.3.2 NVN backend (main+0x189c000..0x18a6000, 0x90 earlier in Sword) outside the command buffer methods gr_rec.c / gr_api.c
//   have; and the few gfl functions (main+0x5e0000..0x690000) that call NVN themselves. Each does exactly what the game's did, read from the ARM64 instructions,
//   with every NVN call made through NVNCALL_GOT (main+got: the GOT entry the game's ADRP / LDR reads, holding the address of the variable holding the function;
//   DM_GR=2 the host's implementation, else the game's pointer).
//
// Sword: SiGfx's and gfl's code is the same words at the same offsets (string ADD immediates and BLs into the nn block differ): SG_FN, shift 0. The nn block is
//   0x90 earlier in Sword: GR_FN.
#include "gr.h"
#include "gr_cl.h"
#include <stdint.h>
#include <string.h>

#define AT(T, p, o) (*(T *)((uint8_t *)(p) + (o)))
#define VT(obj, off, type) ((type)(*(void *const *)(*(uint8_t *const *)(obj) + (off))))   // a virtual function: the object's vptr + off
#define SG_FN(off, type) ((type)(void *)(g_gr_main + (off)))                              // a function outside the nn block (the same offset in Sword)
#define SIG2_STR(sh, sw) ((const char *)(g_gr_main + (g_gr_game == 2 ? (sw) : (sh))))     // a string of the game's (its address differs in Sword)
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);                                // (gr_rec.c: NULL unless this command buffer records into a gr list)

// ---------- Part R2-1: SiGfx's device (init, finalize, scratch memory, origin / depth modes), its canvas (window create / adopt / resize / release, present) and
//   the texture mip generation compute path ----------
// The SiGfx allocators (an object: vt+0x38 alloc(size, align, file, line), vt+0x48 free(p, file, line)); the debug file names differ in address in Sword
typedef void *(*sig2a_alloc_t)(void *, uint64_t, uint32_t, const char *, int);
typedef void (*sig2a_free_t)(void *, void *, const char *, int);
#define SIG2A_ALLOC(a, n, al, f, l) VT(a, 0x38, sig2a_alloc_t)(a, n, al, f, l)
#define SIG2A_FREE(a, p, f, l) VT(a, 0x48, sig2a_free_t)(a, p, f, l)
#define SIG2A_STR_DEV    SIG2_STR(0x1bd67ae, 0x1bd67ae)   // ".../SiGfx_NX_Device_Impl.cpp" (the same address in Sword)
#define SIG2A_STR_CANVAS SIG2_STR(0x1c14696, 0x1c1463e)   // ".../SiGfx_NX_Canvas_Impl.cpp"
#define SIG2A_STR_ARR    SIG2_STR(0x1c0a131, 0x1c0a0d9)   // "../../../../Include\SiCore/SiCore_Array.h"
#define SIG2A_RELEASE(o) VT(o, 0x18, void (*)(void *))(o)   // a SiGfx object's Release
#define SIG2A_MEMCPY(d, s, n) GR_FN(0x18fde50, void *(*)(void *, const void *, uint64_t))(d, s, n)   // (the game's memcpy: nn's block)

// a SiGfx memory pool description (0x58 bytes, as the game builds it on its stack): +0 size, +0x24 4, +0x30 flags, +0x48 / +0x50 -1, the rest 0
static void sig2a_pool_desc(uint8_t d[0x58], uint32_t size, uint32_t flags) {
    memset(d, 0, 0x58); AT(uint32_t, d, 0) = size; AT(uint32_t, d, 0x24) = 4; AT(uint32_t, d, 0x30) = flags; AT(int64_t, d, 0x48) = -1; AT(int64_t, d, 0x50) = -1;
}

// ---------- SiGfxNXDevice (vtable main+0x24ff750): +8 its allocator, +0x50.. the creation description (0xb6 bytes), +0x108 display count and +0x10c.. 0x48-byte
//   display descriptions, +0x2b8 the NVNdevice (0x3000 bytes, allocated), +0x2c0 / +0x2c4 API major / minor, +0x2c8 initialized, +0x2c9 not owned, +0x748 /
//   +0x750 / +0x758 the texture / sampler / second texture descriptor pools, +0x7a0 the scratch memory object, +0x7a8 its size, +0x7b0 / +0x7b8 its offsets ----------

// main+0x4f7d80 (Device [90]) / +0x4f7da0 ([91]): the NVN device's window origin mode / depth mode
int32_t sig2_dev_window_origin(uint8_t *dev) { return NVNCALL_GOT(0x2614390, nvnDeviceGetWindowOriginMode, int32_t (*)(void *))(AT(void *, dev, 0x2b8)); }
int32_t sig2_dev_depth_mode(uint8_t *dev) { return NVNCALL_GOT(0x2614398, nvnDeviceGetDepthMode, int32_t (*)(void *))(AT(void *, dev, 0x2b8)); }

// main+0x4f7e60 (Device [6]) Initialize(x1 kept at +0x230, desc (0xb6 bytes, copied to +0x50), n displays, their descriptions (0x48 bytes each)): the allocator
//   (main+0x5398f0), the NVN device (debug layer flags 0x75 when desc+8 bit 1), origin mode LOWER_LEFT 1 and depth mode 0..1 (1); API version 53.311 or later
//   (else 0); the debug callback (main+0x4f7240) with the debug layer; the device's descriptor pools (textures: GetInteger 0x11 / 0x24, samplers 0x12 / 0x25; sizes
//   + 0xd80: main+0x551980 / +0x551b00 and +0x552160 / +0x5522e0); +0x760..+0x798 zeroed; main+0x4f8350; an optional object (desc+0x53 → +0xa3: main+0x5513b0,
//   vt+0x28); the queues and command list (main+0x4f8710); the displays (or one default 1280 x 720); main+0x4f8860 / +0x4f89a0. 1 / 0
int sig2_dev_init(uint8_t *dev, void *x1, const uint8_t *desc, int32_t n, const uint8_t *disp) {
    AT(void *, dev, 0x230) = x1;
    SIG2A_MEMCPY(dev + 0x50, desc, 0xb6);
    dev[0x2c9] = 0;
    if (!(SG_FN(0x5398f0, uint32_t (*)(void *, int32_t))(AT(void *, dev, 8), 0) & 1)) return 0;
    void *al = AT(void *, dev, 8);
    void *nd = SIG2A_ALLOC(al, 0x3000, 0x10, SIG2A_STR_DEV, 0x174);
    AT(void *, dev, 0x2b8) = nd;
    if (!nd) return 0;
    uint32_t dbg = (uint32_t)(((int32_t)(AT(uint32_t, desc, 8) << 30)) >> 31) & 0x75;
    uint8_t b[0x40]; memset(b, 0, sizeof b);   // (the NVNdeviceBuilder on the stack)
    NVNCALL_GOT(0x26143a0, nvnDeviceBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x26143a8, nvnDeviceBuilderSetFlags, void (*)(void *, int32_t))(b, (int32_t)dbg);
    if ((NVNCALL_GOT(0x26143b0, nvnDeviceInitialize, uint32_t (*)(void *, const void *))(AT(void *, dev, 0x2b8), b) & 0xff) != 1) return 0;
    NVNCALL_GOT(0x26143b8, nvnDeviceSetWindowOriginMode, void (*)(void *, int32_t))(AT(void *, dev, 0x2b8), 1);
    NVNCALL_GOT(0x26143c0, nvnDeviceSetDepthMode, void (*)(void *, int32_t))(AT(void *, dev, 0x2b8), 1);
    void (*geti)(void *, int32_t, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *));
    geti(AT(void *, dev, 0x2b8), 0, (int32_t *)(dev + 0x2c0));
    geti(AT(void *, dev, 0x2b8), 1, (int32_t *)(dev + 0x2c4));
    if (AT(int32_t, dev, 0x2c0) != 0x35) return 0;
    if (AT(int32_t, dev, 0x2c4) < 0x137) return 0;
    dev[0x2c8] = 1;
    if (dbg & 1)
        NVNCALL_GOT(0x26143c8, nvnDeviceInstallDebugCallback, void (*)(void *, void *, void *, uint32_t))(AT(void *, dev, 0x2b8), *(void *const *)(void *)(g_gr_main + 0x26143d0), NULL, 1);
    int32_t v[4];   // (sp+0 GetInteger 0x12, +4 0x11, +8 0x25, +0xc 0x24)
    geti(AT(void *, dev, 0x2b8), 0x24, &v[3]);
    geti(AT(void *, dev, 0x2b8), 0x25, &v[2]);
    geti(AT(void *, dev, 0x2b8), 0x11, &v[1]);
    geti(AT(void *, dev, 0x2b8), 0x12, &v[0]);
    int32_t ns = v[0], nt = v[1] + 0xd80;
    al = AT(void *, dev, 8);
    void *p = SIG2A_ALLOC(al, 0x78, 0x10, SIG2A_STR_DEV, 0x1c9);
    SG_FN(0x551980, void (*)(void *))(p);
    AT(void *, dev, 0x748) = p;
    if (!p || !(SG_FN(0x551b00, uint32_t (*)(void *, void *, int32_t, int32_t))(p, dev, nt, v[1]) & 1)) return 0;
    al = AT(void *, dev, 8);
    p = SIG2A_ALLOC(al, 0x78, 0x10, SIG2A_STR_DEV, 0x1d0);
    SG_FN(0x552160, void (*)(void *))(p);
    AT(void *, dev, 0x750) = p;
    if (!p || !(SG_FN(0x5522e0, uint32_t (*)(void *, void *, int32_t, int32_t))(p, dev, ns + 0xd80, v[0]) & 1)) return 0;
    al = AT(void *, dev, 8);
    p = SIG2A_ALLOC(al, 0x78, 0x10, SIG2A_STR_DEV, 0x1d7);
    SG_FN(0x551980, void (*)(void *))(p);
    AT(void *, dev, 0x758) = p;
    if (!p || !(SG_FN(0x551b00, uint32_t (*)(void *, void *, int32_t, int32_t))(p, dev, nt, v[1]) & 1)) return 0;
    for (uint32_t o = 0x760; o <= 0x798; o += 8) AT(uint64_t, dev, o) = 0;
    SG_FN(0x4f8350, void (*)(void *))(dev);
    if (dev[0xa3]) {
        al = AT(void *, dev, 8);
        void *q = SIG2A_ALLOC(al, 0x78, 0x10, SIG2A_STR_DEV, 0x908);
        SG_FN(0x5513b0, void (*)(void *, void *))(q, dev);
        AT(void *, dev, 0x398) = q;
        VT(q, 0x28, void (*)(void *))(q);
    }
    if (!(SG_FN(0x4f8710, uint32_t (*)(void *))(dev) & 1)) return 0;
    if (n < 1) {   // (one default display: 1280 x 720)
        AT(uint64_t, dev, 0x110) = 0; AT(uint32_t, dev, 0x118) = 0x500; AT(uint32_t, dev, 0x11c) = 0x2d0; AT(uint32_t, dev, 0x120) = 0x500; AT(uint32_t, dev, 0x124) = 0x2d0;
        AT(uint32_t, dev, 0x128) = 1; AT(uint32_t, dev, 0x12c) = 0x1c; AT(uint32_t, dev, 0x130) = 0x2d; AT(uint32_t, dev, 0x108) = 1;
        AT(uint64_t, dev, 0x13c) = 0; AT(uint64_t, dev, 0x144) = 0x100000001ull; AT(uint32_t, dev, 0x14c) = 0; AT(uint16_t, dev, 0x150) = 1;
    } else {
        for (int32_t i = 0; i < n; i++) memcpy(dev + 0x10c + 0x48 * i, disp + 0x48 * i, 0x48);
        AT(int32_t, dev, 0x108) = n;
    }
    SG_FN(0x4f8860, void (*)(void *))(dev);
    SG_FN(0x4f89a0, void (*)(void *))(dev);
    return 1;
}

// main+0x4f9350 (Device [9]) Finalize: main+0x4cde60(main+0x4cbf70(dev), dev), main+0x4f9530; the displays' objects (+0x278.., vt+0x98 then Release) and +0x268 /
//   +0x260 / +0x258 released; main+0x4f7a10; +0x398 released; main+0x4f7bd0; +0x250 released; the descriptor pools +0x748 / +0x750 destroyed (main+0x5519c0 /
//   +0x5521a0) and freed; the NVN device finalized and freed when owned (+0x2c9 clear); then the base's (main+0x539940, empty)
void sig2_dev_finalize(uint8_t *dev) {
    void *r = SG_FN(0x4cbf70, void *(*)(void *))(dev);
    SG_FN(0x4cde60, void (*)(void *, void *))(r, dev);
    SG_FN(0x4f9530, void (*)(void *))(dev);
    if (AT(int32_t, dev, 0x108) >= 1) {
        int32_t n = AT(int32_t, dev, 0x108);
        for (int64_t i = 0; i < n; i++) {
            void *o = AT(void *, dev, 0x278 + 8 * i);
            if (o) { VT(o, 0x98, void (*)(void *))(o); SIG2A_RELEASE(o); n = AT(int32_t, dev, 0x108); }
            AT(void *, dev, 0x278 + 8 * i) = NULL;
        }
    }
    static const uint16_t rel1[3] = { 0x268, 0x260, 0x258 };
    for (int k = 0; k < 3; k++) { void *o = AT(void *, dev, rel1[k]); if (o) { SIG2A_RELEASE(o); AT(void *, dev, rel1[k]) = NULL; } }
    SG_FN(0x4f7a10, void (*)(void *))(dev);
    { void *o = AT(void *, dev, 0x398); if (o) { SIG2A_RELEASE(o); AT(void *, dev, 0x398) = NULL; } }
    SG_FN(0x4f7bd0, void (*)(void *))(dev);
    { void *o = AT(void *, dev, 0x250); if (o) { SIG2A_RELEASE(o); AT(void *, dev, 0x250) = NULL; } }
    void *p = AT(void *, dev, 0x748);
    if (p) { void *al = AT(void *, dev, 8); if (al) { SG_FN(0x5519c0, void (*)(void *))(p); SIG2A_FREE(al, p, SIG2A_STR_DEV, 0x303); } AT(void *, dev, 0x748) = NULL; }
    p = AT(void *, dev, 0x750);
    if (p) { void *al = AT(void *, dev, 8); if (al) { SG_FN(0x5521a0, void (*)(void *))(p); SIG2A_FREE(al, p, SIG2A_STR_DEV, 0x304); } AT(void *, dev, 0x750) = NULL; }
    if (!dev[0x2c9] && AT(void *, dev, 0x2b8)) {
        NVNCALL_GOT(0x26143d8, nvnDeviceFinalize, void (*)(void *))(AT(void *, dev, 0x2b8));
        void *nd = AT(void *, dev, 0x2b8);
        if (nd) { void *al = AT(void *, dev, 8); if (al) SIG2A_FREE(al, nd, SIG2A_STR_DEV, 0x309); AT(void *, dev, 0x2b8) = NULL; }
        AT(void *, dev, 0x2b8) = NULL; dev[0x2c8] = 0;
    }
    SG_FN(0x539940, void (*)(void *))(dev);
}

// main+0x4fb140: the shader scratch memory. +0x7a8 = desc +0xf4 (nothing more when < 1), at least the device's minimum (GetInteger 0x1a), rounded up to its
//   alignment (0x19); a memory object (vt+0xf0(0, NULL)) → +0x7a0, initialized with a pool of that size (flags 0xa1, vt+0x40); a block of it (main+0x553070 →
//   +0x7b0) and its aligned offset +0x7b8. 1 / 0
int sig2_dev_scratch_init(uint8_t *dev) {
    void *nd = AT(void *, dev, 0x2b8);
    int32_t align = 0;
    int32_t want = AT(int32_t, dev, 0xf4);
    AT(int32_t, dev, 0x7a8) = want;
    if (want < 1) return 1;
    int32_t minsz = 0;
    void (*geti)(void *, int32_t, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *));
    geti(nd, 0x1a, &minsz);
    geti(nd, 0x19, &align);
    if (!(AT(int32_t, dev, 0x7a8) > minsz)) AT(int32_t, dev, 0x7a8) = minsz;
    void *mo = VT(dev, 0xf0, void *(*)(void *, int32_t, void *))(dev, 0, NULL);
    AT(void *, dev, 0x7a0) = mo;
    int64_t a = align, size = ((int64_t)AT(int32_t, dev, 0x7a8) + a - 1) & -a;
    uint8_t d[0x58]; sig2a_pool_desc(d, (uint32_t)size, 0xa1);
    if (!(VT(mo, 0x40, uint32_t (*)(void *, void *))(mo, d) & 1)) return 0;
    if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, int64_t, void *))(AT(void *, dev, 0x7a0), (int64_t)(int32_t)size, (int64_t)align, dev + 0x7b0) & 1)) return 0;
    AT(int64_t, dev, 0x7b8) = (AT(int64_t, dev, 0x7b0) + (int64_t)align - 1) & -(int64_t)align;
    return 1;
}

// ---------- SiGfxNXCanvas (vtable main+0x24ffaf0): +0x10 its allocator, +0x20 the device, +0x30 / +0x388 the native window, +0x88 / +0x8c the size, +0x98 the
//   texture count, +0xc0.. the description (0x48 bytes: +0xc / +0x10 size, +0x1c buffer count - 2, +0x20 format, +0x3c present interval), +0x114 / +0x118 the
//   acquired / next texture index, +0x11c / +0x120.. +0x148 / +0x150.. +0x170 / +0x178.. render target objects, +0x198 the NVNwindow (0x180 bytes, allocated),
//   +0x1a0 an array of NVNtexture* (count +0x1b0, capacity +0x1b8, data +0x1c8, begin / end +0x1d0 / +0x1d8, allocator +0x1a8, +0x1e8 not owned), +0x1f0 the same
//   for NVNtextureView* (+0x200, +0x208, +0x218, +0x220 / +0x228, +0x1f8, +0x238), +0x240 the memory object, +0x248.. 16-byte blocks of it {offset, aligned},
//   +0x288 the NVNtextureBuilder, +0x308 the NVNwindowBuilder, +0x348 the acquire NVNsync, +0x390 a 1920 x 1080 texture's storage size, +0x398 created ----------

// the two arrays sized to n (main+0x4fe300 / +0x4fe4a0 grow them), as the create and resize paths do it
static void sig2a_canvas_arrays(uint8_t *c, uint64_t n) {
    if (AT(uint64_t, c, 0x1b0) != n) {
        if (AT(uint64_t, c, 0x1b8) > n || (SG_FN(0x4fe300, uint32_t (*)(void *, uint64_t, int32_t))(c + 0x1a0, n, 1) & 1)) {
            AT(uint64_t, c, 0x1b0) = n;
            if ((uint32_t)n) { uint8_t *d = AT(uint8_t *, c, 0x1c8); AT(uint8_t *, c, 0x1d0) = d; AT(uint8_t *, c, 0x1d8) = d + n * 8; }
            else { AT(uint64_t, c, 0x1d0) = 0; AT(uint64_t, c, 0x1d8) = 0; }
        } else { AT(uint64_t, c, 0x1b0) = 0; AT(uint64_t, c, 0x1d0) = 0; AT(uint64_t, c, 0x1d8) = 0; }
    }
    if (AT(uint64_t, c, 0x200) != n) {
        if (AT(uint64_t, c, 0x208) > n || (SG_FN(0x4fe4a0, uint32_t (*)(void *, uint64_t, int32_t))(c + 0x1f0, n, 1) & 1)) {
            AT(uint64_t, c, 0x200) = n;
            if ((uint32_t)n) { uint8_t *d = AT(uint8_t *, c, 0x218); AT(uint8_t *, c, 0x220) = d; AT(uint8_t *, c, 0x228) = d + n * 8; }
            else { AT(uint64_t, c, 0x228) = 0; AT(uint64_t, c, 0x220) = 0; }
        } else { AT(uint64_t, c, 0x200) = 0; AT(uint64_t, c, 0x228) = 0; AT(uint64_t, c, 0x220) = 0; }
    }
}
// the two arrays' storage freed (unless not owned) and both emptied
static void sig2a_canvas_arrays_free(uint8_t *c) {
    if (!(c[0x1e8] & 1)) {
        void *p = AT(void *, c, 0x1c8);
        if (p) { void *al = AT(void *, c, 0x1a8); if (al) SIG2A_FREE(al, p, SIG2A_STR_ARR, 0x5f2); AT(void *, c, 0x1c8) = NULL; }
    }
    AT(uint64_t, c, 0x1b0) = 0; AT(uint64_t, c, 0x1b8) = 0; AT(uint64_t, c, 0x1e8) = 0; AT(uint64_t, c, 0x1d0) = 0; AT(uint64_t, c, 0x1d8) = 0; AT(uint64_t, c, 0x1c8) = 0;
    if (!(c[0x238] & 1)) {
        void *p = AT(void *, c, 0x218);
        if (p) { void *al = AT(void *, c, 0x1f8); if (al) SIG2A_FREE(al, p, SIG2A_STR_ARR, 0x5f2); AT(void *, c, 0x218) = NULL; }
    }
    AT(uint64_t, c, 0x200) = 0; AT(uint64_t, c, 0x208) = 0; AT(uint64_t, c, 0x238) = 0; AT(uint64_t, c, 0x218) = 0; AT(uint64_t, c, 0x220) = 0; AT(uint64_t, c, 0x228) = 0;
}
// a failed create / resize: textures 0..n-1 finalized (each, set or not, as the game does) and freed with their views (the allocator's debug lines l1 / l2), then
//   the arrays
static void sig2a_canvas_unwind(uint8_t *c, int64_t n, int l1, int l2) {
    for (int64_t j = 0; j < n; j++) {
        NVNCALL_GOT(0x2614490, nvnTextureFinalize, void (*)(void *))(AT(void **, c, 0x1c8)[j]);
        void *t = AT(void **, c, 0x1c8)[j];
        if (t) { void *al = AT(void *, c, 0x10); if (al) SIG2A_FREE(al, t, SIG2A_STR_CANVAS, l1); AT(void **, c, 0x1c8)[j] = NULL; }
        void *v = AT(void **, c, 0x218)[j];
        if (v) { void *al = AT(void *, c, 0x10); if (al) SIG2A_FREE(al, v, SIG2A_STR_CANVAS, l2); AT(void **, c, 0x218)[j] = NULL; }
    }
    sig2a_canvas_arrays_free(c);
}
// release / resize: for each of the +0x98 textures that is set: finalized and freed with its view (lines l1 / l2); every block +0x248.. given back (main+0x5530c0)
//   and cleared; then the arrays
static void sig2a_canvas_textures_release(uint8_t *c, int l1, int l2) {
    for (int64_t i = 0; i < AT(int32_t, c, 0x98); i++) {
        void *t = AT(void **, c, 0x1c8)[i];
        if (t) {
            NVNCALL_GOT(0x2614490, nvnTextureFinalize, void (*)(void *))(t);
            t = AT(void **, c, 0x1c8)[i];
            if (t) { void *al = AT(void *, c, 0x10); if (al) SIG2A_FREE(al, t, SIG2A_STR_CANVAS, l1); AT(void **, c, 0x1c8)[i] = NULL; }
            void *v = AT(void **, c, 0x218)[i];
            if (v) { void *al = AT(void *, c, 0x10); if (al) SIG2A_FREE(al, v, SIG2A_STR_CANVAS, l2); AT(void **, c, 0x218)[i] = NULL; }
        }
        uint8_t *blk = c + 0x248 + 16 * i;
        SG_FN(0x5530c0, void (*)(void *, uint64_t))(AT(void *, c, 0x240), AT(uint64_t, blk, 0));
        AT(uint64_t, blk, 0) = 0; AT(uint64_t, blk, 8) = 0;
    }
    sig2a_canvas_arrays_free(c);
}
// the n swap textures: blocks of the memory object (main+0x553070, aligned), each texture (0xc0 bytes, zeroed) initialized from the builder +0x288 on its block,
//   and a view (0x28 bytes, zeroed) with the texture's format, levels and target. Returns n when all were made, else the index that failed: -1 a block
//   (nothing unwound), else i (texture i failed: 0..i-1 unwound by the caller)
static int64_t sig2a_canvas_textures(uint8_t *c, int64_t n, int64_t asize, int64_t align, int ltex, int lview, int *tex_failed) {
    void *tb = c + 0x288;
    *tex_failed = 0;
    for (int64_t i = 0; i < n; i++) {
        uint8_t *blk = c + 0x248 + 16 * i;
        if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, int64_t, void *))(AT(void *, c, 0x240), (int64_t)(int32_t)asize, align, blk) & 1)) return -1;
        AT(uint64_t, blk, 8) = (AT(uint64_t, blk, 0) + (uint64_t)(align - 1)) & (uint64_t)-align;
        void *al = AT(void *, c, 0x10);
        void *t = SIG2A_ALLOC(al, 0xc0, 0x10, SIG2A_STR_CANVAS, ltex);
        memset(t, 0, 0xc0);
        AT(void **, c, 0x1c8)[i] = t;
        void *mo = AT(void *, c, 0x240);
        void *pool = VT(mo, 0x80, void *(*)(void *))(mo);
        NVNCALL_GOT(0x2614438, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(tb, pool, AT(int64_t, blk, 8));
        if ((NVNCALL_GOT(0x2614440, nvnTextureInitialize, uint32_t (*)(void *, const void *))(AT(void **, c, 0x1c8)[i], tb) & 0xff) != 1) { *tex_failed = 1; return i; }
        al = AT(void *, c, 0x10);
        void *v = SIG2A_ALLOC(al, 0x28, 0x10, SIG2A_STR_CANVAS, lview);
        memset(v, 0, 0x28);
        AT(void **, c, 0x218)[i] = v;
        NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(AT(void **, c, 0x218)[i]);
        v = AT(void **, c, 0x218)[i];
        int32_t f = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(const void *))(AT(void **, c, 0x1c8)[i]);
        NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(v, f);
        v = AT(void **, c, 0x218)[i];
        int32_t lv = NVNCALL_GOT(0x2613ae0, nvnTextureGetLevels, int32_t (*)(const void *))(AT(void **, c, 0x1c8)[i]);
        NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(v, 0, lv);
        v = AT(void **, c, 0x218)[i];
        int32_t tg = NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(const void *))(AT(void **, c, 0x1c8)[i]);
        NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, tg);
    }
    return n;
}
// the texture builder +0x288 for the swap textures (flags 9: DISPLAY | COMPRESSIBLE, target 2D, the format main+0x562f90 gives for SiGfx's
//   format fmt); +0x390 = the storage size at 1920 x 1080, then the real size w x h
static void sig2a_canvas_builder(uint8_t *c, void *nd, int32_t fmt, int32_t w0, int32_t h0, int32_t w, int32_t h) {
    void *tb = c + 0x288;
    NVNCALL_GOT(0x26143f8, nvnTextureBuilderSetDefaults, void (*)(void *))(tb);
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, nd);
    NVNCALL_GOT(0x2614408, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(tb, 9);
    NVNCALL_GOT(0x2614410, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(tb, 1);
    int32_t f = SG_FN(0x562f90, int32_t (*)(int32_t))(fmt);
    NVNCALL_GOT(0x2614418, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(tb, f);
    void (*size2d)(void *, int32_t, int32_t) = NVNCALL_GOT(0x2614420, nvnTextureBuilderSetSize2D, void (*)(void *, int32_t, int32_t));
    size2d(tb, w0, h0);
    AT(uint64_t, c, 0x390) = NVNCALL_GOT(0x2614428, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(tb);
    size2d(tb, w, h);
}
// the render target objects for the +0x11c targets (0x30 bytes each: main+0x555170 / +0x555210, vt+0x40, vt+0x50 → its slot = +0x150 + 8i, vt+0x48) → +0x178..
static void sig2a_canvas_targets(uint8_t *c) {
    int32_t n = AT(int32_t, c, 0x11c);
    AT(int32_t, c, 0x170) = n;
    if (n < 1) return;
    int64_t i = 0;
    do {
        void *al = AT(void *, c, 0x10);
        void *o = SIG2A_ALLOC(al, 0x30, 0x10, SIG2A_STR_CANVAS, 0x503);
        SG_FN(0x555170, void (*)(void *, void *, void *))(o, AT(void *, c, 0x10), AT(void *, c, 0x20));
        SG_FN(0x555210, void (*)(void *, int32_t))(o, 1);
        VT(o, 0x40, void (*)(void *))(o);
        void *tv = AT(void *, c, 0x150 + 8 * i);
        *VT(o, 0x50, void **(*)(void *))(o) = tv;
        VT(o, 0x48, void (*)(void *))(o);
        AT(void *, c, 0x178 + 8 * i) = o;
        i++;
    } while (i < AT(int32_t, c, 0x170));
}
// the first acquire: sync +0x348 on the device's NVN device, AcquireTexture into +0x114, +0x118 = the next index (mod n), wait. 1 / 0
static int sig2a_canvas_acquire(uint8_t *c, void *nd, int32_t n) {
    if ((NVNCALL_GOT(0x2614478, nvnSyncInitialize, uint32_t (*)(void *, void *))(c + 0x348, nd) & 0xff) != 1) return 0;
    NVNCALL_GOT(0x2614480, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(AT(void *, c, 0x198), c + 0x348, (int32_t *)(c + 0x114));
    AT(int32_t, c, 0x118) = (AT(int32_t, c, 0x114) + 1) % n;
    NVNCALL_GOT(0x2614488, nvnSyncWait, int32_t (*)(void *, uint64_t))(c + 0x348, UINT64_MAX);
    return 1;
}
// the window builder +0x308 and the window +0x198: device, native window, the n textures, the present interval
static uint32_t sig2a_canvas_window(uint8_t *c, void *nd, void *nw, int32_t n, int32_t interval) {
    void *wb = c + 0x308;
    NVNCALL_GOT(0x2614448, nvnWindowBuilderSetDefaults, void (*)(void *))(wb);
    NVNCALL_GOT(0x2614450, nvnWindowBuilderSetDevice, void (*)(void *, void *))(wb, nd);
    NVNCALL_GOT(0x2614458, nvnWindowBuilderSetNativeWindow, void (*)(void *, void *))(wb, nw);
    NVNCALL_GOT(0x2614460, nvnWindowBuilderSetTextures, void (*)(void *, int32_t, void *const *))(wb, n, AT(void *const *, c, 0x1c8));
    NVNCALL_GOT(0x2614468, nvnWindowBuilderSetPresentInterval, void (*)(void *, int32_t))(wb, interval);
    return NVNCALL_GOT(0x2614470, nvnWindowInitialize, uint32_t (*)(void *, const void *))(AT(void *, c, 0x198), wb);
}
// the pool for n textures: the builder's storage alignment, the aligned size; the memory object (this vt+0x28 → vt+0xf0(0, NULL)) → +0x240 initialized with
//   (aligned size + alignment) * n bytes (flags 0xa1). 1 / 0
static int sig2a_canvas_pool(uint8_t *c, int64_t n, int64_t *asize, int64_t *align) {
    int64_t a = (int64_t)NVNCALL_GOT(0x2614430, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(c + 0x288);
    *align = a; *asize = (int64_t)((AT(uint64_t, c, 0x390) + (uint64_t)(a - 1)) & (uint64_t)-a);
    void *s = VT(c, 0x28, void *(*)(void *))(c);
    void *mo = VT(s, 0xf0, void *(*)(void *, int32_t, void *))(s, 0, NULL);
    AT(void *, c, 0x240) = mo;
    uint8_t d[0x58]; sig2a_pool_desc(d, ((uint32_t)*asize + (uint32_t)a) * (uint32_t)n, 0xa1);   // (32-bit, as the game multiplies)
    return VT(mo, 0x40, uint32_t (*)(void *, void *))(mo, d) & 1;
}

// main+0x4fbbd0: create the canvas with its own swap textures (desc +0x1c + 2 of them): the native window (+0x30 / +0x388), the description (+0xc0), the NVNwindow
//   (0x180 bytes), the texture builder, the arrays, the pool, the textures, the window (unwound on failure), created (+0x398), main+0x4fc580 / +0x4fc840, the
//   targets, the first acquire. 1 / 0
int sig2_canvas_create(uint8_t *c, void *nw, const uint8_t *desc) {
    AT(void *, c, 0x30) = nw; AT(void *, c, 0x388) = nw;
    memcpy(c + 0xc0, desc, 0x48);
    void *dv = AT(void *, c, 0x20);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    int64_t n0 = AT(int32_t, desc, 0x1c);
    void *al = AT(void *, c, 0x10);
    void *w = SIG2A_ALLOC(al, 0x180, 0x10, SIG2A_STR_CANVAS, 0x85);
    AT(void *, c, 0x198) = w;
    if (!w) return 0;
    int64_t n = n0 + 2;
    sig2a_canvas_builder(c, nd, AT(int32_t, desc, 0x20), 0x780, 0x438, AT(int32_t, desc, 0xc), AT(int32_t, desc, 0x10));
    sig2a_canvas_arrays(c, (uint64_t)n);
    int64_t asize, align;
    if (!sig2a_canvas_pool(c, n, &asize, &align)) return 0;
    if (n0 > -2) {
        int tf; int64_t r = sig2a_canvas_textures(c, n, asize, align, 0xb6, 0xc8, &tf);
        if (r < 0) return 0;
        if (tf) { sig2a_canvas_unwind(c, r, 0xbe, 0xbf); return 0; }
    }
    if ((sig2a_canvas_window(c, nd, nw, (int32_t)n, AT(int32_t, desc, 0x3c)) & 0xff) != 1) {
        sig2a_canvas_unwind(c, n0 >= -1 ? n : 0, 0xdd, 0xde);
        return 0;
    }
    c[0x398] = 1;
    SG_FN(0x4fc580, void (*)(void *))(c);
    SG_FN(0x4fc840, void (*)(void *))(c);
    sig2a_canvas_targets(c);
    return sig2a_canvas_acquire(c, nd, (int32_t)n);
}

// main+0x4fc950: adopt an existing NVNwindow (its native window → +0x30 / +0x388), the description (+0xc0), a new NVNwindow allocation (+0x198, 0x180 bytes; as
//   the game does it, the window passed is not stored), created, main+0x4fc580 / +0x4fc840, the targets, and the first acquire with desc +0x1c + 2 textures. 1 / 0
int sig2_canvas_adopt(uint8_t *c, void *win, const uint8_t *desc) {
    void *nw = NVNCALL_GOT(0x2614498, nvnWindowGetNativeWindow, void *(*)(const void *))(win);
    AT(void *, c, 0x30) = nw; AT(void *, c, 0x388) = nw;
    memcpy(c + 0xc0, desc, 0x48);
    void *al = AT(void *, c, 0x10);
    void *w = SIG2A_ALLOC(al, 0x180, 0x10, SIG2A_STR_CANVAS, 0x110);
    AT(void *, c, 0x198) = w;
    if (!w) return 0;
    c[0x398] = 1;
    SG_FN(0x4fc580, void (*)(void *))(c);
    SG_FN(0x4fc840, void (*)(void *))(c);
    sig2a_canvas_targets(c);
    void *dv = AT(void *, c, 0x20);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    return sig2a_canvas_acquire(c, nd, AT(int32_t, desc, 0x1c) + 2);
}

// the render target objects released: +0x178.. (count +0x170), then +0x150.. (+0x148), +0x140, +0x120.. (+0x11c) in the release order; the counts zeroed
static void sig2a_release_list(uint8_t *c, uint32_t cnt, uint32_t arr) {
    int32_t n = AT(int32_t, c, cnt);
    for (int64_t i = 0; i < n; i++) {
        void *o = AT(void *, c, arr + 8 * i);
        if (o) { SIG2A_RELEASE(o); AT(void *, c, arr + 8 * i) = NULL; n = AT(int32_t, c, cnt); }
    }
}

// main+0x4fccd0 (Canvas [20]) Release: when created, the acquire waited for, the window finalized and freed, the textures released, the sync finalized,
//   +0x398 = 0; then the memory object and the render target objects released
void sig2_canvas_release(uint8_t *c) {
    if (c[0x398]) {
        NVNCALL_GOT(0x2614488, nvnSyncWait, int32_t (*)(void *, uint64_t))(c + 0x348, UINT64_MAX);
        void *w = AT(void *, c, 0x198);
        if (w) {
            NVNCALL_GOT(0x26144a0, nvnWindowFinalize, void (*)(void *))(w);
            w = AT(void *, c, 0x198);
            if (w) { void *al = AT(void *, c, 0x10); if (al) SIG2A_FREE(al, w, SIG2A_STR_CANVAS, 0x1d3); AT(void *, c, 0x198) = NULL; }
        }
        sig2a_canvas_textures_release(c, 0x1db, 0x1dc);
        NVNCALL_GOT(0x26144a8, nvnSyncFinalize, void (*)(void *))(c + 0x348);
        c[0x398] = 0;
    }
    void *o = AT(void *, c, 0x240);
    if (o) { SIG2A_RELEASE(o); AT(void *, c, 0x240) = NULL; }
    sig2a_release_list(c, 0x170, 0x178);
    AT(int32_t, c, 0x170) = 0;
    sig2a_release_list(c, 0x148, 0x150);
    AT(int32_t, c, 0x148) = 0;
    o = AT(void *, c, 0x140);
    if (o) { SIG2A_RELEASE(o); AT(void *, c, 0x140) = NULL; }
    sig2a_release_list(c, 0x11c, 0x120);
    AT(int32_t, c, 0x11c) = 0;
}

// main+0x4fd010 (Canvas [23]) Present: the device's queue (+0x20 vt+0x98 → vt+0x80 the NVNqueue) presents texture +0x114; the next one is acquired into +0x114
//   (sync +0x348), +0x118 = +0x114 + 1 mod +0x11c, waited for; then main+0x4ceb60(main+0x4cbf70()). 1
int sig2_canvas_present(uint8_t *c) {
    void *dv = AT(void *, c, 0x20);
    void *q = VT(dv, 0x98, void *(*)(void *))(dv);
    void *nq = VT(q, 0x80, void *(*)(void *))(q);
    NVNCALL_GOT(0x26144b0, nvnQueuePresentTexture, void (*)(void *, void *, int32_t))(nq, AT(void *, c, 0x198), AT(int32_t, c, 0x114));
    NVNCALL_GOT(0x2614480, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(AT(void *, c, 0x198), c + 0x348, (int32_t *)(c + 0x114));
    AT(int32_t, c, 0x118) = (AT(int32_t, c, 0x114) + 1) % AT(int32_t, c, 0x11c);
    int32_t r = NVNCALL_GOT(0x2614488, nvnSyncWait, int32_t (*)(void *, uint64_t))(c + 0x348, UINT64_MAX);
    void *s = SG_FN(0x4cbf70, void *(*)(int64_t))((int64_t)r);   // (x0 still holds SyncWait's result, as in the game)
    SG_FN(0x4ceb60, void (*)(void *))(s);
    return 1;
}

// main+0x4fd130 (Canvas [27]) Resize(w, h): nothing (0) unless created and the size changes. The render target objects released, the acquire waited for, the
//   window finalized (its allocation kept), the textures released, the sync finalized, the memory object released; then everything made again at w x h with
//   +0x98 textures (as create, the window's native window +0x388 and present interval +0xfc), and +0x88 / +0x8c = w / h. 1 / 0
int sig2_canvas_resize(uint8_t *c, int32_t w, int32_t h) {
    if (!c[0x398]) return 0;
    if (AT(int32_t, c, 0x88) == w && AT(int32_t, c, 0x8c) == h) return 0;
    sig2a_release_list(c, 0x170, 0x178);
    void *o = AT(void *, c, 0x140);
    AT(int32_t, c, 0x170) = 0;
    if (o) { SIG2A_RELEASE(o); AT(void *, c, 0x140) = NULL; }
    sig2a_release_list(c, 0x11c, 0x120);
    AT(int32_t, c, 0x11c) = 0;
    sig2a_release_list(c, 0x148, 0x150);
    void *dv = AT(void *, c, 0x20);
    AT(int32_t, c, 0x148) = 0;
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    int64_t n = AT(int32_t, c, 0x98);
    NVNCALL_GOT(0x2614488, nvnSyncWait, int32_t (*)(void *, uint64_t))(c + 0x348, UINT64_MAX);
    if (AT(void *, c, 0x198)) NVNCALL_GOT(0x26144a0, nvnWindowFinalize, void (*)(void *))(AT(void *, c, 0x198));
    sig2a_canvas_textures_release(c, 0x27a, 0x27b);
    NVNCALL_GOT(0x26144a8, nvnSyncFinalize, void (*)(void *))(c + 0x348);
    o = AT(void *, c, 0x240);
    if (o) { SIG2A_RELEASE(o); AT(void *, c, 0x240) = NULL; }
    sig2a_canvas_builder(c, nd, AT(int32_t, c, 0xe0), w, h, w, h);
    sig2a_canvas_arrays(c, (uint64_t)n);
    int64_t asize, align;
    if (!sig2a_canvas_pool(c, n, &asize, &align)) return 0;
    if ((int32_t)n >= 1) {
        int tf; int64_t r = sig2a_canvas_textures(c, n, asize, align, 0x2b4, 0x2c6, &tf);
        if (r < 0) return 0;
        if (tf) { sig2a_canvas_unwind(c, r, 0x2bc, 0x2bd); return 0; }
    }
    if ((sig2a_canvas_window(c, nd, AT(void *, c, 0x388), (int32_t)n, AT(int32_t, c, 0xfc)) & 0xff) != 1) {
        sig2a_canvas_unwind(c, (int32_t)n >= 1 ? (int64_t)(uint32_t)n : 0, 0x2db, 0x2dc);
        return 0;
    }
    SG_FN(0x4fc580, void (*)(void *))(c);
    SG_FN(0x4fc840, void (*)(void *))(c);
    sig2a_canvas_targets(c);
    if (!sig2a_canvas_acquire(c, nd, (int32_t)n)) return 0;
    AT(int32_t, c, 0x88) = w; AT(int32_t, c, 0x8c) = h;
    return 1;
}

// ---------- SiGfxNXTexture [31] main+0x561280 GenerateMips(draw context): a compute pass (program 0x4b of the device's library: this vt+0x28 → vt+0x170) that
//   writes each mip from the one above (8 x 8 groups, image bindings 0 / 1 of the compute stage, a barrier 0x10 (ORDER_FRAGMENTS?) after each). Image handles
//   for the +0x358 mip views (+0x370..): registered in the device's texture pool (main+0x4fb2e0 → +0x3c0 IDs, +0x410 handles via GetImageHandle) unless already
//   there (+0x3f8). Without handles already, it records on the device's own command list (vt+0x2e0, queue vt+0x2d8) and submits, waits, and unregisters them
//   (main+0x4fb370); else on the draw context's command buffer (vt+0x330). Returns 1, or the wait's result ----------
int sig2_tex_gen_mips(uint8_t *t, void *dc) {
    void *cb = VT(dc, 0x330, void *(*)(void *))(dc);
    int own = 0; void *cl = NULL, *q = NULL; void *one = NULL;
    if (!AT(uint64_t, t, 0x3f8)) {
        uint64_t n = AT(uint64_t, t, 0x358);
        if (n) {
            if (AT(uint64_t, t, 0x400) > n || (SG_FN(0x562820, uint32_t (*)(void *, uint64_t, int32_t))(t + 0x3e8, n, 1) & 1)) {
                uint8_t *d = AT(uint8_t *, t, 0x410); AT(uint8_t *, t, 0x418) = d; AT(uint64_t, t, 0x3f8) = n; AT(uint8_t *, t, 0x420) = d + n * 8;
            } else { AT(uint64_t, t, 0x3f8) = 0; AT(uint64_t, t, 0x420) = 0; AT(uint64_t, t, 0x418) = 0; }
            n = AT(uint64_t, t, 0x358);
        }
        if (AT(uint64_t, t, 0x3a8) != n) {
            if (AT(uint64_t, t, 0x3b0) > n || (SG_FN(0x4e34e0, uint32_t (*)(void *, uint64_t, int32_t))(t + 0x398, n, 1) & 1)) {
                AT(uint64_t, t, 0x3a8) = n;
                if (n) { uint8_t *d = AT(uint8_t *, t, 0x3c0); AT(uint8_t *, t, 0x3c8) = d; AT(uint8_t *, t, 0x3d0) = d + n * 4; }
                else { AT(uint64_t, t, 0x3d0) = 0; AT(uint64_t, t, 0x3c8) = 0; }
            } else { AT(uint64_t, t, 0x3a8) = 0; AT(uint64_t, t, 0x3d0) = 0; AT(uint64_t, t, 0x3c8) = 0; }
        }
        if (AT(int32_t, t, 0x358) >= 1) {
            uint64_t (*imh)(void *, int32_t) = NVNCALL_GOT(0x2614698, nvnDeviceGetImageHandle, uint64_t (*)(void *, int32_t));
            int64_t i = 0;
            do {
                int32_t id = SG_FN(0x4fb2e0, int32_t (*)(void *, void *, void *))(AT(void *, t, 0x28), AT(void *, t, 0x328), AT(void **, t, 0x370)[i]);
                AT(int32_t *, t, 0x3c0)[i] = id;
                void *dv = AT(void *, t, 0x28);
                void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
                AT(uint64_t *, t, 0x410)[i] = imh(nd, AT(int32_t *, t, 0x3c0)[i]);
                i++;
            } while (i < AT(int32_t, t, 0x358));
        }
        void *dv = AT(void *, t, 0x28);
        cl = VT(dv, 0x2e0, void *(*)(void *))(dv);
        one = cl;
        cb = VT(cl, 0x78, void *(*)(void *))(cl);
        dv = AT(void *, t, 0x28);
        q = VT(dv, 0x2d8, void *(*)(void *))(dv);
        VT(q, 0x40, int (*)(void *))(q);
        NVNCALL_GOT(0x2614748, nvnCommandBufferBeginRecording, void (*)(void *))(cb);
        SG_FN(0x4fb410, void (*)(void *, void *))(AT(void *, t, 0x28), cb);   // (the device's texture pool set on it: main+0x552140)
        own = 1;
    }
    void *lib = VT(t, 0x28, void *(*)(void *))(t);
    void *prog = VT(lib, 0x170, void *(*)(void *, int32_t))(lib, 0x4b);
    void *np = VT(prog, 0x130, void *(*)(void *))(prog);
    int32_t st = VT(prog, 0x138, int32_t (*)(void *))(prog);
    NVNCALL_GOT(0x26147e8, nvnCommandBufferBindProgram, void (*)(void *, void *, int32_t))(cb, np, st);
    int32_t mips = AT(int32_t, t, 0x22c), layers = AT(int32_t, t, 0x358) / mips;
    void (*bimg)(void *, int32_t, int32_t, uint64_t) = NVNCALL_GOT(0x2614808, nvnCommandBufferBindImage, void (*)(void *, int32_t, int32_t, uint64_t));
    void (*bar)(void *, int32_t) = NVNCALL_GOT(0x2614810, nvnCommandBufferBarrier, void (*)(void *, int32_t));
    if (layers >= 1) {
        int32_t L = 0;
        do {
            if (mips >= 2) {
                int32_t hh = AT(int32_t, t, 0x1ec), ww = AT(int32_t, t, 0x1e8), m = 0;
                do {
                    bimg(cb, 5, 0, AT(uint64_t *, t, 0x410)[L * mips + m]);
                    ww >>= 1; hh >>= 1;
                    bimg(cb, 5, 1, AT(uint64_t *, t, 0x410)[L * AT(int32_t, t, 0x22c) + m + 1]);
                    m++;
                    uint32_t gx = (uint32_t)((ww + 7) / 8), gy = (uint32_t)((hh + 7) / 8);
                    grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g);
                    if (g) { g->x = (int32_t)gx; g->y = (int32_t)gy; g->z = 1; }
                    else NVNCALL_GOT(0x2614930, nvnCommandBufferDispatchCompute, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, gx, gy, 1);
                    bar(cb, 0x10);
                    mips = AT(int32_t, t, 0x22c);
                } while (m < mips - 1);
            }
            L++;
        } while (L != layers);
    }
    if (!own) return 1;
    SG_FN(0x53a840, void (*)(void *))(cl);   // (the command list's end of recording: sig_cl_end_recording)
    VT(q, 0x50, int (*)(void *, int32_t, void **))(q, 1, &one);
    int32_t idx = VT(q, 0x60, int32_t (*)(void *))(q);
    int32_t r = VT(q, 0x68, int32_t (*)(void *, int32_t))(q, idx);
    VT(q, 0x48, int (*)(void *))(q);
    if (AT(int32_t, t, 0x358) >= 1) {
        int64_t i = 0;
        do { SG_FN(0x4fb370, void (*)(void *, int32_t))(AT(void *, t, 0x28), AT(int32_t *, t, 0x3c0)[i]); i++; } while (i < AT(int32_t, t, 0x358));
    }
    if (AT(uint64_t, t, 0x3a8)) { AT(uint64_t, t, 0x3a8) = 0; AT(uint64_t, t, 0x3d0) = 0; AT(uint64_t, t, 0x3c8) = 0; }
    if (AT(uint64_t, t, 0x3f8)) { AT(uint64_t, t, 0x3f8) = 0; AT(uint64_t, t, 0x420) = 0; AT(uint64_t, t, 0x418) = 0; }
    return r & 1;
}

// ---------- SiGfx buffers, the DrawContext's maps and transient rings, descriptor heaps, memory heaps, pipeline states, queries (fork R2-2) ----------
// The game's memcpy / memset (nn's block: 0x90 earlier in Sword); SiGfx's allocator objects: vt+0x38 alloc(size, align, file, line), vt+0x48 free(p, file, line)
#define SIG2B_MEMCPY(d, s, n) GR_FN(0x18fde50, void *(*)(void *, const void *, uint64_t))(d, s, n)
#define SIG2B_MEMSET(d, v, n) GR_FN(0x18fdc60, void *(*)(void *, int, uint64_t))(d, v, n)
typedef void *(*sig2b_alloc_t)(void *, uint64_t, uint32_t, const char *, int32_t);
typedef void (*sig2b_free_t)(void *, void *, const char *, int32_t);
#define SIG2B_ALLOC(a, n, al, f, l) VT(a, 0x38, sig2b_alloc_t)(a, n, al, f, l)
#define SIG2B_FREE(a, p, f, l) VT(a, 0x48, sig2b_free_t)(a, p, f, l)
#define SIG2B_REL(o) VT(o, 0x18, void (*)(void *))(o)       // Release
#define SIG2B_ADDREF(o) VT(o, 0x10, void (*)(void *))(o)    // AddRef
#define SIG2B_NVNDEV(dev) VT(dev, 0x2a8, void *(*)(void *))(dev)   // a SiGfxDevice's NVNdevice
#define SIG2B_STR_BUF  SIG2_STR(0x1c39d5c, 0x1c39d32)   // ".../SiGfx_NX_Buffer_Impl.cpp"
#define SIG2B_STR_DC   SIG2_STR(0x1bd6897, 0x1bd6897)   // ".../SiGfx_NX_DrawContext_Impl.cpp" (the same address in Sword)
#define SIG2B_STR_HEAP SIG2_STR(0x1c108b1, 0x1c10859)   // ".../SiGfx_NX_DescriptorHeap.cpp"
#define SIG2B_STR_MEM  SIG2_STR(0x1c1ad70, 0x1c1ad26)   // ".../SiGfx_NX_MemoryHeap_Impl.cpp"
#define SIG2B_STR_STR  SIG2_STR(0x1be4ae3, 0x1be4aa2)   // "../../../../Include\SiCore/SiCore_String.inl"
#define SIG2B_EMPTY (*(const char *const *)(void *)(g_gr_main + 0x2613e78))   // (a GOT entry: the address of an empty name; the same entry in Sword)
// NVN through the game's GOT
#define N_BB_DEFAULTS  NVNCALL_GOT(0x2614638, nvnBufferBuilderSetDefaults, void (*)(void *))
#define N_BB_DEVICE    NVNCALL_GOT(0x2614640, nvnBufferBuilderSetDevice, void (*)(void *, void *))
#define N_BB_STORAGE   NVNCALL_GOT(0x2614648, nvnBufferBuilderSetStorage, void (*)(void *, void *, int64_t, uint64_t))
#define N_BUF_INIT     NVNCALL_GOT(0x2614650, nvnBufferInitialize, uint8_t (*)(void *, const void *))
#define N_BUF_MAP      NVNCALL_GOT(0x2614658, nvnBufferMap, void *(*)(void *))
#define N_BUF_FLUSH    NVNCALL_GOT(0x2614660, nvnBufferFlushMappedRange, void (*)(void *, int64_t, uint64_t))
#define N_BUF_INVAL    NVNCALL_GOT(0x2614950, nvnBufferInvalidateMappedRange, void (*)(void *, int64_t, uint64_t))
#define N_BUF_ADDR     NVNCALL_GOT(0x2614668, nvnBufferGetAddress, uint64_t (*)(const void *))
#define N_BUF_FINAL    NVNCALL_GOT(0x26146a0, nvnBufferFinalize, void (*)(void *))
#define N_BUF_LABEL    NVNCALL_GOT(0x2614630, nvnBufferSetDebugLabel, void (*)(void *, const char *))
#define N_DEV_INT      NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(const void *, int32_t, int32_t *))
#define N_VSS_DEFAULTS NVNCALL_GOT(0x2614818, nvnVertexStreamStateSetDefaults, void (*)(void *))
#define N_VSS_STRIDE   NVNCALL_GOT(0x2614820, nvnVertexStreamStateSetStride, void (*)(void *, int64_t))
#define N_TEX_POOL     NVNCALL_GOT(0x2614958, nvnTextureGetMemoryPool, void *(*)(const void *))
#define N_TEX_OFFSET   NVNCALL_GOT(0x2614960, nvnTextureGetMemoryOffset, int64_t (*)(const void *))
#define N_TEX_SSIZE    NVNCALL_GOT(0x2614968, nvnTextureGetStorageSize, uint64_t (*)(const void *))
#define N_MP_INVAL     NVNCALL_GOT(0x2614970, nvnMemoryPoolInvalidateMappedRange, void (*)(void *, int64_t, uint64_t))
#define N_MP_FLUSH     NVNCALL_GOT(0x2614978, nvnMemoryPoolFlushMappedRange, void (*)(void *, int64_t, uint64_t))
#define N_BLEND_DEFAULTS  NVNCALL_GOT(0x26148a0, nvnBlendStateSetDefaults, void (*)(void *))
#define N_VAS_DEFAULTS    NVNCALL_GOT(0x2614870, nvnVertexAttribStateSetDefaults, void (*)(void *))

// a buffer's debug label: its name (+0x38) or the empty one, on its NVNbuffer (+0xd0)
static void sig2b_buf_label(uint8_t *b) {
    const char *n = AT(const char *, b, 0x38);
    N_BUF_LABEL(b + 0xd0, n ? n : SIG2B_EMPTY);
}

// main+0x537610 (Buffer [31] SetName): the name (+0x30, a SiString) is hashed (main+0x4c47b0, +0x4c35c0 → +0xa0) and, once the buffer exists (+0x128), set as its
//   NVN debug label. Returns 1
int sig2_buf_set_name(uint8_t *b) {
    SG_FN(0x4c47b0, void (*)(void *))(b + 0x30);
    AT(uint32_t, b, 0xa0) = SG_FN(0x4c35c0, uint32_t (*)(void *))(b + 0x30);
    if (b[0x128]) sig2b_buf_label(b);
    return 1;
}
// main+0x537680: the same, entered through the second base (this = buffer + 8)
int sig2_buf_set_name_thunk(uint8_t *t) {
    SG_FN(0x4c47b0, void (*)(void *))(t + 0x28);
    AT(uint32_t, t, 0x98) = SG_FN(0x4c35c0, uint32_t (*)(void *))(t + 0x28);
    if (t[0x120]) sig2b_buf_label(t - 8);
    return 1;
}

// The buffer kinds' common tail (desc: +0 format, +4 size, +8 stride, +0x10 copies, +0x18.. +0x24 flags, +0x30 initial data, +0x38 the memory heap)
static void sig2b_buf_fields(uint8_t *b, const uint8_t *d) {
    AT(uint32_t, b, 0xac) = AT(uint32_t, d, 0x1c); AT(uint32_t, b, 0xb0) = AT(uint32_t, d, 0x20); AT(uint32_t, b, 0xb4) = AT(uint32_t, d, 0x24);
    AT(uint32_t, b, 0xa4) = 0xa; AT(uint32_t, b, 0xa8) = AT(uint32_t, d, 0x18);
}
// the buffer builder on the device's NVNdevice (0x40 bytes, zeroed first as the game does)
static void sig2b_builder(uint8_t *bld, void *nd) { memset(bld, 0, 0x40); N_BB_DEFAULTS(bld); N_BB_DEVICE(bld, nd); }
#define SIG2B_PLACE(b, sz, al, d) (SG_FN(0x538780, uint32_t (*)(void *, int64_t *, uint64_t *, const void *))(b, sz, al, d) & 1)   // (the heap placement: offset +0x118)
#define SIG2B_HEAP_POOL(b) VT(AT(void *, b, 0x108), 0x80, void *(*)(void *))(AT(void *, b, 0x108))                                  // (the heap's NVNmemoryPool)

// main+0x5379e0: a vertex buffer (desc +0x1c bit 0): placed in its heap (stride as the alignment), initialized, the initial data copied in when CPU-visible
//   (heap +0x74 bit 0 clear; flushed when bit 2), +0x100 its GPU address. Returns 1 / 0
int sig2_buf_create_vertex(uint8_t *b, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, b, 0x20)); uint8_t bld[0x40]; sig2b_builder(bld, nd);
    int32_t size = AT(int32_t, d, 4), stride = AT(int32_t, d, 8), per = stride >= 1 ? size / stride : 0;
    int64_t total = size; if (AT(int32_t, d, 0x10) > 1) total = (int32_t)(AT(int32_t, d, 0x10) * size);
    void *mo = AT(void *, d, 0x38); if (mo) { AT(void *, b, 0x108) = mo; SIG2B_ADDREF(mo); }
    uint64_t al = (uint64_t)(int64_t)stride;
    if (!SIG2B_PLACE(b, &total, &al, d)) return 0;
    void *pool = SIG2B_HEAP_POOL(b);
    N_BB_STORAGE(bld, pool, AT(int64_t, b, 0x118), (uint64_t)(int64_t)size);
    if (N_BUF_INIT(b + 0xd0, bld) != 1) return 0;
    uint32_t f = AT(uint32_t, AT(uint8_t *, b, 0x108), 0x74);
    if (!(f & 1) && AT(void *, d, 0x30)) {
        void *p = N_BUF_MAP(b + 0xd0); SIG2B_MEMCPY(p, AT(void *, d, 0x30), (uint64_t)(int64_t)size);
        if (f & 4) N_BUF_FLUSH(b + 0xd0, 0, (uint64_t)(int64_t)size);
    }
    AT(uint64_t, b, 0x100) = N_BUF_ADDR(b + 0xd0);
    b[0x128] = 1; AT(int32_t, b, 0xbc) = size; AT(uint32_t, b, 0xc0) = AT(uint32_t, d, 8); AT(uint32_t, b, 0xc4) = (uint32_t)AT(uint64_t, b, 0x118);
    AT(int32_t, b, 0xc8) = per; AT(uint32_t, b, 0xcc) = AT(uint32_t, d, 0x10);
    sig2b_buf_fields(b, d);
    return 1;
}
// main+0x537c10: an index buffer (desc +0x1c bit 1): alignment 2 (R16_UINT 0x39) or 4 (R32_UINT 0x2a); the initial data's size is desc +0x28 when > 0; +0x12c the
//   NVN index type (2 / 1). Returns 1 / 0
int sig2_buf_create_index(uint8_t *b, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, b, 0x20)); uint8_t bld[0x40]; sig2b_builder(bld, nd);
    uint64_t al = 2; int32_t fmt = AT(int32_t, d, 0);
    if (fmt == 0x39) al = 2; else if (fmt == 0x2a) al = 4;
    int32_t size = AT(int32_t, d, 4), stride = AT(int32_t, d, 8), per = stride >= 1 ? size / stride : 0;
    int64_t total = size; if (AT(int32_t, d, 0x10) > 1) total = (int32_t)(AT(int32_t, d, 0x10) * size);
    void *mo = AT(void *, d, 0x38); if (mo) { AT(void *, b, 0x108) = mo; SIG2B_ADDREF(mo); }
    if (!SIG2B_PLACE(b, &total, &al, d)) return 0;
    void *pool = SIG2B_HEAP_POOL(b);
    N_BB_STORAGE(bld, pool, AT(int64_t, b, 0x118), (uint64_t)(int64_t)size);
    if (N_BUF_INIT(b + 0xd0, bld) != 1) return 0;
    uint32_t f = AT(uint32_t, AT(uint8_t *, b, 0x108), 0x74);
    if (!(f & 1) && AT(void *, d, 0x30)) {
        void *p = N_BUF_MAP(b + 0xd0);
        int32_t n = AT(int32_t, d, 0x28) > 0 ? AT(int32_t, d, 0x28) : AT(int32_t, d, 4);
        SIG2B_MEMCPY(p, AT(void *, d, 0x30), (uint64_t)(int64_t)n);
        if (f & 4) N_BUF_FLUSH(b + 0xd0, 0, (uint64_t)(int64_t)size);
    }
    fmt = AT(int32_t, d, 0);
    if (fmt == 0x2a) AT(int32_t, b, 0x12c) = 2; else if (fmt == 0x39) AT(int32_t, b, 0x12c) = 1;
    AT(uint64_t, b, 0x100) = N_BUF_ADDR(b + 0xd0);
    b[0x128] = 1; AT(uint32_t, b, 0xb8) = AT(uint32_t, d, 0); AT(uint32_t, b, 0xbc) = AT(uint32_t, d, 4); AT(uint32_t, b, 0xc0) = AT(uint32_t, d, 8);
    AT(uint32_t, b, 0xc4) = (uint32_t)AT(uint64_t, b, 0x118); AT(int32_t, b, 0xc8) = per; AT(uint32_t, b, 0xcc) = AT(uint32_t, d, 4);   // (+0xcc = the size, as the game does)
    sig2b_buf_fields(b, d);
    return 1;
}
// the alignment of uniform / generic buffers: 8, or UNIFORM_BUFFER_ALIGNMENT (4) when desc +0x1c bit 2 and larger; at least 0x20 for bit 15; then (generic only)
//   0x80 for bit 3; then 0x200 for any of mask
static uint32_t sig2b_align(void *nd, const uint8_t *d, uint32_t m3, uint32_t mask) {
    uint32_t a = 8, f = AT(uint32_t, d, 0x1c);
    if (f & 4) { int32_t v; N_DEV_INT(nd, 4, &v); if (v > 8) a = (uint32_t)v; f = AT(uint32_t, d, 0x1c); }
    if ((f & 0x8000) && !(a > 0x20)) a = 0x20;
    if (m3 && (f & 8) && !(a > 0x80)) a = 0x80;
    if ((f & mask) && !(a > 0x200)) a = 0x200;
    return a;
}
// main+0x537ea0: a constant buffer (desc +0x1c bit 2): its size and each copy's size (+0xbc) rounded up to the alignment. Returns 1 / 0
int sig2_buf_create_constant(uint8_t *b, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, b, 0x20)); uint8_t bld[0x40]; sig2b_builder(bld, nd);
    uint32_t al = sig2b_align(nd, d, 0, 0x4028);
    int32_t size = AT(int32_t, d, 4), stride = AT(int32_t, d, 8), per = stride >= 1 ? size / stride : 0, all = size;
    int64_t total = size; if (AT(int32_t, d, 0x10) > 1) { all = AT(int32_t, d, 0x10) * size; total = all; }
    void *mo = AT(void *, d, 0x38); if (mo) { AT(void *, b, 0x108) = mo; SIG2B_ADDREF(mo); }
    uint64_t a64 = al;
    if (!SIG2B_PLACE(b, &total, &a64, d)) return 0;
    int32_t asz = (int32_t)((al - 1 + (uint32_t)all) & (uint32_t)-al);
    void *pool = SIG2B_HEAP_POOL(b);
    N_BB_STORAGE(bld, pool, AT(int64_t, b, 0x118), (uint64_t)(int64_t)asz);
    if (N_BUF_INIT(b + 0xd0, bld) != 1) return 0;
    int32_t copy = (int32_t)((al - 1 + (uint32_t)size) & (uint32_t)-al);
    AT(uint64_t, b, 0x100) = N_BUF_ADDR(b + 0xd0);
    uint32_t f = AT(uint32_t, AT(uint8_t *, b, 0x108), 0x74);
    if (!(f & 1) && AT(void *, d, 0x30)) {
        void *p = N_BUF_MAP(b + 0xd0); SIG2B_MEMCPY(p, AT(void *, d, 0x30), (uint64_t)(int64_t)AT(int32_t, d, 4));
        if (f & 4) N_BUF_FLUSH(b + 0xd0, 0, (uint64_t)(int64_t)AT(int32_t, d, 4));
    }
    b[0x128] = 1; AT(uint32_t, b, 0xb8) = AT(uint32_t, d, 0); AT(int32_t, b, 0xbc) = copy; AT(uint32_t, b, 0xc0) = AT(uint32_t, d, 8);
    AT(uint32_t, b, 0xc4) = (uint32_t)AT(uint64_t, b, 0x118); AT(int32_t, b, 0xc8) = per; AT(uint32_t, b, 0xcc) = AT(uint32_t, d, 0x10);
    sig2b_buf_fields(b, d);
    return 1;
}
// main+0x538140: any other buffer (+0x110 = 1 set by the caller): as the constant buffer, with the generic alignment; the heap reference is replaced (the old one
//   released), the storage offset taken from +0x120, no flush. Returns 1 / 0
int sig2_buf_create_generic(uint8_t *b, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, b, 0x20)); uint8_t bld[0x40]; sig2b_builder(bld, nd);
    uint32_t al = sig2b_align(nd, d, 1, 0x4020);
    int32_t size = AT(int32_t, d, 4), stride = AT(int32_t, d, 8), per = stride >= 1 ? size / stride : 0, all = size;
    int64_t total = size; if (AT(int32_t, d, 0x10) > 1) { all = AT(int32_t, d, 0x10) * size; total = all; }
    void *mo = AT(void *, d, 0x38); if (mo) SIG2B_ADDREF(mo);
    void *old = AT(void *, b, 0x108); if (old) SIG2B_REL(old);
    AT(void *, b, 0x108) = AT(void *, d, 0x38);
    uint64_t a64 = al;
    if (!SIG2B_PLACE(b, &total, &a64, d)) return 0;
    int32_t asz = (int32_t)((al - 1 + (uint32_t)all) & (uint32_t)-al);
    void *pool = SIG2B_HEAP_POOL(b);
    N_BB_STORAGE(bld, pool, AT(int64_t, b, 0x120), (uint64_t)(int64_t)asz);
    if (N_BUF_INIT(b + 0xd0, bld) != 1) return 0;
    int32_t copy = (int32_t)((al - 1 + (uint32_t)size) & (uint32_t)-al);
    AT(uint64_t, b, 0x100) = N_BUF_ADDR(b + 0xd0);
    if (!(AT(uint32_t, AT(uint8_t *, b, 0x108), 0x74) & 1) && AT(void *, d, 0x30)) {
        void *p = N_BUF_MAP(b + 0xd0); SIG2B_MEMCPY(p, AT(void *, d, 0x30), (uint64_t)(int64_t)AT(int32_t, d, 4));
    }
    b[0x128] = 1; AT(uint32_t, b, 0xb8) = AT(uint32_t, d, 0); AT(int32_t, b, 0xbc) = copy; AT(uint32_t, b, 0xc0) = AT(uint32_t, d, 8);
    AT(uint32_t, b, 0xc4) = (uint32_t)AT(uint64_t, b, 0x118); AT(int32_t, b, 0xc8) = per; AT(uint32_t, b, 0xcc) = AT(uint32_t, d, 0x10);
    sig2b_buf_fields(b, d);
    return 1;
}
// main+0x5383f0: a buffer's image view (desc +0x1e bit 0): an NVN buffer texture over its storage (width desc +4, format 3, target BUFFER 0xa, flags IMAGE 4)
//   and its view (both allocated from +0x10, kept at +0x138 / +0x140), registered with the device (main+0x4fb2b0 → +0x130) and its image handle (+0x148). 1 / 0
int sig2_buf_create_image(uint8_t *b, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, b, 0x20));
    uint8_t bld[0x80]; memset(bld, 0, sizeof bld);
    NVNCALL_GOT(0x26143f8, nvnTextureBuilderSetDefaults, void (*)(void *))(bld);
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(bld, nd);
    NVNCALL_GOT(0x2614670, nvnTextureBuilderSetWidth, void (*)(void *, int32_t))(bld, AT(int32_t, d, 4));
    NVNCALL_GOT(0x2614678, nvnTextureBuilderSetHeight, void (*)(void *, int32_t))(bld, 1);
    NVNCALL_GOT(0x2614680, nvnTextureBuilderSetDepth, void (*)(void *, int32_t))(bld, 1);
    NVNCALL_GOT(0x2614688, nvnTextureBuilderSetLevels, void (*)(void *, int32_t))(bld, 1);
    NVNCALL_GOT(0x2614418, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(bld, 3);
    NVNCALL_GOT(0x2614410, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(bld, 0xa);
    NVNCALL_GOT(0x2614408, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(bld, 4);
    NVNCALL_GOT(0x2614690, nvnTextureBuilderSetStride, void (*)(void *, int64_t))(bld, 1);
    void *pool = SIG2B_HEAP_POOL(b);
    NVNCALL_GOT(0x2614438, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(bld, pool, AT(int64_t, b, 0x118));
    void *al = AT(void *, b, 0x10);
    void *tex = SIG2B_ALLOC(al, 0xc0, 0x10, SIG2B_STR_BUF, 0x259); AT(void *, b, 0x138) = tex; if (!tex) return 0;
    void *view = SIG2B_ALLOC(AT(void *, b, 0x10), 0x28, 0x10, SIG2B_STR_BUF, 0x260); AT(void *, b, 0x140) = view; if (!view) return 0;
    if (NVNCALL_GOT(0x2614440, nvnTextureInitialize, uint8_t (*)(void *, const void *))(AT(void *, b, 0x138), bld) != 1) return 0;
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(AT(void *, b, 0x140));
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(AT(void *, b, 0x140), 0, 1);
    { void *v = AT(void *, b, 0x140); int32_t fm = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(const void *))(AT(void *, b, 0x138));
      NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(v, fm); }
    NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(AT(void *, b, 0x140), 0, 1);
    { void *v = AT(void *, b, 0x140); int32_t tg = NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(const void *))(AT(void *, b, 0x138));
      NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, tg); }
    int32_t id = SG_FN(0x4fb2b0, int32_t (*)(void *, void *, void *))(AT(void *, b, 0x20), AT(void *, b, 0x138), AT(void *, b, 0x140));
    AT(int32_t, b, 0x130) = id;
    if (id == -1) return 0;
    AT(uint64_t, b, 0x148) = NVNCALL_GOT(0x2614698, nvnDeviceGetImageHandle, uint64_t (*)(const void *, int32_t))(nd, id);
    return 1;
}
// main+0x537810 (Buffer [22] Create(desc)): the buffer's own setup (vt+0xb0); desc +0x28 (the initial data's size) defaults to the size and is 0 with no data;
//   by desc +0x1c: vertex (bit 0), index (1), constant (2), else generic (+0x110 = 1); an image view when desc +0x1e bit 0; the per-copy array (+0x170: count
//   +0x180, capacity +0x188, data +0x198, +0x1a0 / +0x1a8 begin / end; grown by main+0x538c00) sized to desc +0x10 and zeroed; +0x150 = 0; the debug label
int sig2_buf_create(uint8_t *b, uint8_t *d) {
    VT(b, 0xb0, void (*)(void *))(b);
    if (AT(int32_t, d, 0x28) <= 0) AT(int32_t, d, 0x28) = AT(int32_t, d, 4);
    if (!AT(void *, d, 0x30)) AT(int32_t, d, 0x28) = 0;
    uint32_t f = AT(uint32_t, d, 0x1c);
    if (f & 1) { b[0x110] = 0; if (!(SG_FN(0x5379e0, uint32_t (*)(void *, void *))(b, d) & 1)) return 0; }
    else if (f & 2) { b[0x110] = 0; if (!(SG_FN(0x537c10, uint32_t (*)(void *, void *))(b, d) & 1)) return 0; }
    else if (f & 4) { b[0x110] = 0; if (!(SG_FN(0x537ea0, uint32_t (*)(void *, void *))(b, d) & 1)) return 0; }
    else { b[0x110] = 1; if (!(SG_FN(0x538140, uint32_t (*)(void *, void *))(b, d) & 1)) return 0; }
    if ((d[0x1e] & 1) && !(SG_FN(0x5383f0, uint32_t (*)(void *, void *))(b, d) & 1)) return 0;
    int64_t n = AT(int32_t, d, 0x10);
    int zero = 1;
    if (AT(int64_t, b, 0x180) != n) {
        int ok = 1;
        if ((uint64_t)AT(int64_t, b, 0x188) <= (uint64_t)n) ok = SG_FN(0x538c00, uint32_t (*)(void *, int64_t, int32_t))(b + 0x170, n, 1) & 1;
        if (!ok) { AT(int64_t, b, 0x180) = 0; zero = 0; }
        else {
            AT(int64_t, b, 0x180) = n;
            if (!(int32_t)n) zero = 0;
            else { uint8_t *p = AT(uint8_t *, b, 0x198); AT(uint8_t *, b, 0x1a0) = p; AT(uint8_t *, b, 0x1a8) = p + n * 8; }
        }
    }
    if (zero) {
        if ((int32_t)n >= 1) { int64_t i = 0; do { AT(uint64_t, AT(uint8_t *, b, 0x198), 8 * i) = 0; i++; } while (i < (int64_t)AT(int32_t, b, 0x180)); }
    } else { AT(uint64_t, b, 0x1a0) = 0; AT(uint64_t, b, 0x1a8) = 0; }
    AT(uint32_t, b, 0x150) = 0;
    if (b[0x128]) sig2b_buf_label(b);
    return 1;
}
// main+0x5386d0 (Buffer [23] Destroy): the NVNbuffer finalized (+0xd0..+0x107 cleared), its image unregistered (main+0x4fb340, unless +0x130 == -1), the heap
//   range given back (main+0x5530c0, when +0x111) and the heap released; +0xa4 = 10, +0xa8..+0xcf cleared
void sig2_buf_destroy(uint8_t *b) {
    if (b[0x128]) {
        N_BUF_FINAL(b + 0xd0);
        b[0x128] = 0; memset(b + 0xd0, 0, 0x38);
    }
    if (AT(int32_t, b, 0x130) != -1) SG_FN(0x4fb340, void (*)(void *, int32_t))(AT(void *, b, 0x20), AT(int32_t, b, 0x130));
    void *mo = AT(void *, b, 0x108);
    if (mo) {
        int rel = 1;
        if (b[0x111]) {
            SG_FN(0x5530c0, void (*)(void *, uint64_t))(mo, AT(uint64_t, b, 0x118));
            mo = AT(void *, b, 0x108); b[0x111] = 0; AT(uint64_t, b, 0x118) = 0; AT(uint64_t, b, 0x120) = 0;
            if (!mo) rel = 0;
        }
        if (rel) { SIG2B_REL(mo); AT(void *, b, 0x108) = NULL; }
    }
    memset(b + 0xb0, 0, 0x20); AT(uint64_t, b, 0xa8) = 0; AT(uint32_t, b, 0xa4) = 0xa;
}

// The vertex stream count the flush binds (+0x9e4): the vertex buffer slots (+0x7c8 + 16s, 16 of them) with an address
static void sig2b_stream_count(uint8_t *ctx) {
    int32_t n = 0;
    for (int s = 0; s < 16; s++) if (AT(uint64_t, ctx, 0x7c8 + 16 * s)) n++;
    AT(int32_t, ctx, 0x9e4) = n;
}
// main+0x53d070 (DrawContext [20] SetVertexBuffers(first, count, buffers, strides, offsets)): nothing unless 0 <= first, count >= 1 and first + count <= 15. Each
//   slot that changes (buffer +0x300, offset +0x3c0, stride +0x380 (the given one, else the buffer's desc +8)) gets its range at +0x7c8 (address vt+0xd8 + offset,
//   size desc +4) and joins the range +0x2790; a stride that changes or is not a multiple of 64 rebuilds its stream state (+0x9e8 + 8s). The last changed
//   slot's verdict decides (as the game keeps one flag): then the stream count and dirty bit 12
void sig2_set_vertex_buffers(uint8_t *ctx, int32_t first, int32_t count, uint8_t *const *bufs, const int32_t *strides, const int32_t *offsets) {
    if (first + count > 15 || first < 0 || count < 1) return;
    uint32_t chg = 0;
    for (int64_t i = 0; i < count; i++) {
        uint8_t *b = bufs[i]; uint64_t gpu = 0; int32_t size = 0, stride;
        if (b) {
            gpu = VT(b, 0xd8, uint64_t (*)(void *))(b);
            size = AT(int32_t, VT(b, 0x88, const uint8_t *(*)(void *))(b), 4);
            stride = strides ? strides[i] : AT(int32_t, VT(b, 0x88, const uint8_t *(*)(void *))(b), 8);
        } else stride = strides ? strides[i] : 0;
        int32_t off = offsets ? offsets[i] : 0;
        int64_t s = (int64_t)first + i;
        if (AT(uint8_t *, ctx, 0x300 + 8 * s) == b && AT(int32_t, ctx, 0x3c0 + 4 * s) == off && AT(int32_t, ctx, 0x380 + 4 * s) == stride) continue;
        uint32_t c = (AT(int32_t, ctx, 0x380 + 4 * s) != stride) | ((stride & 0x3f) != 0);
        AT(uint8_t *, ctx, 0x300 + 8 * s) = b; AT(int32_t, ctx, 0x3c0 + 4 * s) = off; AT(int32_t, ctx, 0x380 + 4 * s) = stride;
        AT(uint64_t, ctx, 0x7c8 + 16 * s) = gpu + (int64_t)off; AT(int64_t, ctx, 0x7d0 + 16 * s) = size;
        chg = c;
        if (c == 1) { N_VSS_DEFAULTS(ctx + 0x9e8 + 8 * s); N_VSS_STRIDE(ctx + 0x9e8 + 8 * s, stride); }
        int32_t w = first + (int32_t)i;
        if (s < (int64_t)AT(int32_t, ctx, 0x2794)) AT(int32_t, ctx, 0x2794) = w;
        if (s > (int64_t)AT(int32_t, ctx, 0x2798)) AT(int32_t, ctx, 0x2798) = w;
        AT(uint64_t, ctx, 0x27a0) |= 1ull << (s & 63);
    }
    if (chg & 1) { sig2b_stream_count(ctx); AT(uint32_t, ctx, 0x30) |= 0x1000; }
}

// main+0x540990 (DrawContext [65] ResolveQueryData(q)): the query's result buffer (+0x88) mapped, its +0x80 bytes invalidated and copied to +0xd8. Returns 1
int sig2_query_resolve(uint8_t *ctx, uint8_t *q) {
    (void)ctx;
    void *p = N_BUF_MAP(q + 0x88);
    N_BUF_INVAL(q + 0x88, 0, (uint64_t)(int64_t)AT(int32_t, q, 0x80));
    SIG2B_MEMCPY(q + 0xd8, p, (uint64_t)(int64_t)AT(int32_t, q, 0x80));
    return 1;
}
// a texture's storage invalidated (Map) or flushed (Unmap) through its pool: offset, and size info +8 (its storage size when negative). NULL texture / pool: 0
static int sig2b_tex_range(void *tex, uint8_t *info, int flush, int store) {
    if (!tex) return 0;
    void *pool = N_TEX_POOL(tex); if (!pool) return 0;
    int64_t off = N_TEX_OFFSET(tex);
    int32_t n = AT(int32_t, info, 8);
    if (n < 0) n = (int32_t)N_TEX_SSIZE(tex);
    if (flush) N_MP_FLUSH(pool, off, (uint64_t)(int64_t)n); else N_MP_INVAL(pool, off, (uint64_t)(int64_t)n);
    if (store) { AT(uint32_t, info, 4) = (uint32_t)off; AT(int32_t, info, 8) = n; }
    return 1;
}
// main+0x540a40 (DrawContext [70] Map(resource, out)): by the resource's type (vt+0x40): 10 a buffer (mapped into out+0x20; invalidated when desc +0x74 bit 2),
//   1 a texture (desc vt+0xa0; its NVNtexture +0x328; layouts 2 / 5 / 4 / 6 (vt+0x98) give the row and slice pitches from +0x260 when +0x248), 3 a render buffer
//   (desc vt+0x90; NVNtexture +0xe0; pitches its own). No CPU access (desc +0x74 bit 0): 0
int sig2_map(uint8_t *ctx, uint8_t *r, uint8_t *out) {
    (void)ctx;
    if (!r) return 0;
    int32_t t = *VT(r, 0x40, const int32_t *(*)(void *))(r);
    if (t == 10) {
        const uint8_t *d = VT(r, 0x98, const uint8_t *(*)(void *))(r);
        AT(void *, out, 0x20) = N_BUF_MAP(r + 0xd0);
        uint32_t f = AT(uint32_t, d, 0x74);
        if (f & 1) return 0;
        if (f & 4) N_BUF_INVAL(r + 0xd0, 0, (uint64_t)(int64_t)AT(int32_t, r, 0xbc));
        return 1;
    }
    if (t == 1) {
        const uint8_t *d = VT(r, 0xa0, const uint8_t *(*)(void *))(r);
        uint32_t f = AT(uint32_t, d, 0x74);
        if (f & 1) return 0;
        if ((f & 4) && !sig2b_tex_range(AT(void *, r, 0x328), out, 0, 1)) return 0;
        AT(uint64_t, out, 0x20) = AT(uint64_t, d, 0x450);
        if (*VT(r, 0x98, const int32_t *(*)(void *))(r) == 2 || *VT(r, 0x98, const int32_t *(*)(void *))(r) == 5 ||
            *VT(r, 0x98, const int32_t *(*)(void *))(r) == 4 || *VT(r, 0x98, const int32_t *(*)(void *))(r) == 6) {
            if (AT(void *, r, 0x248)) {
                const uint8_t *s = AT(const uint8_t *, r, 0x260);
                AT(int32_t, out, 0x28) = AT(int32_t, s, 0x110);
                AT(int32_t, out, 0x2c) = (s[0xa4] ? AT(int32_t, s, 0xac) : AT(int32_t, s, 0x90)) * AT(int32_t, s, 0x110);
            } else VT(r, 0x98, const int32_t *(*)(void *))(r);
        }
        return 1;
    }
    if (t == 3) {
        const uint8_t *d = VT(r, 0x90, const uint8_t *(*)(void *))(r);
        uint32_t f = AT(uint32_t, d, 0x74);
        if (f & 1) return 0;
        if ((f & 4) && !sig2b_tex_range(AT(void *, r, 0xe0), out, 0, 0)) return 0;
        AT(uint64_t, out, 0x20) = AT(uint64_t, d, 0x450);
        AT(int32_t, out, 0x28) = AT(int32_t, r, 0x110);
        AT(int32_t, out, 0x2c) = (r[0xa4] ? AT(int32_t, r, 0xac) : AT(int32_t, r, 0x90)) * AT(int32_t, r, 0x110);
        return 1;
    }
    return 0;
}
// main+0x540d20 (DrawContext [71] Unmap(resource, info)): CPU writes flushed when the desc +0x74 bit 2 (buffer: its copy size +0xbc; textures: their pool range)
int sig2_unmap(uint8_t *ctx, uint8_t *r, uint8_t *info) {
    (void)ctx;
    if (!r) return 0;
    int32_t t = *VT(r, 0x40, const int32_t *(*)(void *))(r);
    if (t == 10) {
        if (VT(r, 0x98, const uint8_t *(*)(void *))(r)[0x74] & 4) N_BUF_FLUSH(r + 0xd0, 0, (uint64_t)(int64_t)AT(int32_t, r, 0xbc));
        return 1;
    }
    if (t == 1) {
        if (!(VT(r, 0xa0, const uint8_t *(*)(void *))(r)[0x74] & 4)) return 1;
        return sig2b_tex_range(AT(void *, r, 0x328), info, 1, 0);
    }
    if (t == 3) {
        if (!(VT(r, 0x90, const uint8_t *(*)(void *))(r)[0x74] & 4)) return 1;
        return sig2b_tex_range(AT(void *, r, 0xe0), info, 1, 0);
    }
    return 0;
}

// main+0x5412c0: the DrawContext's transient rings (kind 0 constants, 1 vertices, 2 indices: ring +0x3e10 + kind * 0x50, its entries +0x3e38, 0x60 bytes each,
//   the entry of the frame +0x3e0c: +8 the chunk in use, +0x20 count, +0x28 capacity, +0x38 the chunks, +0x40 / +0x48 begin / end, +0x50 growth). A chunk
//   {+0 a SiGfx buffer, +8 its memory heap, +0x10 bytes used} with need bytes free is used, else the next one (reset); with none, a new chunk: a 1 MB CPU-visible
//   heap (device vt+0xf0, desc below, vt+0x40) and a buffer in it (device vt+0x1d8, named "DirectMapBuffer::CB_%d_%d" etc., created with vt+0xa8). The chunk's
//   buffer is mapped: out+0x20 = its CPU address. Returns the chunk (NULL: failed). (x2 is not read.)
void *sig2_ring_chunk(uint8_t *ctx, uint32_t kind, int32_t unused, int32_t need, int32_t size, uint8_t *out) {
    (void)unused;
    int64_t ri = AT(int32_t, ctx, 0x3e0c);
    uint8_t *ents = AT(uint8_t *, ctx + (uint64_t)kind * 0x50, 0x3e38);
    uint8_t *e = ents + ri * 0x60;
    uint8_t *c = NULL;
    int64_t cur = AT(int32_t, e, 8);
    if (cur >= 0 && cur < AT(int32_t, e, 0x20) && (c = AT(uint8_t **, e, 0x38)[cur]) != NULL) {
        void *o = AT(void *, c, 0); void *dd = VT(o, 0x98, void *(*)(void *))(o);
        const int32_t *cap = VT(dd, 0x38, const int32_t *(*)(void *))(dd);
        if (*cap - AT(int32_t, c, 0x10) >= need) goto map;
        cur = AT(int32_t, e, 8) + 1; AT(int32_t, e, 8) = (int32_t)cur;
        if (cur < AT(int32_t, e, 0x20)) { c = AT(uint8_t **, e, 0x38)[cur]; AT(int32_t, c, 0x10) = 0; goto map; }
    }
    // a new chunk
    c = SIG2B_ALLOC(AT(void *, ctx, 8), 0x18, 0x10, SIG2B_STR_DC, 0x1097);
    AT(uint32_t, c, 0x10) = 0; AT(uint64_t, c, 0) = 0; AT(uint64_t, c, 8) = 0;
    { void *dev = AT(void *, ctx, 0x18); AT(void *, c, 8) = VT(dev, 0xf0, void *(*)(void *, int32_t, void *))(dev, 0, NULL); }
    uint8_t hd[0x58]; memset(hd, 0, sizeof hd);
    AT(uint32_t, hd, 0) = 0x100000; AT(int64_t, hd, 0x48) = -1; AT(int64_t, hd, 0x50) = -1;
    uint32_t w2 = kind == 0 ? 4 : kind == 1 ? 1 : kind == 2 ? 2 : 0;
    if (kind <= 2) AT(uint32_t, hd, 0x18) = w2;
    AT(uint32_t, hd, 0x10) = 2; AT(uint32_t, hd, 0x1c) = 0x10000;
    AT(uint32_t, hd, 0x30) = (SG_FN(0x5636d0, uint32_t (*)(int32_t, int32_t, uint32_t, int32_t))(0xa, 2, w2, 0x10000) & ~7u) | 2;
    AT(uint32_t, hd, 0x24) = 0x400;
    { void *mo = AT(void *, c, 8);
      if (!(VT(mo, 0x40, uint32_t (*)(void *, void *))(mo, hd) & 1)) { mo = AT(void *, c, 8); if (mo) { SIG2B_REL(mo); AT(void *, c, 8) = NULL; } return NULL; } }
    { void *dev = AT(void *, ctx, 0x18); AT(void *, c, 0) = VT(dev, 0x1d8, void *(*)(void *, void *, int32_t, void *))(dev, NULL, 0, NULL); }
    uint8_t bd[0x58]; memset(bd, 0, sizeof bd);   // (the buffer desc; +0x17 and +0x2c..+0x2f are not written by the game)
    AT(uint64_t, bd, 8) = 0; AT(uint32_t, bd, 0x10) = 1; AT(uint64_t, bd, 0x24) = 0; AT(uint16_t, bd, 0x14) = 0; bd[0x16] = 0;
    AT(uint32_t, bd, 0x40) = 0; AT(uint64_t, bd, 0x38) = 0; AT(uint64_t, bd, 0x30) = 0; AT(int64_t, bd, 0x4c) = -1; AT(int64_t, bd, 0x44) = -1;
    AT(uint32_t, bd, 4) = 0x100000;
    AT(uint32_t, bd, 0x1c) = AT(uint32_t, hd, 0x18); AT(uint32_t, bd, 0x20) = AT(uint32_t, hd, 0x1c); AT(uint32_t, bd, 0x18) = AT(uint32_t, hd, 0x10);
    AT(int32_t, bd, 0) = size; AT(void *, bd, 0x38) = AT(void *, c, 8);
    // the name, a SiString on the stack: +0 its allocator (the DrawContext's +8, else main+0x4bc740 / +0x4bc6f0's), +8 the text (an inline 0x400-byte buffer), +0x20
    //   capacity, +0x28 inline (1)
    uint8_t str[0x30 + 0x400];
    uint8_t *ib = str + 0x30;
    AT(void *, str, 0) = AT(void *, ctx, 8); AT(uint8_t *, str, 8) = ib; AT(uint64_t, str, 0x10) = 0; AT(uint64_t, str, 0x18) = 0; AT(uint64_t, str, 0x20) = 0x400; AT(uint64_t, str, 0x28) = 1;
    if (AT(void *, str, 0)) ib[0] = 0;
    else {
        if (!SG_FN(0x4bc740, void *(*)(void))()) AT(void *, str, 0) = SG_FN(0x4bc6f0, void *(*)(void))();
        else AT(void *, str, 0) = SG_FN(0x4bc740, void *(*)(void))();
        AT(uint8_t *, str, 8)[0] = 0;
    }
    const char *fmt = kind == 0 ? SIG2_STR(0x1bddabe, 0x1bddaa3) : kind == 1 ? SIG2_STR(0x1c03a5f, 0x1c03a07) : kind == 2 ? SIG2_STR(0x1c003cf, 0x1c00377) : NULL;   // "DirectMapBuffer::CB_%d_%d" / VB / IB
    if (fmt) SG_FN(0x4c9140, void (*)(void *, const char *, int32_t, int32_t))(str, fmt, AT(int32_t, ctx, 0x3e0c), AT(int32_t, e, 0x20));
    { uint8_t *o = AT(uint8_t *, c, 0); const char *nm = AT(const char *, str, 8) ? AT(const char *, str, 8) : SIG2B_EMPTY;
      VT(o + 8, 0x10, void (*)(void *, const char *))(o + 8, nm); }
    int fail;
    { void *o = AT(void *, c, 0);
      if (!(VT(o, 0xa8, uint32_t (*)(void *, void *))(o, bd) & 1)) {
          o = AT(void *, c, 0); if (o) { SIG2B_REL(o); AT(void *, c, 0) = NULL; }
          void *mo = AT(void *, c, 8); if (mo) { SIG2B_REL(mo); AT(void *, c, 8) = NULL; }
          fail = 1;
      } else {
          uint64_t n = AT(uint64_t, e, 0x20); AT(uint32_t, e, 8) = (uint32_t)n;
          int ok = 1;
          if (n >= AT(uint64_t, e, 0x28)) {
              uint64_t cap = AT(uint64_t, e, 0x28), g = AT(uint64_t, e, 0x50), nc = g ? g + cap : (cap << 1 ? cap << 1 : 1);
              ok = SG_FN(0x542b50, uint32_t (*)(void *, uint64_t, int32_t))(e + 0x10, nc, 1) & 1;
          }
          if (ok) {
              n = AT(uint64_t, e, 0x20); uint8_t **arr = AT(uint8_t **, e, 0x38);
              arr[n] = c; n++; AT(uint64_t, e, 0x20) = n;
              arr = AT(uint8_t **, e, 0x38); AT(uint8_t **, e, 0x40) = arr; AT(uint8_t **, e, 0x48) = arr + n;
          } else { AT(uint64_t, e, 0x20) = 0; AT(uint64_t, e, 0x40) = 0; AT(uint64_t, e, 0x48) = 0; }
          fail = 0;
      } }
    if (!(str[0x28] & 1)) {
        void *p = AT(void *, str, 8);
        if (p) { void *a = AT(void *, str, 0); if (a) SIG2B_FREE(a, p, SIG2B_STR_STR, 0xe1); AT(void *, str, 8) = NULL; }
        AT(void *, str, 8) = NULL;
    }
    if (fail) return NULL;
map:
    AT(void *, out, 0x20) = N_BUF_MAP(AT(uint8_t *, c, 0) + 0xd0);
    return c;
}
// main+0x5417a0 (DrawContext [73] AllocateDynamicConstantBuffer(-, stage mask, slot, size)): the size rounded by UNIFORM_BUFFER_ALIGNMENT ((a + size) / a * a, as
//   the game does) from ring 0 (current chunk +0x3fc0, its offset +0x3fc8, size +0x3fcc); the GPU address (buffer vt+0xd8 + offset) and size go to the uniform
//   table (+0xaa8 + s*0x70 + 8 slot / +0xd48 + s*0x38 + 4 slot) and range (+0x27a8 + s*0x18) of each stage bit (0x1 0, 0x2 1, 0x4 2, 0x10 3, 0x8 4, 0x20 5).
//   Returns the CPU address (+0x3f20 + offset), NULL on failure
void *sig2_alloc_constants(uint8_t *ctx, void *unused, uint32_t stages, int32_t slot, int32_t size) {
    (void)unused;
    void *nd = SIG2B_NVNDEV(AT(void *, ctx, 0x18));
    int32_t a; N_DEV_INT(nd, 4, &a);
    int32_t sz = (a + size) / a * a;
    uint8_t *c = SG_FN(0x5412c0, uint8_t *(*)(uint8_t *, uint32_t, int32_t, int32_t, int32_t, uint8_t *))(ctx, 0, 0, sz, 0, ctx + 0x3f00);
    if (!c) return NULL;
    AT(uint8_t *, ctx, 0x3fc0) = c; AT(int32_t, ctx, 0x3fc8) = AT(int32_t, c, 0x10); AT(int32_t, ctx, 0x3fcc) = sz;
    uint8_t *base = AT(uint8_t *, ctx, 0x3f20); int64_t off = AT(int32_t, c, 0x10);
    void *o = AT(void *, c, 0);
    uint64_t gpu = VT(o, 0xd8, uint64_t (*)(void *))(o) + (int64_t)AT(int32_t, c, 0x10);
    static const uint8_t bit[6] = { 0, 1, 2, 4, 3, 5 };
    for (uint32_t s = 0; s < 6; s++) {
        if (!(stages & (1u << bit[s]))) continue;
        AT(uint64_t, ctx, 0xaa8 + s * 0x70 + 8 * (int64_t)slot) = gpu; AT(int32_t, ctx, 0xd48 + s * 0x38 + 4 * (int64_t)slot) = sz;
        uint8_t *r = ctx + 0x27a8 + s * 0x18;
        if (AT(int32_t, r, 4) > slot) AT(int32_t, r, 4) = slot;
        if (AT(int32_t, r, 8) < slot) AT(int32_t, r, 8) = slot;
        AT(uint64_t, r, 0x10) |= 1ull << ((uint32_t)slot & 63);
    }
    AT(int32_t, c, 0x10) += sz;
    return base + off;
}
// main+0x541aa0 (DrawContext [75] AllocateDynamicVertexBuffer(slot, count, stride)): count * stride rounded up to the stride, from ring 1 (+0x3fd0 / +0x3fd8 /
//   +0x3fdc); the slot's buffer / offset cleared, its stride, range (+0x7c8) and stream state set; the stream count, the range +0x2790 and dirty bit 12.
//   Returns the CPU address (+0x3f60 + offset), NULL when count * stride < 1 or on failure
void *sig2_alloc_vertices(uint8_t *ctx, int32_t slot, int32_t count, int32_t stride) {
    int32_t n = stride * count;
    if (n < 1) return NULL;
    int32_t sz = (stride + n - 1) / stride * stride;
    uint8_t *c = SG_FN(0x5412c0, uint8_t *(*)(uint8_t *, uint32_t, int32_t, int32_t, int32_t, uint8_t *))(ctx, 1, count, sz, 0, ctx + 0x3f40);
    if (!c) return NULL;
    AT(uint8_t *, ctx, 0x3fd0) = c; AT(int32_t, ctx, 0x3fd8) = AT(int32_t, c, 0x10); AT(int32_t, ctx, 0x3fdc) = sz;
    uint8_t *base = AT(uint8_t *, ctx, 0x3f60); int64_t off = AT(int32_t, c, 0x10);
    void *o = AT(void *, c, 0);
    uint64_t gpu = VT(o, 0xd8, uint64_t (*)(void *))(o);
    int64_t s = slot;
    AT(uint64_t, ctx, 0x300 + 8 * s) = 0; AT(int32_t, ctx, 0x3c0 + 4 * s) = 0; AT(int32_t, ctx, 0x380 + 4 * s) = stride;
    AT(uint64_t, ctx, 0x7c8 + 16 * s) = gpu + (int64_t)AT(int32_t, c, 0x10); AT(int64_t, ctx, 0x7d0 + 16 * s) = sz;
    N_VSS_DEFAULTS(ctx + 0x9e8 + 8 * s); N_VSS_STRIDE(ctx + 0x9e8 + 8 * s, stride);
    sig2b_stream_count(ctx);
    if (AT(int32_t, ctx, 0x2794) > slot) AT(int32_t, ctx, 0x2794) = slot;
    if (AT(int32_t, ctx, 0x2798) < slot) AT(int32_t, ctx, 0x2798) = slot;
    AT(uint64_t, ctx, 0x27a0) |= 1ull << ((uint32_t)slot & 63);
    AT(uint32_t, ctx, 0x30) |= 0x1000;
    AT(int32_t, c, 0x10) += sz;
    return base + off;
}

// ---------- Descriptor heaps (SiGfx_NX_DescriptorHeap: the texture pool main+0x5519f0.., the sampler pool main+0x5521d0..): +0 the slot entries (0x18 bytes:
//   +0 id, +8 prev, +0x10 next; [0] the used list's head, [1] the free list's head, [2..] the slots), +8 the memory heap, +0x10 / +0x18 the two heads, +0x20 a
//   lock, +0x50 the NVN pool (0x20 bytes), +0x58 used, +0x5c count, +0x60 the heap range, +0x68 its aligned offset, +0x70 initialized, +0x74 the first id ----------
typedef struct { int32_t desc_int, flags_arg; uint8_t (*init_fn)(void); int32_t l_slots, l_pool, l_fail1, l_fail2, l_fail3, l_fail4, l_fin1, l_fin2; } sig2b_heap_kind;
static void sig2b_heap_finalize(uint8_t *h, int sampler) {
    if (!h[0x70]) return;
    void *a0 = SG_FN(0x4cbff0, void *(*)(void))();
    void *a = VT(a0, 0x30, void *(*)(void *))(a0);
    if (!(SG_FN(0x5965d0, uint32_t (*)(void *))(h + 0x20) & 1)) do SG_FN(0x596810, void (*)(void))(); while (!(SG_FN(0x5965d0, uint32_t (*)(void *))(h + 0x20) & 1));
    if (AT(void *, h, 0)) { SIG2B_FREE(a, AT(void *, h, 0), SIG2B_STR_HEAP, sampler ? 0x1d3 : 0xc2); AT(void *, h, 0) = NULL; }
    if (AT(void *, h, 8)) {
        SG_FN(0x5530c0, void (*)(void *, uint64_t))(AT(void *, h, 8), AT(uint64_t, h, 0x60));
        void *mo = AT(void *, h, 8); if (mo) { SIG2B_REL(mo); AT(void *, h, 8) = NULL; }
        AT(uint64_t, h, 0x60) = 0; AT(uint64_t, h, 0x68) = 0;
    }
    if (sampler) NVNCALL_GOT(0x2614ad0, nvnSamplerPoolFinalize, void (*)(void *))(AT(void *, h, 0x50));
    else NVNCALL_GOT(0x2614ab8, nvnTexturePoolFinalize, void (*)(void *))(AT(void *, h, 0x50));
    if (AT(void *, h, 0x50)) { if (a) SIG2B_FREE(a, AT(void *, h, 0x50), SIG2B_STR_HEAP, sampler ? 0x1e1 : 0xd0); AT(void *, h, 0x50) = NULL; }
    AT(uint64_t, h, 0x58) = 0; AT(uint32_t, h, 0x74) = 0; h[0x70] = 0;
}
// main+0x5519f0 (texture) / +0x5521d0 (sampler): the heap's destruction (the lock at +0x20 is taken by spinning, main+0x5965d0 / +0x596810, and not given back,
//   as the game does): the entries freed, the heap range given back (main+0x5530c0) and the heap released, the NVN pool finalized and freed
void sig2_texheap_finalize(uint8_t *h) { sig2b_heap_finalize(h, 0); }
void sig2_smpheap_finalize(uint8_t *h) { sig2b_heap_finalize(h, 1); }
static int sig2b_heap_init(uint8_t *h, uint8_t *dev, uint32_t count, int32_t base, int sampler) {
    if (!dev || !count) return 0;
    uint8_t guard[0x10];
    SG_FN(0x5966f0, void (*)(void *, void *, int32_t))(guard, h + 0x20, 1);
    int ret = 0;
    uint32_t total = count + 0x102;
    void *a0 = SG_FN(0x4cbff0, void *(*)(void))();
    void *a = VT(a0, 0x30, void *(*)(void *))(a0);
    uint64_t esz = (uint64_t)total * 0x18;
    AT(void *, h, 0) = SIG2B_ALLOC(a, esz, 1, SIG2B_STR_HEAP, sampler ? 0x157 : 0x44);
    if (!AT(void *, h, 0)) goto out;
    { void *nd = SIG2B_NVNDEV(dev);
      int32_t ds = 0; N_DEV_INT(nd, sampler ? 0x10 : 0xf, &ds);   // (SAMPLER / TEXTURE_DESCRIPTOR_SIZE)
      int64_t dsz = ((int64_t)ds + (uint64_t)(uint32_t)(ds * (int32_t)total) - 1) & -(int64_t)ds;
      AT(void *, h, 8) = VT(dev, 0xf0, void *(*)(void *, int32_t, void *))(dev, 0, NULL);
      uint8_t hd[0x58]; memset(hd, 0, sizeof hd);
      AT(uint32_t, hd, 0) = (uint32_t)dsz; AT(uint32_t, hd, 0x24) = 4; AT(int64_t, hd, 0x48) = -1; AT(int64_t, hd, 0x50) = -1;
      AT(uint32_t, hd, 0x30) = (SG_FN(0x5636d0, uint32_t (*)(int32_t, int32_t, int32_t, int32_t))(sampler ? 0xc : 0, 0, 0, 0) & ~3u) | 2;
      { void *mo = AT(void *, h, 8); if (!(VT(mo, 0x40, uint32_t (*)(void *, void *))(mo, hd) & 1)) goto out; }
      if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, int64_t, void *))(AT(void *, h, 8), (int64_t)(int32_t)dsz, (int64_t)ds, h + 0x60) & 1)) goto out;
      AT(int64_t, h, 0x68) = (AT(int64_t, h, 0x60) + ds - 1) & -(int64_t)ds;
      void *np = SIG2B_ALLOC(a, 0x20, 0x10, SIG2B_STR_HEAP, sampler ? 0x182 : 0x70); AT(void *, h, 0x50) = np;
      if (!np) {
          SIG2B_FREE(a, AT(void *, h, 0), SIG2B_STR_HEAP, sampler ? 0x186 : 0x74);
          { void *mo = AT(void *, h, 8); if (mo) { SIG2B_REL(mo); AT(void *, h, 8) = NULL; } }
          if (AT(void *, h, 0x50)) { SIG2B_FREE(a, AT(void *, h, 0x50), SIG2B_STR_HEAP, sampler ? 0x188 : 0x76); AT(void *, h, 0x50) = NULL; }
          AT(void *, h, 0) = NULL; goto out;
      }
      void *pool = VT(AT(void *, h, 8), 0x80, void *(*)(void *))(AT(void *, h, 8));
      uint8_t ok = sampler ? NVNCALL_GOT(0x2614ad8, nvnSamplerPoolInitialize, uint8_t (*)(void *, void *, int64_t, int32_t))(np, pool, AT(int64_t, h, 0x68), (int32_t)total)
                           : NVNCALL_GOT(0x2614ac0, nvnTexturePoolInitialize, uint8_t (*)(void *, void *, int64_t, int32_t))(np, pool, AT(int64_t, h, 0x68), (int32_t)total);
      if (ok != 1) {
          SIG2B_FREE(a, AT(void *, h, 0), SIG2B_STR_HEAP, sampler ? 0x194 : 0x83);
          { void *mo = AT(void *, h, 8); if (mo) { SIG2B_REL(mo); AT(void *, h, 8) = NULL; } }
          if (AT(void *, h, 0x50)) { SIG2B_FREE(a, AT(void *, h, 0x50), SIG2B_STR_HEAP, sampler ? 0x196 : 0x85); AT(void *, h, 0x50) = NULL; }
          AT(void *, h, 0) = NULL; goto out;
      } }
    AT(int32_t, h, 0x74) = base; AT(uint32_t, h, 0x5c) = count;
    SIG2B_MEMSET(AT(void *, h, 0), 0, esz);
    if (count + 2 >= 3)
        for (uint32_t i = 0; i < count; i++) { uint8_t *e = AT(uint8_t *, h, 0) + 0x18 * (2 + (uint64_t)i); AT(uint64_t, e, 8) = 0; AT(uint64_t, e, 0x10) = 0; AT(uint64_t, e, 0) = 0; AT(int32_t, e, 0) = base + (int32_t)i; }
    { uint8_t *hd0 = AT(uint32_t, h, 0x5c) == 0xfffffffeu ? NULL : AT(uint8_t *, h, 0);   // (the used list's head: itself both ways, id -1)
      AT(uint8_t *, h, 0x10) = hd0; AT(uint8_t *, hd0, 0x10) = hd0; AT(uint8_t *, AT(uint8_t *, h, 0x10), 8) = hd0; AT(int32_t, AT(uint8_t *, h, 0x10), 0) = -1; }
    { uint8_t *hd1 = AT(uint32_t, h, 0x5c) >= 0xfffffffeu ? NULL : AT(uint8_t *, h, 0) + 0x18;   // (the free list's head, id -1, then the free slots chained by +0x10)
      AT(uint8_t *, h, 0x18) = hd1; AT(int32_t, hd1, 0) = -1;
      if (count <= 0xfffffffdu) {
          uint64_t lim = count + 2;
          for (uint64_t j = 1; j < lim; j++) {
              uint8_t *x = j < (uint64_t)(AT(uint32_t, h, 0x5c) + 2) ? AT(uint8_t *, h, 0) + 0x18 * j : NULL;
              AT(uint64_t, x, 8) = 0;
              uint8_t *nx = (j + 1) < (uint64_t)(AT(uint32_t, h, 0x5c) + 2) ? AT(uint8_t *, h, 0) + 0x18 * (j + 1) : NULL;
              AT(uint8_t *, x, 0x10) = nx;
          }
      } }
    AT(uint8_t *, AT(uint8_t *, h, 0) + (uint64_t)(count + 1) * 0x18, 8) = AT(uint8_t *, h, 0x18);
    AT(uint32_t, h, 0x58) = 0; h[0x70] = 1; ret = 1;
out:
    SG_FN(0x596730, void (*)(void *))(guard);
    return ret;
}
// main+0x551b00 / +0x5522e0 (dev, count, first id): the heap's creation: count + 0x102 entries, a CPU-visible memory heap for the NVN descriptors (device vt+0xf0;
//   desc size from TEXTURE / SAMPLER_DESCRIPTOR_SIZE), its range (main+0x553070), the NVN pool initialized on it, the slots' ids (first id + i) and the two lists
int sig2_texheap_init(uint8_t *h, uint8_t *dev, uint32_t count, int32_t base) { return sig2b_heap_init(h, dev, count, base, 0); }
int sig2_smpheap_init(uint8_t *h, uint8_t *dev, uint32_t count, int32_t base) { return sig2b_heap_init(h, dev, count, base, 1); }
// a free slot moved to the used list (NULL: none, or all used); the caller registers it
static uint8_t *sig2b_heap_take(uint8_t *h) {
    uint8_t *fh = AT(uint8_t *, h, 0x18), *e = AT(uint8_t *, fh, 0x10);
    if (e == fh) return NULL;
    if (AT(uint32_t, h, 0x58) + 1 >= AT(uint32_t, h, 0x5c)) return NULL;
    AT(uint8_t *, fh, 0x10) = AT(uint8_t *, e, 0x10);
    AT(uint8_t *, e, 8) = AT(uint8_t *, AT(uint8_t *, h, 0x10), 8);
    AT(uint8_t *, e, 0x10) = AT(uint8_t *, h, 0x10);
    AT(uint8_t *, AT(uint8_t *, h, 0x10), 8) = e;
    AT(uint8_t *, AT(uint8_t *, e, 8), 0x10) = e;
    return e;
}
// main+0x551f80 (tex, view, image): a texture (or image: bit 0) registered in a free slot of the texture heap, under its lock. Returns the id, -1 when full
int32_t sig2_texheap_register(uint8_t *h, void *tex, void *view, uint32_t image) {
    if (!tex || !view) return -1;
    uint8_t guard[0x10]; SG_FN(0x5966f0, void (*)(void *, void *, int32_t))(guard, h + 0x20, 1);
    int32_t r = -1; uint8_t *e = sig2b_heap_take(h);
    if (e) {
        if (image & 1) NVNCALL_GOT(0x2614ac8, nvnTexturePoolRegisterImage, void (*)(void *, int32_t, const void *, const void *))(AT(void *, h, 0x50), AT(int32_t, e, 0), tex, view);
        else NVNCALL_GOT(0x2613ac8, nvnTexturePoolRegisterTexture, void (*)(void *, int32_t, const void *, const void *))(AT(void *, h, 0x50), AT(int32_t, e, 0), tex, view);
        AT(uint32_t, h, 0x58) += 1; r = AT(int32_t, e, 0);
    }
    SG_FN(0x596730, void (*)(void *))(guard);
    return r;
}
// main+0x552760 (sampler): a sampler registered in a free slot of the sampler heap. Returns the id, -1 when full
int32_t sig2_smpheap_register(uint8_t *h, void *smp) {
    if (!smp) return -1;
    uint8_t guard[0x10]; SG_FN(0x5966f0, void (*)(void *, void *, int32_t))(guard, h + 0x20, 1);
    int32_t r = -1; uint8_t *e = sig2b_heap_take(h);
    if (e) {
        NVNCALL_GOT(0x2613ad0, nvnSamplerPoolRegisterSampler, void (*)(void *, int32_t, const void *))(AT(void *, h, 0x50), AT(int32_t, e, 0), smp);
        AT(uint32_t, h, 0x58) += 1; r = AT(int32_t, e, 0);
    }
    SG_FN(0x596730, void (*)(void *))(guard);
    return r;
}

// ---------- The memory heap (SiGfx_NX_MemoryHeap: +0x10 / +0x180 its allocator, +0x28 a name SiString, +0x74 NVN pool flags, +0x78 initialized, +0x80 the
//   NVNmemoryPool, +0x188 its range allocator, +0x448 the storage, +0x450 its CPU mapping, +0x458 the storage again) ----------
static void sig2b_heap_release(uint8_t *m) {
    if (m[0x78]) { NVNCALL_GOT(0x2614ae8, nvnMemoryPoolFinalize, void (*)(void *))(m + 0x80); m[0x78] = 0; }
    if (AT(void *, m, 0x448)) { void *a = AT(void *, m, 0x180); if (!gr_pool_own_free(AT(void *, m, 0x448))) SIG2B_FREE(a, AT(void *, m, 0x448), SIG2B_STR_MEM, 0x13b); AT(void *, m, 0x448) = NULL; }
}
// main+0x552a50 (MemoryHeap destructor): the vtables (from the GOT entry main+0x2614ae0: +0x10 / +0xc0), its range allocator torn down (main+0x4bd600 /
//   +0x4bccf0), the pool finalized, the storage freed, the name freed, the base destructor (main+0x4bf750 on +0x10)
void sig2_memheap_dtor(uint8_t *m) {
    uint8_t *vt = *(uint8_t *const *)(void *)(g_gr_main + 0x2614ae0);
    AT(uint8_t *, m, 0) = vt + 0x10; AT(uint8_t *, m, 8) = vt + 0xc0;
    SG_FN(0x4bd600, void (*)(void *))(m + 0x188);
    sig2b_heap_release(m);
    AT(uint64_t, m, 0x458) = 0; AT(uint64_t, m, 0x450) = 0; AT(uint64_t, m, 0x180) = 0;
    SG_FN(0x4bccf0, void (*)(void *))(m + 0x188);
    if (!(m[0x50] & 1)) {
        void *p = AT(void *, m, 0x30);
        if (p) { void *a = AT(void *, m, 0x28); if (a) SIG2B_FREE(a, p, SIG2B_STR_STR, 0xe1); AT(void *, m, 0x30) = NULL; }
        AT(void *, m, 0x30) = NULL;
    }
    SG_FN(0x4bf750, void (*)(void *))(m + 0x10);
}
// main+0x552ca0 (MemoryHeap Initialize(desc)): fails when initialized. Its allocator (+0x180: +0x10, or the system's vt+0x128 → vt+0x30), the storage (desc +0
//   rounded up to 4 KB, at least 4 KB, 4 KB aligned) filled from desc +0x40 (desc +0x34 bytes) or zeroed, the NVN flags (desc +0x30, else main+0x5636d0 of desc
//   +0x10 / +0x18 / +0x1c; CPU_NO_ACCESS 0x20 added when no CPU bit), the NVNmemoryPool (mapped when CPU-visible), its range allocator (main+0x4bce80). 1 / 0
int sig2_memheap_init(uint8_t *m, const uint8_t *d) {
    if (m[0x78]) return 0;
    AT(void *, m, 0x180) = AT(void *, m, 0x10);
    { void *s = SG_FN(0x4cbff0, void *(*)(void))(); void *x = VT(s, 0x128, void *(*)(void *))(s);
      if (x && VT(x, 0x30, void *(*)(void *))(x)) AT(void *, m, 0x180) = VT(x, 0x30, void *(*)(void *))(x); }
    int32_t sz = AT(int32_t, d, 0); uint32_t asz = (uint32_t)((sz > 0x1000 ? sz : 0x1000) + 0xfff) & 0xfffff000u;
    int64_t n = (int32_t)asz;
    void *a = AT(void *, m, 0x180);
    // the storage: the native renderer's own Vulkan memory where DM_NR_POOL_OWN=1 (gr.h gr_pool_own_alloc). Both frees of +0x448 are host copies (here and
    //   sig2b_heap_release, from the hooked destructor / Finalize; the deleting destructor main+0x552b40 and the thunks +0x552b30 / +0x552b70 reach main+0x552a50);
    //   the game's own heap functions main+0x553000 / +0x553070 / +0x5530c0 only turn range-allocator pointers into offsets from +0x458, the same block
    void *p = gr_pool_own_alloc((uint64_t)n, "Galar SiGfx memory heap");
    if (!p) p = SIG2B_ALLOC(a, (uint64_t)n, 0x1000, SIG2B_STR_MEM, 0xb6);
    AT(void *, m, 0x448) = p;
    if (!p) return 0;
    if (AT(void *, d, 0x40)) SIG2B_MEMCPY(p, AT(void *, d, 0x40), (uint64_t)(int64_t)AT(int32_t, d, 0x34));
    else SIG2B_MEMSET(p, 0, (uint64_t)n);
    uint32_t f = AT(uint32_t, d, 0x30); AT(uint32_t, m, 0x74) = f;
    if (!f) { f = SG_FN(0x5636d0, uint32_t (*)(int32_t, uint32_t, uint32_t, uint32_t))(0xa, AT(uint32_t, d, 0x10), AT(uint32_t, d, 0x18), AT(uint32_t, d, 0x1c)); AT(uint32_t, m, 0x74) = f; }
    if (!(f & 0x38)) AT(uint32_t, m, 0x74) = f | 0x20;
    void *nd = SIG2B_NVNDEV(AT(void *, m, 0x20));
    uint8_t bld[0x40]; memset(bld, 0, sizeof bld);
    NVNCALL_GOT(0x2614af0, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(bld);
    NVNCALL_GOT(0x2614af8, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(bld, nd);
    NVNCALL_GOT(0x2614b00, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(bld, (int32_t)AT(uint32_t, m, 0x74));
    NVNCALL_GOT(0x2614b08, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(bld, AT(void *, m, 0x448), (uint64_t)n);
    if (NVNCALL_GOT(0x2614b10, nvnMemoryPoolInitialize, uint8_t (*)(void *, const void *))(m + 0x80, bld) != 1) {
        void *al = AT(void *, m, 0x180);
        if (gr_pool_own_free(AT(void *, m, 0x448))) { AT(void *, m, 0x448) = NULL; return 0; }   // (ours: cleared, or the release would hand it to the game's allocator)
        SIG2B_FREE(al, AT(void *, m, 0x448), SIG2B_STR_MEM, 0x110); return 0;   // (+0x448 is left as it is, as the game does)
    }
    AT(void *, m, 0x458) = AT(void *, m, 0x448);
    if (m[0x74] & 6) AT(void *, m, 0x450) = NVNCALL_GOT(0x2614b18, nvnMemoryPoolMap, void *(*)(const void *))(m + 0x80);
    int32_t k = AT(int32_t, d, 0x24);
    SG_FN(0x4bce80, void (*)(void *, void *, int32_t, void *, int64_t))(m + 0x188, AT(void *, m, 0x10), k > 1 ? k : 1, AT(void *, m, 0x448), n);
    AT(uint32_t, m, 0x5c) = asz; AT(uint32_t, m, 0x68) = AT(uint32_t, d, 0x18); AT(uint32_t, m, 0x64) = AT(uint32_t, d, 0x14); AT(uint32_t, m, 0x6c) = AT(uint32_t, d, 0x1c);
    AT(uint32_t, m, 0x70) = AT(uint32_t, d, 0x20); m[0x78] = 1; AT(uint32_t, m, 0x60) = AT(uint32_t, d, 0x10);
    return 1;
}
// main+0x552f20 (MemoryHeap Finalize): its range allocator torn down (main+0x4bd600), the pool finalized and the storage freed
void sig2_memheap_finalize(uint8_t *m) {
    SG_FN(0x4bd600, void (*)(void *))(m + 0x188);
    sig2b_heap_release(m);
    AT(uint64_t, m, 0x458) = 0; AT(uint64_t, m, 0x450) = 0; AT(uint64_t, m, 0x180) = 0;
}

// ---------- Pipeline states (+0x558 8 blend states, +0x5c8 32 vertex attributes, +0x648 16 vertex streams, +0x598 polygon, +0x5a0 depth-stencil, +0x5a8
//   multisample, +0x5c0 colour, +0x5c4 channel mask) ----------
static void sig2b_pso_defaults(uint8_t *o) {
    for (int i = 0; i < 8; i++) N_BLEND_DEFAULTS(o + 0x558 + 8 * i);
    for (int i = 0; i < 32; i++) N_VAS_DEFAULTS(o + 0x5c8 + 4 * i);
    for (int i = 0; i < 16; i++) N_VSS_DEFAULTS(o + 0x648 + 8 * i);
}
// main+0x553420 (PipelineState reset): the blend, vertex attribute and vertex stream states back to their defaults
void sig2_pso_reset(uint8_t *o) { sig2b_pso_defaults(o); }
// SiGfx → NVN enums (main+0x562f90.., the same offsets in Sword)
#define SIG2B_VFMT(f)      SG_FN(0x562f90, int32_t (*)(int32_t))(f)
#define SIG2B_BLENDF(f, a) SG_FN(0x563190, int32_t (*)(int32_t, int32_t))(f, a)
#define SIG2B_BLENDEQ(e)   SG_FN(0x563200, int32_t (*)(int32_t))(e)
#define SIG2B_PRIM(t)      SG_FN(0x563210, int32_t (*)(int32_t))(t)
#define SIG2B_DEPTHF(f)    SG_FN(0x563240, int32_t (*)(int32_t))(f)
#define SIG2B_CULL(c)      SG_FN(0x563280, int32_t (*)(int32_t))(c)
#define SIG2B_STENCILF(f)  SG_FN(0x5632a0, int32_t (*)(int32_t))(f)
#define SIG2B_STENCILOP(o) SG_FN(0x5632d0, int32_t (*)(int32_t))(o)
#define SIG2B_POLYMODE(m)  SG_FN(0x563300, int32_t (*)(int32_t))(m)
// main+0x553790 (PipelineState [10] Build): 0 when +0x24 < 1. The NVN state objects from the SiGfx desc: polygon (cull +0x38, front face +0x50, fill +0x3c,
//   offset enables 4), multisample (+0x51, samples +0x4c), depth-stencil (test +0x5c, write +0x5d, func +0x58, stencil +0x60; back (2): func +0x80, ops
//   +0x74 / +0x78 / +0x7c; front (1): +0x70, +0x64 / +0x68 / +0x6c), colour and channel mask, 8 blend targets (+0x88 + 0x20i: enable, factors +4 / +8 / +0x10 /
//   +0x14, equations +0xc / +0x18, mask bytes +0x1c..+0x1f). Vertex attributes (+0x510 count, entries +0x190 + 0x1c k: semantic, index, format, stream, offset):
//   with +0x554 placed by semantic (main+0x5636b0 + index; -1 skipped), else in order; each stream's stride the sum of its formats' sizes (main+0x4ed170),
//   rounded to 64 with +0x554; the streams' states for the first (count of strides > 0) slots. +0x6c8 attribute count, +0x6cc stream count, +0x6d0 patch
//   points (topology 0x21..0x40), +0x6d4 the NVN primitive. Returns 1
int sig2_pso_build(uint8_t *o) {
    if (AT(int32_t, o, 0x24) < 1) return 0;
    sig2b_pso_defaults(o);
    uint8_t *ps = o + 0x598;
    NVNCALL_GOT(0x2614830, nvnPolygonStateSetDefaults, void (*)(void *))(ps);
    NVNCALL_GOT(0x2614838, nvnPolygonStateSetCullFace, void (*)(void *, int32_t))(ps, SIG2B_CULL(AT(int32_t, o, 0x38)));
    NVNCALL_GOT(0x2614840, nvnPolygonStateSetFrontFace, void (*)(void *, int32_t))(ps, o[0x50]);
    NVNCALL_GOT(0x2614848, nvnPolygonStateSetPolygonMode, void (*)(void *, int32_t))(ps, SIG2B_POLYMODE(AT(int32_t, o, 0x3c)));
    NVNCALL_GOT(0x2614850, nvnPolygonStateSetPolygonOffsetEnables, void (*)(void *, int32_t))(ps, 4);
    uint8_t *ms = o + 0x5a8;
    NVNCALL_GOT(0x2614858, nvnMultisampleStateSetDefaults, void (*)(void *))(ms);
    NVNCALL_GOT(0x2614860, nvnMultisampleStateSetMultisampleEnable, void (*)(void *, uint32_t))(ms, o[0x51]);
    NVNCALL_GOT(0x2614868, nvnMultisampleStateSetSamples, void (*)(void *, int32_t))(ms, AT(int32_t, o, 0x4c));
    uint8_t *ds = o + 0x5a0;
    NVNCALL_GOT(0x26148c8, nvnDepthStencilStateSetDefaults, void (*)(void *))(ds);
    NVNCALL_GOT(0x26148d0, nvnDepthStencilStateSetDepthTestEnable, void (*)(void *, uint32_t))(ds, o[0x5c]);
    NVNCALL_GOT(0x26148d8, nvnDepthStencilStateSetDepthWriteEnable, void (*)(void *, uint32_t))(ds, o[0x5d]);
    NVNCALL_GOT(0x26148e0, nvnDepthStencilStateSetDepthFunc, void (*)(void *, int32_t))(ds, SIG2B_DEPTHF(AT(int32_t, o, 0x58)));
    NVNCALL_GOT(0x26148e8, nvnDepthStencilStateSetStencilTestEnable, void (*)(void *, uint32_t))(ds, o[0x60]);
    void (*sfunc)(void *, int32_t, int32_t) = NVNCALL_GOT(0x26148f0, nvnDepthStencilStateSetStencilFunc, void (*)(void *, int32_t, int32_t));
    void (*sop)(void *, int32_t, int32_t, int32_t, int32_t) = NVNCALL_GOT(0x26148f8, nvnDepthStencilStateSetStencilOp, void (*)(void *, int32_t, int32_t, int32_t, int32_t));
    sfunc(ds, 2, SIG2B_STENCILF(AT(int32_t, o, 0x80)));
    { int32_t a = SIG2B_STENCILOP(AT(int32_t, o, 0x74)), b = SIG2B_STENCILOP(AT(int32_t, o, 0x78)), c = SIG2B_STENCILOP(AT(int32_t, o, 0x7c)); sop(ds, 2, a, b, c); }
    sfunc(ds, 1, SIG2B_STENCILF(AT(int32_t, o, 0x70)));
    { int32_t a = SIG2B_STENCILOP(AT(int32_t, o, 0x64)), b = SIG2B_STENCILOP(AT(int32_t, o, 0x68)), c = SIG2B_STENCILOP(AT(int32_t, o, 0x6c)); sop(ds, 1, a, b, c); }
    NVNCALL_GOT(0x2614888, nvnChannelMaskStateSetDefaults, void (*)(void *))(o + 0x5c4);
    NVNCALL_GOT(0x2614890, nvnColorStateSetDefaults, void (*)(void *))(o + 0x5c0);
    for (int i = 0; i < 8; i++) {
        const uint8_t *t = o + 0x88 + 0x20 * i;
        NVNCALL_GOT(0x2614898, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, uint32_t))(o + 0x5c0, i, t[0]);
        uint8_t *bs = o + 0x558 + 8 * i;
        N_BLEND_DEFAULTS(bs);
        NVNCALL_GOT(0x26148a8, nvnBlendStateSetBlendTarget, void (*)(void *, int32_t))(bs, i);
        int32_t sc = SIG2B_BLENDF(AT(int32_t, t, 4), 0), dc = SIG2B_BLENDF(AT(int32_t, t, 8), 0), sa = SIG2B_BLENDF(AT(int32_t, t, 0x10), 1), da = SIG2B_BLENDF(AT(int32_t, t, 0x14), 1);
        NVNCALL_GOT(0x26148b0, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(bs, sc, dc, sa, da);
        int32_t ec = SIG2B_BLENDEQ(AT(int32_t, t, 0xc)), ea = SIG2B_BLENDEQ(AT(int32_t, t, 0x18));
        NVNCALL_GOT(0x26148b8, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(bs, ec, ea);
        NVNCALL_GOT(0x26148c0, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, uint32_t, uint32_t, uint32_t, uint32_t))(o + 0x5c4, i, t[0x1c], t[0x1d], t[0x1e], t[0x1f]);
    }
    int64_t strides[16]; memset(strides, 0, sizeof strides);
    int32_t n = AT(int32_t, o, 0x510); uint8_t bysem = o[0x554]; int32_t na = 0, ns;
    void (*sidx)(void *, int32_t) = NVNCALL_GOT(0x2614878, nvnVertexAttribStateSetStreamIndex, void (*)(void *, int32_t));
    void (*sfmt)(void *, int32_t, int64_t) = NVNCALL_GOT(0x2614880, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t));
    if (n >= 1) {
        if (bysem) {
            for (int64_t k = 0; k < (int64_t)AT(int32_t, o, 0x510); k++) {
                const uint8_t *e = o + 0x190 + 0x1c * k;
                int32_t fmt = SIG2B_VFMT(AT(int32_t, e, 8));
                int32_t loc = SG_FN(0x5636b0, int32_t (*)(int32_t))(AT(int32_t, e, 0));
                if (loc != -1) {
                    int32_t slot = AT(int32_t, e, 4) + loc;
                    if (slot != -1) {
                        if (!(na > slot + 1)) na = slot + 1;
                        uint8_t *a = o + 0x5c8 + 4 * (int64_t)slot;
                        N_VAS_DEFAULTS(a); sidx(a, AT(int32_t, e, 0xc)); sfmt(a, fmt, (int64_t)AT(int32_t, e, 0x10));
                    }
                }
                int32_t sz = SG_FN(0x4ed170, int32_t (*)(int32_t))(AT(int32_t, e, 8));
                strides[AT(int32_t, e, 0xc)] += sz;
            }
        } else {
            uint64_t k = 1; uint8_t *a = o + 0x5c8; const uint8_t *e = o + 0x198;
            do {
                int32_t fmt = SIG2B_VFMT(AT(int32_t, e, 0));
                if (!(k < (uint64_t)(uint32_t)na)) na = (int32_t)k;
                N_VAS_DEFAULTS(a); sidx(a, AT(int32_t, e, 4)); sfmt(a, fmt, (int64_t)AT(int32_t, e, 8));
                int32_t sz = SG_FN(0x4ed170, int32_t (*)(int32_t))(AT(int32_t, e, 0));
                strides[AT(int32_t, e, 4)] += sz;
                e += 0x1c; a += 4;
            } while ((int64_t)k++ < (int64_t)AT(int32_t, o, 0x510));
        }
    }
    ns = 0;
    for (int j = 0; j < 16; j++) if (strides[j] > 0) { if (bysem) strides[j] = (strides[j] + 0x3f) & ~(int64_t)0x3f; ns++; }
    for (int j = 0; j < ns; j++) { N_VSS_DEFAULTS(o + 0x648 + 8 * j); N_VSS_STRIDE(o + 0x648 + 8 * j, strides[j]); }
    if (!bysem) na = AT(int32_t, o, 0x510);
    int32_t topo = AT(int32_t, o, 0x188);
    AT(int32_t, o, 0x6c8) = na; AT(int32_t, o, 0x6cc) = ns; AT(int32_t, o, 0x6d0) = (uint32_t)(topo - 0x21) < 0x20 ? topo - 0x20 : 0;
    AT(int32_t, o, 0x6d4) = SIG2B_PRIM(topo);
    return 1;
}

// ---------- Queries (SiGfxNXQuery: +0x78 type, +0x7c / +0x80 sizes, +0x88 the NVNbuffer, +0xb8 its address, +0xc0 the memory heap, +0xc8 its range, +0xd0 the
//   aligned offset, +0x158 initialized) ----------
// main+0x554db0 (Query Create(desc)): a 16-byte report buffer in a CPU-visible heap of its own (COUNTER_ALIGNMENT, device (vt+0x28) vt+0xf0, range main+0x553070)
int sig2_query_create(uint8_t *q, const uint8_t *d) {
    void *nd = SIG2B_NVNDEV(AT(void *, q, 0x20)); uint8_t bld[0x40]; sig2b_builder(bld, nd);
    int32_t al = 0; N_DEV_INT(nd, 0xa, &al);
    int64_t hsz = ((int64_t)al + 0xf) & -(int64_t)al;
    void *dev = VT(q, 0x28, void *(*)(void *))(q);
    void *mo = VT(dev, 0xf0, void *(*)(void *, int32_t, void *))(dev, 0, NULL); AT(void *, q, 0xc0) = mo;
    uint8_t hd[0x58]; memset(hd, 0, sizeof hd);
    AT(uint32_t, hd, 0) = (uint32_t)hsz; AT(uint32_t, hd, 0x24) = 4; AT(int64_t, hd, 0x48) = -1; AT(int64_t, hd, 0x50) = -1;
    if (!(VT(mo, 0x40, uint32_t (*)(void *, void *))(mo, hd) & 1)) return 0;
    if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, int64_t, void *))(AT(void *, q, 0xc0), (int64_t)(int32_t)hsz, (int64_t)al, q + 0xc8) & 1)) return 0;
    AT(int64_t, q, 0xd0) = (AT(int64_t, q, 0xc8) + al - 1) & -(int64_t)al;
    void *pool = VT(AT(void *, q, 0xc0), 0x80, void *(*)(void *))(AT(void *, q, 0xc0));
    N_BB_STORAGE(bld, pool, AT(int64_t, q, 0xd0), 0x10);
    if (N_BUF_INIT(q + 0x88, bld) != 1) return 0;
    AT(uint32_t, q, 0x7c) = AT(uint32_t, d, 4); AT(uint32_t, q, 0x78) = AT(uint32_t, d, 0); AT(uint32_t, q, 0x80) = 0x10;
    AT(uint64_t, q, 0xb8) = N_BUF_ADDR(q + 0x88);
    q[0x158] = 1;
    return 1;
}
// main+0x554fa0 (Query Destroy): the buffer finalized (+0x88..+0xbf cleared), the heap range given back and the heap released
void sig2_query_destroy(uint8_t *q) {
    if (q[0x158]) { N_BUF_FINAL(q + 0x88); q[0x158] = 0; memset(q + 0x88, 0, 0x38); }
    if (AT(void *, q, 0xc0)) {
        SG_FN(0x5530c0, void (*)(void *, uint64_t))(AT(void *, q, 0xc0), AT(uint64_t, q, 0xc8));
        void *mo = AT(void *, q, 0xc0); AT(uint64_t, q, 0xc8) = 0; AT(uint64_t, q, 0xd0) = 0;
        if (mo) { SIG2B_REL(mo); AT(void *, q, 0xc0) = NULL; }
    }
}

// ---------- SiGfx samplers, shader programs, shaders, the state block, surfaces and textures (main+0x558df0..0x563700; fork R2-3) ----------
// The SiGfx allocator object: vt+0x38 alloc(size, align, file, line), vt+0x40 array alloc(1, size, align, file, line), vt+0x48 free(p, file, line). The source
//   file names are the game's strings (another address in Sword)
typedef void *(*sig2c_alloc_t)(void *, uint64_t, uint32_t, const char *, int32_t);
typedef void *(*sig2c_aalloc_t)(void *, uint32_t, uint64_t, int32_t, const char *, int32_t);
typedef void (*sig2c_free_t)(void *, void *, const char *, int32_t);
#define SIG2C_STR_STRING  SIG2_STR(0x1be4ae3, 0x1be4aa2)   // "../../../../Include\SiCore/SiCore_String.inl"
#define SIG2C_STR_PROGRAM SIG2_STR(0x1c2c487, 0x1c2c454)   // ".../SiGfx_NX_ShaderProgram_Impl.cpp"
#define SIG2C_STR_SHADER  SIG2_STR(0x1c14794, 0x1c1473c)   // ".../SiGfx_NX_Shader_Impl.cpp"
#define SIG2C_STR_SURFACE SIG2_STR(0x1c17a86, 0x1c17a3c)   // ".../SiGfx_NX_Surface_Impl.cpp"
#define SIG2C_STR_TEXTURE SIG2_STR(0x1c1aebf, 0x1c1ae75)   // ".../SiGfx_NX_Texture_Impl.cpp"
#define SIG2C_MEMCPY(d, s, n) GR_FN(0x18fde50, void *(*)(void *, const void *, uint64_t))(d, s, n)
#define SIG2C_MEMSET(d, v, n) GR_FN(0x18fdc60, void *(*)(void *, int, uint64_t))(d, v, n)
// a GOT word of the game's (a relocated pointer: the same offset and target in both builds): the Sampler vtable (main+0x2503028), the empty debug label
#define SIG2C_GOT(off) (*(uint8_t *const *)(void *)(g_gr_main + (off)))
#define SIG2C_LABEL(o, off) (AT(const char *, o, off) ? AT(const char *, o, off) : (const char *)SIG2C_GOT(0x2613e78))
// the SiGfx enum translations used here (main+0x562f90.., Sword shift 0): format → NVN format, NVN format → SiGfx format
#define SIG2C_FMT(f)    SG_FN(0x562f90, int32_t (*)(int32_t))(f)
#define SIG2C_FMT_SI(f) SG_FN(0x562fc0, int32_t (*)(int32_t))(f)
static inline int32_t sig2c_max1(int32_t v) { return v > 1 ? v : 1; }

// ----- Sampler (vtable main+0x2503028; +0x10 the base, +0x20 the SiGfxDevice, +0x28 its desc, +0x30 the name (SiString; +0x38 its text), +0x60 its hash,
//   +0x78.. the desc copy (+0x78 filter, +0x7c / +0x80 / +0x84 wrap u / v / w, +0x88 LOD bias, +0x8c / +0x90 LOD min / max, +0x94 max anisotropy, +0x98 compare
//   function, +0x9c border colour), +0xc0 the NVNsampler, +0x120 its sampler pool ID (-1 none), +0x124 initialized)

// main+0x558df0: the destructor's body: the vptrs set back to Sampler's (GOT main+0x2614b78 + 0x10 / + 0xd8), the pool ID unregistered (main+0x4fb3a0 on the device),
//   the NVNsampler finalized and zeroed, the device's sampler list left (main+0x4f96f0), the name's buffer freed (unless +0x58 bit 0), then the base (main+0x4bf750 on +0x10)
void sig2_sampler_dtor(uint8_t *s) {
    uint8_t *vt = SIG2C_GOT(0x2614b78);
    AT(uint8_t *, s, 0) = vt + 0x10; AT(uint8_t *, s, 8) = vt + 0xd8;
    if (AT(int32_t, s, 0x120) != -1 && AT(void *, s, 0x20)) {
        SG_FN(0x4fb3a0, void (*)(void *, int32_t))(AT(void *, s, 0x20), AT(int32_t, s, 0x120));
        AT(int32_t, s, 0x120) = -1;
    }
    if (s[0x124]) {
        NVNCALL_GOT(0x2614b80, nvnSamplerFinalize, void (*)(void *))(s + 0xc0);
        memset(s + 0xc0, 0, 0x60); s[0x124] = 0;
    }
    if (AT(void *, s, 0x28)) { SG_FN(0x4f96f0, void (*)(void *, void *))(AT(void *, s, 0x20), s); AT(void *, s, 0x28) = NULL; }
    if (!(s[0x58] & 1)) {
        void *p = AT(void *, s, 0x38);
        if (p) {
            void *a = AT(void *, s, 0x30);
            if (a) VT(a, 0x48, sig2c_free_t)(a, p, SIG2C_STR_STRING, 0xe1);
            AT(void *, s, 0x38) = NULL;
        }
        AT(void *, s, 0x38) = NULL;
    }
    SG_FN(0x4bf750, void (*)(void *))(s + 0x10);
}
// main+0x558f40: Create(desc): +0x28 = desc; an NVNsamplerBuilder on the stack from the desc copy (filter → min / mag and compare enable by main+0x562ff0, wrap
//   modes by +0x563160, compare function by +0x563250), the NVNsampler initialized at +0xc0 and registered in the device's sampler pool (main+0x4fb310 → +0x120);
//   then +0x124 = 1 and the debug label. 1 on success
int sig2_sampler_create(uint8_t *s, void *desc) {
    AT(void *, s, 0x28) = desc;
    void *dv = AT(void *, s, 0x20);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    int32_t mn = 0, mg = 0, cmp = 0, unused = 0;
    SG_FN(0x562ff0, void (*)(int32_t, int32_t *, int32_t *, int32_t *, int32_t *))(AT(int32_t, s, 0x78), &mn, &mg, &cmp, &unused);
    uint8_t b[0x60]; memset(b, 0, sizeof b);
    NVNCALL_GOT(0x2614b88, nvnSamplerBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x2614b90, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(b, nd);
    NVNCALL_GOT(0x2614b98, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, int32_t, int32_t))(b, mn, mg);
    int32_t (*wrap)(int32_t) = SG_FN(0x563160, int32_t (*)(int32_t));
    int32_t wu = wrap(AT(int32_t, s, 0x7c)), wv = wrap(AT(int32_t, s, 0x80)), ww = wrap(AT(int32_t, s, 0x84));
    NVNCALL_GOT(0x2614ba0, nvnSamplerBuilderSetWrapMode, void (*)(void *, int32_t, int32_t, int32_t))(b, wu, wv, ww);
    if ((uint8_t)cmp) {
        int32_t f = SG_FN(0x563250, int32_t (*)(int32_t))(AT(int32_t, s, 0x98));
        NVNCALL_GOT(0x2614ba8, nvnSamplerBuilderSetCompare, void (*)(void *, int32_t, int32_t))(b, 1, f);
    }
    NVNCALL_GOT(0x2614bb0, nvnSamplerBuilderSetBorderColor, void (*)(void *, const float *))(b, (const float *)(s + 0x9c));
    NVNCALL_GOT(0x2614bb8, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(b, AT(float, s, 0x88));
    NVNCALL_GOT(0x2614bc0, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(b, AT(float, s, 0x8c), AT(float, s, 0x90));
    NVNCALL_GOT(0x2614bc8, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(b, (float)AT(int32_t, s, 0x94));
    NVNCALL_GOT(0x2614bd0, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, 0);
    uint8_t ok = NVNCALL_GOT(0x2614bd8, nvnSamplerInitialize, uint8_t (*)(void *, const void *))(s + 0xc0, b);
    if (ok != 1) return 0;
    int32_t id = SG_FN(0x4fb310, int32_t (*)(void *, void *))(AT(void *, s, 0x20), s + 0xc0);
    AT(int32_t, s, 0x120) = id;
    if (id == -1) return 0;
    s[0x124] = 1;
    NVNCALL_GOT(0x2614be0, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(s + 0xc0, SIG2C_LABEL(s, 0x38));
    return 1;
}
// main+0x559160 / +0x5591d0 (the second through the other base: this - 8): SetName: the name (+0x30) taken (main+0x4c47b0), its hash (main+0x4c35c0) at +0x60,
//   and the NVNsampler's debug label when initialized. 1
int sig2_sampler_set_name(uint8_t *s) {
    SG_FN(0x4c47b0, void (*)(void *))(s + 0x30);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(s + 0x30);
    AT(int32_t, s, 0x60) = h;
    if (s[0x124]) NVNCALL_GOT(0x2614be0, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(s + 0xc0, SIG2C_LABEL(s, 0x38));
    return 1;
}
int sig2_sampler_set_name2(uint8_t *s8) {   // (s8 = sampler + 8)
    SG_FN(0x4c47b0, void (*)(void *))(s8 + 0x28);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(s8 + 0x28);
    AT(int32_t, s8, 0x58) = h;
    if (s8[0x11c]) { uint8_t *s = s8 - 8; NVNCALL_GOT(0x2614be0, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(s + 0xc0, SIG2C_LABEL(s, 0x38)); }
    return 1;
}

// ----- ShaderProgram (+0x10 its allocator, +0x20 the SiGfxDevice, +0x30 the name (+0x38 text), +0x60 hash, +0x7c all shaders valid, +0x80 / +0x88 / +0x90 / +0x98 /
//   +0xa0 / +0xa8 the vertex / fragment / geometry / tess control / tess evaluation / compute shaders, +0xb0 its reflection object, +0xb8 the NVNprogram, +0x178 NVN
//   stage bits, +0x17c stage count, +0x180 the stages, +0x198 initialized)
int sig2_program_set_name(uint8_t *p) {   // main+0x55a1b0
    SG_FN(0x4c47b0, void (*)(void *))(p + 0x30);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(p + 0x30);
    AT(int32_t, p, 0x60) = h;
    if (p[0x198]) NVNCALL_GOT(0x2614c00, nvnProgramSetDebugLabel, void (*)(void *, const char *))(p + 0xb8, SIG2C_LABEL(p, 0x38));
    return 1;
}
int sig2_program_set_name2(uint8_t *p8) {   // main+0x55a220 (p8 = program + 8)
    SG_FN(0x4c47b0, void (*)(void *))(p8 + 0x28);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(p8 + 0x28);
    AT(int32_t, p8, 0x58) = h;
    if (p8[0x190]) { uint8_t *p = p8 - 8; NVNCALL_GOT(0x2614c00, nvnProgramSetDebugLabel, void (*)(void *, const char *))(p + 0xb8, SIG2C_LABEL(p, 0x38)); }
    return 1;
}
// main+0x55a390: Create(vs, fs, gs, hs, ds, cs) (main+0x55a380 enters here with no compute shader). Each shader is kept (AddRef vt+0x10); a valid one (vt+0xa0
//   bit 0) gives its NVNshaderData (vt+0xa8, 16 bytes) and its stage: compute first (bit 0x20, stage 5), then vertex (bits 0x1f, stage 0), fragment (2, 1),
//   geometry (4, 2), tess control (8, 3: its validity is asked of the vertex shader, as the game does), tess evaluation (0x10, 4). +0x7c = all present ones valid;
//   then (with a vertex shader) a reflection object (0x238 bytes, main+0x55ac60 / +0x55ad10) at +0xb0. The NVNprogram is initialized and given the shaders
//   (count = shaders present); 1 on success
int sig2_program_create(uint8_t *p, void *vs, void *fs, void *gs, void *hs, void *ds, void *cs) {
    AT(void *, p, 0x80) = vs; AT(void *, p, 0x88) = fs; AT(void *, p, 0x90) = gs; AT(void *, p, 0x98) = hs; AT(void *, p, 0xa0) = ds; AT(void *, p, 0xa8) = cs;
    uint8_t sd[0x50]; memset(sd, 0, sizeof sd);
    AT(uint64_t, p, 0x178) = 0;
    uint32_t present = 0, valid = 0;
#define SIG2C_STAGE(slot, check, bits, stage) do { \
        void *sh_ = AT(void *, p, slot); \
        if (sh_) { \
            VT(sh_, 0x10, void (*)(void *))(sh_); \
            void *ck_ = AT(void *, p, check); \
            if (VT(ck_, 0xa0, uint32_t (*)(void *))(ck_) & 1) { \
                void *s2_ = AT(void *, p, slot); const uint8_t *d_ = VT(s2_, 0xa8, const uint8_t *(*)(void *))(s2_); \
                memcpy(sd + 16 * valid, d_, 16); valid++; \
                AT(uint32_t, p, 0x178) |= (bits); \
                AT(int32_t, p, 0x180 + 4 * (int64_t)AT(int32_t, p, 0x17c)) = (stage); AT(int32_t, p, 0x17c) += 1; \
            } \
            present++; \
        } } while (0)
    SIG2C_STAGE(0xa8, 0xa8, 0x20, 5);
    SIG2C_STAGE(0x80, 0x80, 0x1f, 0);
    SIG2C_STAGE(0x88, 0x88, 0x2, 1);
    SIG2C_STAGE(0x90, 0x90, 0x4, 2);
    SIG2C_STAGE(0x98, 0x80, 0x8, 3);
    SIG2C_STAGE(0xa0, 0xa0, 0x10, 4);
#undef SIG2C_STAGE
    if (present == valid) {
        p[0x7c] = 1;
        void *r = AT(void *, p, 0xb0);
        if (r) { VT(r, 0x18, void (*)(void *))(r); AT(void *, p, 0xb0) = NULL; }
        if (AT(void *, p, 0x80)) {
            void *a = AT(void *, p, 0x10);
            void *o = VT(a, 0x38, sig2c_alloc_t)(a, 0x238, 0x10, SIG2C_STR_PROGRAM, 0x2a2);
            SG_FN(0x55ac60, void (*)(void *, void *, void *))(o, AT(void *, p, 0x10), AT(void *, p, 0x20));
            AT(void *, p, 0xb0) = o;
            SG_FN(0x55ad10, void (*)(void *, void *))(o, p);
        }
    } else p[0x7c] = 0;
    void *dv = AT(void *, p, 0x20);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    if (NVNCALL_GOT(0x2614c08, nvnProgramInitialize, uint8_t (*)(void *, void *))(p + 0xb8, nd) != 1) return 0;
    if (NVNCALL_GOT(0x2614c10, nvnProgramSetShaders, uint8_t (*)(void *, int32_t, const void *))(p + 0xb8, (int32_t)present, sd) == 1) {
        p[0x198] = 1;
        NVNCALL_GOT(0x2614c00, nvnProgramSetDebugLabel, void (*)(void *, const char *))(p + 0xb8, SIG2C_LABEL(p, 0x38));
        return 1;
    }
    NVNCALL_GOT(0x2614c18, nvnProgramFinalize, void (*)(void *))(p + 0xb8);
    return 0;
}
// main+0x55a850: Release: the reflection object and the six shaders released (vt+0x18), the NVNprogram finalized and zeroed (+0xb8..+0x177) when initialized, +0x7c = 0
void sig2_program_release(uint8_t *p) {
    static const uint16_t slots[7] = { 0xb0, 0x80, 0x88, 0x90, 0x98, 0xa0, 0xa8 };
    for (int i = 0; i < 7; i++) { void *o = AT(void *, p, slots[i]); if (o) { VT(o, 0x18, void (*)(void *))(o); AT(void *, p, slots[i]) = NULL; } }
    if (p[0x198]) { NVNCALL_GOT(0x2614c18, nvnProgramFinalize, void (*)(void *))(p + 0xb8); memset(p + 0xb8, 0, 0xc0); p[0x198] = 0; }
    p[0x7c] = 0;
}

// ----- Shader (+0x10 its allocator, +0x90 the code's GPU address, +0x98 the control data, +0xa0 its memory pool object, +0xa8 the control copy, +0xb0 the code's
//   offset in the pool)
// main+0x55b330: Load(x1, bin): vt+0x98 first (its result unused). bin: a shader binary (+0 magic 0x19866891, +0x4c entry count; entries 0x90 bytes at +0x90:
//   +4 the data's offset, +8 zero for the one taken, +0x30 / +0x3c control offset / size, +0x34 / +0x38 code offset / size). The control section is copied to
//   +0xa8 (array alloc); the code (+0x100 alignment) into a memory pool (made on first use: size rounded to 256 + 0x400, flags 0x62) at +0xb0 (main+0x553070),
//   flushed; +0x98 = the control copy, +0x90 = the pool's buffer address + the aligned offset. 1 on success
int sig2_shader_load(uint8_t *sh, void *x1, const uint8_t *bin) {
    VT(sh, 0x98, void *(*)(void *))(sh);
    if (!x1 || !bin) return 0;
    if (AT(uint32_t, bin, 0) != 0x19866891u) return 0;
    uint32_t n = AT(uint32_t, bin, 0x4c);
    if (!n) return 0;
    int32_t i = 0;
    for (;;) {
        if (!AT(uint32_t, bin, 0x98 + 0x90 * (uint64_t)(uint32_t)i)) break;
        i++;
        if ((uint32_t)i >= n) { i = -1; break; }
    }
    void *a = AT(void *, sh, 0x10);
    if (!a) { AT(void *, sh, 0xa8) = NULL; return 0; }
    const uint8_t *e = bin + 0x90 + (int64_t)i * 0x90;
    uint32_t dof = AT(uint32_t, e, 4);
    void *ctl = VT(a, 0x40, sig2c_aalloc_t)(a, 1, AT(uint32_t, e, 0x3c), 8, SIG2C_STR_SHADER, 0x14b);
    AT(void *, sh, 0xa8) = ctl;
    if (!ctl) return 0;
    const uint8_t *data = bin + dof;
    SIG2C_MEMCPY(ctl, data + AT(uint32_t, e, 0x30), AT(uint32_t, e, 0x3c));
    int32_t size = (int32_t)((AT(uint32_t, e, 0x38) + 0xff) & 0xffffff00u);
    void *pool = AT(void *, sh, 0xa0);
    if (!pool) {
        size += 0x400;
        void *dv = VT(sh, 0x28, void *(*)(void *))(sh);
        pool = VT(dv, 0xf0, void *(*)(void *, int32_t, void *))(dv, 0, NULL);
        AT(void *, sh, 0xa0) = pool;
        uint8_t d[0x58]; memset(d, 0, sizeof d);
        AT(int32_t, d, 0) = size; AT(int32_t, d, 0x24) = 1; AT(int32_t, d, 0x30) = 0x62; AT(int64_t, d, 0x48) = -1; AT(int64_t, d, 0x50) = -1;
        if (!(VT(pool, 0x40, uint32_t (*)(void *, void *))(pool, d) & 1)) return 0;
        pool = AT(void *, sh, 0xa0);
    }
    int64_t sz = size;
    if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, int64_t, void *))(pool, sz, 0x100, sh + 0xb0) & 1)) return 0;
    uint64_t off = AT(uint64_t, sh, 0xb0), aligned = (off + 0xff) & ~(uint64_t)0xff;
    SIG2C_MEMCPY(AT(uint8_t *, AT(uint8_t *, sh, 0xa0), 0x450) + off, data + AT(uint32_t, e, 0x34), AT(uint32_t, e, 0x38));
    void *po = AT(void *, sh, 0xa0);
    void *np = VT(po, 0x80, void *(*)(void *))(po);
    NVNCALL_GOT(0x2614978, nvnMemoryPoolFlushMappedRange, void (*)(void *, int64_t, int64_t))(np, AT(int64_t, sh, 0xb0), sz);
    AT(void *, sh, 0x98) = AT(void *, sh, 0xa8);
    po = AT(void *, sh, 0xa0);
    np = VT(po, 0x80, void *(*)(void *))(po);
    uint64_t ga = NVNCALL_GOT(0x2614c30, nvnMemoryPoolGetBufferAddress, uint64_t (*)(void *))(np);
    AT(uint64_t, sh, 0x90) = ga + aligned;
    return 1;
}

// main+0x55bd40: a state block's reset (0x2258 bytes zeroed; +0x548 = 0x1f; NVN defaults for its polygon +0x3f8, multisample +0x408, depth-stencil +0x400, colour
//   +0x420, channel mask +0x424, 8 blend states +0x3b8.., 32 vertex attribute states +0x42c.., 16 vertex stream states +0x4b0..; six identity binding tables 0..63
//   at +0x1c50 + 0x100 * s; +0xe50 .. +0x104f = 0xff)
void sig2_state_reset(uint8_t *st) {
    SIG2C_MEMSET(st, 0, 0x2258);
    AT(int32_t, st, 0x548) = 0x1f;
    NVNCALL_GOT(0x2614830, nvnPolygonStateSetDefaults, void (*)(void *))(st + 0x3f8);
    NVNCALL_GOT(0x2614858, nvnMultisampleStateSetDefaults, void (*)(void *))(st + 0x408);
    NVNCALL_GOT(0x26148c8, nvnDepthStencilStateSetDefaults, void (*)(void *))(st + 0x400);
    NVNCALL_GOT(0x2614890, nvnColorStateSetDefaults, void (*)(void *))(st + 0x420);
    NVNCALL_GOT(0x2614888, nvnChannelMaskStateSetDefaults, void (*)(void *))(st + 0x424);
    void (*blend)(void *) = NVNCALL_GOT(0x26148a0, nvnBlendStateSetDefaults, void (*)(void *));
    for (int i = 0; i < 8; i++) blend(st + 0x3b8 + 8 * i);
    void (*attr)(void *) = NVNCALL_GOT(0x2614870, nvnVertexAttribStateSetDefaults, void (*)(void *));
    for (int i = 0; i < 32; i++) attr(st + 0x42c + 4 * i);
    void (*stream)(void *) = NVNCALL_GOT(0x2614818, nvnVertexStreamStateSetDefaults, void (*)(void *));
    for (int i = 0; i < 16; i++) stream(st + 0x4b0 + 8 * i);
    for (int s = 0; s < 6; s++) for (int t = 0; t < 64; t++) AT(int32_t, st, 0x1c50 + 0x100 * s + 4 * t) = t;
    SIG2C_MEMSET(st + 0xe50, 0xff, 0x200);
}

// ----- Surface (+0x10 its allocator, +0x20 the SiGfxDevice, +0x64.. its desc fields, +0xc8 / +0xd8 source objects, +0xe0 the NVNtexture, +0xe8 the NVNtextureView,
//   +0xf0 its memory pool object, +0xf8 / +0x100 the storage offset / aligned offset, +0x10c owns them, +0x110 its row size)
// main+0x55ca50: Release: (when owned) the NVNtexture finalized and freed, the view freed; the storage given back (main+0x5530c0) and the pool released; the desc
//   reset (+0x64 = 3, the rest 0)
void sig2_surface_release(uint8_t *s) {
    if (s[0x10c]) {
        if (AT(void *, s, 0xe0)) {
            NVNCALL_GOT(0x2614490, nvnTextureFinalize, void (*)(void *))(AT(void *, s, 0xe0));
            void *p = AT(void *, s, 0xe0);
            if (p) { void *a = AT(void *, s, 0x10); if (a) VT(a, 0x48, sig2c_free_t)(a, p, SIG2C_STR_SURFACE, 0x21d); AT(void *, s, 0xe0) = NULL; }
        }
        void *v = AT(void *, s, 0xe8);
        if (v) { void *a = AT(void *, s, 0x10); if (a) VT(a, 0x48, sig2c_free_t)(a, v, SIG2C_STR_SURFACE, 0x221); AT(void *, s, 0xe8) = NULL; }
    }
    void *po = AT(void *, s, 0xf0);
    AT(uint64_t, s, 0xe0) = 0; AT(uint64_t, s, 0xe8) = 0;
    if (po) {
        SG_FN(0x5530c0, void (*)(void *, uint64_t))(po, AT(uint64_t, s, 0xf8));
        po = AT(void *, s, 0xf0);
        AT(uint64_t, s, 0xf8) = 0; AT(uint64_t, s, 0x100) = 0;
        if (po) { VT(po, 0x18, void (*)(void *))(po); AT(void *, s, 0xf0) = NULL; }
    }
    AT(uint64_t, s, 0x68) = 0; AT(uint64_t, s, 0x70) = 0; AT(int32_t, s, 0x64) = 3; AT(uint64_t, s, 0xd8) = 0; AT(int32_t, s, 0x110) = 0; s[0x10c] = 0;
    AT(uint64_t, s, 0x78) = 0; memset(s + 0x80, 0, 0x50);
}
// main+0x55ce20: SetupDesc(kind, mip, face): the desc fields from the NVNtexture (format → SiGfx format +0x7c, width / height) or, with a source texture (+0xd8,
//   desc vt+0x98), from its desc (mip-shifted size; +0xb8 = the face mod 6 for cube kinds 4 / 6, else 4), or with +0xc8 its +0x20; samples, block compression
//   (main+0x4ed1d0 / +0x4ed1a0: block counts +0xa8 / +0xac, block size +0xb0), +0x9d, bytes per texel +0xa0 and the row size +0x110
void sig2_surface_setup(uint8_t *s, int32_t kind, int32_t mip, int32_t face) {
    int32_t fmt = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(void *))(AT(void *, s, 0xe0));
    AT(int32_t, s, 0x78) = kind; AT(int32_t, s, 0xbc) = 0;
    AT(int32_t, s, 0x7c) = SIG2C_FMT_SI(fmt);
    AT(int32_t, s, 0x8c) = NVNCALL_GOT(0x2614c48, nvnTextureGetWidth, int32_t (*)(void *))(AT(void *, s, 0xe0));
    AT(int32_t, s, 0x90) = NVNCALL_GOT(0x2614c50, nvnTextureGetHeight, int32_t (*)(void *))(AT(void *, s, 0xe0));
    void *src = AT(void *, s, 0xd8);
    AT(int32_t, s, 0xc0) = mip;
#define SIG2C_SD(o) (VT(AT(void *, s, 0xd8), 0x98, const uint8_t *(*)(void *))(AT(void *, s, 0xd8)) + (o))
    if (src) {
        AT(int32_t, s, 0x80) = *(const int32_t *)SIG2C_SD(8);
        AT(int32_t, s, 0x88) = *(const int32_t *)SIG2C_SD(0x10);
        AT(int32_t, s, 0x84) = *(const int32_t *)SIG2C_SD(0xc);
        AT(int32_t, s, 0x8c) = sig2c_max1(*(const int32_t *)SIG2C_SD(0x14) >> mip);
        AT(int32_t, s, 0x90) = sig2c_max1(*(const int32_t *)SIG2C_SD(0x18) >> mip);
        int32_t v;
        if (*(const int32_t *)SIG2C_SD(0) == 4 || *(const int32_t *)SIG2C_SD(0) == 6) v = face % 6; else v = 4;
        AT(int32_t, s, 0xb8) = v;
    } else {
        void *o = AT(void *, s, 0xc8);
        if (o) AT(int32_t, s, 0x88) = AT(int32_t, VT(o, 0xa0, const uint8_t *(*)(void *))(o), 0x20);
    }
#undef SIG2C_SD
    s[0x9c] = 1;
    int32_t smp = NVNCALL_GOT(0x2614c58, nvnTextureGetSamples, int32_t (*)(void *))(AT(void *, s, 0xe0));
    AT(int32_t, s, 0x94) = SG_FN(0x4ed230, int32_t (*)(int32_t))(smp);
    uint32_t bc = SG_FN(0x4ed1d0, uint32_t (*)(int32_t))(AT(int32_t, s, 0x7c));
    s[0xa4] = bc & 1;
    if (bc & 1) {
        int32_t w = AT(int32_t, s, 0x8c), h = AT(int32_t, s, 0x90);
        AT(int32_t, s, 0xa8) = (w + 3 < 0 ? w + 6 : w + 3) >> 2;
        AT(int32_t, s, 0xac) = (h + 3 < 0 ? h + 6 : h + 3) >> 2;
        AT(int32_t, s, 0xb0) = SG_FN(0x4ed1a0, int32_t (*)(int32_t))(AT(int32_t, s, 0x7c));
    }
    s[0x9d] = SG_FN(0x4ed790, uint32_t (*)(int32_t))(AT(int32_t, s, 0x7c)) & 1;
    int32_t bpp = SG_FN(0x4ed170, int32_t (*)(int32_t))(AT(int32_t, s, 0x7c));
    AT(int32_t, s, 0x110) = AT(int32_t, s, 0x8c) * bpp;
    AT(int32_t, s, 0xa0) = bpp;
    if (s[0xa4]) AT(int32_t, s, 0x110) = AT(int32_t, s, 0xa8) * AT(int32_t, s, 0xb0);
}
// main+0x55d080: Create(desc object): a 2D render texture (desc vt+0x88: +8 / +0xc size, +0x28 format, +0x2c samples; target 2D or 2D multisample, flags COMPRESSIBLE 8)
//   in a memory pool of its own (flags 0xa1, +0x24 = 4), the NVNtexture (0xc0) and view (0x28) allocated and zeroed, initialized; then SetupDesc(4, 0, 0). 1 on success
int sig2_surface_create(uint8_t *s, void *dobj) {
    void *dv = AT(void *, s, 0x20);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    const uint8_t *d = VT(dobj, 0x88, const uint8_t *(*)(void *))(dobj);
    int32_t samples = SG_FN(0x5636a0, int32_t (*)(int32_t))(AT(int32_t, d, 0x2c));
    int32_t fmt = SIG2C_FMT(AT(int32_t, d, 0x28));
    uint8_t b[0x80]; memset(b, 0, sizeof b);
    NVNCALL_GOT(0x26143f8, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, nd);
    NVNCALL_GOT(0x2614420, nvnTextureBuilderSetSize2D, void (*)(void *, int32_t, int32_t))(b, AT(int32_t, d, 8), AT(int32_t, d, 0xc));
    NVNCALL_GOT(0x2614418, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, fmt);
    NVNCALL_GOT(0x2614c60, nvnTextureBuilderSetSamples, void (*)(void *, int32_t))(b, samples);
    NVNCALL_GOT(0x2614410, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, samples > 0 ? 5 : 1);
    NVNCALL_GOT(0x2614408, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(b, 8);
    uint64_t size = NVNCALL_GOT(0x2614428, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(b);
    uint64_t align = NVNCALL_GOT(0x2614430, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(b);
    uint64_t am1 = align - 1, mask = (uint64_t)0 - align, asize = (am1 + size) & mask;
    void *dv2 = VT(s, 0x28, void *(*)(void *))(s);
    void *pool = VT(dv2, 0xf0, void *(*)(void *, int32_t, void *))(dv2, 0, NULL);
    AT(void *, s, 0xf0) = pool;
    uint8_t pd[0x58]; memset(pd, 0, sizeof pd);
    AT(int32_t, pd, 0) = (int32_t)asize; AT(int32_t, pd, 0x24) = 4; AT(int32_t, pd, 0x30) = 0xa1; AT(int64_t, pd, 0x48) = -1; AT(int64_t, pd, 0x50) = -1;
    if (!(VT(pool, 0x40, uint32_t (*)(void *, void *))(pool, pd) & 1)) return 0;
    if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, uint64_t, void *))(AT(void *, s, 0xf0), (int64_t)(int32_t)asize, align, s + 0xf8) & 1)) return 0;
    AT(uint64_t, s, 0x100) = (am1 + AT(uint64_t, s, 0xf8)) & mask;
    void *a = AT(void *, s, 0x10);
    uint8_t *tex = VT(a, 0x38, sig2c_alloc_t)(a, 0xc0, 0x10, SIG2C_STR_SURFACE, 0x197);
    memset(tex, 0, 0xc0);
    AT(void *, s, 0xe0) = tex;
    a = AT(void *, s, 0x10);
    uint8_t *view = VT(a, 0x38, sig2c_alloc_t)(a, 0x28, 0x10, SIG2C_STR_SURFACE, 0x19a);
    memset(view, 0, 0x28);
    AT(void *, s, 0xe8) = view;
    s[0x10c] = 1;
    void *po = AT(void *, s, 0xf0);
    void *np = VT(po, 0x80, void *(*)(void *))(po);
    NVNCALL_GOT(0x2614438, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, np, AT(int64_t, s, 0x100));
    if (NVNCALL_GOT(0x2614440, nvnTextureInitialize, uint8_t (*)(void *, const void *))(AT(void *, s, 0xe0), b) != 1) return 0;
    SG_FN(0x55ce20, void (*)(uint8_t *, int32_t, int32_t, int32_t))(s, 4, 0, 0);
    return 1;
}

// ----- Texture (+0x18 its allocator, +0x28 the SiGfxDevice, +0x38 the name (+0x40 text), +0xa8 hash, +0xb0.. the desc copy, +0x1c0.. the resource desc, +0x1d4 its
//   kind, +0x318 a source object, +0x328 the NVNtexture, +0x330 the NVNtextureView, +0x338 its texture pool ID, +0x340 its image handle, +0x348 an array of views
//   per (layer, level) (+0x358 count, +0x360 capacity, +0x370 data, +0x378 / +0x380 begin / end), +0x398 their pool IDs (+0x3a8 count, +0x3b0 capacity, +0x3c0 data,
//   +0x3c8 / +0x3d0), +0x3e8 their image handles (+0x3f8 / +0x400 / +0x410 / +0x418 / +0x420), +0x438 its memory pool object, +0x440 / +0x448 storage offset /
//   aligned, +0x450 owns the NVN objects, +0x451 wraps another's)
int sig2_texture_set_name(uint8_t *t) {   // main+0x55f290
    SG_FN(0x4c47b0, void (*)(void *))(t + 0x38);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(t + 0x38);
    AT(int32_t, t, 0xa8) = h;
    void *nt = AT(void *, t, 0x328);
    if (nt) NVNCALL_GOT(0x2614c90, nvnTextureSetDebugLabel, void (*)(void *, const char *))(nt, SIG2C_LABEL(t, 0x40));
    return 1;
}
int sig2_texture_set_name2(uint8_t *t8) {   // main+0x55f300 (t8 = texture + 8)
    SG_FN(0x4c47b0, void (*)(void *))(t8 + 0x30);
    int32_t h = SG_FN(0x4c35c0, int32_t (*)(void *))(t8 + 0x30);
    AT(int32_t, t8, 0xa0) = h;
    void *nt = AT(void *, t8, 0x320);
    if (nt) { uint8_t *t = t8 - 8; NVNCALL_GOT(0x2614c90, nvnTextureSetDebugLabel, void (*)(void *, const char *))(nt, SIG2C_LABEL(t, 0x40)); }
    return 1;
}
// main+0x563320: an NVNtextureBuilder from a texture desc d for the texture kind (1 1D (array), 2 2D (multisample), 3 3D, 4 / 6 cube (array), 5 2D array
//   (multisample)): size (each at least 1; depth / layers by target), levels, format (+0 / +4 / +8 / +0xc by the usage flags +0x34: 0x20, 0x4000, 8), flags
//   (+0x34 & 0x4020 render target: LINEAR_RENDER_TARGET 0x44 with linear tiling (+0x40 == 8) else 0xc; else 4, or LINEAR 0x14 for linear image use), and for a
//   linear texture its stride (the device's linear alignment, NVN integer 0x39 / 0x38)
void sig2_texture_builder(void *nd, int32_t kind, const uint8_t *d, void *b) {
    int32_t w = sig2c_max1(AT(int32_t, d, 0x10)), h = sig2c_max1(AT(int32_t, d, 0x14)), dep = sig2c_max1(AT(int32_t, d, 0x18)), lv = sig2c_max1(AT(int32_t, d, 0x1c));
    int32_t arr = AT(int32_t, d, 0x20), layers = sig2c_max1(arr), tgt, sp0, sp4 = w, sp8 = h;
    switch (kind) {
    case 1: tgt = arr > 1 ? 3 : 0; sp0 = dep; if (tgt == 3) sp8 = layers; break;
    case 2: tgt = AT(int32_t, d, 0x24) ? 5 : 1; sp0 = dep; break;
    case 3: sp0 = dep; tgt = 2; break;
    case 4: case 6: tgt = arr > 1 ? 9 : 8; sp0 = arr > 1 ? arr * 6 : 6; break;
    case 5: tgt = AT(int32_t, d, 0x24) == 0 ? 4 : 6; sp0 = layers; break;
    default: sp0 = dep; tgt = 1; break;
    }
    int32_t d0 = AT(int32_t, d, 0);
    int32_t f = SIG2C_FMT(d0);
    int32_t f4 = AT(int32_t, d, 4) ? AT(int32_t, d, 4) : d0, f8 = AT(int32_t, d, 8) ? AT(int32_t, d, 8) : d0;
    uint32_t use = AT(uint32_t, d, 0x34);
    if (use & 0x20) f = SIG2C_FMT(AT(int32_t, d, 0xc) ? AT(int32_t, d, 0xc) : d0);
    if (use & 0x4000) f = SIG2C_FMT(f8);
    if (use & 8) f = SIG2C_FMT(f4);
    int32_t lin = AT(int32_t, d, 0x40), flags, stride_al = 0;
    if (use & 0x4020) {
        if (lin != 8) flags = 0xc;
        else { NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(nd, 0x39, &stride_al); flags = 0x44; }
    } else {
        flags = 4;
        if ((use & 8) && lin == 8) { NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(nd, 0x38, &stride_al); flags = 0x14; }
    }
    NVNCALL_GOT(0x26143f8, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    if (stride_al) {
        int32_t w0 = AT(int32_t, d, 0x10);
        int32_t q = (w0 + 4 < 0 ? w0 + 7 : w0 + 4);
        uint32_t bc = SG_FN(0x4ed1d0, uint32_t (*)(int32_t))(AT(int32_t, d, 0));
        int32_t cols = AT(int32_t, d, 0x10);
        if (bc & 1) { int32_t bw = q >> 2; cols = (bw + cols - 1) / bw; }
        int32_t bpp = SG_FN(0x4ed170, int32_t (*)(int32_t))(AT(int32_t, d, 0));
        int32_t st = (bpp * cols + stride_al - 1) & -stride_al;
        NVNCALL_GOT(0x2614690, nvnTextureBuilderSetStride, void (*)(void *, int64_t))(b, (int64_t)st);
    }
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, nd);
    NVNCALL_GOT(0x2614670, nvnTextureBuilderSetWidth, void (*)(void *, int32_t))(b, sp4);
    NVNCALL_GOT(0x2614678, nvnTextureBuilderSetHeight, void (*)(void *, int32_t))(b, sp8);
    NVNCALL_GOT(0x2614680, nvnTextureBuilderSetDepth, void (*)(void *, int32_t))(b, sp0);
    NVNCALL_GOT(0x2614688, nvnTextureBuilderSetLevels, void (*)(void *, int32_t))(b, lv);
    NVNCALL_GOT(0x2614418, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, f);
    NVNCALL_GOT(0x2614410, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, tgt);
    NVNCALL_GOT(0x2614408, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(b, flags);
}

// the per-(layer, level) view array resized to n (main+0x4fe4a0 grows it); 0 when growing failed (then count and range are 0)
static int sig2c_views_resize(uint8_t *t, int64_t n) {
    if (AT(uint64_t, t, 0x360) <= (uint64_t)n && !(SG_FN(0x4fe4a0, uint32_t (*)(void *, int64_t, int32_t))(t + 0x348, n, 1) & 1)) {
        AT(uint64_t, t, 0x358) = 0; AT(uint64_t, t, 0x380) = 0; AT(uint64_t, t, 0x378) = 0; return 0;
    }
    AT(int64_t, t, 0x358) = n;
    if (!(int32_t)n) { AT(uint64_t, t, 0x380) = 0; AT(uint64_t, t, 0x378) = 0; return 1; }
    uint8_t *v = AT(uint8_t *, t, 0x370); AT(uint8_t *, t, 0x378) = v; AT(uint8_t *, t, 0x380) = v + n * 8;
    return 1;
}
// main+0x55f480: Create(d): a desc that names another texture (+0x98 or +0xc8) is only copied (+0xb0.. 0x88 bytes, two strings by main+0x4c80d0, +0xe8..+0x108).
//   Else (main+0x560080 first, on +0xb0) the NVNtexture (0xc0) is allocated, its builder made (sig2_texture_builder; packaged layout +0x48 when set), a memory pool
//   taken (d+0x80, kept) or made (flags from main+0x5636d0, +0x80 for render targets with non-linear tiling; initial data d+0x50 / +0x60: for linear textures
//   (+0x40 == 8) repacked row by row to the builder's stride into a buffer of the pool's size), the storage allocated (main+0x553070), the texture initialized, its
//   view (0x28: all levels, its format, layers unless kind 3, depth mode for depth textures (+0x35 bit 6), target), its pool ID (main+0x4fb280: +0x338; image
//   handle +0x340 for +0x35 bit 7), one view per (layer, level), the resource desc +0x1c0.., image handles per view when +0x3c bit 0 (pool IDs by main+0x4fb2b0),
//   then main+0x560260 and the debug label. 1 on success
int sig2_texture_create(uint8_t *t, uint8_t *d) {
    if (AT(void *, d, 0x98) || AT(void *, d, 0xc8)) {
        SIG2C_MEMCPY(t + 0xb0, d, 0x88);
        SG_FN(0x4c80d0, void (*)(void *, const void *))(t + 0x138, d + 0x88);
        SG_FN(0x4c80d0, void (*)(void *, const void *))(t + 0x168, d + 0xb8);
        AT(uint64_t, t, 0x198) = AT(uint64_t, d, 0xe8);
        memcpy(t + 0x1a0, d + 0xf0, 0x20);
        return 1;
    }
    SG_FN(0x560080, void (*)(void *, void *))(t + 0xb0, d);
    t[0x451] = 0;
    void *dv = AT(void *, t, 0x28);
    void *nd = VT(dv, 0x2a8, void *(*)(void *))(dv);
    void *al = AT(void *, t, 0x18);
    void *tex = VT(al, 0x38, sig2c_alloc_t)(al, 0xc0, 0x10, SIG2C_STR_TEXTURE, 0x12a);
    AT(void *, t, 0x328) = tex;
    if (!tex) return 0;
    uint32_t pflags = SG_FN(0x5636d0, uint32_t (*)(int32_t, int32_t, int32_t, int32_t))(1, AT(int32_t, d, 0x30), AT(int32_t, d, 0x34), AT(int32_t, d, 0x38));
    if (AT(uint16_t, d, 0x34) & 0x4020) { if (AT(int32_t, d, 0x40) != 8) pflags |= 0x80; }
    int32_t w = sig2c_max1(AT(int32_t, d, 0x10)), h = sig2c_max1(AT(int32_t, d, 0x14)), dep = sig2c_max1(AT(int32_t, d, 0x18));
    int32_t levels_d = AT(int32_t, d, 0x1c);
    if (!levels_d) {
        int32_t k = AT(int32_t, t, 0x1d4);
        if (k == 3) levels_d = SG_FN(0x4ed3b0, int32_t (*)(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t))(AT(int32_t, d, 0x10), AT(int32_t, d, 0x14), AT(int32_t, d, 0x18), 0, 0, 0);
        else if (k == 1) levels_d = SG_FN(0x4ed250, int32_t (*)(int32_t, int32_t))(AT(int32_t, d, 0x10), 0);
        else levels_d = SG_FN(0x4ed2b0, int32_t (*)(int32_t, int32_t, int32_t, int32_t))(AT(int32_t, d, 0x10), AT(int32_t, d, 0x14), 0, 0);
        AT(int32_t, d, 0x1c) = levels_d;
    }
    uint8_t b[0x80]; memset(b, 0, sizeof b);
    SG_FN(0x563320, void (*)(void *, int32_t, const void *, void *))(nd, AT(int32_t, t, 0x1d4), d, b);
    int packaged = 0; for (int i = 0; i < 8; i++) if (d[0x48 + i]) packaged = 1;
    if (packaged) NVNCALL_GOT(0x2614c98, nvnTextureBuilderSetPackagedTextureLayout, void (*)(void *, const void *))(b, d + 0x48);
    uint64_t size = NVNCALL_GOT(0x2614428, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(b);
    uint64_t align = NVNCALL_GOT(0x2614430, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(b);
    uint64_t mask = (uint64_t)0 - align;
    int32_t psize = (int32_t)((align + size - 1) & mask);
    void *pool = AT(void *, d, 0x80);
    AT(void *, t, 0x438) = pool;
    if (pool) VT(pool, 0x10, void (*)(void *))(pool);
    if (!AT(void *, t, 0x438)) {
        void *dv2 = VT(t, 0x28, void *(*)(void *))(t);
        pool = VT(dv2, 0xf0, void *(*)(void *, int32_t, void *))(dv2, 0, NULL);
        AT(void *, t, 0x438) = pool;
        uint8_t pd[0x58]; memset(pd, 0, sizeof pd);   // (the pool desc: size, +0x10 / +0x1c from the desc, +0x24 1, +0x30 flags, +0x34 / +0x40 initial data size / pointer)
        AT(int32_t, pd, 0) = psize; AT(int32_t, pd, 0x24) = 1; AT(int64_t, pd, 0x48) = -1; AT(int64_t, pd, 0x50) = -1;
        AT(int32_t, pd, 0x1c) = AT(int32_t, d, 0x38); AT(int32_t, pd, 0x10) = AT(int32_t, d, 0x30); AT(uint32_t, pd, 0x30) = pflags;
        uint8_t *buf = NULL;
        const uint8_t *const *src = AT(const uint8_t *const *, d, 0x60);
        if (AT(int32_t, d, 0x50) >= 1 && src && *src) {
            int64_t bn = psize;
            void *al2 = AT(void *, t, 0x18);
            buf = al2 ? VT(al2, 0x40, sig2c_aalloc_t)(al2, 1, (uint64_t)bn, -1, SIG2C_STR_TEXTURE, 0x19a) : NULL;
            SIG2C_MEMSET(buf, 0, (uint64_t)bn);
            if (AT(int32_t, d, 0x40) != 8) { AT(int32_t, pd, 0x34) = AT(int32_t, d, 0x50); AT(const void *, pd, 0x40) = *src; }
            else {
                int64_t stride = NVNCALL_GOT(0x2614ca0, nvnTextureBuilderGetStride, int64_t (*)(const void *))(b);
                int64_t rs = (int32_t)stride; uint8_t *dst = buf;
                for (int64_t i = 0; i < AT(int32_t, d, 0x54); i++) {
                    const uint8_t *e = AT(const uint8_t *, d, 0x60) + i * 0x18;
                    int32_t rows = AT(int32_t, e, 8) / AT(int32_t, e, 0x10);
                    AT(int32_t, pd, 0x34) += rows * (int32_t)stride;
                    if (rows - 1 < 0) continue;
                    uint8_t *o = dst;
                    for (int32_t r = 0; r < rows; r++) { int64_t pitch = AT(int32_t, e, 0x10); SIG2C_MEMCPY(o, AT(const uint8_t *, e, 0) + pitch * r, (uint64_t)pitch); o += rs; }
                    dst += rs * rows;
                }
                AT(int32_t, pd, 0x34) = psize; AT(void *, pd, 0x40) = buf;
            }
        }
        if (!(VT(AT(void *, t, 0x438), 0x40, uint32_t (*)(void *, void *))(AT(void *, t, 0x438), pd) & 1)) return 0;
        if (buf && AT(void *, t, 0x18)) VT(AT(void *, t, 0x18), 0x48, sig2c_free_t)(AT(void *, t, 0x18), buf, SIG2C_STR_TEXTURE, 0x1c0);
    }
    if (!(SG_FN(0x553070, uint32_t (*)(void *, int64_t, uint64_t, void *))(AT(void *, t, 0x438), (int64_t)psize, align, t + 0x440) & 1)) return 0;
    AT(uint64_t, t, 0x448) = (align + AT(uint64_t, t, 0x440) - 1) & mask;
    void *po = AT(void *, t, 0x438);
    void *np = VT(po, 0x80, void *(*)(void *))(po);
    NVNCALL_GOT(0x2614438, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, np, AT(int64_t, t, 0x448));
    if (NVNCALL_GOT(0x2614440, nvnTextureInitialize, uint8_t (*)(void *, const void *))(AT(void *, t, 0x328), b) != 1) return 0;
    int32_t (*get_levels)(void *) = NVNCALL_GOT(0x2613ae0, nvnTextureGetLevels, int32_t (*)(void *));
    int32_t (*get_format)(void *) = NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(void *));
    int32_t (*get_target)(void *) = NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(void *));
    void (*v_defaults)(void *) = NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *));
    void (*v_levels)(void *, int32_t, int32_t) = NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t));
    void (*v_format)(void *, int32_t) = NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t));
    void (*v_layers)(void *, int32_t, int32_t) = NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t));
    void (*v_dsmode)(void *, int32_t) = NVNCALL_GOT(0x2613b18, nvnTextureViewSetDepthStencilMode, void (*)(void *, int32_t));
    void (*v_target)(void *, int32_t) = NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t));
    int32_t levels = get_levels(AT(void *, t, 0x328));
    al = AT(void *, t, 0x18);
    void *view = VT(al, 0x38, sig2c_alloc_t)(al, 0x28, 0x10, SIG2C_STR_TEXTURE, 0x1d7);
    AT(void *, t, 0x330) = view;
    if (!view) return 0;
    v_defaults(view);
    v_levels(AT(void *, t, 0x330), 0, levels);
    v_format(AT(void *, t, 0x330), get_format(AT(void *, t, 0x328)));
    if (AT(int32_t, t, 0x1d4) != 3) v_layers(AT(void *, t, 0x330), 0, NVNCALL_GOT(0x2613b20, nvnTextureGetDepth, int32_t (*)(void *))(AT(void *, t, 0x328)));
    if (d[0x35] & 0x40) v_dsmode(AT(void *, t, 0x330), 0);
    v_target(AT(void *, t, 0x330), get_target(AT(void *, t, 0x328)));
    int32_t id = SG_FN(0x4fb280, int32_t (*)(void *, void *, void *))(AT(void *, t, 0x28), AT(void *, t, 0x328), AT(void *, t, 0x330));
    AT(int32_t, t, 0x338) = id;
    if (id == -1) return 0;
    if (d[0x35] & 0x80) AT(uint64_t, t, 0x340) = NVNCALL_GOT(0x2614698, nvnDeviceGetImageHandle, uint64_t (*)(void *, int32_t))(nd, id);
    int32_t lay = sig2c_max1(AT(int32_t, d, 0x20));
    if ((AT(int32_t, t, 0x1d4) | 2) == 6) lay *= 6;
    int64_t n = (int32_t)(lay * levels);
    int path;   // (0: no views, 1: the one view is the texture's, 2: one view per (layer, level))
    if (AT(int64_t, t, 0x358) != n) {
        if (!sig2c_views_resize(t, n)) path = (int32_t)n == 1 ? 1 : 2;
        else if (!(int32_t)n) path = 0;
        else path = (int32_t)n == 1 ? 1 : 2;
    } else path = (int32_t)n == 1 ? 1 : 2;
    if (path == 1) *AT(void **, t, 0x370) = AT(void *, t, 0x330);
    else if (path == 2 && (int32_t)n >= 1) {
        for (uint64_t i = 0; i < (uint64_t)(uint32_t)n; i++) {
            al = AT(void *, t, 0x18);
            void *v = VT(al, 0x38, sig2c_alloc_t)(al, 0x28, 0x10, SIG2C_STR_TEXTURE, 0x215);
            int32_t layer = (int32_t)i / levels, lvl = (int32_t)i - levels * layer;
            AT(void **, t, 0x370)[i] = v;
            v_defaults(AT(void **, t, 0x370)[i]);
            void *vv = AT(void **, t, 0x370)[i];
            v_format(vv, get_format(AT(void *, t, 0x328)));
            if (d[0x35] & 0x40) v_dsmode(AT(void **, t, 0x370)[i], 0);
            if (AT(int32_t, t, 0x1d4) != 3) v_layers(AT(void **, t, 0x370)[i], layer, 1);
            vv = AT(void **, t, 0x370)[i];
            v_target(vv, get_target(AT(void *, t, 0x328)));
            v_levels(AT(void **, t, 0x370)[i], lvl, 1);
        }
    }
    t[0x450] = 1;
    int32_t a20 = sig2c_max1(AT(int32_t, d, 0x20));
    AT(int32_t, t, 0x1f8) = a20;
    if ((AT(int32_t, t, 0x1d4) | 2) == 6) AT(int32_t, t, 0x1f8) = a20 * 6;
    int32_t d0 = AT(int32_t, d, 0);
    AT(int32_t, t, 0x1d8) = d0; AT(int32_t, t, 0x1dc) = AT(int32_t, d, 4); AT(int32_t, t, 0x1e4) = AT(int32_t, d, 0xc); AT(int32_t, t, 0x1e0) = AT(int32_t, d, 8);
    AT(int32_t, t, 0x1f0) = dep; AT(int32_t, t, 0x1e8) = w; AT(int32_t, t, 0x1ec) = h; t[0x20c] = 1;
    AT(int32_t, t, 0x208) = AT(int32_t, d, 0x28); AT(int32_t, t, 0x204) = AT(int32_t, d, 0x24); AT(int32_t, t, 0x1f4) = levels_d; AT(int32_t, t, 0x21c) = AT(int32_t, d, 0x40);
    uint32_t bc = SG_FN(0x4ed1d0, uint32_t (*)(int32_t))(d0);
    t[0x20e] = bc & 1;
    int32_t bs;
    if (bc & 1) {
        AT(uint32_t, t, 0x210) = ((uint32_t)w + 3) >> 2; AT(uint32_t, t, 0x214) = ((uint32_t)h + 3) >> 2;
        bs = SG_FN(0x4ed1a0, int32_t (*)(int32_t))(AT(int32_t, t, 0x1d8));
    } else { bs = 0; AT(uint64_t, t, 0x210) = 0; }
    AT(int32_t, t, 0x218) = bs;
    t[0x450] = 1;
    AT(int32_t, t, 0x230) = sig2c_max1(AT(int32_t, d, 0x20));
    AT(int32_t, t, 0x22c) = AT(int32_t, t, 0x1f4);
    AT(int32_t, t, 0x1c8) = AT(int32_t, d, 0x34); AT(int32_t, t, 0x1cc) = AT(int32_t, d, 0x38); AT(int32_t, t, 0x1d0) = AT(int32_t, d, 0x3c);
    AT(int32_t, t, 0x1c0) = 1; AT(int32_t, t, 0x1c4) = AT(int32_t, d, 0x30);
    if (!AT(uint64_t, t, 0x3f8) && (d[0x3c] & 1)) {
        uint64_t m = AT(uint64_t, t, 0x358);
        if (m) {
            if (AT(uint64_t, t, 0x400) <= m && !(SG_FN(0x562820, uint32_t (*)(void *, uint64_t, int32_t))(t + 0x3e8, m, 1) & 1)) {
                AT(uint64_t, t, 0x3f8) = 0; AT(uint64_t, t, 0x420) = 0; AT(uint64_t, t, 0x418) = 0;
            } else {
                uint8_t *v = AT(uint8_t *, t, 0x410); AT(uint8_t *, t, 0x418) = v; AT(uint64_t, t, 0x3f8) = m; AT(uint8_t *, t, 0x420) = v + m * 8;
            }
            m = AT(uint64_t, t, 0x358);
        }
        if (AT(uint64_t, t, 0x3a8) != m) {
            if (AT(uint64_t, t, 0x3b0) <= m && !(SG_FN(0x4e34e0, uint32_t (*)(void *, uint64_t, int32_t))(t + 0x398, m, 1) & 1)) {
                AT(uint64_t, t, 0x3a8) = 0; AT(uint64_t, t, 0x3d0) = 0; AT(uint64_t, t, 0x3c8) = 0;
            } else {
                AT(uint64_t, t, 0x3a8) = m;
                if (!m) { AT(uint64_t, t, 0x3d0) = 0; AT(uint64_t, t, 0x3c8) = 0; }
                else { uint8_t *v = AT(uint8_t *, t, 0x3c0); AT(uint8_t *, t, 0x3c8) = v; AT(uint8_t *, t, 0x3d0) = v + m * 4; }
            }
        }
        for (int64_t i = 0; i < AT(int32_t, t, 0x358); i++) {
            int32_t pid = SG_FN(0x4fb2b0, int32_t (*)(void *, void *, void *))(AT(void *, t, 0x28), AT(void *, t, 0x328), AT(void **, t, 0x370)[i]);
            AT(int32_t *, t, 0x3c0)[i] = pid;
            void *dv3 = AT(void *, t, 0x28);
            void *nd3 = VT(dv3, 0x2a8, void *(*)(void *))(dv3);
            AT(uint64_t *, t, 0x410)[i] = NVNCALL_GOT(0x2614698, nvnDeviceGetImageHandle, uint64_t (*)(void *, int32_t))(nd3, AT(int32_t *, t, 0x3c0)[i]);
        }
    }
    if (!(SG_FN(0x560260, uint32_t (*)(void *))(t) & 1)) return 0;
    if (AT(void *, t, 0x328)) NVNCALL_GOT(0x2614c90, nvnTextureSetDebugLabel, void (*)(void *, const char *))(AT(void *, t, 0x328), SIG2C_LABEL(t, 0x40));
    return 1;
}
// main+0x560ec0: Release: the resource desc cleared (+0x1c0 = 1), the pool IDs unregistered (main+0x4fb340: the views', then +0x338); for a wrapper (+0x451) the
//   pointers dropped; for an owner (+0x450) the NVNtexture finalized and freed, its view and the per-(layer, level) views freed (when 2 or more); the storage given
//   back (main+0x5530c0) and the pool released; +0x450 / +0x451 = 0; the source object (+0x318) released
void sig2_texture_release(uint8_t *t) {
    memset(t + 0x1c0, 0, 0x10); AT(int32_t, t, 0x1c0) = 1; AT(int32_t, t, 0x1d0) = 0; AT(int32_t, t, 0x1d8) = 0; AT(uint64_t, t, 0x204) = 0;
    t[0x20e] = 0; AT(uint64_t, t, 0x210) = 0; AT(int32_t, t, 0x218) = 0; AT(int32_t, t, 0x1f8) = 0; memset(t + 0x1e8, 0, 0x10);
    void (*unreg)(void *, int32_t) = SG_FN(0x4fb340, void (*)(void *, int32_t));
    if (AT(void *, t, 0x28)) {
        for (int64_t i = 0; i < AT(int32_t, t, 0x3a8); i++) unreg(AT(void *, t, 0x28), AT(int32_t *, t, 0x3c0)[i]);
        if (AT(int32_t, t, 0x338) != -1) { unreg(AT(void *, t, 0x28), AT(int32_t, t, 0x338)); AT(int32_t, t, 0x338) = -1; }
    }
    if (t[0x451]) {
        AT(void *, t, 0x330) = NULL; AT(void *, t, 0x328) = NULL; AT(uint16_t, t, 0x450) = 0;
    } else {
        if (t[0x450]) {
            NVNCALL_GOT(0x2614490, nvnTextureFinalize, void (*)(void *))(AT(void *, t, 0x328));
            void *p = AT(void *, t, 0x328);
            if (p) { void *a = AT(void *, t, 0x18); if (a) VT(a, 0x48, sig2c_free_t)(a, p, SIG2C_STR_TEXTURE, 0x36d); AT(void *, t, 0x328) = NULL; }
            p = AT(void *, t, 0x330);
            if (p) { void *a = AT(void *, t, 0x18); if (a) VT(a, 0x48, sig2c_free_t)(a, p, SIG2C_STR_TEXTURE, 0x36e); AT(void *, t, 0x330) = NULL; }
            uint64_t n = AT(uint64_t, t, 0x358);
            if (n >= 2 && (int32_t)n >= 1) {
                for (int64_t i = 0; i < (int32_t)n; i++) {
                    void *v = AT(void **, t, 0x370)[i];
                    if (!v) continue;
                    void *a = AT(void *, t, 0x18);
                    if (a) VT(a, 0x48, sig2c_free_t)(a, v, SIG2C_STR_TEXTURE, 0x376);
                    AT(void **, t, 0x370)[i] = NULL;
                    n = AT(uint64_t, t, 0x358);
                }
            }
            t[0x450] = 0;
        }
        void *po = AT(void *, t, 0x438);
        if (po) {
            SG_FN(0x5530c0, void (*)(void *, uint64_t))(po, AT(uint64_t, t, 0x440));
            po = AT(void *, t, 0x438);
            AT(uint64_t, t, 0x448) = 0; AT(uint64_t, t, 0x440) = 0;
            if (po) { VT(po, 0x18, void (*)(void *))(po); AT(void *, t, 0x438) = NULL; }
            AT(void *, t, 0x438) = NULL;
        }
        AT(uint16_t, t, 0x450) = 0;
    }
    void *src = AT(void *, t, 0x318);
    if (src) { VT(src, 0x18, void (*)(void *))(src); AT(void *, t, 0x318) = NULL; }
}
// main+0x561e70: the view of (level, layer): +0x370[layer * levels + level]
void *sig2_texture_view(uint8_t *t, int32_t level, int32_t layer) {
    int32_t lv = NVNCALL_GOT(0x2613ae0, nvnTextureGetLevels, int32_t (*)(void *))(AT(void *, t, 0x328));
    return AT(void **, t, 0x370)[(int32_t)(lv * layer + level)];
}
// main+0x561ec0: the CPU pointer of the texture's memory pool (NULL with none)
void *sig2_texture_map(uint8_t *t) {
    void *p = NVNCALL_GOT(0x2614958, nvnTextureGetMemoryPool, void *(*)(void *))(AT(void *, t, 0x328));
    if (!p) return NULL;
    return NVNCALL_GOT(0x2614b18, nvnMemoryPoolMap, void *(*)(void *))(p);
}
// main+0x561f00: the texture's storage flushed (its pool's mapped range at its offset, its storage size)
void sig2_texture_flush(uint8_t *t) {
    void *p = NVNCALL_GOT(0x2614958, nvnTextureGetMemoryPool, void *(*)(void *))(AT(void *, t, 0x328));
    if (!p) return;
    int64_t off = NVNCALL_GOT(0x2614960, nvnTextureGetMemoryOffset, int64_t (*)(void *))(AT(void *, t, 0x328));
    uint64_t sz = NVNCALL_GOT(0x2614968, nvnTextureGetStorageSize, uint64_t (*)(void *))(AT(void *, t, 0x328));
    NVNCALL_GOT(0x2614978, nvnMemoryPoolFlushMappedRange, void (*)(void *, int64_t, int64_t))(p, off, (int64_t)(int32_t)sz);
}
// main+0x561fa0: InitFromNative(tex, view): wraps an NVNtexture / view made elsewhere (+0x450 / +0x451 = 1): pool ID (main+0x4fb430), kind from the NVN target
//   (1D 1, 2D 2, 3D 3 (depth), 1D array 1, 2D array 5, 2D MS 2, 2D MS array 2 (layers), rectangle 2, cube 4, cube array 6), the resource desc from the texture
//   and view (format; a depth-stencil view: +0x1e0, else +0x1dc), every (layer, level) slot of +0x370 = the view; then main+0x560260
int sig2_texture_wrap(uint8_t *t, void *tex, void *view) {
    if (!tex || !view) return 0;
    AT(void *, t, 0x328) = tex; AT(void *, t, 0x330) = view;
    AT(int32_t, t, 0x338) = SG_FN(0x4fb430, int32_t (*)(void *, void *, void *))(AT(void *, t, 0x28), tex, view);
    AT(uint16_t, t, 0x450) = 0x101;
    uint32_t tg = (uint32_t)NVNCALL_GOT(0x2613b00, nvnTextureGetTarget, int32_t (*)(void *))(AT(void *, t, 0x328));
    int32_t arr = 0, vol = 0, kind = 0;   // (w21: layered, w22: 3D, w24: the kind)
    switch (tg) {
    case 0: kind = 1; break;
    case 1: case 5: case 7: kind = 2; break;
    case 2: vol = 1; kind = 3; break;
    case 3: arr = 1; kind = 1; break;
    case 4: arr = 1; kind = 5; break;
    case 6: arr = 1; kind = 2; break;
    case 8: kind = 4; break;
    case 9: kind = 6; break;
    default: kind = 0; break;
    }
    int32_t fl = NVNCALL_GOT(0x2614ca8, nvnTextureGetFlags, int32_t (*)(void *))(AT(void *, t, 0x328));
    int32_t notcomp = ~fl & 8;
    int32_t dsm = 0, vfmt = 0;
    uint8_t isds = NVNCALL_GOT(0x2614cb0, nvnTextureViewGetDepthStencilMode, uint8_t (*)(const void *, int32_t *))(AT(void *, t, 0x330), &dsm);
    NVNCALL_GOT(0x2614cb8, nvnTextureViewGetFormat, uint8_t (*)(const void *, int32_t *))(AT(void *, t, 0x330), &vfmt);
    int32_t sv = SIG2C_FMT_SI(vfmt);
    AT(int32_t, t, 0x1d0) = 0; AT(uint64_t, t, 0x1c0) = 1; AT(uint64_t, t, 0x1c8) = 8;
    AT(int32_t, t, 0x1d4) = kind;
    int32_t st = SIG2C_FMT_SI(NVNCALL_GOT(0x2613af0, nvnTextureGetFormat, int32_t (*)(void *))(AT(void *, t, 0x328)));
    AT(int32_t, t, 0x1dc) = isds == 1 ? 0 : sv;
    AT(int32_t, t, 0x1d8) = st; AT(int32_t, t, 0x1e4) = 0;
    AT(int32_t, t, 0x1e0) = isds == 1 ? sv : 0;
    AT(int32_t, t, 0x1e8) = NVNCALL_GOT(0x2614c48, nvnTextureGetWidth, int32_t (*)(void *))(AT(void *, t, 0x328));
    AT(int32_t, t, 0x1ec) = NVNCALL_GOT(0x2614c50, nvnTextureGetHeight, int32_t (*)(void *))(AT(void *, t, 0x328));
    int32_t (*get_depth)(void *) = NVNCALL_GOT(0x2613b20, nvnTextureGetDepth, int32_t (*)(void *));
    AT(int32_t, t, 0x1f0) = vol ? get_depth(AT(void *, t, 0x328)) : 0;
    int32_t lv = NVNCALL_GOT(0x2613ae0, nvnTextureGetLevels, int32_t (*)(void *))(AT(void *, t, 0x328));
    AT(int32_t, t, 0x1f4) = lv;
    int32_t layers = arr ? get_depth(AT(void *, t, 0x328)) : 0;
    AT(int32_t, t, 0x1f8) = layers;
    AT(int32_t, t, 0x1fc) = lv * (arr ? layers : 1);
    AT(int32_t, t, 0x200) = lv;
    AT(int32_t, t, 0x204) = NVNCALL_GOT(0x2614c58, nvnTextureGetSamples, int32_t (*)(void *))(AT(void *, t, 0x328));
    AT(int32_t, t, 0x208) = 0; t[0x20c] = 1;
    t[0x20d] = SG_FN(0x4ed790, uint32_t (*)(int32_t))(sv) & 1;
    uint32_t bc = SG_FN(0x4ed1d0, uint32_t (*)(int32_t))(AT(int32_t, t, 0x1d8));
    t[0x20e] = bc & 1; t[0x20f] = 0; AT(int32_t, t, 0x21c) = notcomp;
    int32_t bs;
    if (bc & 1) {
        int32_t w = AT(int32_t, t, 0x1e8), h = AT(int32_t, t, 0x1ec);
        AT(int32_t, t, 0x210) = (w + 3 < 0 ? w + 6 : w + 3) >> 2;
        AT(int32_t, t, 0x214) = (h + 3 < 0 ? h + 6 : h + 3) >> 2;
        bs = SG_FN(0x4ed1a0, int32_t (*)(int32_t))(AT(int32_t, t, 0x1d8));
    } else { bs = 0; AT(uint64_t, t, 0x210) = 0; }
    int32_t l9 = AT(int32_t, t, 0x1f8), l8 = AT(int32_t, t, 0x1f4);
    AT(int32_t, t, 0x230) = l9; AT(int32_t, t, 0x22c) = l8;
    int64_t n = (int32_t)(sig2c_max1(l9) * l8);
    AT(int32_t, t, 0x218) = bs;
    int fill = 1;
    if (AT(int64_t, t, 0x358) != n) {
        if (!sig2c_views_resize(t, n)) fill = (int32_t)n >= 1;
        else if (!(int32_t)n) fill = 0;
    }
    if (fill && (int32_t)n >= 1)
        for (uint64_t i = 0; i < (uint64_t)n; i++) AT(void **, t, 0x370)[i] = AT(void *, t, 0x330);
    return (int)(SG_FN(0x560260, uint32_t (*)(void *))(t) & 1);
}

// ---------- nn::gfx 7.3.2's NVN backend (main+0x189c000..0x18a6000, 0x90 earlier in Sword: every call into it is GR_FN): the object methods outside the command
//   buffer (gr_api.c / gr_rec.c have those). An nn::gfx object keeps its state byte at +0 (1 initialized) and flags at +1; its NVN object is embedded and +8 (or +0)
//   points at it, as each function below says. Read from the instructions; nvn-wrappers-dec.c is the map ----------
#define SIG2D_ASSERT() GR_FN(0x1900f40, void (*)(const char *, const char *, int))(SIG2_STR(0x1c3857a, 0x1c38550), SIG2_STR(0x1c3857a, 0x1c38550), 0)   // (does not return)
#define SIG2D_GETINT(dev, what, out) NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, what, out)
#define SIG2D_TAB(off, i) (((const int32_t *)(void *)(g_gr_main + (off)))[i])   // a table of the block's rodata (the same address in Sword: checked)

// main+0x189c5f0: a buffer's alignment for its GPU access flags (device: +0 the NVNdevice): 8, raised to the uniform buffer alignment (4) for bit 4, to the
//   integers 0xd and 0x35 for bit 9, to 0xa for bit 11; at least 0x20 with bit 6 (when not above it), 0x200 with any of 0x1a0 (when not above it)
int64_t sig2_nn_buffer_alignment(const uint8_t *dev, uint32_t f) {
    int32_t a = 8, v4 = 0, v8 = 0, vc = 0;
    if (f & 0x10) { SIG2D_GETINT(AT(void *, dev, 0), 4, &vc); if (vc > 8) a = vc; }
    if (f & 0x200) {
        SIG2D_GETINT(AT(void *, dev, 0), 0xd, &v8); if (a < v8) a = v8;
        SIG2D_GETINT(AT(void *, dev, 0), 0x35, &v8); if (a < v8) a = v8;
    }
    if (f & 0x800) { SIG2D_GETINT(AT(void *, dev, 0), 0xa, &v4); if (a < v4) a = v4; }
    int32_t r = (a <= 0x20 && (f & 0x40)) ? 0x20 : a;
    return (r <= 0x200 && (f & 0x1a0)) ? 0x200 : (int64_t)r;
}
// main+0x189c740: BufferImpl Initialize(device, info {+0 size}, memory pool object {+0 the NVNmemoryPool}, offset): the NVNbuffer at +0x10 (+8 points at it);
//   +1 bit 1 = the pool is CPU cached (its flags & 4), bit 0 cleared; +0 = 1
void sig2_nn_buffer_init(uint8_t *o, const uint8_t *dev, const uint8_t *info, const uint8_t *pool, int64_t off) {
    uint64_t bb[8];
    NVNCALL_GOT(0x2614638, nvnBufferBuilderSetDefaults, void (*)(void *))(bb);
    NVNCALL_GOT(0x2614640, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, AT(void *, dev, 0));
    NVNCALL_GOT(0x2614648, nvnBufferBuilderSetStorage, void (*)(void *, void *, int64_t, uint64_t))(bb, AT(void *, pool, 0), off, AT(uint32_t, info, 0));
    AT(uint8_t *, o, 8) = o + 0x10;
    NVNCALL_GOT(0x2614650, nvnBufferInitialize, uint8_t (*)(void *, const void *))(o + 0x10, bb);
    int32_t fl = NVNCALL_GOT(0x2631358, nvnMemoryPoolGetFlags, int32_t (*)(const void *))(AT(void *, pool, 0));
    uint8_t b = o[1]; b = (fl & 4) ? (b | 2) : (b & 0xfc); o[1] = b & 0xfe; o[0] = 1;
}
// main+0x189c830: BufferImpl Finalize: BufferFinalize(+8); +8 = 0; +0 = 0
void sig2_nn_buffer_finalize(uint8_t *o) {
    NVNCALL_GOT(0x26146a0, nvnBufferFinalize, void (*)(void *))(AT(void *, o, 8));
    AT(void *, o, 8) = NULL; o[0] = 0;
}
// main+0x189c870: BufferImpl Map: BufferMap(+8)
void *sig2_nn_buffer_map(const uint8_t *o) { return NVNCALL_GOT(0x2614658, nvnBufferMap, void *(*)(const void *))(AT(void *, o, 8)); }
// main+0x189c8a0 / +0x189c8c0: BufferImpl FlushMappedRange / InvalidateMappedRange(offset, size): only for a CPU-cached buffer (+1 bit 1)
void sig2_nn_buffer_flush(const uint8_t *o, int64_t off, uint64_t n) {
    if (o[1] & 2) NVNCALL_GOT(0x2614660, nvnBufferFlushMappedRange, void (*)(const void *, int64_t, uint64_t))(AT(void *, o, 8), off, n);
}
void sig2_nn_buffer_invalidate(const uint8_t *o, int64_t off, uint64_t n) {
    if (o[1] & 2) NVNCALL_GOT(0x2614950, nvnBufferInvalidateMappedRange, void (*)(const void *, int64_t, uint64_t))(AT(void *, o, 8), off, n);
}
// main+0x189c940 / +0x189c980: a device integer (0x13 / 0x14: the command buffer's command / control memory alignment), sign-extended
int64_t sig2_nn_device_int_13(const uint8_t *dev) { int32_t v; SIG2D_GETINT(AT(void *, dev, 0), 0x13, &v); return v; }
int64_t sig2_nn_device_int_14(const uint8_t *dev) { int32_t v; SIG2D_GETINT(AT(void *, dev, 0), 0x14, &v); return v; }
// main+0x189ca10: CommandBufferImpl Initialize(device): +8 device, +0xb8 = the NVNcommandBuffer at +0x18 (Initialize on the device), +0xd0 / +0xd8 = 0, the
//   memory callback main+0x189cac0 with this object as its data, +0xc0 = 0; +1 bit 1 = the device's +0x300c bit 3, bit 0 cleared; +0 = 1
void sig2_nn_cmd_init(uint8_t *o, uint8_t *dev) {
    AT(uint8_t *, o, 8) = dev;
    AT(uint8_t *, o, 0xb8) = o + 0x18;
    NVNCALL_GOT(0x2614700, nvnCommandBufferInitialize, uint8_t (*)(void *, void *))(o + 0x18, AT(void *, dev, 0));
    AT(uint64_t, o, 0xd0) = 0; AT(uint64_t, o, 0xd8) = 0;
    NVNCALL_GOT(0x2614708, nvnCommandBufferSetMemoryCallback, void (*)(void *, void *))(AT(void *, o, 0xb8), GR_FN(0x189cac0, void *));
    NVNCALL_GOT(0x2614718, nvnCommandBufferSetMemoryCallbackData, void (*)(void *, void *))(AT(void *, o, 0xb8), o);
    AT(uint64_t, o, 0xc0) = 0;
    uint8_t b = o[1]; b = (AT(uint32_t, dev, 0x300c) & 8) ? (b | 2) : (b & 0xfc); o[1] = b & 0xfe; o[0] = 1;
}
// main+0x189e3f0: DescriptorPoolImpl memory size(device, info {+0 type 0 buffer / 1 texture / 2 sampler, +4 count}): 16 bytes a buffer descriptor; for textures
//   (integers 0x11 then 0xf) / samplers (0x12 then 0x10): count × the descriptor size (the second integer)
int64_t sig2_nn_pool_size(const uint8_t *dev, const uint8_t *info) {
    uint8_t t = info[0]; int32_t a = 0, b = 0;
    if (!t) return (int64_t)AT(int32_t, info, 4) << 4;
    if (t == 2) { SIG2D_GETINT(AT(void *, dev, 0), 0x12, &a); SIG2D_GETINT(AT(void *, dev, 0), 0x10, &b); }
    else if (t == 1) { SIG2D_GETINT(AT(void *, dev, 0), 0x11, &a); SIG2D_GETINT(AT(void *, dev, 0), 0xf, &b); }
    else { SIG2D_ASSERT(); return 0; }
    return (int64_t)b * (int64_t)AT(int32_t, info, 4);
}
// main+0x189e4e0: DescriptorPoolImpl alignment(device, info): 4 for buffers, integer 0xf for textures, 0x10 for samplers
int64_t sig2_nn_pool_alignment(const uint8_t *dev, const uint8_t *info) {
    uint8_t t = info[0]; int32_t v = 0;
    if (!t) return 4;
    if (t == 2) SIG2D_GETINT(AT(void *, dev, 0), 0x10, &v);
    else if (t == 1) SIG2D_GETINT(AT(void *, dev, 0), 0xf, &v);
    else { SIG2D_ASSERT(); return 0; }
    return v;
}
// main+0x189e5c0: DescriptorPoolImpl Initialize(device, info, memory pool object {+0 NVN pool, +8 its CPU address}, offset): +1 type, +4 count; buffers: +0x10 =
//   the pool's CPU address + offset; textures / samplers: the NVN pool at +0x18 (+0x10 points at it) initialized on the memory pool, +8 = integer 0x11 / 0x12
//   (the reserved descriptors; 0x24 / 0x25 also read, unused). +2 bit 0 cleared; +0 = 1
void sig2_nn_pool_init(uint8_t *o, const uint8_t *dev, const uint8_t *info, const uint8_t *mp, int64_t off) {
    uint8_t t = info[0]; o[1] = t; AT(uint32_t, o, 4) = AT(uint32_t, info, 4);
    if (!t) AT(uint64_t, o, 0x10) = AT(uint64_t, mp, 8) + (uint64_t)off;
    else {
        AT(uint8_t *, o, 0x10) = o + 0x18;
        int32_t r[2] = { 0, 0 };   // (sp+8 the second integer, sp+0xc the first: one 8-byte zero store)
        if (t == 1) {
            SIG2D_GETINT(AT(void *, dev, 0), 0x11, &r[1]); SIG2D_GETINT(AT(void *, dev, 0), 0x24, &r[0]);
            NVNCALL_GOT(0x2614ac0, nvnTexturePoolInitialize, uint8_t (*)(void *, void *, int64_t, int32_t))(AT(void *, o, 0x10), AT(void *, mp, 0), off, AT(int32_t, info, 4));
        } else {
            SIG2D_GETINT(AT(void *, dev, 0), 0x12, &r[1]); SIG2D_GETINT(AT(void *, dev, 0), 0x25, &r[0]);
            NVNCALL_GOT(0x2614ad8, nvnSamplerPoolInitialize, uint8_t (*)(void *, void *, int64_t, int32_t))(AT(void *, o, 0x10), AT(void *, mp, 0), off, AT(int32_t, info, 4));
        }
        AT(int32_t, o, 8) = r[1];
    }
    o[2] &= 0xfe; o[0] = 1;
}
// main+0x189e6e0: DescriptorPoolImpl Finalize: the texture / sampler pool finalized; +0x10 = 0; +0 = 0
void sig2_nn_pool_finalize(uint8_t *o) {
    if (o[1] == 2) NVNCALL_GOT(0x2614ad0, nvnSamplerPoolFinalize, void (*)(void *))(AT(void *, o, 0x10));
    else if (o[1] == 1) NVNCALL_GOT(0x2614ab8, nvnTexturePoolFinalize, void (*)(void *))(AT(void *, o, 0x10));
    AT(void *, o, 0x10) = NULL; o[0] = 0;
}
// main+0x189e7b0: SetSampler(index, sampler object {+8 the NVNsampler}); main+0x189e7d0: SetTextureView(index, view object {+8 NVNtexture, +0x10 NVNtextureView})
void sig2_nn_pool_set_sampler(const uint8_t *o, int32_t i, const uint8_t *s) {
    NVNCALL_GOT(0x2613ad0, nvnSamplerPoolRegisterSampler, void (*)(void *, int32_t, const void *))(AT(void *, o, 0x10), i, AT(void *, s, 8));
}
void sig2_nn_pool_set_texture(const uint8_t *o, int32_t i, const uint8_t *v) {
    NVNCALL_GOT(0x2613ac8, nvnTexturePoolRegisterTexture, void (*)(void *, int32_t, const void *, const void *))(AT(void *, o, 0x10), i, AT(void *, v, 8), AT(void *, v, 0x10));
}
// main+0x189e890: MemoryPoolImpl Initialize(device, info {+0 flags, +4 size, +8 memory}): +0 = the NVNmemoryPool at +0x10, +8 = the memory; built by
//   main+0x18a26e0 (after SetDevice, as the game orders them); +0x111 bit 0 cleared; +0x110 = 1
void sig2_nn_mempool_init(uint8_t *o, const uint8_t *dev, const uint8_t *info) {
    uint64_t b[8];
    AT(uint8_t *, o, 0) = o + 0x10; AT(uint64_t, o, 8) = AT(uint64_t, info, 8);
    NVNCALL_GOT(0x2614af8, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
    GR_FN(0x18a26e0, void (*)(void *, const void *))(b, info);
    NVNCALL_GOT(0x2614b10, nvnMemoryPoolInitialize, uint8_t (*)(void *, const void *))(AT(void *, o, 0), b);
    o[0x111] &= 0xfe; o[0x110] = 1;
}
// main+0x189e920: MemoryPoolImpl Finalize; main+0x189e960: Map
void sig2_nn_mempool_finalize(uint8_t *o) {
    NVNCALL_GOT(0x2614ae8, nvnMemoryPoolFinalize, void (*)(void *))(AT(void *, o, 0));
    AT(uint64_t, o, 8) = 0; o[0x110] = 0;
}
void *sig2_nn_mempool_map(const uint8_t *o) { return NVNCALL_GOT(0x2614b18, nvnMemoryPoolMap, void *(*)(const void *))(AT(void *, o, 0)); }
// main+0x18a5fe0: MemoryPoolImpl SetDebugLabel
void sig2_nn_mempool_label(const uint8_t *o, const char *s) { NVNCALL_GOT(0x26315c0, nvnMemoryPoolSetDebugLabel, void (*)(void *, const char *))(AT(void *, o, 0), s); }
// main+0x18a2400: the device's feature bits (NVNdevice): bit k set when the k-th of the integers 0x28, 0x29, 0x2a, 0x32, 0x3b, 0x42..0x45, 0x47..0x4c, 0x57, 0x5a is
//   not 0 (one stack slot for all of them, as the game's)
uint32_t sig2_nn_device_features(void *nd) {
    static const int32_t q[17] = { 0x28, 0x29, 0x2a, 0x32, 0x3b, 0x42, 0x43, 0x44, 0x45, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x57, 0x5a };
    uint32_t r = 0; int32_t v = 0;
    for (int i = 0; i < 17; i++) { SIG2D_GETINT(nd, q[i], &v); if (v) r |= 1u << i; else r &= ~(1u << i); }
    return r;
}
// main+0x18a26e0: a memory pool builder from info {+0 flags, +4 size, +8 memory}
void sig2_nn_mempool_builder(void *b, const uint8_t *info) {
    NVNCALL_GOT(0x2614af0, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x2614b00, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(b, AT(int32_t, info, 0));
    NVNCALL_GOT(0x2614b08, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(b, AT(void *, info, 8), AT(uint32_t, info, 4));
}
// main+0x18a2740: a texture builder from TextureInfo (+0 flags byte, +1 dimension, +2 tile mode, +6 levels, +8 samples, +0xc format, +0x10 GPU access, +0x14 / +0x18
//   / +0x1c width, height, depth, +0x20 array length, +0x24 the packaged layout). The target: table main+0x2088270[main+0x189c570(dimension, array > 1,
//   samples > 1)]; the format: a binary search of main+0x25e4d28 (0x62 {nn format, NVN format} pairs; 0 when absent); flags 4 / 0xc (+ bit 0 from access bit 10,
//   bit 5 from flags bit 2), linear: +0x10 / 0x40 and the stride rounded to 0x20 / 0x80 (main+0x189c4b0's row pitch)
void sig2_nn_texture_builder(void *b, const uint8_t *info) {
    uint32_t arr = AT(uint32_t, info, 0x20); uint16_t smp = AT(uint16_t, info, 8);
    uint32_t dim = GR_FN(0x189c570, uint32_t (*)(uint32_t, uint32_t, uint32_t))(info[1], (int32_t)arr > 1, smp > 1);
    int32_t tgt = SIG2D_TAB(0x2088270, dim);
    NVNCALL_GOT(0x26143f8, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x2614670, nvnTextureBuilderSetWidth, void (*)(void *, int32_t))(b, AT(int32_t, info, 0x14));
    NVNCALL_GOT(0x2614678, nvnTextureBuilderSetHeight, void (*)(void *, int32_t))(b, dim == 4 ? (int32_t)arr : AT(int32_t, info, 0x18));
    NVNCALL_GOT(0x2614680, nvnTextureBuilderSetDepth, void (*)(void *, int32_t))(b, (tgt | 2) == 6 ? (int32_t)arr : AT(int32_t, info, 0x1c));
    NVNCALL_GOT(0x2614688, nvnTextureBuilderSetLevels, void (*)(void *, int32_t))(b, AT(uint16_t, info, 6));
    smp = AT(uint16_t, info, 8);
    if (smp >= 2) NVNCALL_GOT(0x2614c60, nvnTextureBuilderSetSamples, void (*)(void *, int32_t))(b, smp);
    NVNCALL_GOT(0x2614410, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, tgt);
    int32_t fmt = AT(int32_t, info, 0xc);
    const int32_t *it = (const int32_t *)(void *)(g_gr_main + 0x25e4d28), *end = (const int32_t *)(void *)(g_gr_main + 0x25e5038);
    int64_t n = 0x62;
    while (n) { int64_t h = n / 2; const int32_t *m = it + 2 * h; if (m[0] < fmt) { it = m + 2; n = n - h - 1; } else n = h; }
    NVNCALL_GOT(0x2614418, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, (it == end || it[0] > fmt) ? 0 : it[1]);
    uint32_t acc = AT(uint32_t, info, 0x10), a180 = acc & 0x180; uint16_t tile = AT(uint16_t, info, 2);
    uint32_t fl = (tile == 1 || !a180) ? 4 : 0xc;
    fl = (fl & ~1u) | ((acc >> 10) & 1);
    fl = (fl & ~0x20u) | (((uint32_t)(info[0] >> 2) & 1) << 5);
    if (tile == 1) {
        uint64_t al = a180 ? 0x80 : 0x20; fl |= a180 ? 0x40 : 0x10;
        uint64_t row = GR_FN(0x189c4b0, uint64_t (*)(uint32_t, int32_t))(AT(uint32_t, info, 0x14), AT(int32_t, info, 0xc) >> 8);
        NVNCALL_GOT(0x2614690, nvnTextureBuilderSetStride, void (*)(void *, int64_t))(b, (int64_t)((al + row - 1) & (0 - al)));
    }
    NVNCALL_GOT(0x2614408, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(b, (int32_t)fl);
    if (info[0] & 1) NVNCALL_GOT(0x2614c98, nvnTextureBuilderSetPackagedTextureLayout, void (*)(void *, const void *))(b, info + 0x24);
}
// main+0x18a29b0: a sampler builder from SamplerInfo (+0..+2 wrap modes, +3 compare function, +4 border colour, +5 max anisotropy, +6 filter bits, +8 / +0xc LOD clamp,
//   +0x10 LOD bias); tables main+0x2088360 (wrap), +0x1c4dc40 (compare), +0x2088398 (border colours, 16 bytes), +0x208838c (reduction); a bad filter asserts
void sig2_nn_sampler_builder(void *b, const uint8_t *info) {
    NVNCALL_GOT(0x2614b88, nvnSamplerBuilderSetDefaults, void (*)(void *))(b);
    uint16_t h = AT(uint16_t, info, 6); uint32_t m = (h >> 4) & 3, min, alt;
    if (m == 2) { min = (h & 3) == 2 ? 5 : 1; alt = 3; }
    else if (m == 1) { min = (h & 3) == 2 ? 4 : 0; alt = 2; }
    else { SIG2D_ASSERT(); return; }
    uint32_t minf = (h & 3) == 1 ? alt : min, mag, mg = (h >> 2) & 3;
    if (mg == 1) mag = 0; else if (mg == 2) mag = 1; else { SIG2D_ASSERT(); return; }
    NVNCALL_GOT(0x2614b98, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, int32_t, int32_t))(b, (int32_t)minf, (int32_t)mag);
    NVNCALL_GOT(0x2614ba0, nvnSamplerBuilderSetWrapMode, void (*)(void *, int32_t, int32_t, int32_t))(b, SIG2D_TAB(0x2088360, info[0]), SIG2D_TAB(0x2088360, info[1]), SIG2D_TAB(0x2088360, info[2]));
    NVNCALL_GOT(0x2614bc0, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(b, AT(float, info, 8), AT(float, info, 0xc));
    NVNCALL_GOT(0x2614bb8, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(b, AT(float, info, 0x10));
    h = AT(uint16_t, info, 6);
    NVNCALL_GOT(0x2614ba8, nvnSamplerBuilderSetCompare, void (*)(void *, int32_t, int32_t))(b, (h >> 7) & 1, SIG2D_TAB(0x1c4dc40, info[3]));
    NVNCALL_GOT(0x2614bb0, nvnSamplerBuilderSetBorderColor, void (*)(void *, const float *))(b, (const float *)(void *)(g_gr_main + 0x2088398 + 16 * (uint32_t)info[4]));
    h = AT(uint16_t, info, 6);
    if (h & 0x40) { NVNCALL_GOT(0x2614bc8, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(b, (float)info[5]); h = AT(uint16_t, info, 6); }
    NVNCALL_GOT(0x2614bd0, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, SIG2D_TAB(0x208838c, (h >> 8) & 3));
}
// main+0x18a3180: SamplerImpl Initialize(device, info): built (main+0x18a29b0), no reduction filter unless the device's +0x300c bit 0; the NVNsampler at +0x10 (+8)
void sig2_nn_sampler_init(uint8_t *o, const uint8_t *dev, const uint8_t *info) {
    uint64_t b[12];
    NVNCALL_GOT(0x2614b90, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
    GR_FN(0x18a29b0, void (*)(void *, const void *))(b, info);
    if (!(dev[0x300c] & 1)) NVNCALL_GOT(0x2614bd0, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, 0);
    AT(uint8_t *, o, 8) = o + 0x10;
    NVNCALL_GOT(0x2614bd8, nvnSamplerInitialize, uint8_t (*)(void *, const void *))(o + 0x10, b);
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x18a3230: SamplerImpl Finalize
void sig2_nn_sampler_finalize(uint8_t *o) {
    NVNCALL_GOT(0x2614b80, nvnSamplerFinalize, void (*)(void *))(AT(void *, o, 8));
    AT(void *, o, 8) = NULL; o[0] = 0;
}
// main+0x18a2c90: QueueImpl Finish; main+0x18a2cb0: SyncSemaphore(semaphore {+8 the NVNsync}): QueueWaitSync
void sig2_nn_queue_finish(const uint8_t *q) { NVNCALL_GOT(0x2614a18, nvnQueueFinish, void (*)(void *))(AT(void *, q, 8)); }
void sig2_nn_queue_wait_sync(const uint8_t *q, const uint8_t *s) { NVNCALL_GOT(0x2631c90, nvnQueueWaitSync, void (*)(void *, void *))(AT(void *, q, 8), AT(void *, s, 8)); }
// main+0x18a2cd0: QueueImpl Present(swap chain, interval): the window's present interval set when it changes; a swap chain that has not acquired (+0x191 & 3 == 1:
//   bit 0 cleared) acquires through the queue first (+0x194 the index); present +0x194; then, unless +0x191 bit 1 (the game acquires itself), acquire the next
void sig2_nn_queue_present(const uint8_t *q, uint8_t *sc, int32_t interval) {
    if (NVNCALL_GOT(0x2631560, nvnWindowGetPresentInterval, int32_t (*)(const void *))(AT(void *, sc, 8)) != interval)
        NVNCALL_GOT(0x2631568, nvnWindowSetPresentInterval, void (*)(void *, int32_t))(AT(void *, sc, 8), interval);
    int32_t idx;
    if ((sc[0x191] & 3) == 1) {
        sc[0x191] &= 0xfe;
        int32_t t = -1;
        NVNCALL_GOT(0x2631518, nvnQueueAcquireTexture, int32_t (*)(void *, void *, int32_t *))(AT(void *, q, 8), AT(void *, sc, 8), &t);
        idx = t; AT(int32_t, sc, 0x194) = idx;
    } else idx = AT(int32_t, sc, 0x194);
    NVNCALL_GOT(0x26144b0, nvnQueuePresentTexture, void (*)(void *, void *, int32_t))(AT(void *, q, 8), AT(void *, sc, 8), idx);
    if (!(sc[0x191] & 2)) {
        int32_t t = -1;
        NVNCALL_GOT(0x2631518, nvnQueueAcquireTexture, int32_t (*)(void *, void *, int32_t *))(AT(void *, q, 8), AT(void *, sc, 8), &t);
        AT(int32_t, sc, 0x194) = t;
    }
}
// main+0x18a2dd0: a shader set's scratch memory size (info: +8..+0x30 six stage codes, each +0x28 per-warp size, +0x2c recommended per-warp), on the device:
//   the largest of each; with none of the first, the second × integer 0x18; rounded up to integer 0x1a (0 when both are 0)
uint32_t sig2_nn_scratch_size(const uint8_t *info, const uint8_t *dev) {
    uint32_t a = 0, b = 0;
    const uint8_t *p = AT(const uint8_t *, info, 8);
    if (p) { a = AT(uint32_t, p, 0x28); b = AT(uint32_t, p, 0x2c); }
    for (int i = 2; i <= 6; i++) {
        const uint8_t *s = AT(const uint8_t *, info, 8 * i);
        if (s) { uint32_t x = AT(uint32_t, s, 0x28), y = AT(uint32_t, s, 0x2c); if (a < x) a = x; if (b < y) b = y; }
    }
    if (!a) {
        if (!b) return 0;
        int32_t w = 0; SIG2D_GETINT(AT(void *, dev, 0), 0x18, &w); a = (uint32_t)w * b;
    }
    int32_t g = 0; SIG2D_GETINT(AT(void *, dev, 0), 0x1a, &g);
    if (!g) return 0;   // (AArch64 UDIV by 0 gives 0)
    return (a + (uint32_t)g - 1) / (uint32_t)g * (uint32_t)g;
}
// main+0x18a2f10: a shader code block's GPU addresses (o: +0x28 the block {+8 offset, +0x20 its own memory pool object, +0x30 the pool used}, +0x1c count, +0x20 the
//   per-frame entries 0x40 apart, indexed by *(*(main+0x26157f0))): with a memory pool given, its buffer address + (ptr - o) + offset; else the block's own pool
//   initialized (main+0x189e890) and its address. Every stage (main+0x18a3120(entry, stage), 0..5) of every entry gets +0 = base - offset + its +0x10; +0x14 = 0
void sig2_nn_shader_code_address(uint8_t *o, const uint8_t *dev, const uint8_t *mp, uint64_t ptr) {
    uint8_t *blk = AT(uint8_t *, o, 0x28); uint64_t base;
    if (mp) {
        AT(const uint8_t *, blk, 0x30) = mp;
        uint64_t off = AT(uint64_t, blk, 8);
        uint64_t a = NVNCALL_GOT(0x2614c30, nvnMemoryPoolGetBufferAddress, uint64_t (*)(const void *))(AT(void *, mp, 0));
        base = (ptr - (uint64_t)(uintptr_t)o) + off + a;
    } else {
        uint8_t *pool = AT(uint8_t *, blk, 0x20);
        GR_FN(0x189e890, void (*)(void *, const void *, const void *))(pool, dev, blk);
        AT(uint8_t *, blk, 0x30) = pool;
        base = NVNCALL_GOT(0x2614c30, nvnMemoryPoolGetBufferAddress, uint64_t (*)(const void *))(AT(void *, pool, 0));
    }
    int32_t n = AT(int32_t, o, 0x1c);
    if (n >= 1) {
        const uint64_t *fi = *(const uint64_t *const *)(void *)(g_gr_main + 0x26157f0);
        for (int64_t k = 0; k < n; k++) {
            void *e = AT(void *, AT(uint8_t *, o, 0x20) + *fi, k * 0x40);
            if (!e) continue;
            for (int s = 0; s < 6; s++) {
                uint8_t *c = GR_FN(0x18a3120, uint8_t *(*)(void *, int32_t))(e, s);
                if (c) AT(uint64_t, c, 0) = base - AT(uint64_t, blk, 8) + AT(uint64_t, c, 0x10);
            }
        }
    }
    o[0x14] = 0;
}
// main+0x18a3dc0: ShaderImpl Finalize: ProgramFinalize(+8); +8 = 0; its own code block (+0xd8: an NVNmemoryPool at +0, +0x100 / +0x108 storage, +0x110 a copy)
//   finalized and freed (main+0x8c0)
void sig2_nn_shader_finalize(uint8_t *o) {
    NVNCALL_GOT(0x2614c18, nvnProgramFinalize, void (*)(void *))(AT(void *, o, 8));
    uint8_t *c = AT(uint8_t *, o, 0xd8);
    AT(void *, o, 8) = NULL;
    if (c) {
        if (AT(void *, c, 0x100)) {
            NVNCALL_GOT(0x2614ae8, nvnMemoryPoolFinalize, void (*)(void *))(c);
            SG_FN(0x8c0, void (*)(void *))(AT(void *, c, 0x100));
            AT(uint64_t, c, 0x100) = 0; AT(uint64_t, c, 0x108) = 0;
        }
        if (AT(void *, c, 0x110)) { SG_FN(0x8c0, void (*)(void *))(AT(void *, c, 0x110)); AT(void *, c, 0x110) = NULL; }
        AT(uint64_t, c, 0x188) = 0;
        SG_FN(0x8c0, void (*)(void *))(AT(void *, o, 0xd8)); AT(void *, o, 0xd8) = NULL;
    }
    o[0] = 0;
}
// main+0x18a4380: RasterizerStateImpl Initialize(device, info): NVNpolygonState +0 (cull, front face, fill mode by main+0x18a23a0 / +0x18a2310 / +0x18a2320;
//   offset enables 7 unless all of slope, bias, clamp are 0), +0x20 / +0x24 / +0x28 bias (float of the int), slope, clamp, +0x1c the sample mask; the
//   NVNmultisampleState at +4 (enable, samples when > 1, alpha to coverage); +0x2d bits: 1 multisample, 2 not depth clip, 4 not ... (info +4 bits 1 / 2 / 0),
//   8 conservative (+6 == 1); +0x2c = 1
void sig2_nn_raster_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    NVNCALL_GOT(0x2614830, nvnPolygonStateSetDefaults, void (*)(void *))(o);
    NVNCALL_GOT(0x2614838, nvnPolygonStateSetCullFace, void (*)(void *, int32_t))(o, GR_FN(0x18a23a0, int32_t (*)(uint32_t))(info[2]));
    NVNCALL_GOT(0x2614840, nvnPolygonStateSetFrontFace, void (*)(void *, int32_t))(o, GR_FN(0x18a2310, int32_t (*)(uint32_t))(info[1]));
    NVNCALL_GOT(0x2614848, nvnPolygonStateSetPolygonMode, void (*)(void *, int32_t))(o, GR_FN(0x18a2320, int32_t (*)(uint32_t))(info[0]));
    int32_t bias = AT(int32_t, info, 0xc); float slope = AT(float, info, 0x10), clamp = AT(float, info, 8);
    AT(float, o, 0x20) = (float)bias; AT(float, o, 0x24) = slope; AT(float, o, 0x28) = clamp;
    NVNCALL_GOT(0x2614850, nvnPolygonStateSetPolygonOffsetEnables, void (*)(void *, int32_t))(o, (clamp == 0.0f && slope == 0.0f && bias == 0) ? 0 : 7);
    AT(uint32_t, o, 0x1c) = AT(uint32_t, info, 0x1c);
    NVNCALL_GOT(0x2614858, nvnMultisampleStateSetDefaults, void (*)(void *))(o + 4);
    NVNCALL_GOT(0x2614860, nvnMultisampleStateSetMultisampleEnable, void (*)(void *, uint32_t))(o + 4, (AT(uint16_t, info, 4) >> 1) & 1);
    NVNCALL_GOT(0x2614868, nvnMultisampleStateSetSamples, void (*)(void *, int32_t))(o + 4, info[0x18] > 1 ? info[0x18] : 0);
    NVNCALL_GOT(0x2631918, nvnMultisampleStateSetAlphaToCoverageEnable, void (*)(void *, uint32_t))(o + 4, info[0x1a] & 1);
    uint8_t b = o[0x2d];
    b = (AT(uint16_t, info, 4) & 2) ? (b | 1) : (b & ~1); o[0x2d] = b;
    b = (AT(uint16_t, info, 4) & 4) ? (b & ~2) : (b | 2); o[0x2d] = b;
    b = (AT(uint16_t, info, 4) & 1) ? (b & ~4) : (b | 4); o[0x2d] = b;
    b = info[6] == 1 ? (b | 8) : (b & 0xf7); o[0x2d] = b;
    o[0x2c] = 1;
}
// main+0x18a45b0: BlendStateImpl Initialize(device, info {+0 target count, +1 logic op, +2 flags (4 independent blend, 8 logic op), +4..+0x10 the constant colour,
//   +0x18 the targets, 0x20 each}): +0x10..+0x1c the colour; the NVNcolorState +8 / NVNchannelMaskState +0xc; the NVNblendStates at *(+0) (8 bytes each); +0x25 the
//   count; factors / equations by main+0x18a22f0 / +0x18a22e0; +0x24 = 1
void sig2_nn_blend_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    const uint8_t *tg = AT(const uint8_t *, info, 0x18);
    AT(uint32_t, o, 0x10) = AT(uint32_t, info, 4); AT(uint32_t, o, 0x14) = AT(uint32_t, info, 8);
    AT(uint32_t, o, 0x18) = AT(uint32_t, info, 0xc); AT(uint32_t, o, 0x1c) = AT(uint32_t, info, 0x10);
    uint8_t *bs = AT(uint8_t *, o, 0);
    NVNCALL_GOT(0x2614890, nvnColorStateSetDefaults, void (*)(void *))(o + 8);
    NVNCALL_GOT(0x2614888, nvnChannelMaskStateSetDefaults, void (*)(void *))(o + 0xc);
    o[0x25] = info[0];
    uint32_t n = info[0]; uint16_t f = AT(uint16_t, info, 2);
    typedef int32_t (*tr_t)(uint32_t);
    for (uint64_t i = 0; i < n; i++, bs += 8) {
        const uint8_t *t = tg + ((f & 4) ? i : 0) * 0x20;
        NVNCALL_GOT(0x2614898, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, uint32_t))(o + 8, (int32_t)i, t[0] & 1);
        NVNCALL_GOT(0x26148a0, nvnBlendStateSetDefaults, void (*)(void *))(bs);
        NVNCALL_GOT(0x26148a8, nvnBlendStateSetBlendTarget, void (*)(void *, int32_t))(bs, (int32_t)i);
        int32_t a = GR_FN(0x18a22f0, tr_t)(t[1]), b = GR_FN(0x18a22f0, tr_t)(t[2]), c = GR_FN(0x18a22f0, tr_t)(t[4]), d = GR_FN(0x18a22f0, tr_t)(t[5]);
        NVNCALL_GOT(0x26148b0, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(bs, a, b, c, d);
        int32_t e = GR_FN(0x18a22e0, tr_t)(t[3]), g = GR_FN(0x18a22e0, tr_t)(t[6]);
        NVNCALL_GOT(0x26148b8, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(bs, e, g);
        uint8_t m = t[7];
        NVNCALL_GOT(0x26148c0, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, uint32_t, uint32_t, uint32_t, uint32_t))(o + 0xc, (int32_t)i, m & 1, (m >> 1) & 1, (m >> 2) & 1, (m >> 3) & 1);
        n = info[0]; f = AT(uint16_t, info, 2);
    }
    if (f & 8) NVNCALL_GOT(0x26318e8, nvnColorStateSetLogicOp, void (*)(void *, int32_t))(o + 8, GR_FN(0x18a2300, tr_t)(info[1]));
    o[0x24] = 1;
}
// main+0x18a47f0: DepthStencilStateImpl Initialize(device, info): +0x1a the flags (+4: bit 0 depth test, 1 depth write, 2 stencil test); depth function
//   (main+0x18a22b0); back (2: +0x18..+0x1b) and front (1: +8..+0xb) stencil ops / functions (main+0x18a22c0 / +0x18a22d0); +0x10 / +0x14 / +8 / +0xc the back
//   reference, front reference, read mask, write mask; +0x18 = 1
void sig2_nn_depth_stencil_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    typedef int32_t (*tr_t)(uint32_t);
    AT(uint16_t, o, 0x1a) = AT(uint16_t, info, 4);
    NVNCALL_GOT(0x26148c8, nvnDepthStencilStateSetDefaults, void (*)(void *))(o);
    NVNCALL_GOT(0x26148d0, nvnDepthStencilStateSetDepthTestEnable, void (*)(void *, uint32_t))(o, info[4] & 1);
    NVNCALL_GOT(0x26148d8, nvnDepthStencilStateSetDepthWriteEnable, void (*)(void *, uint32_t))(o, (AT(uint16_t, info, 4) >> 1) & 1);
    NVNCALL_GOT(0x26148e8, nvnDepthStencilStateSetStencilTestEnable, void (*)(void *, uint32_t))(o, (AT(uint16_t, info, 4) >> 2) & 1);
    NVNCALL_GOT(0x26148e0, nvnDepthStencilStateSetDepthFunc, void (*)(void *, int32_t))(o, GR_FN(0x18a22b0, tr_t)(info[0]));
    void (*sf)(void *, int32_t, int32_t) = NVNCALL_GOT(0x26148f0, nvnDepthStencilStateSetStencilFunc, void (*)(void *, int32_t, int32_t));
    void (*so)(void *, int32_t, int32_t, int32_t, int32_t) = NVNCALL_GOT(0x26148f8, nvnDepthStencilStateSetStencilOp, void (*)(void *, int32_t, int32_t, int32_t, int32_t));
    sf(o, 2, GR_FN(0x18a22d0, tr_t)(info[0x1b]));
    { int32_t a = GR_FN(0x18a22c0, tr_t)(info[0x18]), b = GR_FN(0x18a22c0, tr_t)(info[0x19]), c = GR_FN(0x18a22c0, tr_t)(info[0x1a]); so(o, 2, a, b, c); }
    sf(o, 1, GR_FN(0x18a22d0, tr_t)(info[0xb]));
    { int32_t a = GR_FN(0x18a22c0, tr_t)(info[8]), b = GR_FN(0x18a22c0, tr_t)(info[9]), c = GR_FN(0x18a22c0, tr_t)(info[0xa]); so(o, 1, a, b, c); }
    AT(uint32_t, o, 0x10) = info[0x1c]; AT(uint32_t, o, 0x14) = info[0xc]; AT(uint32_t, o, 8) = info[1]; AT(uint32_t, o, 0xc) = info[2];
    o[0x18] = 1;
}
// main+0x18a4a60: VertexStateImpl Initialize(device, info {+0 attribute count, +2 stream count, +8 attributes 0x28 each, +0x10 streams 16 each}, shader or NULL):
//   +4 the stream count, the NVNvertexStreamStates at *(+0x10) (stride, divisor), the NVNvertexAttribStates after them (+0x18); each attribute at its location
//   (the shader's main+0x18a3e60 for a named one, else +2; negative: left out): format (main+0x18a2230) at +8, stream +4. +8 = the highest location + 1 (0 with no
//   attributes); the locations up to it that none set get defaults (a 256-bit set, initialized by main+0x1900f50); +0 = 1
void sig2_nn_vertex_state_init(uint8_t *o, const void *dev, const uint8_t *info, void *shader) {
    (void)dev;
    AT(uint32_t, o, 4) = AT(uint16_t, info, 2);
    AT(uint8_t *, o, 0x18) = AT(uint8_t *, o, 0x10) + 8 * (uint64_t)AT(uint16_t, info, 2);
    if (AT(uint16_t, info, 2)) {
        void (*sd)(void *) = NVNCALL_GOT(0x2614818, nvnVertexStreamStateSetDefaults, void (*)(void *));
        void (*ss)(void *, int64_t) = NVNCALL_GOT(0x2614820, nvnVertexStreamStateSetStride, void (*)(void *, int64_t));
        void (*sv)(void *, int32_t) = NVNCALL_GOT(0x2631a18, nvnVertexStreamStateSetDivisor, void (*)(void *, int32_t));
        for (uint64_t i = 0; i < AT(uint16_t, info, 2); i++) {
            uint8_t *st = AT(uint8_t *, o, 0x10) + 8 * i;
            const uint8_t *d = AT(const uint8_t *, info, 0x10) + 16 * i;
            sd(st); ss(st, (int64_t)AT(int32_t, d, 0)); sv(st, AT(int32_t, d, 4));
        }
    }
    uint64_t bits[4] = { 0, 0, 0, 0 };
    struct { uint64_t *p; uint32_t n; } bs = { bits, 0x100 };
    GR_FN(0x1900f50, void (*)(void *))(&bs);
    int32_t mx = -1;
    uint32_t n = AT(uint16_t, info, 0);
    if (n) {
        void (*ad)(void *) = NVNCALL_GOT(0x2614870, nvnVertexAttribStateSetDefaults, void (*)(void *));
        void (*af)(void *, int32_t, int64_t) = NVNCALL_GOT(0x2614880, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t));
        void (*ai)(void *, int32_t) = NVNCALL_GOT(0x2614878, nvnVertexAttribStateSetStreamIndex, void (*)(void *, int32_t));
        for (uint64_t k = 0; k < AT(uint16_t, info, 0); k++) {
            const uint8_t *a = AT(const uint8_t *, info, 8) + 0x28 * k;
            int32_t loc;
            if (shader && AT(void *, a, 0x10)) loc = GR_FN(0x18a3e60, int32_t (*)(void *, int32_t, int32_t, const void *))(shader, 0, 0, AT(void *, a, 0x10));
            else loc = AT(int16_t, a, 2);
            if (loc < 0) continue;
            uint8_t *at = AT(uint8_t *, o, 0x18) + 4 * (int64_t)loc;
            ad(at);
            af(at, GR_FN(0x18a2230, int32_t (*)(uint32_t))(AT(uint32_t, a, 0xc)), (int64_t)AT(uint32_t, a, 8));
            ai(at, AT(uint16_t, a, 4));
            bs.p[(uint32_t)loc >> 6] |= 1ull << (loc & 63);
            if (mx < loc) mx = loc;
        }
        AT(int32_t, o, 8) = mx + 1;
    } else AT(int32_t, o, 8) = 0;
    if (!(mx < (int32_t)AT(uint16_t, info, 0)) && mx >= 0) {
        void (*ad)(void *) = NVNCALL_GOT(0x2614870, nvnVertexAttribStateSetDefaults, void (*)(void *));
        for (uint64_t i = 0; i < (uint64_t)(uint32_t)(mx + 1); i++)
            if (!(bs.p[i >> 6] & (1ull << (i & 63)))) ad(AT(uint8_t *, o, 0x18) + 4 * i);
    }
    o[0] = 1;
}
// main+0x18a50a0: SwapChainImpl Initialize(device, info {+0 buffer count, +4 format, +0x18 the layer}, memory pool, offset): +0 device, +0x198 the count, +0x194 =
//   main+0x18a5e10 (0) for 2+ buffers, +0x191 bit 0; the scan buffers (TextureImpl at +0x1a0, 0xd8 apart; their ColorTargetViews at +0x500, 0x48 apart) made in the
//   pool from offset, each rounded to the texture alignment (main+0x18a23c0 the texture info, +0x18a56d0 / +0x18a5730 alignment and size, +0x18a57e0 / +0x18a5aa0);
//   the NVNwindow at +0x10 (+8) on the layer's native window (main+0x18feb00), present interval 1; +0x190 = 1
void sig2_nn_swapchain_init(uint8_t *o, uint8_t *dev, const uint8_t *info, void *mp, uint64_t off) {
    AT(uint8_t *, o, 0) = dev;
    AT(uint32_t, o, 0x198) = info[0];
    int32_t r = info[0] >= 2 ? GR_FN(0x18a5e10, int32_t (*)(void *, void *, const void *))(o, dev, info) : 0;
    AT(int32_t, o, 0x194) = r;
    o[0x191] |= 1;
    uint64_t ti[8] = { 0 };   // (the texture info, sp+0x58..+0x98)
    GR_FN(0x18a23c0, void (*)(void *, const void *))(ti, info);
    uint64_t al = GR_FN(0x18a56d0, uint64_t (*)(void *, const void *))(dev, ti);
    uint64_t sz = GR_FN(0x18a5730, uint64_t (*)(void *, const void *))(dev, ti);
    void *tex[16];
    if (info[0]) {
        uint64_t step = (al + sz - 1) & (0 - al);
        uint8_t *t = o + 0x1a0, *v = o + 0x500;
        for (uint64_t k = 0; k < info[0]; k++, off += step, t += 0xd8, v += 0x48) {
            GR_FN(0x18a57e0, void (*)(void *, void *, const void *, void *, uint64_t, uint64_t))(t, dev, ti, mp, off, step);
            tex[k] = AT(void *, t, 8);
            uint8_t vi[0x30]; memset(vi, 0, sizeof vi);   // (ColorTargetViewInfo: +0 type 1, +4 format, +0xc 1 (array length), +0x18 the texture)
            vi[0] = 1; AT(uint32_t, vi, 4) = AT(uint32_t, info, 4); AT(uint64_t, vi, 8) = 0x100000000ull; AT(uint8_t *, vi, 0x18) = t;
            GR_FN(0x18a5aa0, void (*)(void *, void *, const void *))(v, dev, vi);
        }
    }
    AT(uint8_t *, o, 8) = o + 0x10;
    void *nw = NULL;
    GR_FN(0x18feb00, void (*)(void **, void *))(&nw, AT(void *, info, 0x18));
    uint64_t wb[8];
    NVNCALL_GOT(0x2614450, nvnWindowBuilderSetDevice, void (*)(void *, void *))(wb, AT(void *, dev, 0));
    NVNCALL_GOT(0x2614448, nvnWindowBuilderSetDefaults, void (*)(void *))(wb);
    NVNCALL_GOT(0x2614458, nvnWindowBuilderSetNativeWindow, void (*)(void *, void *))(wb, nw);
    NVNCALL_GOT(0x2614460, nvnWindowBuilderSetTextures, void (*)(void *, int32_t, void *const *))(wb, info[0], tex);
    NVNCALL_GOT(0x2614468, nvnWindowBuilderSetPresentInterval, void (*)(void *, int32_t))(wb, 1);
    NVNCALL_GOT(0x2614470, nvnWindowInitialize, uint8_t (*)(void *, const void *))(AT(void *, o, 8), wb);
    o[0x190] = 1;
}
// main+0x18a52c0: SwapChainImpl Finalize(device): WindowFinalize; +8 = 0; each scan buffer's view (main+0x18a5b80) and texture (+0x18a58b0) finalized; +0x190 = 0
void sig2_nn_swapchain_finalize(uint8_t *o, void *dev) {
    NVNCALL_GOT(0x26144a0, nvnWindowFinalize, void (*)(void *))(AT(void *, o, 8));
    AT(void *, o, 8) = NULL;
    for (int64_t k = 0; k < AT(int32_t, o, 0x198); k++) {
        GR_FN(0x18a5b80, void (*)(void *, void *))(o + 0x500 + 0x48 * k, dev);
        GR_FN(0x18a58b0, void (*)(void *, void *))(o + 0x1a0 + 0xd8 * k, dev);
    }
    o[0x190] = 0;
}
// main+0x18a54a0: SwapChainImpl AcquireNextScanBuffer(index out, semaphore {+8 NVNsync}, fence or NULL): WindowAcquireTexture; +0x194 the index; the fence takes the
//   semaphore's sync; +0x191 bit 1 (acquired by the game); true when the result is not 0
int sig2_nn_swapchain_acquire(uint8_t *o, int32_t *idx, const uint8_t *sem, uint8_t *fence) {
    int32_t r = NVNCALL_GOT(0x2614480, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(AT(void *, o, 8), AT(void *, sem, 8), idx);
    AT(int32_t, o, 0x194) = *idx;
    if (fence) AT(void *, fence, 8) = AT(void *, sem, 8);
    o[0x191] |= 2;
    return r != 0;
}
// main+0x18a5550 / +0x18a5650: Fence / Semaphore Initialize(device): +0 device, the NVNsync at +0x10 (+8), +0x50 = 1
void sig2_nn_sync_init(uint8_t *o, uint8_t *dev) {
    AT(uint8_t *, o, 0) = dev; AT(uint8_t *, o, 8) = o + 0x10;
    NVNCALL_GOT(0x2614478, nvnSyncInitialize, uint8_t (*)(void *, void *))(o + 0x10, AT(void *, dev, 0));
    o[0x50] = 1;
}
// main+0x18a5590: FenceImpl Finalize (the embedded sync +0x10); main+0x18a5690: SemaphoreImpl Finalize (the sync +8 points at); +8 = 0, +0x50 = 0
void sig2_nn_fence_finalize(uint8_t *o) {
    NVNCALL_GOT(0x26144a8, nvnSyncFinalize, void (*)(void *))(o + 0x10);
    AT(void *, o, 8) = NULL; o[0x50] = 0;
}
void sig2_nn_semaphore_finalize(uint8_t *o) {
    NVNCALL_GOT(0x26144a8, nvnSyncFinalize, void (*)(void *))(AT(void *, o, 8));
    AT(void *, o, 8) = NULL; o[0x50] = 0;
}
// main+0x18a55d0: FenceImpl Sync(timeout): SyncWait; the result mapped by main+0x2088988 (3 and above assert)
int32_t sig2_nn_fence_wait(const uint8_t *o, uint64_t timeout) {
    int32_t r = NVNCALL_GOT(0x2614488, nvnSyncWait, int32_t (*)(const void *, uint64_t))(AT(void *, o, 8), timeout);
    if ((uint32_t)r >= 3) { SIG2D_ASSERT(); return 0; }
    return SIG2D_TAB(0x2088988, r);
}
// main+0x18a56d0 / +0x18a5730: a texture's storage alignment / size (device, TextureInfo): a builder on the device (main+0x18a2740)
uint64_t sig2_nn_texture_alignment(const uint8_t *dev, const uint8_t *info) {
    uint64_t b[16];
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
    GR_FN(0x18a2740, void (*)(void *, const void *))(b, info);
    return NVNCALL_GOT(0x2614430, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(b);
}
uint64_t sig2_nn_texture_size(const uint8_t *dev, const uint8_t *info) {
    uint64_t b[16];
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
    GR_FN(0x18a2740, void (*)(void *, const void *))(b, info);
    return NVNCALL_GOT(0x2614428, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(b);
}
// main+0x18a57e0: TextureImpl Initialize(device, info, memory pool object, offset, size): storage in the pool at offset; a texture with access bit 5 also goes to
//   main+0x18a5e20 (an empty function); the NVNtexture at +0x10 (+8); +1 bit 0 cleared; +0 = 1
void sig2_nn_texture_init(uint8_t *o, const uint8_t *dev, const uint8_t *info, const uint8_t *mp, int64_t off, uint64_t size) {
    uint64_t b[16];
    NVNCALL_GOT(0x2614400, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, AT(void *, dev, 0));
    GR_FN(0x18a2740, void (*)(void *, const void *))(b, info);
    NVNCALL_GOT(0x2614438, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, AT(void *, mp, 0), off);
    if (info[0x10] & 0x20) GR_FN(0x18a5e20, void (*)(void *, const void *, int64_t, uint64_t))(b, mp, off, size);
    AT(uint8_t *, o, 8) = o + 0x10;
    NVNCALL_GOT(0x2614440, nvnTextureInitialize, uint8_t (*)(void *, const void *))(o + 0x10, b);
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x18a58b0: TextureImpl Finalize
void sig2_nn_texture_finalize(uint8_t *o) {
    NVNCALL_GOT(0x2614490, nvnTextureFinalize, void (*)(void *))(AT(void *, o, 8));
    AT(void *, o, 8) = NULL; o[0] = 0;
}
// main+0x18a5920: TextureViewImpl Initialize(device, info {+0 type, +1 depth-stencil mode, +4 format, +8..+0xb swizzle, +0x10 / +0x12 levels, +0x20 / +0x24
//   layers (not for type 2), +0x30 the texture}): +8 the NVNtexture, the NVNtextureView at +0x18 (+0x10); format through main+0x18a21c0 and +0x18a5e30, swizzle by
//   main+0x2088994, target main+0x18a22a0; +1 bit 0 cleared; +0 = 1
void sig2_nn_texture_view_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    AT(void *, o, 8) = AT(void *, AT(const uint8_t *, info, 0x30), 8); AT(uint8_t *, o, 0x10) = o + 0x18;
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(uint16_t, info, 0x10), AT(uint16_t, info, 0x12));
    if (info[0] != 2) NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(int32_t, info, 0x20), AT(int32_t, info, 0x24));
    void *v = AT(void *, o, 0x10);
    int32_t f = GR_FN(0x18a21c0, int32_t (*)(uint32_t))(AT(uint32_t, info, 4));
    GR_FN(0x18a5e30, void (*)(void *, int32_t, void *))(v, f, AT(void *, o, 8));
    NVNCALL_GOT(0x2631720, nvnTextureViewSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(AT(void *, o, 0x10), SIG2D_TAB(0x2088994, info[8]), SIG2D_TAB(0x2088994, info[9]),
                                                                                                       SIG2D_TAB(0x2088994, info[0xa]), SIG2D_TAB(0x2088994, info[0xb]));
    NVNCALL_GOT(0x2613b18, nvnTextureViewSetDepthStencilMode, void (*)(void *, int32_t))(AT(void *, o, 0x10), info[1] != 0);
    v = AT(void *, o, 0x10);
    NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, GR_FN(0x18a22a0, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x18a5aa0: ColorTargetViewImpl Initialize(device, info {+0 type, +2 level, +4 format, +8 / +0xc layers, +0x18 the texture}): one level, its layers, format,
//   target; main+0x18a5bc0: DepthStencilViewImpl Initialize (the same without the format)
void sig2_nn_color_view_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    AT(void *, o, 8) = AT(void *, AT(const uint8_t *, info, 0x18), 8); AT(uint8_t *, o, 0x10) = o + 0x18;
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(uint16_t, info, 2), 1);
    NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(int32_t, info, 8), AT(int32_t, info, 0xc));
    void *v = AT(void *, o, 0x10);
    NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(v, GR_FN(0x18a21c0, int32_t (*)(uint32_t))(AT(uint32_t, info, 4)));
    v = AT(void *, o, 0x10);
    NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, GR_FN(0x18a22a0, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
void sig2_nn_depth_view_init(uint8_t *o, const void *dev, const uint8_t *info) {
    (void)dev;
    AT(void *, o, 8) = AT(void *, AT(const uint8_t *, info, 0x18), 8); AT(uint8_t *, o, 0x10) = o + 0x18;
    NVNCALL_GOT(0x2613ad8, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL_GOT(0x2613ae8, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(uint16_t, info, 2), 1);
    NVNCALL_GOT(0x2613b28, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(AT(void *, o, 0x10), AT(int32_t, info, 8), AT(int32_t, info, 0xc));
    void *v = AT(void *, o, 0x10);
    NVNCALL_GOT(0x2613b08, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, GR_FN(0x18a22a0, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x18a5e30: TextureViewSetFormat(view, format) (x2 passes through, unused)
void sig2_nn_view_set_format(void *v, int32_t f) { NVNCALL_GOT(0x2613af8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(v, f); }
// main+0x18a5d00: DeviceImpl Initialize(info): main+0x189c3c0; the bootstrap's nvnDeviceGetProcAddress (main+0x18fe660 by name) resolves the function pointers
//   without a device (main+0x189e990); version check (main+0x18a21b0(0x35, 0x137)); the NVNdevice at +8 (+0) with flags 0; resolved again on it; +0x300c = the
//   feature bits (main+0x18a2400); +0x3009 bit 0 cleared; +0x3008 = 1
void sig2_nn_device_init(uint8_t *o, const void *info) {
    GR_FN(0x189c3c0, void (*)(uint8_t *, const void *))(o, info);
    void *gpa = GR_FN(0x18fe660, void *(*)(const char *))(SIG2_STR(0x1bdda93, 0x1bdda78));
    GR_FN(0x189e990, void (*)(void *, void *))(NULL, gpa);
    GR_FN(0x18a21b0, void (*)(int32_t, int32_t))(0x35, 0x137);
    uint64_t b[8];
    NVNCALL_GOT(0x26143a0, nvnDeviceBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x26143a8, nvnDeviceBuilderSetFlags, void (*)(void *, int32_t))(b, 0);
    AT(uint8_t *, o, 0) = o + 8;
    NVNCALL_GOT(0x26143b0, nvnDeviceInitialize, uint8_t (*)(void *, const void *))(o + 8, b);
    GR_FN(0x189e990, void (*)(void *, void *))(AT(void *, o, 0), gpa);
    AT(uint32_t, o, 0x300c) = GR_FN(0x18a2400, uint32_t (*)(void *))(AT(void *, o, 0));
    o[0x3009] &= 0xfe; o[0x3008] = 1;
}
// main+0x18a5dd0: DeviceImpl Finalize
void sig2_nn_device_finalize(uint8_t *o) {
    NVNCALL_GOT(0x26143d8, nvnDeviceFinalize, void (*)(void *))(AT(void *, o, 0));
    AT(void *, o, 0) = NULL; o[0x3008] = 0;
}

// ---------- gfl (Game Freak's engine, main+0x5e0000..0x690000): the functions that call NVN themselves (fork R2-5) ----------
// gfl's helpers, read from the instructions: a GOT entry's value (the address of a global); a ref-counted object's interface at +0x48 (vt+0x10 add a reference,
//   vt+0x18 release); the thread's allocator stack (main+0x18fdd20 on the TLS index *GOT(0x2610860): +0x80 count, +0 up to 16 allocators; past 16 the game aborts,
//   main+0x18fdcf0); an allocator's vt+0x10 alloc(size, align) and vt+0xb8 (out of memory)
#define SIG2E_GOT(off) (*(void *const *)(void *)(g_gr_main + (off)))
#define SIG2E_DEV() (*(void *const *)SIG2E_GOT(0x26155e8))          // the NVNdevice (the global the GOT entry 0x26155e8 points at)
#define SIG2E_GETINT(dev, what, out) NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, what, out)
typedef struct { uint64_t v[4]; } sig2e_r32;   // (a C++ result returned through x8: a struct past 16 bytes makes the C compiler pass x8 the same way)
static void sig2e_release(void *p) { uint8_t *s = (uint8_t *)p + 0x48; VT(s, 0x18, void (*)(void *))(s); }
static void sig2e_addref(void *p) { uint8_t *s = (uint8_t *)p + 0x48; VT(s, 0x10, void (*)(void *))(s); }
static uint8_t *sig2e_tls(void) { return GR_FN(0x18fdd20, uint8_t *(*)(uint32_t))(*(const uint32_t *)SIG2E_GOT(0x2610860)); }
static uint8_t *sig2e_push(void *al) {   // (the allocator pushed on the thread's stack for the constructor that follows)
    uint8_t *t = sig2e_tls();
    if (AT(uint64_t, t, 0x80) >= 0x10) { GR_FN(0x18fdcf0, void (*)(void))(); __builtin_unreachable(); }
    AT(void *, t, 8 * AT(uint64_t, t, 0x80)) = al; AT(uint64_t, t, 0x80) += 1;
    return t;
}
static void *sig2e_alloc(void *al, uint64_t size, uint64_t align) {
    void *p = VT(al, 0x10, void *(*)(void *, uint64_t, uint64_t))(al, size, align);
    if (!p) VT(al, 0xb8, void (*)(void *))(al);
    return p;
}
static void *sig2e_cur_alloc(void) {   // (the thread's current allocator, else main+0x65ecb0's default)
    uint8_t *t = sig2e_tls(); void *p = NULL;
    if (t && AT(uint64_t, t, 0x80)) p = AT(void *, t, 8 * AT(uint64_t, t, 0x80) - 8);
    return p ? p : SG_FN(0x65ecb0, void *(*)(void))();
}
static void sig2e_drop(uint8_t *o, uint32_t off) { void *p = AT(void *, o, off); if (p) { sig2e_release(p); AT(void *, o, off) = NULL; } }

// main+0x5e8e70 / +0x5e8f20: two gfl render-context finalizers (the same code, other offsets): two syncs finalized through nn's wrapper (main+0x18a5590, with the
//   device global), the object at +q-0x90 let go, nvnQueueFinalize on the NVNqueue at +q, then two more objects let go (each field cleared before the release)
static void sig2e_queue_fini(uint8_t *o, uint32_t s0, uint32_t s1, uint32_t a, uint32_t q, uint32_t b, uint32_t c) {
    void *g = SIG2E_GOT(0x26155e8);
    GR_FN(0x18a5590, void (*)(void *, void *))(o + s0, g);
    GR_FN(0x18a5590, void (*)(void *, void *))(o + s1, g);
    void *p = AT(void *, o, a); AT(void *, o, a) = NULL; if (p) sig2e_release(p);
    NVNCALL_GOT(0x2614a20, nvnQueueFinalize, void (*)(void *))(o + q);
    p = AT(void *, o, b); AT(void *, o, b) = NULL; if (p) sig2e_release(p);
    p = AT(void *, o, c); AT(void *, o, c) = NULL; if (p) sig2e_release(p);
}
void sig2_gfl_queue_fini_a(uint8_t *o) { sig2e_queue_fini(o, 0x4218, 0x4270, 0x160, 0x1f0, 0x1e8, 0x168); }
void sig2_gfl_queue_fini_b(uint8_t *o) { sig2e_queue_fini(o, 0x41d0, 0x4228, 0x118, 0x1a8, 0x1a0, 0x120); }

// main+0x5e9a10: the render context's queue. Command memory size +0x98 raised to the device's minimum (GetInteger 0x51) and rounded up to its granularity (0x50);
//   the flush threshold +0xa0 raised to the minimum (0x56); nvnQueueInitialize at +0x1f0 from a builder (device, defaults, those two); nn's fence object at
//   +0x21f0 made for it (main+0x189c390); then a 0x110-byte gfl object (main+0x5f2bd0 (obj, 0, 7, 0, *GOT(0x26154f0)+0x30)) from the context's allocator +8 is
//   kept at +0x160 (the old one released)
void sig2_gfl_queue_init(uint8_t *o) {
    void *dev = SIG2E_DEV();
    int32_t v = 0; SIG2E_GETINT(dev, 0x51, &v);
    if (AT(uint64_t, o, 0x98) < (uint64_t)(int64_t)v) AT(uint64_t, o, 0x98) = (uint64_t)(int64_t)v;
    int32_t g = 0; SIG2E_GETINT(dev, 0x50, &g);
    { uint64_t x = AT(uint64_t, o, 0x98), a = (uint64_t)(int64_t)g; if (x % a) AT(uint64_t, o, 0x98) = (x + a - 1) / a * a; }
    int32_t t = 0; SIG2E_GETINT(dev, 0x56, &t);
    if (AT(uint64_t, o, 0xa0) < (uint64_t)(int64_t)t) AT(uint64_t, o, 0xa0) = (uint64_t)(int64_t)t;
    uint64_t qb[9];   // (an NVNqueueBuilder, on the stack)
    NVNCALL_GOT(0x2614a30, nvnQueueBuilderSetDevice, void (*)(void *, void *))(qb, dev);
    NVNCALL_GOT(0x2614a28, nvnQueueBuilderSetDefaults, void (*)(void *))(qb);
    NVNCALL_GOT(0x2614a38, nvnQueueBuilderSetCommandMemorySize, void (*)(void *, uint64_t))(qb, AT(uint64_t, o, 0x98));
    NVNCALL_GOT(0x2614a48, nvnQueueBuilderSetCommandFlushThreshold, void (*)(void *, uint64_t))(qb, AT(uint64_t, o, 0xa0));
    NVNCALL_GOT(0x2614a60, nvnQueueInitialize, uint8_t (*)(void *, const void *))(o + 0x1f0, qb);
    GR_FN(0x189c390, void (*)(void *, void *, void *))(o + 0x21f0, o + 0x1f0, SIG2E_GOT(0x26155e8));
    void *arg = AT(void *, *(uint8_t *const *)SIG2E_GOT(0x26154f0), 0x30);
    void *al = AT(void *, o, 8);
    uint8_t *tl = sig2e_push(al);
    uint8_t *x = sig2e_alloc(al, 0x110, 0x10);
    SG_FN(0x5f2bd0, void (*)(void *, int32_t, int32_t, int32_t, void *))(x, 0, 7, 0, arg);
    AT(void *, x, 8) = al; AT(void *, x, 0x10) = x; AT(uint64_t, x, 0x18) = 0x110; AT(uint64_t, x, 0x20) = 0x10;
    AT(uint64_t, tl, 0x80) -= 1;
    if (x) sig2e_addref(x);
    sig2e_drop(o, 0x160);
    AT(void *, o, 0x160) = x;
}

// main+0x5f18c0: the frame's window step. +0x8a0 = 1; when the display mode (*GOT(0x2610910)+0x70) changed from +0xdc, the window +0xe8 gets the crop
//   (0, 0, main+0x5f8300 / +0x5f8380 (this, mode != 0)) and +0xdc the mode; then the window texture acquired through nn (main+0x18a54a0: +0xe0, +0xd8, the
//   frame's sync +0x720 + i*0x58, +0x7d0 + i*0x58), timed (main+0x18fe0b0 / +0x18fe0c0, the span at +0xd0), and the queue a1 waits on that sync (main+0x18a2cb0)
void sig2_gfl_window_frame(uint8_t *o, void *queue) {
    o[0x8a0] = 1;
    uint32_t mode = AT(uint32_t, *(uint8_t *const *)SIG2E_GOT(0x2610910), 0x70);
    if (AT(uint32_t, o, 0xdc) != mode) {
        void *win = AT(void *, o, 0xe8); int32_t on = mode != 0;
        int32_t w = SG_FN(0x5f8300, int32_t (*)(void *, int32_t))(o, on);
        int32_t h = SG_FN(0x5f8380, int32_t (*)(void *, int32_t))(o, on);
        NVNCALL_GOT(0x2615778, nvnWindowSetCrop, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(win, 0, 0, w, h);
        AT(uint32_t, o, 0xdc) = mode;
    }
    uint64_t t0 = GR_FN(0x18fe0c0, uint64_t (*)(uint64_t))(GR_FN(0x18fe0b0, uint64_t (*)(void))());
    int64_t fi = *(const int32_t *)SIG2E_GOT(0x2615500);
    GR_FN(0x18a54a0, void (*)(void *, void *, void *, void *))(o + 0xe0, o + 0xd8, o + 0x720 + fi * 0x58, o + fi * 0x58 + 0x7d0);
    uint64_t t1 = GR_FN(0x18fe0c0, uint64_t (*)(uint64_t))(GR_FN(0x18fe0b0, uint64_t (*)(void))());
    AT(uint64_t, o, 0xd0) = t1 - t0;
    fi = *(const int32_t *)SIG2E_GOT(0x2615500);
    GR_FN(0x18a2cb0, void (*)(void *, void *))(queue, o + 0x720 + fi * 0x58);
}

// main+0x5f3880 and +0x5f38a0 (two identical copies): nvnCommandBufferDownsample on an nn::gfx command buffer object's NVN buffer (+0xb8): NVN's source is a2's
//   NVNtexture (+8), its destination a1's
void sig2_gfl_downsample(uint8_t *o, const uint8_t *a1, const uint8_t *a2) {
    NVNCALL_GOT(0x26157b0, nvnCommandBufferDownsample, void (*)(void *, const void *, const void *))(AT(void *, o, 0xb8), AT(void *, a2, 8), AT(void *, a1, 8));
}

// FNV-1a 64 over n bytes (gfl's inline key hash)
static uint64_t sig2e_fnv(const uint8_t *p, int n) { uint64_t h = 0xcbf29ce484222645ull; for (int i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull; return h; }

// main+0x5f8410: a gfl descriptor-pool owner's constructor (base main+0x5f8770; vtable *GOT(0x26157c8) +0x10 / +0x40 at +0 / +0x48). Three containers at
//   +0x140 / +0x160 / +0x1a0 take the thread's allocator; +0x180 = 1.0f. GetInteger 0x12 (its size) and 0x25 (into the descriptor, which is then cleared: as
//   the game does); the descriptor (nn's info, main+0x189bfc0: kind 2, 0x1000 slots) makes the pool (main+0x5f88a0); the descriptor reset (main+0x189c070)
//   and hashed (FNV-1a over its 32 bytes); a pool object for that hash (main+0x5f8c40, returned through x8) is entered in the map +0x130 (main+0x5f8d80),
//   kept at +0x1b8 (the old one released) and set up (main+0x5fa3c0 (obj, this+0x50, descriptor, hash))
void sig2_gfl_pool_ctor_a(uint8_t *o) {
    SG_FN(0x5f8770, void (*)(void *))(o);
    uint8_t *vt = SIG2E_GOT(0x26157c8);
    AT(void *, o, 0x48) = vt + 0x40; AT(void *, o, 0) = vt + 0x10;
    AT(uint64_t, o, 0x130) = 0; AT(uint64_t, o, 0x138) = 0;
    void *a = sig2e_cur_alloc();
    AT(void *, o, 0x140) = a; AT(uint64_t, o, 0x148) = 0; AT(uint32_t, o, 0x150) = 0; AT(uint64_t, o, 0x158) = 0;
    a = sig2e_cur_alloc();
    AT(void *, o, 0x160) = a; AT(uint64_t, o, 0x168) = 0; AT(uint32_t, o, 0x170) = 0; AT(uint64_t, o, 0x178) = 0;
    AT(uint32_t, o, 0x180) = 0x3f800000; AT(uint64_t, o, 0x188) = 0; AT(uint64_t, o, 0x190) = 0; AT(uint64_t, o, 0x198) = 0;
    a = sig2e_cur_alloc();
    AT(void *, o, 0x1a0) = a; AT(uint64_t, o, 0x1a8) = 0; AT(uint32_t, o, 0x1b0) = 0; AT(uint64_t, o, 0x1b8) = 0;
    int32_t n = 0; SIG2E_GETINT(SIG2E_DEV(), 0x12, &n);
    uint8_t d[0x20];
    SIG2E_GETINT(SIG2E_DEV(), 0x25, (int32_t *)(void *)d);
    memset(d, 0, sizeof d);
    GR_FN(0x189bfc0, void (*)(void *))(d);
    d[0] = 2; AT(uint32_t, d, 4) = 0x1000;
    SG_FN(0x5f88a0, void (*)(void *, void *, int32_t))(o, d, n);
    memset(d, 0, sizeof d);
    GR_FN(0x189c070, void (*)(void *))(d);
    uint64_t h = sig2e_fnv(d, 0x20), hk = h;
    sig2e_r32 r = SG_FN(0x5f8c40, sig2e_r32 (*)(void *))(o);
    void *obj = (void *)(uintptr_t)r.v[0];
    *SG_FN(0x5f8d80, void **(*)(void *, uint64_t *))(o + 0x130, &hk) = obj;
    sig2e_drop(o, 0x1b8);
    AT(void *, o, 0x1b8) = obj;
    SG_FN(0x5fa3c0, void (*)(void *, void *, void *, uint64_t))(obj, o + 0x50, d, h);
}

// main+0x5fc750: the other pool owner's constructor (base main+0x5fc830; vtable *GOT(0x2615830)). a1 >= 1 sets the global slot count *GOT(0x2615838);
//   GetInteger 0x11 (its size) and 0x24 (into the descriptor, then cleared); the descriptor (main+0x189bfc0: kind 1, the slot count) makes the pool (main+0x5fc960)
void sig2_gfl_pool_ctor_b(uint8_t *o, int32_t count) {
    SG_FN(0x5fc830, void (*)(void *))(o);
    uint8_t *vt = SIG2E_GOT(0x2615830);
    AT(void *, o, 0) = vt + 0x10; AT(void *, o, 0x48) = vt + 0x40;
    int32_t n = 0;
    if (count >= 1) *(int32_t *)SIG2E_GOT(0x2615838) = count;
    SIG2E_GETINT(SIG2E_DEV(), 0x11, &n);
    uint8_t d[0x20];
    SIG2E_GETINT(SIG2E_DEV(), 0x24, (int32_t *)(void *)d);
    memset(d, 0, sizeof d);
    GR_FN(0x189bfc0, void (*)(void *))(d);
    d[0] = 1; AT(uint32_t, d, 4) = *(const uint32_t *)SIG2E_GOT(0x2615838);
    SG_FN(0x5fc960, void (*)(void *, void *, int32_t))(o, d, n);
}

// main+0x5fa810: a gfl shader container's load (o, a1). +0xa8 = main+0x189bff0(+0x58); its header (main+0x18feb40) has its programs set up through nn
//   (main+0x18a2f10 with the device global); the entry array +0x78 / +0x80 (32-byte entries) resized to the header's count (+0x1c: grown by main+0x5fb010, shrunk
//   with each dropped entry destroyed (main+0x5f6820) and its +8 released); then for each program (the header's +0x20 plus the offset table *GOT(0x26157f0)[header
//   +0x14], 0x40 apart): nn's shader init (main+0x18a3270 (+0x68, device, shader)) and its code (main+0x18a2dd0); with code: GetInteger 0x19 (alignment) and a
//   gfl shader object made from it (main+0x5f1b70 (a1, 1, code, alignment), through x8) moved into the entry, the temporary reset and destroyed
void sig2_gfl_shaders_load(uint8_t *o, void *a1) {
    void *r0 = GR_FN(0x189bff0, void *(*)(void *))(AT(void *, o, 0x58));
    AT(void *, o, 0xa8) = r0;
    uint8_t *hd = GR_FN(0x18feb40, uint8_t *(*)(void *))(r0);
    void *g = SIG2E_GOT(0x26155e8);
    GR_FN(0x18a2f10, void (*)(void *, void *, int64_t, int64_t, int64_t))(hd, g, 0, 0, 0);
    uint8_t *beg = AT(uint8_t *, o, 0x78), *end = AT(uint8_t *, o, 0x80);
    uint64_t want = (uint64_t)(int64_t)AT(int32_t, hd, 0x1c), cnt = (uint64_t)((int64_t)(end - beg) >> 5);
    if (cnt < want) {
        SG_FN(0x5fb010, void (*)(void *, uint64_t))(o + 0x78, want - cnt);
    } else if (cnt > want) {
        uint8_t *ne = beg + want * 32;
        while (end != ne) {
            uint8_t *e = end - 0x20;
            SG_FN(0x5f6820, void (*)(void *))(e);
            void *p = AT(void *, end, -0x18); if (p) { sig2e_release(p); AT(void *, end, -0x18) = NULL; }
            end = e;
        }
        AT(uint8_t *, o, 0x80) = ne;
    }
    if (AT(int32_t, hd, 0x1c) < 1) return;
    const uint64_t *tab = SIG2E_GOT(0x26157f0);
    int64_t i = 0;
    do {
        uint8_t *sh = AT(uint8_t *, AT(uint64_t, hd, 0x20) + tab[hd[0x14]], 0x40 * i);
        GR_FN(0x18a3270, void (*)(void *, void *, void *))(AT(void *, sh, 0x68), g, sh);
        void *code = GR_FN(0x18a2dd0, void *(*)(void *, void *))(sh, g);
        if (code) {
            int32_t al;
            SIG2E_GETINT(*(void *const *)g, 0x19, &al);
            sig2e_r32 t = SG_FN(0x5f1b70, sig2e_r32 (*)(void *, int32_t, void *, int64_t))(a1, 1, code, (int64_t)al);
            uint8_t *e = AT(uint8_t *, o, 0x78) + 0x20 * i;
            AT(uint64_t, e, 0) = t.v[0];
            void *p = AT(void *, e, 8); if (p) { sig2e_release(p); AT(void *, e, 8) = NULL; }
            AT(uint64_t, e, 8) = t.v[1]; t.v[1] = 0;
            AT(uint64_t, e, 0x10) = t.v[2]; AT(uint64_t, e, 0x18) = t.v[3];
            p = (void *)(uintptr_t)t.v[1]; t.v[0] = 0; t.v[1] = 0;
            if (p) sig2e_release(p);
            t.v[2] = (uint64_t)-1; t.v[3] = 0;
            SG_FN(0x5f6820, void (*)(void *))(&t);
            p = (void *)(uintptr_t)t.v[1]; if (p) { sig2e_release(p); t.v[1] = 0; }
        }
        i++;
    } while (i < AT(int32_t, hd, 0x1c));
}

// main+0x629ff0: a gfl pass's shader bind on the frame's nn::gfx command buffer object (a1+0x58 + frame * 0x170): with a scratch requirement (main+0x5faaa0
//   (+8, +0x118): +0x10 offset (not negative), +0x18 size), SetShaderScratchMemory on its NVN buffer (+0xb8) with the pool main+0x5f6880 gives; then nn's
//   SetShader (main+0x189d180: +0x110's shader +0x68 or NULL, the stage bits +0x11c)
void sig2_gfl_shader_scratch(uint8_t *o, uint8_t *a1) {
    if (AT(void *, o, 8)) {
        uint8_t *r = SG_FN(0x5faaa0, uint8_t *(*)(void *, uint32_t))(AT(void *, o, 8), AT(uint32_t, o, 0x118));
        if (AT(int64_t, r, 0x10) >= 0) {
            int64_t fi = *(const int32_t *)SIG2E_GOT(0x2615500);
            void *cb = AT(void *, AT(uint8_t *, a1, 0x58) + fi * 0x170, 0xb8);
            void *pool = *SG_FN(0x5f6880, void **(*)(void *))(r);
            NVNCALL_GOT(0x2614750, nvnCommandBufferSetShaderScratchMemory, void (*)(void *, void *, int64_t, uint64_t))(cb, pool, AT(int64_t, r, 0x10), AT(uint64_t, r, 0x18));
        }
    }
    uint8_t *sh = AT(uint8_t *, o, 0x110); uint32_t st = AT(uint32_t, o, 0x11c);
    int64_t fi = *(const int32_t *)SIG2E_GOT(0x2615500);
    GR_FN(0x189d180, void (*)(void *, void *, uint32_t))(AT(uint8_t *, a1, 0x58) + fi * 0x170, sh ? AT(void *, sh, 0x68) : NULL, st);
}

// main+0x66a170: a gfl screen pass's resize (o, width, height). Its four objects (+0x90 / +0x98 / +0x88 / +0x60) released, +0x1d1 = 0, +0x54 / +0x58 = the size.
//   A 0x140-byte constant buffer (main+0x66a7e0 (obj, 4, 0x60, *GOT(0x26154f0)+0x10), vtable *GOT(0x2616098)) at +0x60: its 0x60 bytes (main+0x5f6800 maps)
//   get a quad's vertices scaled by the aspect correction ((w/h) / (display w/h): main+0x5f82b0 / +0x5f8330 of *GOT(0x2610910)+0x168), flushed and unmapped
//   through nn (main+0x189c8a0 / +0x189c890). GetInteger 0x38 (an alignment) sizes a 0x140-byte buffer object at +0x88 (main+0x699060 (obj, 3, size,
//   ...), vtable *GOT(0x26160a0)): (align-rounded width) * height * 1.5. Two 0x4a8-byte textures (main+0x5fdd90 from a descriptor: full size, then half) at
//   +0x90 / +0x98. +0x1d1 = 1; the constant buffer's +0x58 finished (main+0x5f6810)
void sig2_gfl_screen_resize(uint8_t *o, int32_t w, int32_t h) {
    sig2e_drop(o, 0x90); sig2e_drop(o, 0x98); sig2e_drop(o, 0x88); sig2e_drop(o, 0x60);
    o[0x1d1] = 0;
    void *disp = AT(void *, *(uint8_t *const *)SIG2E_GOT(0x2610910), 0x168);
    AT(int32_t, o, 0x54) = w; AT(int32_t, o, 0x58) = h;
    int32_t dw = SG_FN(0x5f82b0, int32_t (*)(void *))(disp), dh = SG_FN(0x5f8330, int32_t (*)(void *))(disp);
    void *al = AT(void *, o, 8);
    uint8_t *tl = sig2e_push(al);
    float s8 = (float)dw / (float)dh, s9 = (float)w / (float)h;
    uint8_t *cb = sig2e_alloc(al, 0x140, 8);
    void *arg = AT(void *, *(uint8_t *const *)SIG2E_GOT(0x26154f0), 0x10);
    s8 = s9 / s8;
    SG_FN(0x66a7e0, void (*)(void *, int32_t, int32_t, void *))(cb, 4, 0x60, arg);
    uint8_t *vt = SIG2E_GOT(0x2616098);
    AT(void *, cb, 0) = vt + 0x10; AT(void *, cb, 8) = al; AT(void *, cb, 0x48) = vt + 0x50;
    AT(void *, cb, 0x10) = cb; AT(uint64_t, cb, 0x18) = 0x140; AT(uint64_t, cb, 0x20) = 8;
    AT(uint64_t, tl, 0x80) -= 1;
    if (cb) sig2e_addref(cb);
    s9 = -s8;
    sig2e_drop(o, 0x60);
    uint8_t *buf = cb + 0x58;
    AT(void *, o, 0x60) = cb;
    uint8_t *m = SG_FN(0x5f6800, uint8_t *(*)(void *))(buf);
    const uint32_t one = 0x3f800000u, mone = 0xbf800000u;
    AT(float, m, 0) = s9;   AT(uint32_t, m, 4) = one;  AT(uint32_t, m, 8) = 0;     AT(uint32_t, m, 0xc) = one;  AT(uint32_t, m, 0x10) = 0;   AT(uint32_t, m, 0x14) = 0;
    AT(float, m, 0x18) = s9; AT(uint32_t, m, 0x1c) = mone; AT(uint32_t, m, 0x20) = 0; AT(uint32_t, m, 0x24) = one; AT(uint32_t, m, 0x28) = 0;  AT(uint32_t, m, 0x2c) = one;
    AT(float, m, 0x30) = s8; AT(uint32_t, m, 0x34) = one; AT(uint32_t, m, 0x38) = 0;  AT(uint32_t, m, 0x3c) = one; AT(uint32_t, m, 0x40) = one; AT(uint32_t, m, 0x44) = 0;
    AT(float, m, 0x48) = s8; AT(uint32_t, m, 0x4c) = mone; AT(uint32_t, m, 0x50) = 0; AT(uint32_t, m, 0x54) = one; AT(uint32_t, m, 0x58) = one; AT(uint32_t, m, 0x5c) = one;
    GR_FN(0x189c8a0, void (*)(void *, int64_t, int64_t))(buf, 0, 0x60);
    GR_FN(0x189c890, void (*)(void *))(buf);
    int32_t ga;
    SIG2E_GETINT(SIG2E_DEV(), 0x38, &ga);
    uint32_t A = (uint32_t)w, G = (uint32_t)ga, B = (uint32_t)h;
    void *al2 = AT(void *, o, 8);
    uint8_t *t2 = sig2e_push(al2);
    uint32_t r9 = (A / G) * G - A; r9 = G + r9; r9 = r9 % G; r9 += A; r9 *= B;
    int64_t sz = (int32_t)r9; uint64_t size = (uint64_t)sz + ((uint64_t)sz >> 1);
    uint8_t *vb = sig2e_alloc(al2, 0x140, 8);
    SG_FN(0x699060, void (*)(void *, int32_t, uint64_t, void *))(vb, 3, size, AT(void *, *(uint8_t *const *)SIG2E_GOT(0x26154f0), 0x10));
    vt = SIG2E_GOT(0x26160a0);
    AT(void *, vb, 0) = vt + 0x10; AT(void *, vb, 8) = al2; AT(void *, vb, 0x48) = vt + 0x50;
    AT(void *, vb, 0x10) = vb; AT(uint64_t, vb, 0x18) = 0x140; AT(uint64_t, vb, 0x20) = 8;
    AT(uint64_t, t2, 0x80) -= 1;
    if (vb) sig2e_addref(vb);
    sig2e_drop(o, 0x88);
    AT(void *, o, 0x88) = vb;
    // the texture descriptor (the game's stack sp+8..: its padding bytes are left as zero here)
    uint8_t d[0x40]; memset(d, 0, sizeof d);
    AT(int32_t, d, 0x24) = 8; AT(int32_t, d, 0x28) = 0xb01; AT(int32_t, d, 0x2c) = 1; AT(int32_t, d, 0x30) = 1;
    AT(int32_t, d, 0x14) = w; AT(int32_t, d, 0x18) = h; d[0x34] = 0; AT(int32_t, d, 0x1c) = 0x201; AT(int32_t, d, 0x20) = 8;
    AT(uint32_t, d, 0x38) = 0; AT(int32_t, d, 0x10) = 0x201; AT(uint64_t, d, 0) = 0; AT(int32_t, d, 8) = w; AT(int32_t, d, 0xc) = h;
    void *al3 = AT(void *, o, 8);
    uint8_t *t3 = sig2e_push(al3);
    uint8_t *tx = sig2e_alloc(al3, 0x4a8, 8);
    SG_FN(0x5fdd90, void (*)(void *, void *))(tx, d);
    AT(void *, tx, 8) = al3; AT(void *, tx, 0x10) = tx; AT(uint64_t, tx, 0x18) = 0x4a8; AT(uint64_t, tx, 0x20) = 8;
    AT(uint64_t, t3, 0x80) -= 1;
    if (tx) sig2e_addref(tx);
    sig2e_drop(o, 0x90);
    AT(void *, o, 0x90) = tx;
    AT(int32_t, d, 0x14) = w / 2; AT(int32_t, d, 0x18) = h / 2; AT(int32_t, d, 0x1c) = 0x901;
    memcpy(d + 8, d + 0x14, 12);   // (the half size and 0x901 copied to +8..+0x13)
    void *al4 = AT(void *, o, 8);
    uint8_t *t4 = sig2e_push(al4);
    uint8_t *tx2 = sig2e_alloc(al4, 0x4a8, 8);
    SG_FN(0x5fdd90, void (*)(void *, void *))(tx2, d);
    AT(void *, tx2, 8) = al4; AT(void *, tx2, 0x10) = tx2; AT(uint64_t, tx2, 0x18) = 0x4a8; AT(uint64_t, tx2, 0x20) = 8;
    AT(uint64_t, t4, 0x80) -= 1;
    if (tx2) sig2e_addref(tx2);
    sig2e_drop(o, 0x98);
    AT(void *, o, 0x98) = tx2;
    o[0x1d1] = 1;
    SG_FN(0x5f6810, void (*)(void *))(buf);
}

// main+0x18a6000 / +0x18a6020: BufferImpl / SamplerImpl SetDebugLabel (the NVN object at +8)
void sig2_nn_buffer_label(const uint8_t *o, const char *s) { NVNCALL_GOT(0x2614630, nvnBufferSetDebugLabel, void (*)(void *, const char *))(AT(void *, o, 8), s); }
void sig2_nn_sampler_label(const uint8_t *o, const char *s) { NVNCALL_GOT(0x2614be0, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(AT(void *, o, 8), s); }
