// The game renderer for Legends: Arceus 1.1.1, part 2: Game Freak's command-buffer recording, state, copy and memory functions (main+0x2a8c2a8..0x2abda10),
//   each a host version doing exactly what the game's did, read from the instructions (Ghidra arceus_main.elf, address = main + 0x100000; not the decompile).
//   One function for both stages: every NVN call is a typed gr command where one has NVN's meaning, else NVNCALL (DM_GR=2: the host's nvn<name>, so the game
//   makes no NVN call; else the game's own table entry at main+0x42f0030 + 8 x (index in dm/gfx/nvn/names.txt), as the game called it).
//   GF's table ends at main+0x42f1080 (523 entries, filled by main+0x2a8e180); the two words after it are not names.txt's: main+0x42f1088 holds
//   nvnDeviceGetProcAddress and main+0x42f1090 nvnDeviceInitialize (main+0x2a8b6bc loads them through nvnBootstrapLoader).
//
// The record context ctx (0x468 bytes, set up by main+0x2a9cc04(ctx, device)): +0x00 the device object, +0x08 the GF command buffer object, +0x10 its
//   NVNcommandBuffer (CTX_CB), +0x18 the colour NVNtextures [8], +0x58 their views [8], +0x98 / +0xa0 depth texture / view, +0xa8 a byte, +0xac viewports [16] {x, y, w, h}
//   (floats), +0x12c scissors [8] {x, y, w, h}, +0x1ac depth bounds on (+0x1b0 / +0x1b4 min / max), +0x360.. cached state references {u8 valid; key} (+0x360 polygon,
//   +0x370 multisample, +0x380 depth-stencil, +0x3a8 colour, +0x3b8 channel mask, +0x3c8 + 0x10 x k blend k), +0x390.. stencil value mask / mask / ref (front, back),
//   +0x448 blend colour, +0x458 alpha ref, +0x45c polygon offset (factor, units, clamp).
#include "gr.h"
#include "gr_cl.h"
#include <string.h>
#include <pthread.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);

#define CTX_CB(ctx) (*(void **)((uint8_t *)(ctx) + 0x10))
#define U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define F32(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define VFN(o, off, type) ((type)(*(void **)(PTR(o, 0) + (off))))   // a virtual function of a C++ object (its vtable at +0)

// a ring object's entry for this frame (the device's frame counter +0x98 -> +0x138 modulo the count at +0xa0, a mask for 1 or 2; resolved by main+0x2ac0470)
static uint8_t *arc2_ring(const uint8_t *obj) {
    uint64_t fc = U64(PTR(obj, 0x98), 0x138); uint32_t rn = U32(obj, 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    return GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)i, obj + 0x58);
}
// a ring entry's object, or NULL when the entry is not valid ({u8 valid; obj *})
static uint8_t *arc2_obj(const uint8_t *e) { return e[0] ? PTR(e, 8) : NULL; }
// a cached reference differs from a new one: both valid and another key, or only one valid
static int arc2_differs(const uint8_t *c, const uint8_t *e) { return c[0] && e[0] ? U64(c, 8) != U64(e, 8) : (c[0] | e[0]) != 0; }

// nn::os (the SDK's, through main's PLT): GetCurrentThread, WaitLightEvent, SignalLightEvent; and the game's lock word idiom (a CAS of 0 to the current thread,
//   waiting on the light event beside it while held)
static void arc2_lock(uint8_t *word, uint8_t *ev) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    for (;;) {
        uint64_t exp = 0;
        if (__atomic_compare_exchange_n((uint64_t *)word, &exp, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        GR_FN(0x32a4540, void (*)(void *))(ev);
    }
}
static void arc2_unlock(uint8_t *word, uint8_t *ev) { __atomic_store_n((uint64_t *)word, 0, __ATOMIC_RELEASE); GR_FN(0x32a4550, void (*)(void *))(ev); }

// the guest's tpidr_el0 (its ELF TLS block): the value the game's patched `mrs xN, tpidr_el0` reads (dm/host/loader.c dm_slot_set, slot KTLS)
extern pthread_key_t g_keytls;
static uint8_t *arc2_guest_tp(void) {
#ifdef __ANDROID__
    uint64_t *tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    return (uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)tp[2])[1 + 1];   // (the slot block in bionic's application slot; entry 1 + DM_SLOT_KTLS)
#else
    return (uint8_t *)pthread_getspecific(g_keytls);
#endif
}
// Game Freak's allocator free, as inlined everywhere here: alloc->vt[0xc0]() bit 0 asks for the thread's deferral check: the thread-local block at tp+0x80078
//   (its flag byte tp+0x38d488, set once with a zeroed pair at tp+0x38d478 and __cxa_thread_atexit(main+0x2acbe54, tp+0x80078, main+0x401a000)); while its
//   count tp+0x38d480 is 1 or more the free is deferred (main+0x2acc824(alloc, p, size, align)); else alloc->vt[0x18](alloc, p, size, align)
static void arc2_free(uint8_t *alloc, void *p, uint64_t size, uint64_t align) {
    if (VFN(alloc, 0xc0, uint32_t (*)(void *))(alloc) & 1) {
        uint8_t *tp = arc2_guest_tp();
        if (!tp[0x38d488]) {
            tp[0x38d488] = 1; memset(tp + 0x38d478, 0, 16);
            GR_FN(0x32a4530, int (*)(void *, void *, void *))(g_gr_main + 0x2acbe54, tp + 0x80078, g_gr_main + 0x401a000);   // __cxa_thread_atexit
        }
        if (I32(tp, 0x38d480) >= 1) { GR_FN(0x2acc824, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    }
    VFN(alloc, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align);
}
// a 32-byte {?, refcounted object, ?, ?} element's destructor, as inlined in main+0x2a9f690: obj->vt[0x30](obj, e), the first two words cleared, the object
//   word reread (its references dropped through +0x50 when still set: obj->vt[0x10] at zero), +0x10 = -1, +0x18 = 0
static void arc2_drop(uint8_t *o) { if (o && __atomic_sub_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL) == 0) VFN(o, 0x10, void (*)(void *))(o); }
static void arc2_elem_destroy(uint8_t *e) {
    uint8_t *o = PTR(e, 8); if (!o) return;
    VFN(o, 0x30, void (*)(void *, void *))(o, e);
    o = PTR(e, 8); U64(e, 0) = 0; U64(e, 8) = 0;   // (the object word reread before it is cleared, then its reference dropped: main+0x2a9f8e8)
    arc2_drop(o);
    o = PTR(e, 8); U64(e, 0x10) = ~0ull; U64(e, 0x18) = 0;
    arc2_drop(o);
}

// ---------- main+0x2ab04cc SetRenderTargets(ps, ctx). ps+0x00..+0x08: colour entries of 0x28 bytes {u32 index; +8 ring object; +0x10 int ring index (< 0: this
//   frame's); +0x18 a view reference}. Each: ctx+0x58 + 8 x index = the view (main+0x2a7f96c(*ctx, ref) when ref valid, else NULL); with a ring object and a valid
//   entry: ctx+0x18 + 8 x index = its NVNtexture (obj+0x48), viewport index = {0, 0, w, h} (floats, obj+0x70 / +0x78) and scissor index = {0, 0, w, h}; else the
//   texture slot = NULL; ctx+0xa8 = 1 after each. Then the depth (ps+0x38 ring object, ps+0x40 view reference): ctx+0xa0 = its view, ctx+0x98 = its texture
//   (viewport / scissor 0 from it when colour 0 has no texture). SetRenderTargets(8, ctx+0x18, ctx+0x58, depth, depth view) between ctx+0xa8 = 1 and = 0 ----------
static void arc2_full_vp_sc(uint8_t *ctx, uint32_t idx, const uint8_t *t) {
    uint8_t *v = ctx + 4 * (uint64_t)(uint32_t)(idx << 2);
    U64(v, 0xac) = 0; F32(v, 0xb4) = (float)U64(t, 0x70); F32(v, 0xb8) = (float)U64(t, 0x78);
    U64(v, 0x12c) = 0; U32(v, 0x134) = (uint32_t)U64(t, 0x70); U32(v, 0x138) = (uint32_t)U64(t, 0x78);
}
void arc2_set_render_targets(const uint8_t *ps, uint8_t *ctx) {
    for (const uint8_t *e = PTR(ps, 0), *end = PTR(ps, 8); e != end; e += 0x28) {
        const uint8_t *ro = PTR(e, 8); uint32_t idx = U32(e, 0);
        if (!ro) {
            U64(ctx, 0x58 + 8 * (uint64_t)idx) = e[0x18] ? (uint64_t)(uintptr_t)GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), e + 0x18) : 0;
            U64(ctx, 0x18 + 8 * (uint64_t)idx) = 0;
        } else {
            int64_t ri = I32(e, 0x10); uint8_t *r;
            if (ri >= 0) r = GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))(ri, ro + 0x58);
            else r = arc2_ring(ro);
            U64(ctx, 0x58 + 8 * (uint64_t)idx) = e[0x18] ? (uint64_t)(uintptr_t)GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), e + 0x18) : 0;
            if (!r[0]) U64(ctx, 0x18 + 8 * (uint64_t)idx) = 0;
            else { const uint8_t *t = PTR(r, 8); U64(ctx, 0x18 + 8 * (uint64_t)idx) = U64(t, 0x48); arc2_full_vp_sc(ctx, idx, t); }
        }
        ctx[0xa8] = 1;
    }
    const uint8_t *dob = PTR(ps, 0x38); uint8_t dv = 0; const uint8_t *dt = NULL;
    if (dob) { const uint8_t *r = arc2_ring(dob); dv = r[0]; dt = PTR(r, 8); }
    void *dview = ps[0x40] ? GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), ps + 0x40) : NULL;
    U64(ctx, 0xa0) = (uint64_t)(uintptr_t)dview;
    void *dtex = NULL;
    if (dv) { dtex = PTR(dt, 0x48); U64(ctx, 0x98) = (uint64_t)(uintptr_t)dtex; if (!U64(ctx, 0x18)) arc2_full_vp_sc(ctx, 0, dt); }
    else U64(ctx, 0x98) = 0;
    ctx[0xa8] = 1;
    NVNCALL(0x42f0e78, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, const void *, const void *, const void *, const void *))
        (CTX_CB(ctx), 8, ctx + 0x18, ctx + 0x58, dtex, dview);
    ctx[0xa8] = 0;
}

