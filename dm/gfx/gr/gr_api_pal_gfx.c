// The game renderer for Scarlet / Violet 4.0.0, part two: nn::gfx 13.3.13's copies, clears, barriers and render targets (CommandBufferImpl<NvnApi>: the
//   NVNcommandBuffer at +0xb0; NVN through the SDK's global function pointers main+0x46ff600..0x4700698, reached by ADRP / LDR X8, [X8, #got] / LDR X8, [X8]) and Game
//   Freak's queue / frame functions (NVN through its own GOT main+0x46e0bd0.. into the SDK's direct table main+0x475ca10..: the slots named here are the direct ones).
//   Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000); every address below is a MAIN offset. Violet's main has the same words (checked:
//   every function here, whole). One host function per game function for both stages: a typed gr command where one fits (gr_rec.c gr_nvn_put), else NVNCALL (DM_GR=2:
//   the host's NVN directly; else the game's own pointer, as the game called it).
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload); int gr_nvn_recording(void *cb);

#define PALG_CB(o) (*(void **)((uint8_t *)(o) + 0xb0))
// nn::gfx's NVN pointer variables (GOT main+0x46d2xxx -> variable: the RELATIVE relocations' addends)
enum {
    PGV_TEX_TARGET = 0x46ffc80,      // nvnTextureGetTarget            (GOT 0x46d2220)
    PGV_VIEW_DEFAULTS = 0x46ffbd8,   // nvnTextureViewSetDefaults      (GOT 0x46d2228)
    PGV_VIEW_LEVELS = 0x46ffbe0,     // nvnTextureViewSetLevels        (GOT 0x46d2230)
    PGV_COPY_T2T = 0x4700418,        // nvnCommandBufferCopyTextureToTexture (GOT 0x46d2238)
    PGV_ALPHA_TEST = 0x46fff10,      // nvnColorStateSetAlphaTest      (GOT 0x46d23a8)
    PGV_ALPHA_REF = 0x47003d0,       // nvnCommandBufferSetAlphaRef    (GOT 0x46d23b0)
    PGV_SET_RT = 0x4700478,          // nvnCommandBufferSetRenderTargets (GOT 0x46d2848)
    PGV_VIEW_GET_LEVELS = 0x46ffc10, // nvnTextureViewGetLevels        (GOT 0x46d2878)
    PGV_VIEW_GET_TARGET = 0x46ffc38, // nvnTextureViewGetTarget        (GOT 0x46d2880)
    PGV_VIEW_GET_LAYERS = 0x46ffc18, // nvnTextureViewGetLayers        (GOT 0x46d2888)
    PGV_TEX_WIDTH = 0x46ffc88,       // nvnTextureGetWidth             (GOT 0x46d2890)
    PGV_TEX_HEIGHT = 0x46ffc90,      // nvnTextureGetHeight            (GOT 0x46d2898)
    PGV_TEX_DEPTH = 0x46ffc98,       // nvnTextureGetDepth             (GOT 0x46d28a0)
    PGV_CLEAR_TEX = 0x4700430,       // nvnCommandBufferClearTexture   (GOT 0x46d28a8)
    PGV_SCISSOR = 0x4700330,         // nvnCommandBufferSetScissor     (GOT 0x46d28b0)
    PGV_CLEAR_DS = 0x4700300,        // nvnCommandBufferClearDepthStencil (GOT 0x46d28b8)
    PGV_DOWNSAMPLE = 0x4700490,      // nvnCommandBufferDownsample     (GOT 0x46d28c0)
    PGV_BARRIER = 0x47004b0,         // nvnCommandBufferBarrier        (GOT 0x46d28c8)
    PGV_LINE_WIDTH = 0x47003c0,      // nvnCommandBufferSetLineWidth   (GOT 0x46d28d0)
};
// Game Freak's GOT entries -> the SDK's direct slots
enum {
    PGS_QB_DEFAULTS = 0x475cb28,     // nvnQueueBuilderSetDefaults     (GOT 0x46e1c68)
    PGS_QB_DEVICE = 0x475cb20,       // nvnQueueBuilderSetDevice       (GOT 0x46e1c70)
    PGS_QB_FLAGS = 0x475cb30,        // nvnQueueBuilderSetFlags        (GOT 0x46e1c78)
    PGS_QB_CMD_SIZE = 0x475cb38,     // nvnQueueBuilderSetCommandMemorySize (GOT 0x46e1c80)
    PGS_QB_COMPUTE_SIZE = 0x475cb40, // nvnQueueBuilderSetComputeMemorySize (GOT 0x46e1c88)
    PGS_QB_CTL_SIZE = 0x475cb48,     // nvnQueueBuilderSetControlMemorySize (GOT 0x46e1c90)
    PGS_QB_PRIORITY = 0x475cb68,     // nvnQueueBuilderSetQueuePriority (GOT 0x46e1c98)
    PGS_QB_FLUSH = 0x475cb60,        // nvnQueueBuilderSetCommandFlushThreshold (GOT 0x46e1ca0)
    PGS_QB_MEM_SIZE = 0x475cb50,     // nvnQueueBuilderGetQueueMemorySize (GOT 0x46e1ca8)
    PGS_QB_MEMORY = 0x475cb58,       // nvnQueueBuilderSetQueueMemory  (GOT 0x46e1cb0)
    PGS_Q_INIT = 0x475cbb8,          // nvnQueueInitialize             (GOT 0x46e1cb8)
    PGS_Q_FINALIZE = 0x475cbc0,      // nvnQueueFinalize               (GOT 0x46e1cc0)
    PGS_Q_SUBMIT = 0x475cbd0,        // nvnQueueSubmitCommands         (GOT 0x46e1980)
    PGS_Q_FENCE = 0x475d9c8,         // nvnQueueFenceSync              (GOT 0x46e1978)
    PGS_Q_PRESENT = 0x475cbe8,       // nvnQueuePresentTexture         (GOT 0x46e1988)
    PGS_CB_FINALIZE = 0x475d518,     // nvnCommandBufferFinalize       (GOT 0x46e1990)
};