// ---------- The state functions. A state reference {u8 valid; key} is bound when it differs from its cache in ctx (arc2_differs); the cache takes it; when valid
//   the NVN state object main+getter(*ctx, ref) gives is bound ----------
typedef void (*arc2_bind_t)(void *, const void *);
static void arc2_ref(uint8_t *ctx, const uint8_t *ref, uint32_t cache, uint32_t getter, arc2_bind_t bind) {
    if (!arc2_differs(ctx + cache, ref)) return;
    memcpy(ctx + cache, ref, 16);
    if (!ref[0]) return;
    const void *st = GR_FN(getter, const void *(*)(void *, const uint8_t *))(PTR(ctx, 0), ref);
    bind(CTX_CB(ctx), st);
}
#define BIND_POLY    NVNCALL(0x42f0be0, nvnCommandBufferBindPolygonState, arc2_bind_t)
#define BIND_DS      NVNCALL(0x42f0be8, nvnCommandBufferBindDepthStencilState, arc2_bind_t)
#define BIND_COLOR   NVNCALL(0x42f0bd0, nvnCommandBufferBindColorState, arc2_bind_t)
#define BIND_CHMASK  NVNCALL(0x42f0bc8, nvnCommandBufferBindChannelMaskState, arc2_bind_t)
#define BIND_BLEND   NVNCALL(0x42f0bc0, nvnCommandBufferBindBlendState, arc2_bind_t)
#define BIND_MS      NVNCALL(0x42f0bd8, nvnCommandBufferBindMultisampleState, arc2_bind_t)
// SetScissors(first, n, rects) as gr's command (its meaning: rects first.. first + n - 1)
static void arc2_scissors(void *cb, int32_t first, int32_t n, const void *r) {
    grc_scissors *g = first >= 0 && n >= 0 && first + n <= 16 ? gr_nvn_put(cb, GRC_SCISSORS, sizeof *g) : NULL;
    if (g) { g->first = first; g->n = n; memcpy(g->r, r, 16 * (size_t)n); return; }
    NVNCALL(0x42f0d48, nvnCommandBufferSetScissors, void (*)(void *, int32_t, int32_t, const void *))(cb, first, n, r);
}
// main+0x2ab8290 (ps, ctx, def): the material's render state; each reference is ps's own when its valid byte is set, else the default's (def: the pass's, built by
//   main+0x2abda10). ps: +0x00 polygon, +0x10 polygon offset object (+0xc on) with ps+0x30..+0x38 factor / units / clamp, +0x40 depth-stencil, +0x70 / +0x74 depth
//   bounds (+0x78 on), +0x7c / +0x80 stencil value mask front / back, +0x84 / +0x88 stencil mask, +0x8c / +0x90 stencil ref, +0x98 colour, +0xc8 alpha ref,
//   +0xd0 channel mask, +0x108 + 0x10 x k blend k (8), +0x188 blend colour, +0x198..+0x1a0 scissor entries of 0x14 bytes {u32 index; x, y, w, h}, +0x1d0
//   multisample. def: +0x00 polygon, +0x10 depth-stencil, +0x20 colour, +0x30 channel mask, +0x40 + 0x10 x k blend, +0xc0 scissors set (+0xc4 [8]), +0x148
//   multisample. Getters: main+0x2a7fdb0 polygon, +0x2a80088 depth-stencil, +0x2a801f4 colour, +0x2a80360 channel mask, +0x2a804cc blend, +0x2a7ff1c multisample
void arc2_state(const uint8_t *ps, uint8_t *ctx, const uint8_t *def) {
    arc2_ref(ctx, ps[0] ? ps : def, 0x360, 0x2a7fdb0, BIND_POLY);
    const uint8_t *po = PTR(ps, 0x10);
    if (po && U32(po, 0xc)) {
        float f = F32(ps, 0x30), u = F32(ps, 0x34), c = F32(ps, 0x38);
        if (F32(ctx, 0x45c) != f || F32(ctx, 0x460) != u || F32(ctx, 0x464) != c) {
            F32(ctx, 0x45c) = f; F32(ctx, 0x460) = u; F32(ctx, 0x464) = c;
            NVNCALL(0x42f0dc8, nvnCommandBufferSetPolygonOffsetClamp, void (*)(void *, float, float, float))(CTX_CB(ctx), f, u, c);
        }
    }
    arc2_ref(ctx, ps[0x40] ? ps + 0x40 : def + 0x10, 0x380, 0x2a80088, BIND_DS);
    {   uint8_t on = ps[0x78]; float n = F32(ps, 0x70), f = F32(ps, 0x74);
        if (ctx[0x1ac] != on || (on && (F32(ctx, 0x1b0) != n || F32(ctx, 0x1b4) != f))) {
            ctx[0x1ac] = on; F32(ctx, 0x1b0) = n; F32(ctx, 0x1b4) = f;
            NVNCALL(0x42f0d58, nvnCommandBufferSetDepthBounds, void (*)(void *, uint32_t, float, float))(CTX_CB(ctx), on, n, f);
        } }
    // stencil: (ps offset, ctx cache) for front (face 1) then back (face 2) of each
    static const struct { uint32_t ps, c; } st[3] = { { 0x7c, 0x390 }, { 0x84, 0x394 }, { 0x8c, 0x398 } };
    for (int k = 0; k < 3; k++) for (int face = 1; face <= 2; face++) {
        uint32_t v = U32(ps, st[k].ps + 4 * (face - 1)); uint32_t co = st[k].c + 0xc * (face - 1);
        if (U32(ctx, co) == v) continue;
        void *cb = CTX_CB(ctx);
        if (k == 0) NVNCALL(0x42f0d98, nvnCommandBufferSetStencilValueMask, void (*)(void *, int32_t, uint32_t))(cb, face, v);
        else if (k == 1) NVNCALL(0x42f0da0, nvnCommandBufferSetStencilMask, void (*)(void *, int32_t, uint32_t))(cb, face, v);
        else NVNCALL(0x42f0da8, nvnCommandBufferSetStencilRef, void (*)(void *, int32_t, uint32_t))(cb, face, v);
        U32(ctx, co) = v;
    }
    arc2_ref(ctx, ps[0x98] ? ps + 0x98 : def + 0x20, 0x3a8, 0x2a801f4, BIND_COLOR);
    arc2_ref(ctx, ps[0xd0] ? ps + 0xd0 : def + 0x30, 0x3b8, 0x2a80360, BIND_CHMASK);
    {   float c[4]; memcpy(c, ps + 0x188, 16);
        if (F32(ctx, 0x448) != c[0] || F32(ctx, 0x44c) != c[1] || F32(ctx, 0x450) != c[2] || F32(ctx, 0x454) != c[3]) {
            memcpy(ctx + 0x448, c, 16);
            NVNCALL(0x42f0db0, nvnCommandBufferSetBlendColor, void (*)(void *, const float *))(CTX_CB(ctx), (const float *)(ctx + 0x448));
        } }
    {   float a = F32(ps, 0xc8);
        if (F32(ctx, 0x458) != a) { F32(ctx, 0x458) = a; NVNCALL(0x42f0dd0, nvnCommandBufferSetAlphaRef, void (*)(void *, float))(CTX_CB(ctx), a); } }
    for (int k = 0; k < 8; k++) arc2_ref(ctx, ps[0x108 + 0x10 * k] ? ps + 0x108 + 0x10 * k : def + 0x40 + 0x10 * k, 0x3c8 + 0x10 * k, 0x2a804cc, BIND_BLEND);
    const uint8_t *sb = PTR(ps, 0x198), *se = PTR(ps, 0x1a0);
    if (sb == se) {
        if (def[0xc0] && memcmp(ctx + 0x12c, def + 0xc4, 0x80)) { memcpy(ctx + 0x12c, def + 0xc4, 0x80); arc2_scissors(CTX_CB(ctx), 0, 8, ctx + 0x12c); }
    } else {
        for (const uint8_t *e = sb; e != se; e += 0x14) {
            uint32_t idx = U32(e, 0); uint8_t *d = ctx + 0x12c + 4 * (uint64_t)(uint32_t)(idx << 2);
            memcpy(d, e + 4, 8); U32(d, 8) = U32(e, 0xc); U32(d, 0xc) = U32(e, 0x10);
            arc2_scissors(CTX_CB(ctx), (int32_t)idx, 1, d);
        }
    }
    arc2_ref(ctx, ps[0x1d0] ? ps + 0x1d0 : def + 0x148, 0x370, 0x2a7ff1c, BIND_MS);
}
// main+0x2ab8c1c (unused, ctx, def): the default's references only (polygon, depth-stencil, colour, channel mask, blend 0..7, multisample)
void arc2_state_default(const void *unused, uint8_t *ctx, const uint8_t *def) {
    (void)unused;
    arc2_ref(ctx, def, 0x360, 0x2a7fdb0, BIND_POLY);
    arc2_ref(ctx, def + 0x10, 0x380, 0x2a80088, BIND_DS);
    arc2_ref(ctx, def + 0x20, 0x3a8, 0x2a801f4, BIND_COLOR);
    arc2_ref(ctx, def + 0x30, 0x3b8, 0x2a80360, BIND_CHMASK);
    for (int k = 0; k < 8; k++) arc2_ref(ctx, def + 0x40 + 0x10 * k, 0x3c8 + 0x10 * k, 0x2a804cc, BIND_BLEND);
    arc2_ref(ctx, def + 0x148, 0x370, 0x2a7ff1c, BIND_MS);
}