// ---------- nn::gfx: copies ----------
static int32_t palg_tex_target(const void *tex) { return NVNCALL(PGV_TEX_TARGET, nvnTextureGetTarget, int32_t (*)(const void *))(tex); }
static void palg_view_level(void *view, int32_t level) {   // nvnTextureViewSetDefaults, then SetLevels(level, 1) (object functions)
    NVNCALL(PGV_VIEW_DEFAULTS, nvnTextureViewSetDefaults, void (*)(void *))(view);
    NVNCALL(PGV_VIEW_LEVELS, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(view, level, 1);
}
static int32_t palg_max1(int32_t v) { return v > 1 ? v : 1; }
// a TextureCopyRegion (int r[9]: x, y, z, w, h, d; +0x18 the mip level (u16), r[7] the base array index, r[8] the array count) as NVN's copy region for a texture's
//   target: 2D array / 2D multisample array (4 / 6): z the base index, depth the count (at least 1); 1D array (3): y the base index, height the count
static void palg_region(int32_t target, const int32_t *r, int32_t *out) {
    int32_t y = r[1], h = r[4], z, d;
    if (target == 6 || target == 4) { z = r[7]; d = palg_max1(r[8]); }
    else { z = r[2]; d = r[5]; if (target == 3) { y = r[7]; h = palg_max1(r[8]); } }
    out[0] = r[0]; out[1] = y; out[2] = z; out[3] = r[3]; out[4] = h; out[5] = d;
}
// main+0x7f0bec CopyImage(dst texture, dst region, src texture, src region, flags): each texture's target (dst first), its region, a view of its region's mip
//   level (the dst's set up first), then nvnCommandBufferCopyTextureToTexture(src, src view, src region, dst, dst view, dst region, flags & 1)
void palg_copy_image(uint8_t *o, const uint8_t *dst, const int32_t *dr, const uint8_t *src, const int32_t *sr, uint32_t flags) {
    int32_t dreg[6], sreg[6];
    palg_region(palg_tex_target(*(void *const *)(dst + 8)), dr, dreg);
    palg_region(palg_tex_target(*(void *const *)(src + 8)), sr, sreg);
    uint64_t dv[2] = { 0, 0 }, sv[2] = { 0, 0 };   // (NVNtextureView: 16 bytes in this SDK, the game's stack slots sp+0x20 / sp+0x10)
    palg_view_level(dv, *(const uint16_t *)((const uint8_t *)dr + 0x18));
    palg_view_level(sv, *(const uint16_t *)((const uint8_t *)sr + 0x18));
    NVNCALL(PGV_COPY_T2T, nvnCommandBufferCopyTextureToTexture, void (*)(void *, const void *, const void *, const int32_t *, const void *, const void *, const int32_t *, uint32_t))
        (PALG_CB(o), *(void *const *)(src + 8), sv, sreg, *(void *const *)(dst + 8), dv, dreg, flags & 1);
}
// main+0x7966f8 (a virtual: no direct callers): a screen-space copy of B's texture. a: +0x38 the camera (+0x18 its matrix block, rows at +0x70 / +0x80 used; +0x30..+0x38
//   the position; +0x50 / +0x54 the size), +0x20 -> +0x18 the other texture object; b: +0xe0 / +0xe4 the target width / height, +0xd8 the texture object, +0x100..+0x10c a
//   scale and offset, +0x18e bit 3 the direction. The projected point centres a size-wide rectangle, clipped to the target; nothing is copied when it misses. Bit 3 set:
//   CopyImage (main+0x7f0bec, the game's) from b's texture to a's; else straight through NVN from a's texture to b's (flags 8). Read from the instructions: the matrix
//   rows take fused multiply-adds (FMLA), the scale path separate multiplies and adds, as the game's
void palg_copy_screen(const uint8_t *a, const uint8_t *b, uint8_t *o) {
    int32_t W = *(const int32_t *)(b + 0xe0), H = *(const int32_t *)(b + 0xe4);
    // the locals as the game's helpers set them: a TextureSubresource {u16 mip; u32 array index} (main+0x7f0578), two TextureCopyRegions (main+0x7f0584: offsets 0,
    //   size 1 x 1 x 1, mip 0, array 0, count 1)
    struct { uint16_t mip; uint16_t pad; int32_t layer; } sub = { 0, 0, 0 };
    int32_t r1[9] = { 0, 0, 0, 1, 1, 1, 0, 0, 1 }, r2[9] = { 0, 0, 0, 1, 1, 1, 0, 0, 1 };
    const uint8_t *cam = *(const uint8_t *const *)(a + 0x38); const float *m = (const float *)(*(const uint8_t *const *)(cam + 0x18) + 0x70);
    float px = *(const float *)(cam + 0x30), py = *(const float *)(cam + 0x34), pz = *(const float *)(cam + 0x38);
    float rx = __builtin_fmaf(m[2], pz, __builtin_fmaf(m[1], py, m[0] * px)); rx = rx + m[3];
    float ry = __builtin_fmaf(m[6], pz, __builtin_fmaf(m[5], py, m[4] * px)); ry = ry + m[7];
    int32_t sw = (int32_t)*(const float *)(cam + 0x50), sh = (int32_t)*(const float *)(cam + 0x54);
    int32_t x0 = W / 2 - sw / 2 + (int32_t)rx, y0 = H / 2 - (int32_t)ry - sh / 2;
    int32_t cx = x0 < 0 ? 0 : x0, cy = y0 < 0 ? 0 : y0;
    int32_t cw = (x0 < 0 ? x0 : 0) + sw, ch = (y0 < 0 ? y0 : 0) + sh;
    { int32_t t = W - (cw + cx); cw += t < 0 ? t : 0; }
    { int32_t t = H - (ch + cy); ch += t < 0 ? t : 0; }
    if (!(cy < H && cx < W && cw + cx >= 1 && ch + cy >= 1)) return;
    uint8_t fl = b[0x18e]; float s1 = *(const float *)(b + 0x108), s0 = *(const float *)(b + 0x10c);
    int32_t ty = (fl & 8) ? H - (ch + cy) : cy, dx, dy, dw, dh;
    if (s1 == 0.0f && s0 == 0.0f) { dx = cx; dy = (H - ch) - ty; dw = cw; dh = ch; }
    else {
        float sx = s1 / (float)W, sy = s0 / (float)H, t;
        t = sx * (float)cx; t = t + *(const float *)(b + 0x100); dx = (int32_t)t;
        t = sy * (float)((H - ch) - ty); t = t + *(const float *)(b + 0x104); dy = (int32_t)t;
        dw = (int32_t)(sx * (float)cw); dh = (int32_t)(sy * (float)ch);
    }
    r1[0] = dx; r1[1] = dy; r1[3] = dw; r1[4] = dh;
    int32_t ox = x0 < 0 ? -x0 : 0, oy = y0 < 0 ? -y0 : 0;
    const uint8_t *t1 = *(const uint8_t *const *)(b + 0xd8), *t2 = *(const uint8_t *const *)(*(const uint8_t *const *)(a + 0x20) + 0x18);
    if (fl & 8) {
        r2[0] = ox; r2[1] = oy; r2[3] = cw; r2[4] = ch;
        GR_FN(0x7f0bec, void (*)(uint8_t *, const uint8_t *, const int32_t *, const uint8_t *, const int32_t *, uint32_t))(o, t2, r2, t1, r1, 0);
        return;
    }
    int32_t tg = palg_tex_target(*(void *const *)(t1 + 8));
    int32_t c1[6] = { r1[0], r1[1], r1[2], r1[3], r1[4], 1 }, c2[6];
    c2[0] = ox;
    if (tg == 3) { c2[1] = sub.layer; c2[2] = 0; }
    else { c2[1] = oy; c2[2] = (tg & ~2) == 4 ? sub.layer : 0; }
    c2[3] = cw; c2[4] = ch; c2[5] = 1;
    uint64_t v1[2] = { 0, 0 }, v2[2] = { 0, 0 };   // (sp+0x10: r1's level; sp: the subresource's)
    palg_view_level(v1, *(const uint16_t *)((const uint8_t *)r1 + 0x18));
    palg_view_level(v2, sub.mip);
    NVNCALL(PGV_COPY_T2T, nvnCommandBufferCopyTextureToTexture, void (*)(void *, const void *, const void *, const int32_t *, const void *, const void *, const int32_t *, uint32_t))
        (PALG_CB(o), *(void *const *)(t1 + 8), v1, c1, *(void *const *)(t2 + 8), v2, c2, 8);
}

// ---------- nn::gfx: alpha test (Game Freak's material binds around SetBlendState) ----------
// s: +0x10 flags (bit 9: alpha test; bits 0..5 pick the entry), +0x18 the alpha entries (20 bytes: byte 0 the compare function's index into main+0x3bbf000's table,
//   +4 the reference), +0x40 the nn::gfx BlendStateImpl (its NVNcolorState at +8). The colour state's alpha test is set, the reference set, the blend state bound
//   (main+0xb5b260, pal_set_blend), and the test put back to 8 (ALWAYS) at once: the blend state object is changed and changed back
static void palg_alpha_bind(const uint8_t *s, uint8_t *o) {
    uint32_t f = *(const uint32_t *)(s + 0x10);
    const uint8_t *e = *(const uint8_t *const *)(s + 0x18) + (((uint64_t)(f & 3) << 4) + (f & 0x30)) + (uint64_t)((f >> 2) & 3) * 0x14;
    uint8_t *bs = *(uint8_t *const *)(s + 0x40);
    NVNCALL(PGV_ALPHA_TEST, nvnColorStateSetAlphaTest, void (*)(void *, uint32_t))(bs + 8, ((const uint32_t *)(void *)(g_gr_main + 0x3bbf000))[e[0]]);
    NVNCALL(PGV_ALPHA_REF, nvnCommandBufferSetAlphaRef, void (*)(void *, float))(PALG_CB(o), *(const float *)(e + 4));
    GR_FN(0xb5b260, void (*)(uint8_t *, void *))(o, *(void *const *)(s + 0x40));
    NVNCALL(PGV_ALPHA_TEST, nvnColorStateSetAlphaTest, void (*)(void *, uint32_t))(*(uint8_t *const *)(s + 0x40) + 8, 8);
}
// main+0x7a5cd4: the blend state, with the alpha test when s+0x10 bit 9
void palg_blend_alpha(const uint8_t *s, uint8_t *o) {
    if (!(*(const uint32_t *)(s + 0x10) & 0x200)) { GR_FN(0xb5b260, void (*)(uint8_t *, void *))(o, *(void *const *)(s + 0x40)); return; }
    palg_alpha_bind(s, o);
}
// main+0x7a57b0: the same, then SetConstantBuffer (main+0x7f1150, pal_set_constant_buffer) slot *(*(s+0x20)+0x18)[s.u16 +0x4a], stage 0, the frame's buffer
//   (*(d+0xc8): +0x10 GpuAddresses, +0x30 the index) + s.u32 +0x30, size 0x230 + *(u32 *)*(s+0x38) (0x230 without it); then, when *(s+0x38) has +0xc set, slot
//   *(*(s+0x20)+0x20)[s.u16 +0x4a], stage 3, address + its +0xc, size its +8; then main+0x7a5a40(s, o, d)
void palg_blend_alpha_cb(const uint8_t *s, uint8_t *o, const uint8_t *d) {
    if (!(*(const uint32_t *)(s + 0x10) & 0x200)) GR_FN(0xb5b260, void (*)(uint8_t *, void *))(o, *(void *const *)(s + 0x40));
    else palg_alpha_bind(s, o);
    typedef void (*setcb_t)(uint8_t *, uint32_t, int32_t, const uint64_t *, uint64_t);
    const uint8_t *fb = *(const uint8_t *const *)(d + 0xc8);
    const uint64_t *ga = (const uint64_t *)(*(const uint8_t *const *)(fb + 0x10) + ((int64_t)*(const int32_t *)(fb + 0x30) << 4));
    uint64_t g[2] = { ga[0] + *(const uint32_t *)(s + 0x30), ga[1] };
    const uint8_t *ex = *(const uint8_t *const *)(s + 0x38);
    uint64_t size = ex ? (uint64_t)*(const uint32_t *)ex + 0x230 : 0x230;
    uint16_t k = *(const uint16_t *)(s + 0x4a);
    GR_FN(0x7f1150, setcb_t)(o, ((const uint32_t *)*(const uint8_t *const *)(*(const uint8_t *const *)(s + 0x20) + 0x18))[k], 0, g, size);
    ex = *(const uint8_t *const *)(s + 0x38);
    if (ex && *(const uint32_t *)(ex + 0xc)) {
        fb = *(const uint8_t *const *)(d + 0xc8);
        ga = (const uint64_t *)(*(const uint8_t *const *)(fb + 0x10) + ((int64_t)*(const int32_t *)(fb + 0x30) << 4));
        uint64_t g2[2] = { ga[0] + *(const uint32_t *)(ex + 0xc), ga[1] };
        GR_FN(0x7f1150, setcb_t)(o, ((const uint32_t *)*(const uint8_t *const *)(*(const uint8_t *const *)(s + 0x20) + 0x20))[k], 3, g2, *(const uint32_t *)(ex + 8));
    }
    GR_FN(0x7a5a40, void (*)(const uint8_t *, uint8_t *, const uint8_t *))(s, o, d);
}

// ---------- nn::gfx: clears, downsample, barriers, line width, render targets ----------
// main+0x7f0dc8 ClearColorTarget(ColorTargetView: +8 the NVNtexture, +0x10 its NVNtextureView or NULL; rgba; TextureArrayRange {base, count} or NULL): the region is
//   the whole of the view's first mip (width / height / depth shifted by its base level, at least 1; height for 2D-and-up, depth for 3D), its layers from the range
//   (1D array: y / height; 2D array (4 / 6): z / depth) or, without one, the view's layer count; then nvnCommandBufferClearTexture(texture, view, region, rgba, 0xf)
void palg_clear_color(uint8_t *o, const uint8_t *cv, const float *rgba, const int32_t *range) {
    void *tex = *(void *const *)(cv + 8), *view = *(void *const *)(cv + 0x10);
    int32_t reg[6] = { 0, 0, 0, 0, 0, 0 }; int32_t base = 0, nlev = 0, target = 0, lmin = 0, nlay = 0; int has_layers;
    if (view) {
        NVNCALL(PGV_VIEW_GET_LEVELS, nvnTextureViewGetLevels, uint32_t (*)(const void *, int32_t *, int32_t *))(view, &base, &nlev);
        NVNCALL(PGV_VIEW_GET_TARGET, nvnTextureViewGetTarget, uint32_t (*)(const void *, int32_t *))(view, &target);
        has_layers = (NVNCALL(PGV_VIEW_GET_LAYERS, nvnTextureViewGetLayers, uint32_t (*)(const void *, int32_t *, int32_t *))(view, &lmin, &nlay) & 0xff) == 1;
    } else { target = palg_tex_target(tex); has_layers = 0; }
    int32_t w = NVNCALL(PGV_TEX_WIDTH, nvnTextureGetWidth, int32_t (*)(const void *))(tex);
    int32_t h = NVNCALL(PGV_TEX_HEIGHT, nvnTextureGetHeight, int32_t (*)(const void *))(tex); reg[4] = h;
    int32_t dp = NVNCALL(PGV_TEX_DEPTH, nvnTextureGetDepth, int32_t (*)(const void *))(tex);
    reg[3] = palg_max1(w >> base); reg[5] = dp;
    if (target != 0 && target != 3) {
        reg[4] = palg_max1(h >> base);
        if (target == 2) { reg[5] = palg_max1(dp >> base); if (has_layers) reg[5] = nlay; goto clear; }
    }
    if (range) {
        if (target == 3) { reg[1] = range[0]; reg[4] = range[1]; }
        else if ((target & ~2) == 4) { reg[2] = range[0]; reg[5] = range[1]; }
    } else if (has_layers) {
        if (target == 3) reg[4] = nlay; else if ((target & ~2) == 4) reg[5] = nlay;
    }
clear:
    (void)nlev; (void)lmin;
    NVNCALL(PGV_CLEAR_TEX, nvnCommandBufferClearTexture, void (*)(void *, const void *, const void *, const int32_t *, const float *, int32_t))(PALG_CB(o), tex, view, reg, rgba, 0xf);
}
// main+0x7f0fd0 ClearDepthStencil(DepthStencilView: +8 the NVNtexture, +0x10 its view; depth; stencil; mode 1 depth / 2 stencil / 3 both; range, unused): the object's
//   +0xb0 is the NVNcommandBuffer as for the others. SetScissor(0, 0, 0x7fffffff, 0x7fffffff), SetRenderTargets(0 colour, the depth view), ClearDepthStencil(depth,
//   depth mask: modes 1 / 3, stencil, stencil mask: 0 for mode 1, ~0 else); any other mode: the game's abort (main+0x343db20). The target and scissor stay set after
//   (as NVN's). gr: GRC_SCISSOR, GRC_RT (the view object itself: gr_exec reads +8 / +0x10, as the game does here) and GRC_CLEAR_BOUND_DS
void palg_clear_depth_stencil(uint8_t *o, const uint8_t *dsv, float depth, int32_t stencil, int32_t mode, const void *range) {
    (void)range; void *cb = PALG_CB(o);
    grc_scissor *sc = gr_nvn_put(cb, GRC_SCISSOR, sizeof *sc);
    if (sc) *sc = (grc_scissor){ 0, 0, 0x7fffffff, 0x7fffffff };
    else NVNCALL(PGV_SCISSOR, nvnCommandBufferSetScissor, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(cb, 0, 0, 0x7fffffff, 0x7fffffff);
    grc_rt *rt = gr_nvn_put(cb, GRC_RT, sizeof *rt);
    if (rt) { memset(rt, 0, sizeof *rt); rt->n = 0; rt->depth = dsv; }
    else NVNCALL(PGV_SET_RT, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, const void *, const void *, const void *, const void *))
        (cb, 0, NULL, NULL, *(void *const *)(dsv + 8), *(void *const *)(dsv + 0x10));
    uint32_t dm; int32_t smask;
    if (mode == 1) { dm = 1; smask = 0; } else if (mode == 2) { dm = 0; smask = -1; } else if (mode == 3) { dm = 1; smask = -1; }
    else { GR_FN(0x343db20, void (*)(const void *, const void *, int32_t))(g_gr_main + 0x3b886bc, g_gr_main + 0x3b886bc, 0); __builtin_unreachable(); }
    grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) *g = (grc_clear_bound_ds){ depth, (int32_t)dm, stencil, smask };
    else NVNCALL(PGV_CLEAR_DS, nvnCommandBufferClearDepthStencil, void (*)(void *, float, uint32_t, int32_t, int32_t))(cb, depth, dm, stencil, smask);
}
// main+0x7f10ec: nvnCommandBufferDownsample(src = the fourth argument's texture (+8), dst = the first's (+8)); the middle two unused
void palg_downsample(uint8_t *o, const uint8_t *dst, const void *a2, const void *a3, const uint8_t *src) {
    (void)a2; (void)a3;
    NVNCALL(PGV_DOWNSAMPLE, nvnCommandBufferDownsample, void (*)(void *, const void *, const void *))(PALG_CB(o), *(void *const *)(src + 8), *(void *const *)(dst + 8));
}
// main+0x7f110c Barrier(nn::gfx GPU access bits): NVN bits ((f >> 6) & 0x48) | 0x10 if f & 0x4020 | 0x20 if f & 0x2050; none: no call
void palg_barrier(uint8_t *o, uint32_t f) {
    uint32_t b = (f >> 6) & 0x48;
    b |= (uint32_t)((f & 0x4020) != 0) << 4; b |= (uint32_t)((f & 0x2050) != 0) << 5;
    if (b) NVNCALL(PGV_BARRIER, nvnCommandBufferBarrier, void (*)(void *, uint32_t))(PALG_CB(o), b);
}
// main+0xc8d070: Barrier(1) when the bits have any of 0x49c0
void palg_barrier_order(uint8_t *o, uint32_t f) {
    if (f & 0x49c0) NVNCALL(PGV_BARRIER, nvnCommandBufferBarrier, void (*)(void *, uint32_t))(PALG_CB(o), 1);
}
// main+0xc8d098 SetLineWidth
void palg_set_line_width(uint8_t *o, float w) {
    void *cb = PALG_CB(o); grc_line_width *g = gr_nvn_put(cb, GRC_LINE_WIDTH, sizeof *g);
    if (g) g->w = w; else NVNCALL(PGV_LINE_WIDTH, nvnCommandBufferSetLineWidth, void (*)(void *, float))(cb, w);
}
// main+0xb6cfb4 SetRenderTargets(n, ColorTargetView *[n], DepthStencilView *): +8 each view's NVNtexture, +0x10 its NVNtextureView (NULL views leave both NULL);
//   the game keeps 8 of each on its stack. gr: GRC_RT with the view objects (gr_exec reads the same +8 / +0x10)
void palg_set_render_targets(uint8_t *o, int32_t n, const uint8_t *const *cv, const uint8_t *dsv) {
    void *cb = PALG_CB(o);
    grc_rt *g = n >= 0 && n <= 8 ? gr_nvn_put(cb, GRC_RT, sizeof *g) : NULL;
    if (g) { memset(g, 0, sizeof *g); g->n = n; for (int32_t i = 0; i < n; i++) g->color[i] = cv[i]; g->depth = dsv; return; }
    const void *tex[8] = { 0 }, *view[8] = { 0 };
    for (int32_t i = 0; i < n && i < 8; i++) if (cv[i]) { tex[i] = *(void *const *)(cv[i] + 8); view[i] = *(void *const *)(cv[i] + 0x10); }
    NVNCALL(PGV_SET_RT, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, const void *const *, const void *const *, const void *, const void *))
        (cb, n, tex, view, dsv ? *(void *const *)(dsv + 8) : NULL, dsv ? *(void *const *)(dsv + 0x10) : NULL);
}