// ---------- Copies ----------
// main+0x2a9d180 (ctx, src entry, src view ref, src region, dst entry, dst view ref, dst region, flags): CopyTextureToTexture. Regions as GF keeps them: {w, h, d,
//   x, y, z}; NVN's NVNcopyRegion is {x, y, z, w, h, d}
static void arc2_region(int32_t *r, const int32_t *g) { r[0] = g[3]; r[1] = g[4]; r[2] = g[5]; r[3] = g[0]; r[4] = g[1]; r[5] = g[2]; }
void arc2_copy_texture(uint8_t *ctx, const uint8_t *se, const uint8_t *sview, const int32_t *sreg, const uint8_t *de, const uint8_t *dview, const int32_t *dreg, int32_t flags) {
    const uint8_t *s = arc2_obj(se), *d = arc2_obj(de);
    if (!s || !d) return;
    void *st = PTR(s, 0x48), *dt = PTR(d, 0x48);
    if (!st || !dt) return;
    void *sv = GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), sview);
    int32_t sr[6], dr[6]; arc2_region(sr, sreg);
    void *dv = GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), dview);
    arc2_region(dr, dreg);
    NVNCALL(0x42f0e18, nvnCommandBufferCopyTextureToTexture, void (*)(void *, void *, void *, const int32_t *, void *, void *, const int32_t *, int32_t))
        (CTX_CB(ctx), st, sv, sr, dt, dv, dr, flags);
}
// main+0x2aa4fc0 (c, ctx): a copy of kind c+0x74 (0 buffer to texture, 1 texture to buffer, 2 texture to texture, 3 buffer to buffer; others nothing; the game's
//   jump table main+0x3983f60). Source: ring object c+0x00 (view ref c+0x08, region c+0x18); destination: ring object c+0x30 (view ref c+0x38, region c+0x48);
//   c+0x60 the size (buffer to buffer), c+0x68 the source buffer offset (buffer to texture), c+0x70 the flags
void arc2_copy(const uint8_t *c, uint8_t *ctx) {
    uint32_t kind = U32(c, 0x74);
    if (kind > 3) return;
    const uint8_t *r0 = arc2_ring(PTR(c, 0)), *r1 = arc2_ring(PTR(c, 0x30));
    if (kind == 2) { GR_FN(0x2a9d180, void (*)(uint8_t *, const uint8_t *, const uint8_t *, const int32_t *, const uint8_t *, const uint8_t *, const int32_t *, int32_t))
        (ctx, r0, c + 8, (const int32_t *)(c + 0x18), r1, c + 0x38, (const int32_t *)(c + 0x48), I32(c, 0x70)); return; }
    const uint8_t *a = arc2_obj(r0), *b = arc2_obj(r1);
    if (kind == 0) {   // buffer a -> texture b
        if (!a || !b || !PTR(a, 0x20)) return;
        void *tex = PTR(b, 0x48); if (!tex) return;
        int32_t fl = I32(c, 0x70);
        void *view = GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), c + 0x38);
        int32_t r[6]; arc2_region(r, (const int32_t *)(c + 0x48));
        NVNCALL(0x42f0e08, nvnCommandBufferCopyBufferToTexture, void (*)(void *, uint64_t, void *, void *, const int32_t *, int32_t))
            (CTX_CB(ctx), U64(a, 0x40) + U64(c, 0x68), tex, view, r, fl);
    } else if (kind == 1) {   // texture a -> buffer b
        if (!a || !b) return;
        void *tex = PTR(a, 0x48); if (!tex || !PTR(b, 0x20)) return;
        int32_t fl = I32(c, 0x70);
        void *view = GR_FN(0x2a7f96c, void *(*)(void *, const void *))(PTR(ctx, 0), c + 8);
        int32_t r[6]; arc2_region(r, (const int32_t *)(c + 0x18));
        NVNCALL(0x42f0e10, nvnCommandBufferCopyTextureToBuffer, void (*)(void *, void *, void *, const int32_t *, uint64_t, int32_t))
            (CTX_CB(ctx), tex, view, r, U64(b, 0x40), fl);
    } else {   // buffer a -> buffer b (the host's NVN ignores the flags, as gr's command)
        if (!a || !b || !PTR(a, 0x20) || !PTR(b, 0x20)) return;
        void *cb = CTX_CB(ctx); uint64_t src = U64(a, 0x40), dst = U64(b, 0x40), n = U64(c, 0x60);
        grc_copy_buffer *g = gr_nvn_put(cb, GRC_COPY_BUFFER, sizeof *g);
        if (g) *g = (grc_copy_buffer){ dst, src, n };
        else NVNCALL(0x42f0e20, nvnCommandBufferCopyBufferToBuffer, void (*)(void *, uint64_t, uint64_t, uint64_t, int32_t))(cb, src, dst, n, I32(c, 0x70));
    }
}