// ---------- Game Freak's queue and frame functions ----------
// The game's own helpers: the thread (main+0x343c290), wait / wake on an object (+0x343e5d0 / +0x343e5e0), the per-thread deferred-free scope (+0xb4e600 its state:
//   +0x12c8 the depth; +0xb4e5a0 / +0xb4e70c a scope's begin / end), the deferred free (+0xb48fe8)
static void *palg_self(void) { return GR_FN(0x343c290, void *(*)(void))(); }
static void palg_wait(void *w) { GR_FN(0x343e5d0, void (*)(void *))(w); }
static void palg_wake(void *w) { GR_FN(0x343e5e0, void (*)(void *))(w); }
typedef unsigned __int128 palg_u128;
static palg_u128 palg_ld128(void *p) { palg_u128 e = 0; __atomic_compare_exchange_n((palg_u128 *)p, &e, e, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); return e; }
// a shared lock {owner thread; readers} at t+0x40 (its waiters on t+0x50), as the game's LDXP / LDAXP / STLXP loops: a reader waits while another thread owns it
static void palg_rlock(uint8_t *t) {
    void *self = palg_self(); palg_u128 *p = (palg_u128 *)(void *)(t + 0x40);
    palg_u128 v = palg_ld128(p);
    for (;;) {
        uint64_t own = (uint64_t)v, n = (uint64_t)(v >> 64);
        if (own && own != (uint64_t)(uintptr_t)self) { palg_wait(t + 0x50); v = palg_ld128(p); continue; }
        palg_u128 nv = (palg_u128)own | ((palg_u128)(n + 1) << 64);
        if (__atomic_compare_exchange_n(p, &v, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
}
static void palg_runlock(uint8_t *t) {
    palg_u128 *p = (palg_u128 *)(void *)(t + 0x40); palg_u128 v = palg_ld128(p);
    for (;;) { palg_u128 nv = (palg_u128)(uint64_t)v | ((palg_u128)((uint64_t)(v >> 64) - 1) << 64); if (__atomic_compare_exchange_n(p, &v, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break; }
    palg_wake(t + 0x50);
}
// an object by handle {u8 valid; u64 index} from the table t (+0 / +8 its 32-byte entries, each's first word the object), under the shared lock; NULL when out of range
static void *palg_lookup(uint8_t *t, const uint8_t *h) {
    palg_rlock(t);
    void *r = NULL;
    if (h[0]) { const uint8_t *b = *(const uint8_t *const *)t, *e = *(const uint8_t *const *)(t + 8); uint64_t i = *(const uint64_t *)(h + 8);
        if (i < (uint64_t)((int64_t)(e - b) >> 5)) r = *(void *const *)(b + (i << 5)); }
    palg_runlock(t);
    return r;
}
// an allocator's free as the game inlines it: its +0xf8 virtual says "deferred while a scope is open" (then main+0xb48fe8 when the depth is at least 1), else its +0x18
static void palg_free(void *alloc, void *p, uint64_t size, uint64_t align) {
    void *const *vt = *(void *const *const *)alloc;
    if ((((uint32_t (*)(void *))vt[0xf8 / 8])(alloc) & 1) && *(const int32_t *)(GR_FN(0xb4e600, uint8_t *(*)(void))() + 0x12c8) >= 1) {
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    ((void (*)(void *, void *, uint64_t, uint64_t))vt[0x18 / 8])(alloc, p, size, align);
}

// main+0xcd1a74 QueueSubmitCommands(engine, queue handle, n, NVNcommandHandle[]): 0 when the handle is not valid or names no queue
uint32_t palg_queue_submit(uint8_t *eng, const uint8_t *hq, int32_t n, const uint64_t *cmds) {
    if (!hq[0]) return 0;
    void *q = palg_lookup(*(uint8_t *const *)(eng + 0x60a0), hq);
    if (!q) return 0;
    NVNCALL(PGS_Q_SUBMIT, nvnQueueSubmitCommands, void (*)(void *, int32_t, const uint64_t *))(q, n, cmds);
    return 1;
}
// main+0xcd1c54 QueueFenceSync(engine, queue handle, sync handle {u8 valid; +8 the sync object: the NVNsync, +0x40 its condition flag (NVN's is its xor 1), +0x41 the
//   flags}): both handles must be valid; the queue as looked up (the game calls even when it is NULL)
void palg_queue_fence(uint8_t *eng, const uint8_t *hq, const uint8_t *hs) {
    if (!hq[0] || !hs[0]) return;
    uint8_t *t = *(uint8_t *const *)(eng + 0x60a0); uint8_t *sy = *(uint8_t *const *)(hs + 8);
    void *q = palg_lookup(t, hq);
    NVNCALL(PGS_Q_FENCE, nvnQueueFenceSync, void (*)(void *, void *, uint32_t, uint32_t))(q, sy, (uint32_t)sy[0x40] ^ 1, sy[0x41]);
}

// the engine's command buffer object (main+0xcd268c's deferred destruction): +0x150 initialised (then nvnCommandBufferFinalize on it), +0xa0 its members
//   (main+0x2652a30: the two vectors at +0xa8 / +0xe0 with their allocators), freed by the map node's allocator {+0x20 allocator, +0x28 size, +0x30 alignment}; inside
//   a deferred-free scope. The game inlines all of this; the out-of-line copies (main+0x2652b60, the same destruction for another map) call these helpers
static void palg_cb_destroy(uint8_t *node, uint8_t *c) {
    uint64_t scope[3];
    GR_FN(0xb4e5a0, void (*)(void *, void *))(scope, NULL);
    if (c[0x150]) NVNCALL(PGS_CB_FINALIZE, nvnCommandBufferFinalize, void (*)(void *))(c);
    GR_FN(0x2652a30, void (*)(void *))(c + 0xa0);
    palg_free(*(void *const *)(node + 0x20), c, *(const uint64_t *)(node + 0x28), *(const uint64_t *)(node + 0x30));
    GR_FN(0xb4e70c, void (*)(void *))(scope);
}
// libc++'s bucket of a hash (the identity here) for n buckets
static uint64_t palg_bucket(uint64_t h, uint64_t n) { return __builtin_popcountll(n) <= 1 ? h & (n - 1) : (h < n ? h : h % n); }
// the command buffer map m (*(engine + 0x6100): +8 buckets, +0x10 bucket count, +0x38 the list head, +0x40 the node allocator, +0x60 the size, +0x70 its exclusive lock
//   {owner; 0} with waiters on +0x80): the node {next; hash; key; +0x18 the object} for key is unlinked (libc++ remove) and its object destroyed, under the lock
static void palg_erase(uint8_t *eng, uint64_t key) {
    uint8_t *m = *(uint8_t *const *)(eng + 0x6100); palg_u128 *lk = (palg_u128 *)(void *)(m + 0x70); void *self = palg_self();
    for (;;) { palg_u128 z = 0; if (__atomic_compare_exchange_n(lk, &z, (palg_u128)(uint64_t)(uintptr_t)self, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break; palg_wait(m + 0x80); }
    uint64_t bc = *(const uint64_t *)(m + 0x10);
    if (bc) {
        uint64_t idx = palg_bucket(key, bc); uint8_t **bk = *(uint8_t ***)(m + 8);
        uint8_t *nd = bk[idx] ? *(uint8_t **)bk[idx] : NULL;
        for (; nd; nd = *(uint8_t **)nd) {
            uint64_t h = *(const uint64_t *)(nd + 8);
            if (h == key) { if (*(const uint64_t *)(nd + 0x10) == key) break; }
            else if (palg_bucket(h, bc) != idx) { nd = NULL; break; }
        }
        if (nd) {
            uint8_t *pn = bk[idx]; while (*(uint8_t **)pn != nd) pn = *(uint8_t **)pn;
            uint8_t *nx = *(uint8_t **)nd;
            if (pn == m + 0x38 || palg_bucket(*(const uint64_t *)(pn + 8), bc) != idx) { if (!nx || palg_bucket(*(const uint64_t *)(nx + 8), bc) != idx) bk[idx] = NULL; }
            if (nx) { uint64_t ni = palg_bucket(*(const uint64_t *)(nx + 8), bc); if (ni != idx) (*(uint8_t ***)(m + 8))[ni] = pn; nx = *(uint8_t **)nd; }
            *(uint8_t **)pn = nx; *(uint8_t **)nd = NULL; *(uint64_t *)(m + 0x60) -= 1;
            uint8_t *c = *(uint8_t **)(nd + 0x18); *(uint8_t **)(nd + 0x18) = NULL;
            if (c) palg_cb_destroy(nd, c);
            palg_free(*(void *const *)(m + 0x40), nd, 0x38, 8);
        }
    }
    palg_u128 v = palg_ld128(lk);
    for (;;) { palg_u128 nv = (palg_u128)((uint64_t)(v >> 64)) << 64; if (__atomic_compare_exchange_n(lk, &v, nv, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) break; }
    palg_wake(m + 0x80);
}
// main+0xcd268c Present(engine, queue handle, window handle {u8 valid; +4 u32 index into *(engine+0x6030), 32-byte entries}): nvnQueuePresentTexture(queue, window,
//   window+0x180 the texture index); then the frame ring (engine+0x6390, mod 3, advanced under the lock word engine+0x62d0 with waiters on +0x62d8): the next slot's
//   list of 16-byte entries {u8 valid; key} (engine + slot x 0x38 + 0x62e8 / +0x62f0) has each valid key's command buffer destroyed (palg_erase), and is emptied
void palg_present(uint8_t *eng, const uint8_t *hq, const uint8_t *hw) {
    if (!hq[0] || !hw[0]) return;
    uint8_t *win = *(uint8_t **)(*(uint8_t *const *)(eng + 0x6030) + ((uint64_t)*(const uint32_t *)(hw + 4) << 5));
    uint8_t *t = *(uint8_t *const *)(eng + 0x60a0);
    int32_t ti = *(const int32_t *)(win + 0x180);
    void *q = palg_lookup(t, hq);
    NVNCALL(PGS_Q_PRESENT, nvnQueuePresentTexture, void (*)(void *, void *, int32_t))(q, win, ti);
    uint64_t *lw = (uint64_t *)(void *)(eng + 0x62d0); void *self = palg_self();
    for (;;) { uint64_t z = 0; if (__atomic_compare_exchange_n(lw, &z, (uint64_t)(uintptr_t)self, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break; palg_wait(eng + 0x62d8); }
    uint32_t *ri = (uint32_t *)(void *)(eng + 0x6390);
    *ri = (*ri + 1) % 3;
    __atomic_store_n(lw, 0, __ATOMIC_RELEASE);
    palg_wake(eng + 0x62d8);
    uint8_t *r = eng + (uint64_t)((*ri + 1) % 3) * 0x38;
    uint8_t *b = *(uint8_t **)(r + 0x62e8), *end = *(uint8_t **)(r + 0x62f0);
    if (b != end) {
        for (uint8_t *e = b; e != end; e += 16) if (e[0]) palg_erase(eng, *(const uint64_t *)(e + 8));
        b = *(uint8_t **)(r + 0x62e8);
    }
    *(uint8_t **)(r + 0x62f0) = b;
}

// The queue's owner: a unique pointer {object; deleter: allocator, size, alignment}, 32 bytes (returned through X8 by main+0xbcd600)
typedef struct { uint8_t *p; void *alloc; uint64_t size, align; } palg_uptr;
typedef struct { uint64_t a, b; } palg_pair;   // (X0, X1)
// main+0xbcd600: the queue object (0x2028 bytes from the allocator's +0x10, alignment 8; NULL: an empty result) with the allocator pushed on the thread's allocator
//   stack (main+0xf53840's TLS slot, main+0x343da20: 16 entries, the count at +0x80; full: abort) around nvnQueueInitialize(queue, **pb); +0x2000..+0x2018 zeroed
//   first, +0x2020 the result
palg_uptr palg_queue_init(void *alloc, void *const *pb) {
    uint8_t *q = ((uint8_t *(*)(void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[2])(alloc, 0x2028, 8);
    if (!q) return (palg_uptr){ 0, 0, 0, 0 };
    uint8_t *st = GR_FN(0x343da20, uint8_t *(*)(uint32_t))(*GR_FN(0xf53840, const uint32_t *(*)(void))());
    uint64_t n = *(uint64_t *)(st + 0x80);
    if (n >= 16) { GR_FN(0x343c640, void (*)(void))(); __builtin_unreachable(); }
    ((void **)st)[n] = alloc; *(uint64_t *)(st + 0x80) += 1;
    *(uint64_t *)(q + 0x2018) = 0; *(uint64_t *)(q + 0x2010) = 0; *(uint64_t *)(q + 0x2008) = 0; *(uint64_t *)(q + 0x2000) = 0;
    uint32_t ok = NVNCALL(PGS_Q_INIT, nvnQueueInitialize, uint32_t (*)(void *, void *))(q, *pb);
    q[0x2020] = (ok & 0xff) != 0;
    palg_uptr r = { q, alloc, 0x2028, 8 };
    *(uint64_t *)(st + 0x80) -= 1;
    return r;
}
// main+0xbdf7a4: the queue's deleter (d: allocator, size, alignment): nvnQueueFinalize when initialised, its memory released (main+0xbcd574 on +0x2000), the object
//   freed (main+0xb4e564 says deferred: main+0xb48fe8; else the allocator's +0x18), inside a deferred-free scope
void palg_queue_finalize(const uint64_t *d, uint8_t *q) {
    uint64_t scope[3];
    GR_FN(0xb4e5a0, void (*)(void *, void *))(scope, NULL);
    if (q[0x2020]) NVNCALL(PGS_Q_FINALIZE, nvnQueueFinalize, void (*)(void *))(q);
    GR_FN(0xbcd574, void (*)(void *, void *))(q + 0x2000, NULL);
    void *alloc = (void *)(uintptr_t)d[0]; uint64_t size = d[1], align = d[2];
    if (GR_FN(0xb4e564, uint32_t (*)(void *))(alloc) & 1) GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(alloc, q, size, align);
    else ((void (*)(void *, void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[3])(alloc, q, size, align);
    GR_FN(0xb4e70c, void (*)(void *))(scope);
}
// main+0xbcd35c: a queue from desc {+0 command memory / 16, +4 compute memory, +8 control memory / 16, +0xc priority (0: 1000, else 10), +0x18 byte (0: flag 2)} on
//   dev (+0 the allocator, +0x10 the NVNdevice): the builder (a flush threshold of the command size when desc+0 >= 0x100), the queue memory (the allocator's +0x10,
//   alignment 0x1000), main+0xbcd600, the memory moved into the queue (+0x2000 by main+0xbcd574, its deleter at +0x2008..), then main+0xbcd6e0(self, the owner): its
//   (X0, X1) returned; an owner it left is deleted (main+0xbdf7a4)
palg_pair palg_queue_create(void *self, uint8_t *dev, const int32_t *desc) {
    int64_t cmd = (int64_t)desc[0] << 4, ctl = (int64_t)desc[2] << 4;
    uint64_t qb[8] __attribute__((aligned(16))); memset(qb, 0, sizeof qb);   // (NVNqueueBuilder: the game's sp+0x40..+0x80)
    NVNCALL(PGS_QB_DEFAULTS, nvnQueueBuilderSetDefaults, void (*)(void *))(qb);
    NVNCALL(PGS_QB_DEVICE, nvnQueueBuilderSetDevice, void (*)(void *, void *))(qb, *(void *const *)(dev + 0x10));
    NVNCALL(PGS_QB_FLAGS, nvnQueueBuilderSetFlags, void (*)(void *, int32_t))(qb, (((const uint8_t *)desc)[0x18] == 0) << 1);
    NVNCALL(PGS_QB_CMD_SIZE, nvnQueueBuilderSetCommandMemorySize, void (*)(void *, uint64_t))(qb, (uint64_t)cmd);
    NVNCALL(PGS_QB_COMPUTE_SIZE, nvnQueueBuilderSetComputeMemorySize, void (*)(void *, uint64_t))(qb, (uint64_t)(int64_t)desc[1]);
    NVNCALL(PGS_QB_CTL_SIZE, nvnQueueBuilderSetControlMemorySize, void (*)(void *, uint64_t))(qb, (uint64_t)ctl);
    NVNCALL(PGS_QB_PRIORITY, nvnQueueBuilderSetQueuePriority, void (*)(void *, int32_t))(qb, desc[3] == 0 ? 1000 : 10);
    if (desc[0] >= 0x100) NVNCALL(PGS_QB_FLUSH, nvnQueueBuilderSetCommandFlushThreshold, void (*)(void *, uint64_t))(qb, (uint64_t)cmd);
    uint64_t size = NVNCALL(PGS_QB_MEM_SIZE, nvnQueueBuilderGetQueueMemorySize, uint64_t (*)(const void *))(qb);
    void *alloc = *(void *const *)dev;
    void *mem = ((void *(*)(void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[2])(alloc, size, 0x1000);
    palg_uptr local = { NULL, alloc, size, 0x1000 };
    NVNCALL(PGS_QB_MEMORY, nvnQueueBuilderSetQueueMemory, void (*)(void *, void *, uint64_t))(qb, mem, size);
    void *pb = qb;
    palg_uptr own = GR_FN(0xbcd600, palg_uptr (*)(void *, void *const *))(*(void *const *)dev, &pb);
    uint8_t *q = own.p;
    GR_FN(0xbcd574, void (*)(void *, void *))(q + 0x2000, mem);
    *(uint64_t *)(q + 0x2018) = local.align; *(uint64_t *)(q + 0x2010) = local.size; *(void **)(q + 0x2008) = local.alloc;
    palg_pair ret = GR_FN(0xbcd6e0, palg_pair (*)(void *, palg_uptr *))(self, &own);
    uint8_t *left = own.p; own.p = NULL;
    if (left) GR_FN(0xbdf7a4, void (*)(const void *, void *))(&own.alloc, left);
    GR_FN(0xbcd574, void (*)(void *, void *))(&local.p, NULL);
    return ret;
}