// ---------- Command and control memory (the NVN memory callback main+0x2a9f680 sends here; main+0x2aac564 / +0x2abda10 call them before each recording).
//   cb: the GF command buffer object (the NVNcommandBuffer at +0; +0x118 command chunk size, +0x120 control chunk size, +0x128 the control allocator, +0x130 two
//   command pool allocators (+0x148 picks: the other one), +0x138 the NVNdevice, +0x140 / +0x144 chunks used this recording). Chunks are kept in vectors
//   (32-byte elements) and reused from the start at every recording (main+0x2aac564 zeroes +0x140) ----------
// vector growth, as libc++ inlined it: n + 1 within the maximum (+max: the allocator holder's next word), capacity doubled (or n + 1), from alloc->vt[0x10]
static uint64_t arc2_grow_cap(uint8_t *cb, uint32_t vec, uint32_t maxw, uint64_t *n) {
    uint8_t *b = PTR(cb, vec), *e = PTR(cb, vec + 8), *cap = PTR(cb, vec + 0x10);
    *n = (uint64_t)((int64_t)(e - b) >> 5);
    uint64_t mx = U64(cb, maxw); if (mx >= 0x7fffffffffffffffull) mx = 0x7fffffffffffffffull;
    if (mx < *n + 1) { GR_FN(0x32a31a0, void (*)(void *))(cb + vec); __builtin_unreachable(); }   // (length_error: does not return)
    uint64_t cc = (uint64_t)((int64_t)(cap - b) >> 5);
    if (cc < mx >> 1) { uint64_t two = (uint64_t)((int64_t)(cap - b) >> 4); mx = two < *n + 1 ? *n + 1 : two; }
    return mx;
}
static uint8_t *arc2_alloc(uint8_t *alloc, uint64_t size, uint64_t align) {
    uint8_t *p = VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, align);
    if (!p) VFN(alloc, 0xb8, void (*)(void *))(alloc);   // (out of memory)
    return p;
}
// main+0x2a9f690: the next command chunk. Reused (+0xa8 vector, index +0x140) or a new one from the pool allocator (vt[0x28](size, alignment: DeviceGetInteger
//   COMMAND_BUFFER_COMMAND_ALIGNMENT (0x13)), a 32-byte {?, memory pool object (vt[0x68]: its NVNmemoryPool), offset, ?}, pushed (element copy main+0x2a61974);
//   AddCommandMemory(pool, offset, +0x118)
void arc2_add_command_memory(uint8_t *cb) {
    uint32_t i = U32(cb, 0x140); U32(cb, 0x140) = i + 1;
    uint8_t *b = PTR(cb, 0xa8);
    typedef void (*add_t)(void *, void *, uint64_t, uint64_t);
    if ((uint64_t)(i + 1) <= (uint64_t)((int64_t)(PTR(cb, 0xb0) - b) >> 5)) {
        uint8_t *e = b + 32 * (uint64_t)i; uint8_t *o = PTR(e, 8);
        void *pool = o ? VFN(o, 0x68, void *(*)(void *))(o) : NULL;
        NVNCALL(0x42f0b60, nvnCommandBufferAddCommandMemory, add_t)(cb, pool, U64(e, 0x10), U64(cb, 0x118));
        return;
    }
    int32_t align = 0;
    NVNCALL(0x42f0068, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(PTR(cb, 0x138), 0x13, &align);   // (a query)
    uint8_t *pa = PTR(PTR(cb, 0x130), 8 * (uint64_t)(cb[0x148] ^ 1));
    uint8_t R[32] __attribute__((aligned(16)));
    { struct r32 { uint64_t w[4]; } (*f)(void *, uint64_t, int64_t) = VFN(pa, 0x28, struct r32 (*)(void *, uint64_t, int64_t));   // (returns 32 bytes through x8)
      struct r32 v = f(pa, U64(cb, 0x118), (int64_t)align); memcpy(R, &v, 32); }
    uint8_t *o = PTR(R, 8);
    void *pool = o ? VFN(o, 0x68, void *(*)(void *))(o) : NULL;
    NVNCALL(0x42f0b60, nvnCommandBufferAddCommandMemory, add_t)(cb, pool, U64(R, 0x10), U64(cb, 0x118));
    uint8_t *ah = cb + 0xc0;   // (the allocator holder: the element copies get it)
    typedef void (*cpy_t)(void *, void *, void *);
    if (PTR(cb, 0xb0) < PTR(cb, 0xb8)) {
        GR_FN(0x2a61974, cpy_t)(ah, PTR(cb, 0xb0), R); U64(cb, 0xb0) += 0x20;
    } else {
        uint64_t n, nc = arc2_grow_cap(cb, 0xa8, 0xc8, &n);
        uint8_t *nb = nc ? arc2_alloc(PTR(ah, 0), nc << 5, 8) : NULL;
        uint8_t *pos = nb + (n << 5), *ncap = nb + (nc << 5), *nend = pos + 0x20;
        GR_FN(0x2a61974, cpy_t)(ah, pos, R);
        uint8_t *ob = PTR(cb, 0xa8), *oe = PTR(cb, 0xb0);
        for (uint8_t *s = oe; s != ob; ) { pos -= 0x20; s -= 0x20; GR_FN(0x2a61974, cpy_t)(ah, pos, s); }
        U64(cb, 0xa8) = (uint64_t)(uintptr_t)pos; U64(cb, 0xb0) = (uint64_t)(uintptr_t)nend;
        uint8_t *ocap = PTR(cb, 0xb8); U64(cb, 0xb8) = (uint64_t)(uintptr_t)ncap;
        for (uint8_t *s = oe; s != ob; ) { s -= 0x20; arc2_elem_destroy(s); }
        if (ob) arc2_free(PTR(ah, 0), ob, (uint64_t)(ocap - ob), 8);
    }
    arc2_elem_destroy(R);
}
// main+0x2a9faf0: the next control chunk. Reused (+0xe0 vector of {memory, allocator, size, alignment}, index +0x144) or a new one: +0x128's vt[0x10](+0x120,
//   alignment: DeviceGetInteger COMMAND_BUFFER_CONTROL_ALIGNMENT (0x14)); AddControlMemory(memory, +0x120); pushed (element move main+0x2aa04a8; a reallocation's
//   old storage freed through the split buffer main+0x2aa058c); the local's memory, still owned, freed (arc2_free with its own size and alignment)
void arc2_add_control_memory(uint8_t *cb) {
    uint32_t i = U32(cb, 0x144); U32(cb, 0x144) = i + 1;
    uint8_t *b = PTR(cb, 0xe0);
    typedef void (*add_t)(void *, void *, uint64_t);
    if ((uint64_t)(i + 1) <= (uint64_t)((int64_t)(PTR(cb, 0xe8) - b) >> 5)) {
        NVNCALL(0x42f0b68, nvnCommandBufferAddControlMemory, add_t)(cb, PTR(b, 32 * (uint64_t)i), U64(cb, 0x120));
        return;
    }
    int32_t align = 0;
    NVNCALL(0x42f0068, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(PTR(cb, 0x138), 0x14, &align);   // (a query)
    uint64_t size = U64(cb, 0x120); uint8_t *al = PTR(cb, 0x128);
    uint8_t *mem = VFN(al, 0x10, uint8_t *(*)(void *, uint64_t, int64_t))(al, size, (int64_t)align);
    uint64_t R[4] = { (uint64_t)(uintptr_t)mem, (uint64_t)(uintptr_t)al, size, (uint64_t)(int64_t)align };
    NVNCALL(0x42f0b68, nvnCommandBufferAddControlMemory, add_t)(cb, mem, U64(cb, 0x120));
    uint8_t *ah = cb + 0xf8;
    typedef void (*mv_t)(void *, void *, void *);
    if (PTR(cb, 0xe8) < PTR(cb, 0xf0)) {
        GR_FN(0x2aa04a8, mv_t)(ah, PTR(cb, 0xe8), R); U64(cb, 0xe8) += 0x20;
    } else {
        uint64_t n, nc = arc2_grow_cap(cb, 0xe0, 0x100, &n);
        uint64_t sb[5];   // the split buffer {first, begin, end, capacity end, allocator holder}
        sb[3] = 0; sb[4] = (uint64_t)(uintptr_t)ah;
        uint8_t *nb = nc ? arc2_alloc(PTR(ah, 0), nc << 5, 8) : NULL;
        uint8_t *pos = nb + (n << 5), *ncap = nb + (nc << 5);
        sb[3] = (uint64_t)(uintptr_t)ncap; sb[0] = (uint64_t)(uintptr_t)nb; sb[1] = (uint64_t)(uintptr_t)pos;
        GR_FN(0x2aa04a8, mv_t)(ah, pos, R);
        uint8_t *nend = pos + 0x20; sb[2] = (uint64_t)(uintptr_t)nend;
        uint8_t *ob = PTR(cb, 0xe0), *oe = PTR(cb, 0xe8);
        if (oe != ob) {
            for (uint8_t *s = oe; s != ob; ) { pos -= 0x20; s -= 0x20; GR_FN(0x2aa04a8, mv_t)(ah, pos, s); }
            sb[1] = (uint64_t)(uintptr_t)pos;
            ob = PTR(cb, 0xe0); oe = PTR(cb, 0xe8);
        }
        U64(cb, 0xe0) = (uint64_t)(uintptr_t)pos; U64(cb, 0xe8) = (uint64_t)(uintptr_t)nend;
        sb[1] = (uint64_t)(uintptr_t)ob; sb[2] = (uint64_t)(uintptr_t)oe;
        uint64_t ocap = U64(cb, 0xf0); U64(cb, 0xf0) = (uint64_t)(uintptr_t)ncap;
        sb[3] = ocap; sb[0] = (uint64_t)(uintptr_t)ob;
        GR_FN(0x2aa058c, void (*)(void *))(sb);
    }
    void *p = (void *)(uintptr_t)R[0]; R[0] = 0;
    if (p) arc2_free((uint8_t *)(uintptr_t)R[1], p, R[2], R[3]);
}

// ---------- Recording ----------
// a GF command buffer object's ring slot for this frame (obj+vec: entries of 0x18 {u8 valid; cb object; u8 dirty}; two: frame & 1, else frame % n), kept at +idx;
//   an empty slot gets a new command buffer object from main+0x2a9e938(dev+0x6100, {dev+8, dev+0x6098, dev+0x10}) and obj+owner = dev
static uint8_t *arc2_slot(uint8_t *obj, uint32_t vec, uint32_t idxw, uint32_t owner, uint8_t *dev, uint64_t frame, uint8_t *args) {
    uint64_t bytes = U64(obj, vec + 8) - U64(obj, vec);
    uint32_t i = bytes == 0x30 ? (uint32_t)(frame & 1) : (uint32_t)(frame - frame / (bytes / 0x18) * (bytes / 0x18));
    U32(obj, idxw) = i;
    if (!U8(PTR(obj, vec), 0x18 * (uint64_t)i)) {
        U64(args, 0) = U64(dev, 8); U64(args, 8) = U64(dev, 0x6098); U64(args, 0x10) = (uint64_t)(uintptr_t)(dev + 0x10);
        struct r16 { uint64_t a, b; } r = GR_FN(0x2a9e938, struct r16 (*)(void *, void *))(PTR(dev, 0x6100), args);
        memcpy(PTR(obj, vec) + 0x18 * (uint64_t)U32(obj, idxw), &r, 16);
        U64(obj, owner) = (uint64_t)(uintptr_t)dev;
    }
    return PTR(obj, vec) + 0x18 * (uint64_t)U32(obj, idxw);
}
// a slot's command buffer starts recording: +0x140 = 0 (its chunks reused from the first), a command and a control chunk, ctx+8 = it, ctx+0x10 = it, BeginRecording
static void arc2_begin(uint8_t *ctx, uint8_t *e) {
    uint8_t *cb = PTR(e, 8);
    U64(cb, 0x140) = 0;
    GR_FN(0x2a9f690, void (*)(uint8_t *))(cb);
    GR_FN(0x2a9faf0, void (*)(uint8_t *))(cb);
    U64(ctx, 8) = (uint64_t)(uintptr_t)cb;
    if (!cb) return;
    U64(ctx, 0x10) = (uint64_t)(uintptr_t)cb;
    NVNCALL(0x42f0ba0, nvnCommandBufferBeginRecording, void (*)(void *))(cb);
}
#define BARRIER(cb, bits) NVNCALL(0x42f0eb0, nvnCommandBufferBarrier, void (*)(void *, int32_t))(cb, bits)
#define RESET_COUNTER(cb, t) NVNCALL(0x42f0e58, nvnCommandBufferResetCounter, void (*)(void *, int32_t))(cb, t)
#define REPORT_COUNTER(cb, t, a) NVNCALL(0x42f0e50, nvnCommandBufferReportCounter, void (*)(void *, int32_t, uint64_t))(cb, t, a)
// a counter object c {+8 the NVN counter type (0x10: timestamp), +0x10 its ring buffer}: ResetCounter unless the type is 0 or 0x10, then ReportCounter at the
//   buffer's start; at the end ReportCounter (type, or 0 for 0x10) at +0x10
static void arc2_counter_begin(uint8_t *ctx, const uint8_t *c) {
    if ((U32(c, 8) | 0x10) != 0x10) RESET_COUNTER(CTX_CB(ctx), I32(c, 8));
    const uint8_t *r = arc2_ring(PTR(c, 0x10));
    if (r[0] && PTR(r, 8)) REPORT_COUNTER(CTX_CB(ctx), I32(c, 8), U64(PTR(r, 8), 0x40));
}
static void arc2_counter_end(uint8_t *ctx, const uint8_t *c) {
    int32_t t = U32(c, 8) == 0x10 ? 0 : I32(c, 8);
    const uint8_t *r = arc2_ring(PTR(c, 0x10));
    if (r[0] && PTR(r, 8)) REPORT_COUNTER(CTX_CB(ctx), t, U64(PTR(r, 8), 0x40) + 0x10);
}
static void arc2_ubo(uint8_t *ctx, const uint8_t *p) {   // p+0x148 a uniform ring object bound for stage bits p+0x140, slot p+0x144 (main+0x2a9cd4c)
    const uint8_t *r = arc2_ring(PTR(p, 0x148));
    GR_FN(0x2a9cd4c, void (*)(uint8_t *, uint32_t, int32_t, const uint8_t *))(ctx, U32(p, 0x140), I32(p, 0x144), r);
}

// main+0x2aac564 (obj, dev, frame): bake a draw object's command buffer. Its resources' dirty bytes cleared (+0x78 / +0xb0 entries of 0x18: main+0x2ac05e4(e+8, 0)),
//   its counter (+0x210) prepared (main+0x2aa457c); the slot (+0x238, index +0x270, owner +0x230); nothing when neither the slot's dirty byte (+0x10) nor a
//   callback (+0x280) asks. Then main+0x2ab814c(obj, dev), the context, recording: +0x278 and the pass +0x58's barrier (+0xd8 on, +0xdc bits); the counter; the
//   pass begin (main+0x2ab0408 when +0x58); main+0x2ab14cc; images (+0x158 entries of 0x10 {bits, slot, ring object}: main+0x2a9d08c); main+0x2ab1868(obj, ctx, 0);
//   the vertex input (main+0x2ab91c0 when +0x1b0); the draw (main+0x2aaa398 with +0x1d0); a copy (main+0x2aa4fc0 with +0x1f0); the callback +0x280(obj+0x2a0, the
//   slot's 16 bytes); the counter's end; the closing barrier (+0xe0 on, +0xe4 bits); EndRecording into the command buffer object's +0xa0; the slot's dirty byte cleared
void arc2_bake(uint8_t *obj, uint8_t *dev, uint64_t frame) {
    uint8_t ctx[0x470] __attribute__((aligned(16))); uint8_t cpy[16] __attribute__((aligned(16)));
    memset(ctx, 0, sizeof ctx);
    for (uint8_t *e = PTR(obj, 0x78), *end = PTR(obj, 0x80); e != end; e += 0x18) GR_FN(0x2ac05e4, void (*)(void *, int32_t))(PTR(e, 8), 0);
    for (uint8_t *e = PTR(obj, 0xb0), *end = PTR(obj, 0xb8); e != end; e += 0x18) GR_FN(0x2ac05e4, void (*)(void *, int32_t))(PTR(e, 8), 0);
    if (PTR(obj, 0x210)) GR_FN(0x2aa457c, void (*)(void *))(PTR(obj, 0x210));
    uint8_t *e = arc2_slot(obj, 0x238, 0x270, 0x230, dev, frame, ctx);
    if (!e[0x10] && !PTR(obj, 0x280)) return;
    GR_FN(0x2ab814c, void (*)(uint8_t *, uint8_t *))(obj, dev);
    GR_FN(0x2a9cc04, void (*)(uint8_t *, uint8_t *))(ctx, dev);
    e = PTR(obj, 0x238) + 0x18 * (uint64_t)U32(obj, 0x270);
    if (e[0]) arc2_begin(ctx, e);
    const uint8_t *pass = PTR(obj, 0x58);
    if (obj[0x278] && pass && pass[0xd8]) BARRIER(CTX_CB(ctx), I32(pass, 0xdc));
    if (PTR(obj, 0x210)) arc2_counter_begin(ctx, PTR(obj, 0x210));
    if (PTR(obj, 0x58)) GR_FN(0x2ab0408, void (*)(const uint8_t *, uint8_t *, uint8_t *))(PTR(obj, 0x58), dev, ctx);
    GR_FN(0x2ab14cc, void (*)(uint8_t *, uint8_t *))(obj, ctx);
    for (const uint8_t *im = PTR(obj, 0x158), *end = PTR(obj, 0x160); im != end; im += 0x10) {
        if (!PTR(im, 8)) continue;
        const uint8_t *r = arc2_ring(PTR(im, 8));
        GR_FN(0x2a9d08c, void (*)(uint8_t *, uint32_t, int32_t, const uint8_t *))(ctx, U32(im, 0), I32(im, 4), r);
    }
    GR_FN(0x2ab1868, void (*)(uint8_t *, uint8_t *, int32_t))(obj, ctx, 0);
    if (PTR(obj, 0x1b0)) GR_FN(0x2ab91c0, void (*)(uint8_t *, uint8_t *))(obj, ctx);
    if (PTR(obj, 0x1d0)) GR_FN(0x2aaa398, void (*)(const uint8_t *, uint8_t *))(PTR(obj, 0x1d0), ctx);
    if (PTR(obj, 0x1f0)) GR_FN(0x2aa4fc0, void (*)(const uint8_t *, uint8_t *))(PTR(obj, 0x1f0), ctx);
    if (PTR(obj, 0x280)) {
        memcpy(cpy, PTR(obj, 0x238) + 0x18 * (uint64_t)U32(obj, 0x270), 16);
        ((void (*)(void *, void *))(void *)PTR(obj, 0x280))(obj + 0x2a0, cpy);
    }
    if (PTR(obj, 0x210)) arc2_counter_end(ctx, PTR(obj, 0x210));
    pass = PTR(obj, 0x58);
    if (obj[0x278] && pass && pass[0xe0]) BARRIER(CTX_CB(ctx), I32(pass, 0xe4));
    uint64_t h = NVNCALL(0x42f0ba8, nvnCommandBufferEndRecording, uint64_t (*)(void *))(CTX_CB(ctx));
    U64(PTR(ctx, 8), 0xa0) = h;
    U8(PTR(obj, 0x238) + 0x18 * (uint64_t)U32(obj, 0x270), 0x10) = 0;
}

// main+0x2aac990 (obj, unused, ctx, def, x4): call a draw object's baked command buffer from the pass being recorded, when its slot (+0x238 / +0x270) is valid and
//   +0x278 is clear: its state (main+0x2ab8290 with +0x190, else main+0x2ab8c1c when +0x1d0), main+0x2ab15d8(obj, ctx, x4) when x4, main+0x2ab1868(obj, ctx, 1);
//   then CallCommands(1, the slot's command buffer object +0xa0) when the slot is still valid
void arc2_call(uint8_t *obj, void *unused, uint8_t *ctx, const uint8_t *def, void *x4) {
    (void)unused;
    if (!U8(PTR(obj, 0x238), 0x18 * (uint64_t)U32(obj, 0x270)) || obj[0x278]) return;
    if (PTR(obj, 0x190)) GR_FN(0x2ab8290, void (*)(const uint8_t *, uint8_t *, const uint8_t *))(PTR(obj, 0x190), ctx, def);
    else if (PTR(obj, 0x1d0)) GR_FN(0x2ab8c1c, void (*)(const void *, uint8_t *, const uint8_t *))(NULL, ctx, def);
    if (x4) GR_FN(0x2ab15d8, void (*)(uint8_t *, uint8_t *, void *))(obj, ctx, x4);
    GR_FN(0x2ab1868, void (*)(uint8_t *, uint8_t *, int32_t))(obj, ctx, 1);
    const uint8_t *e = PTR(obj, 0x238) + 0x18 * (uint64_t)U32(obj, 0x270);
    if (!e[0]) return;
    NVNCALL(0x42f0bb0, nvnCommandBufferCallCommands, void (*)(void *, int32_t, const void *))(CTX_CB(ctx), 1, PTR(e, 8) + 0xa0);
}

// a shared object's value at +0x58 read under a reference (+0x50: taken, dropped; vt[0x10] at zero), as main+0x2abda10 inlines it (a NULL object: the game reads
//   address 0x58, as here)
static uint8_t *arc2_shared58(uint8_t *o) {
    if (!o) return *(uint8_t *volatile *)(uintptr_t)0x58;
    __atomic_add_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL);
    uint8_t *v = PTR(o, 0x58);
    arc2_drop(o);
    return v;
}
// main+0x2abda10 (obj, out, index, flags): record a pass's command buffer (frame begin and end in one function; main+0x2abdd64 is inside it, not a function).
//   obj: +0x58 the pass description (+0x58 the device, +0x138 the frame counter, +0xb8 its counter object, +0x140.. a uniform buffer), slot +0x158 (index +0x190,
//   owner +0x150). flags[0]: the start (pools from the device's texture / sampler pool objects +0x6140 / +0x6160 (+0xb0), the counter, the uniform buffer);
//   flags[1]: the counter's end. The default state D (handed to every draw object's call: main+0x2aac990) is built from the obj chain (+0x148 the parent): each
//   field D doesn't have yet taken from node+0x80 -> +0x190's (when set); the scissors from obj+0x248..+0x250 entries {index; x, y, w, h} under the lock
//   +0x290 (event +0x284). Then the draw objects (+0x80 and +0x88's entries listed in +0xd8 (u32 indices; 0x30 bytes each, +0x28 on)), the uniform buffer again
//   (+0x242), a barrier (+0x200 on, +0x204 bits), downsamples (+0x208 entries {int key; ring object}: the source found by key in the chain's +0x80 -> +0x58 lists
//   (0x28-byte entries {u32 key; +8 object}), or for a negative key its +0x38), EndRecording into the command buffer object's +0xa0 and out+8 [index]
void arc2_pass(uint8_t *obj, uint8_t *out, uint32_t index, const uint8_t *flags) {
    struct { uint8_t ctx[0x468]; uint8_t d[0x160]; } f __attribute__((aligned(16)));
    memset(&f, 0, sizeof f);
    uint8_t *ctx = f.ctx, *D = f.d;
    uint8_t *dev = PTR(PTR(obj, 0x58), 0x58);
    uint8_t *e = arc2_slot(obj, 0x158, 0x190, 0x150, dev, U64(PTR(obj, 0x58), 0x138), ctx);
    (void)e;
    GR_FN(0x2a9cc04, void (*)(uint8_t *, uint8_t *))(ctx, dev);
    e = PTR(obj, 0x158) + 0x18 * (uint64_t)U32(obj, 0x190);
    if (e[0]) {
        arc2_begin(ctx, e);
        if (PTR(ctx, 8) && flags[0]) {
            NVNCALL(0x42f0ec8, nvnCommandBufferSetTexturePool, void (*)(void *, const void *))(CTX_CB(ctx), PTR(PTR(ctx, 0), 0x6140) + 0xb0);
            NVNCALL(0x42f0ed0, nvnCommandBufferSetSamplerPool, void (*)(void *, const void *))(CTX_CB(ctx), PTR(PTR(ctx, 0), 0x6160) + 0xb0);
        }
    }
    if (flags[0]) {
        arc2_counter_begin(ctx, PTR(PTR(obj, 0x58), 0xb8));
        uint8_t *p = PTR(obj, 0x58);
        if (PTR(p, 0x148)) { GR_FN(0x2ac05e4, void (*)(void *, int32_t))(PTR(p, 0x148), 0); arc2_ubo(ctx, p); }
    }
    if (obj[0x1f8]) BARRIER(CTX_CB(ctx), I32(obj, 0x1fc));
    uint8_t *dev2 = PTR(PTR(obj, 0x58), 0x58);
    // the default state: unset fields from each node's +0x80 -> +0x190, nearest first
    static const uint16_t src[12] = { 0x00, 0x40, 0x98, 0xd0, 0x108, 0x118, 0x128, 0x138, 0x148, 0x158, 0x168, 0x178 };
    for (uint8_t *node = obj; node; node = PTR(node, 0x148)) {
        const uint8_t *s = PTR(PTR(node, 0x80), 0x190);
        if (!s) continue;
        for (int k = 0; k < 12; k++) if (!D[0x10 * k]) memcpy(D + 0x10 * k, s + src[k], 16);
        if (!D[0x148]) memcpy(D + 0x148, s + 0x1d0, 16);
    }
    arc2_lock(obj + 0x290, obj + 0x284);
    D[0xc0] = PTR(obj, 0x250) != PTR(obj, 0x248);
    for (const uint8_t *s = PTR(obj, 0x248), *end = PTR(obj, 0x250); s != end; s += 0x14) {
        uint32_t idx = U32(s, 0);
        for (uint32_t j = 0; j < 4; j++) U32(D + 0xc4, 4 * (uint64_t)(uint32_t)((idx << 2) | j)) = U32(s, 4 + 4 * j);
    }
    arc2_unlock(obj + 0x290, obj + 0x284);
    uint8_t *x24 = PTR(obj, 0x1d8);
    if (x24) for (uint32_t j = 0, n = U32(x24, 0x504); j != n; j++) {
        x24[(uint64_t)(uint32_t)(j + U32(x24, 0x500)) << 4] = 0;
        x24[((uint64_t)(uint32_t)(j + U32(x24, 0x500)) << 4) + 0x280] = 0;
    }
    typedef void (*call_t)(uint8_t *, void *, uint8_t *, uint8_t *, void *);
    GR_FN(0x2aac990, call_t)(PTR(obj, 0x80), dev2, ctx, D, x24);
    for (const uint32_t *k = (const uint32_t *)PTR(obj, 0xd8), *end = (const uint32_t *)PTR(obj, 0xe0); k != end; k++) {
        uint8_t *de = PTR(obj, 0x88) + 0x30 * (uint64_t)*k;
        if (de[0x28]) GR_FN(0x2aac990, call_t)(PTR(de, 0), dev2, ctx, D, x24);
    }
    if (obj[0x242]) { uint8_t *p = PTR(obj, 0x58); if (PTR(p, 0x148)) arc2_ubo(ctx, p); }
    if (obj[0x200]) BARRIER(CTX_CB(ctx), I32(obj, 0x204));
    for (const uint8_t *ds = PTR(obj, 0x208), *end = PTR(obj, 0x210); ds != end; ds += 0x10) {
        if (!PTR(ds, 8)) continue;
        int32_t key = I32(ds, 0); uint8_t *t = NULL;
        for (uint8_t *node = obj; node && !t; node = PTR(node, 0x148)) {
            uint8_t *v = arc2_shared58(PTR(node, 0x80));
            if (!v) continue;
            if (key < 0) { t = PTR(v, 0x38); continue; }
            for (uint8_t *it = PTR(v, 0), *ie = PTR(v, 8); it != ie; it += 0x28)
                if (U32(it, 0) == (uint32_t)key) { t = PTR(it, 8); break; }
        }
        if (!t) continue;
        __atomic_add_fetch((int32_t *)(t + 0x50), 1, __ATOMIC_ACQ_REL);
        const uint8_t *a = arc2_obj(arc2_ring(t)), *b = arc2_obj(arc2_ring(PTR(ds, 8)));
        if (a && b && PTR(a, 0x48) && PTR(b, 0x48))
            NVNCALL(0x42f0e90, nvnCommandBufferDownsample, void (*)(void *, const void *, const void *))(CTX_CB(ctx), PTR(a, 0x48), PTR(b, 0x48));
        arc2_drop(t);
    }
    if (flags[1]) arc2_counter_end(ctx, PTR(PTR(obj, 0x58), 0xb8));
    uint64_t h = NVNCALL(0x42f0ba8, nvnCommandBufferEndRecording, uint64_t (*)(void *))(CTX_CB(ctx));
    U64(PTR(ctx, 8), 0xa0) = h;
    U64(PTR(out, 8), 8 * (uint64_t)index) = h;
}

// nvnDeviceGetTextureHandle / nvnBufferGetSize for GF's table (arc2_device_init): the host NVN layer's own answers (hle_nvn.c), without an NVN call
static uint64_t arc2_tex_handle(const void *dev, int32_t tex, int32_t samp) { (void)dev; return (uint64_t)(uint32_t)tex | (uint64_t)(uint32_t)samp << 20; }
static uint64_t arc2_buffer_size(const void *buf) { return GR_HLE(nvnBufferGetSize, uint64_t (*)(const void *))(buf); }
// ---------- Device and queue ----------
// main+0x2a8c2a8 (obj, cfg) -> bool: the NVN device. cfg+0x2f: the display first (nn::vi through main's PLT on *(obj+0x6030): main+0x32a4fe0 / +0x32a4ff0,
//   +0x32a5000, +0x32a5010); the builder (defaults; flags cfg+0x2d << 3 | 0x100 when cfg+0x2e); nvnDeviceInitialize from main+0x42f1090 (false: return false);
//   the SDK's C procs (main+0x778570) and GF's table (main+0x2a8e180) from nvnDeviceGetProcAddress (main+0x42f1088, as data); window origin mode 1, depth mode 1
//   (0..1); main+0x776e58(obj+0x3010, device); obj->vt[8](obj, cfg)
int arc2_device_init(uint8_t *obj, const uint8_t *cfg) {
    if (cfg[0x2f]) {
        uint8_t *v = PTR(PTR(obj, 0x6030), 0);
        if (PTR(v, 0x1d8)) GR_FN(0x32a4fe0, int (*)(void *, void *))(v + 0x180, PTR(v, 0x1d8));
        else GR_FN(0x32a4ff0, int (*)(void *))(v + 0x180);
        GR_FN(0x32a5000, int (*)(void *, void *))(v + 0x188, PTR(v, 0x180));
        GR_FN(0x32a5010, int (*)(void *, void *))(v + 0x1d0, PTR(v, 0x188));
    }
    uint8_t builder[0x40] __attribute__((aligned(16)));
    NVNCALL(0x42f0030, nvnDeviceBuilderSetDefaults, void (*)(void *))(builder);
    uint32_t fl = (uint32_t)cfg[0x2d] << 3; if (cfg[0x2e]) fl |= 0x100;
    NVNCALL(0x42f0038, nvnDeviceBuilderSetFlags, void (*)(void *, int32_t))(builder, (int32_t)fl);
    uint8_t *dev = obj + 0x10;
    if (!(NVNCALL(0x42f1090, nvnDeviceInitialize, uint32_t (*)(void *, const void *))(dev, builder) & 0xff)) return 0;
    GR_FN(0x778570, void (*)(void *, void *))(dev, PTR(g_gr_main, 0x42f1088));
    GR_FN(0x2a8e180, void (*)(void *, void *))(dev, PTR(g_gr_main, 0x42f1088));
    { void *gr_buffer_map(void *); *(void **)(void *)(g_gr_main + 0x42f0470) = (void *)gr_buffer_map; }   // (GF's nvnBufferMap entry: its remaining users map buffers through the game renderer, gr_hooks.c)
    // GF's nvnDeviceGetTextureHandle (+0x42f0080) and nvnBufferGetSize (+0x42f04a0) entries: the last NVN calls Game Freak's code made every frame under DM_GR=2
    //   (S25+ 12-05: 113 + 16 a frame), plain queries: answered by the host (arc2_tex_handle, arc2_buffer_size), so the game makes no NVN call
    if (gr_nvn_mode()) { *(void **)(void *)(g_gr_main + 0x42f0080) = (void *)arc2_tex_handle; *(void **)(void *)(g_gr_main + 0x42f04a0) = (void *)arc2_buffer_size; }
    NVNCALL(0x42f00a8, nvnDeviceSetWindowOriginMode, void (*)(void *, int32_t))(dev, 1);
    NVNCALL(0x42f00b0, nvnDeviceSetDepthMode, void (*)(void *, int32_t))(dev, 1);
    GR_FN(0x776e58, void (*)(void *, void *))(obj + 0x3010, dev);
    VFN(obj, 8, void (*)(void *, const void *))(obj, cfg);
    return 1;
}
// main+0x2aa2d6c (obj): the frame's fence and acquire. obj+0xf0 / +0x110: QueueFenceSync(the device's queue +0x60a0 [obj+0xf8] (32-byte entries; NULL past the
//   end), the sync obj+0x118 (condition: its +0x40 ^ 1, flags +0x41)); the present main+0x2a7e6c0(device, obj+0xf0, obj+0xe8); obj+0xe8 / +0x100:
//   WindowAcquireTexture(the window +0x6030 [obj+0xec], sync obj+0x108) into the window's +0x190; obj+0x130 = that index (else 0); main+0x2aa457c(obj+0xb8);
//   obj+0x158 = its +0x30 - its +0x20
void arc2_fence_acquire(uint8_t *obj) {
    uint8_t *dev = PTR(obj, 0x58);
    if (obj[0xf0] && obj[0x110]) {
        const uint8_t *qv = PTR(dev, 0x60a0); uint8_t *qb = PTR(qv, 0), *qe = PTR(qv, 8);
        uint64_t i = U64(obj, 0xf8);
        void *q = i < (uint64_t)((int64_t)(qe - qb) >> 5) ? PTR(qb, 32 * i) : NULL;
        const uint8_t *s = PTR(obj, 0x118);
        NVNCALL(0x42f0fb8, nvnQueueFenceSync, void (*)(void *, const void *, int32_t, int32_t))(q, s, s[0x40] ^ 1, s[0x41]);
        dev = PTR(obj, 0x58);
    }
    GR_FN(0x2a7e6c0, void (*)(void *, void *, void *))(dev, obj + 0xf0, obj + 0xe8);
    int32_t idx = 0;
    if (obj[0xe8] && obj[0x100]) {
        uint8_t *win = PTR(PTR(PTR(obj, 0x58), 0x6030), 32 * (uint64_t)U32(obj, 0xec));
        NVNCALL(0x42f0298, nvnWindowAcquireTexture, int32_t (*)(void *, const void *, int32_t *))(win, PTR(obj, 0x108), &idx);
        I32(win, 0x190) = idx;
    }
    I32(obj, 0x130) = idx;
    { void nvn_lag_finish(void); nvn_lag_finish(); }   // (nvn_frame.c: the wait put off at 60; the timestamps read next are the frame before's)
    GR_FN(0x2aa457c, void (*)(void *))(PTR(obj, 0xb8));
    uint8_t *c = PTR(obj, 0xb8);
    U64(obj, 0x158) = U64(c, 0x30) - U64(c, 0x20);
}
