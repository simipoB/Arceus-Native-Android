// The game renderer, stage 1 for Legends: Arceus 1.1.1 (DM_GR=1): host versions of Game Freak's own NVN renderer (main+0x2a7xxxx..0x2acxxxx; mapped in
//   galar-re/ghidra-out/arceus-gfx-api.md), each doing exactly what the game's did, through the game's own NVN table (main+0x42f0000: each entry holds the
//   function; ADRP / LDR X8, [X8, #slot] / BLR X8). Read from the instructions (Ghidra arceus_main.elf, address = main + 0x100000), not the decompile.
//
// The record context ctx (on the caller's stack, set up by main+0x2a9cc04): +0x10 the NVNcommandBuffer; +0x2b8 index size, +0x2c0 the index buffer's ring entry
//   (16 bytes, cached), +0x2d0 NVN index type, +0x2d8 its GPU address, +0x358 the current primitive.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

#define CTX_CB(ctx) (*(void **)((uint8_t *)(ctx) + 0x10))

// main+0x2a9cd4c: a uniform buffer bound for each stage in a stage mask (bit 1 vertex, 2 fragment, 4 geometry, 8 tess control, 0x10 tess eval, 0x20 compute;
//   the game's jump table main+0x3983ee0 maps any other bit to the fragment stage). buf: a resource entry {u8 valid; obj *}; obj+0x20 the NVNbuffer, +0x40 its address
static uint32_t arc_stage(uint32_t bit) {
    switch (bit) { case 1: return 0; case 4: return 2; case 8: return 3; case 0x10: return 4; case 0x20: return 5; default: return 1; }
}
void arc_bind_uniform_buffer(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *buf) {
    if (!buf[0] || !bits) return;
    const uint8_t *obj = *(const uint8_t *const *)(buf + 8); void *nb = *(void *const *)(obj + 0x20);
    for (uint32_t bit = 1; bit <= bits; bit <<= 1) {
        if (!(bits & bit)) continue;
        uint32_t st = arc_stage(bit); void *cb = CTX_CB(ctx); uint64_t a = *(const uint64_t *)(obj + 0x40);
        uint64_t n = GR_GFN(0x42f04a0, uint64_t (*)(void *))(nb);   // nvnBufferGetSize
        GR_GFN(0x42f0c18, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, n);   // nvnCommandBufferBindUniformBuffer
        if (bit == 0x80000000u) break;
    }
}

// main+0x2aaa8b0: the only draw executor (every draw and dispatch of the renderer). d: the DrawCall (+0x58 index buffer, +0x60 index bits, +0x64 the NVN primitive,
//   +0x68 point size, +0x6c line width, +0x70 count, +0x74 instances, +0x78 first vertex / base vertex, +0x7c first index, +0x80 base instance, +0x84.. dispatch, +0x90 compute)
static uint64_t arc_index_address(const uint8_t *d, uint8_t *ctx, const uint8_t *ib);
void arc_draw(const uint8_t *d, uint8_t *ctx) {
    void *cb = CTX_CB(ctx);
    if (d[0x90]) { GR_GFN(0x42f0d18, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, *(const uint32_t *)(d + 0x84), *(const uint32_t *)(d + 0x88), *(const uint32_t *)(d + 0x8c)); return; }
    uint32_t prim = *(const uint32_t *)(d + 0x64); *(uint32_t *)(ctx + 0x358) = prim;
    if (prim <= 0xb) {
        if ((1u << prim) & 0xc0eu) GR_GFN(0x42f0dc0, void (*)(void *, float))(cb, *(const float *)(d + 0x6c));   // nvnCommandBufferSetLineWidth
        else if (prim == 0) GR_GFN(0x42f0db8, void (*)(void *, float))(cb, *(const float *)(d + 0x68));       // nvnCommandBufferSetPointSize
    }
    const uint8_t *ib = *(const uint8_t *const *)(d + 0x58);
    uint32_t count = *(const uint32_t *)(d + 0x70), inst = *(const uint32_t *)(d + 0x74), v0 = *(const uint32_t *)(d + 0x78);
    if (!ib) {
        if (inst >= 2) GR_GFN(0x42f0cc8, void (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))(cb, *(const uint32_t *)(ctx + 0x358), v0, count, *(const uint32_t *)(d + 0x80), inst);
        else GR_GFN(0x42f0cb0, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, *(const uint32_t *)(ctx + 0x358), v0, count);
        return;
    }
    uint64_t addr = arc_index_address(d, ctx, ib);
    uint32_t p = *(const uint32_t *)(ctx + 0x358), t = *(const uint32_t *)(ctx + 0x2d0);
    if (inst >= 2) GR_GFN(0x42f0cd0, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t, uint32_t, uint32_t, uint32_t))(cb, p, t, count, addr, v0, *(const uint32_t *)(d + 0x80), inst);
    else if (v0) GR_GFN(0x42f0cc0, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t, uint32_t))(cb, p, t, count, addr, v0);
    else GR_GFN(0x42f0cb8, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t))(cb, p, t, count, addr);
}
// the index buffer's entry for this frame: its ring index (the device's frame counter, +0x98 → +0x138, modulo the ring's count at +0xa0; a mask for 1 or 2), resolved by
//   main+0x2ac0470, cached in ctx as the game does (+0x2c0 the entry, +0x2d8 its address, +0x2d0 the NVN index type, +0x2b8 the index size); the first index's address
static uint64_t arc_index_address(const uint8_t *d, uint8_t *ctx, const uint8_t *ib) {
    uint64_t fc = *(const uint64_t *)(*(const uint8_t *const *)(ib + 0x98) + 0x138); uint32_t rn = *(const uint32_t *)(ib + 0xa0);
    uint64_t ri = rn <= 2 ? fc & (uint64_t)(uint32_t)(rn - 1) : fc % rn;
    const uint8_t *e = GR_FN(0x2ac0470, const uint8_t *(*)(int64_t, const void *))((int64_t)(int32_t)ri, ib + 0x58);
    uint32_t bits = *(const uint32_t *)(d + 0x60); uint8_t cv = ctx[0x2c0], ev = e[0];
    int update = (cv && ev) ? *(const uint64_t *)(ctx + 0x2c8) != *(const uint64_t *)(e + 8) : (ev != 0);
    if (update) {
        const uint8_t *obj = ev ? *(const uint8_t *const *)(e + 8) : NULL;
        *(uint64_t *)(ctx + 0x2d8) = *(const uint64_t *)(obj + 0x40);
        memcpy(ctx + 0x2c0, e, 16);
        if (bits == 8) *(uint32_t *)(ctx + 0x2d0) = 0; else if (bits == 16) *(uint32_t *)(ctx + 0x2d0) = 1; else if (bits == 32) *(uint32_t *)(ctx + 0x2d0) = 2;
        *(uint32_t *)(ctx + 0x2b8) = bits >> 3;
    }
    uint32_t first = *(const uint32_t *)(d + 0x7c);
    return *(const uint64_t *)(ctx + 0x2d8) + (uint64_t)*(const uint32_t *)(ctx + 0x2b8) * first;
}

// ---------- Stage 2 (DM_GR=2): the same functions recording gr's own commands into the list the command buffer records into (gr_rec.c gr_nvn_put); a command buffer
//   that is not recording into gr goes through the stage 1 version. The values are what the NVN calls above would have recorded (hle_nvn.c), so gr runs the same
//   draws; line width and point size are left out as the host's NVN leaves them (the shader gives the point size) ----------
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);
void arcl_bind_uniform_buffer(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *buf) {
    if (!buf[0] || !bits) return;
    const uint8_t *obj = *(const uint8_t *const *)(buf + 8); void *nb = *(void *const *)(obj + 0x20);
    for (uint32_t bit = 1; bit <= bits; bit <<= 1) {
        if (!(bits & bit)) continue;
        uint32_t st = arc_stage(bit); void *cb = CTX_CB(ctx); uint64_t a = *(const uint64_t *)(obj + 0x40);
        uint64_t n = GR_GFN(0x42f04a0, uint64_t (*)(void *))(nb);   // (nvnBufferGetSize: the host's own buffer, a query)
        grc_buf *g = gr_nvn_put(cb, GRC_CONSTANT_BUFFER, sizeof *g);
        if (g) *g = (grc_buf){ slot, (int32_t)st, a, n };
        else GR_GFN(0x42f0c18, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, n);
        if (bit == 0x80000000u) break;
    }
}
void arcl_draw(const uint8_t *d, uint8_t *ctx) {
    void *cb = CTX_CB(ctx);
    if (d[0x90]) {
        grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g); if (!g) { arc_draw(d, ctx); return; }
        *g = (grc_dispatch){ *(const int32_t *)(d + 0x84), *(const int32_t *)(d + 0x88), *(const int32_t *)(d + 0x8c) }; return; }
    uint32_t prim = *(const uint32_t *)(d + 0x64);
    const uint8_t *ib = *(const uint8_t *const *)(d + 0x58);
    uint32_t count = *(const uint32_t *)(d + 0x70), inst = *(const uint32_t *)(d + 0x74), v0 = *(const uint32_t *)(d + 0x78), bi = *(const uint32_t *)(d + 0x80);
    if (!ib) {
        grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g); if (!g) { arc_draw(d, ctx); return; }
        *(uint32_t *)(ctx + 0x358) = prim;
        *g = inst >= 2 ? (grc_draw){ (int32_t)prim, (int32_t)count, (int32_t)v0, (int32_t)inst, (int32_t)bi } : (grc_draw){ (int32_t)prim, (int32_t)count, (int32_t)v0, 1, 0 };
        return; }
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g); if (!g) { arc_draw(d, ctx); return; }
    *(uint32_t *)(ctx + 0x358) = prim;
    uint64_t addr = arc_index_address(d, ctx, ib);
    int32_t t = *(const int32_t *)(ctx + 0x2d0);
    *g = inst >= 2 ? (grc_draw_indexed){ (int32_t)prim, t, (int32_t)count, (int32_t)v0, (int32_t)inst, (int32_t)bi, addr } : (grc_draw_indexed){ (int32_t)prim, t, (int32_t)count, (int32_t)v0, 1, 0, addr };
}

// ---------- More binds (read from the instructions; the same stage jump tables as main+0x2a9cd4c's: main+0x3983f00 / +0x3983f20 / +0x3983f40) ----------
// main+0x2a9ce4c: a storage buffer for each stage in the mask (as the uniform buffer)
void arc_bind_storage_buffer(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *buf) {
    if (!buf[0] || !bits) return;
    const uint8_t *obj = *(const uint8_t *const *)(buf + 8); void *nb = *(void *const *)(obj + 0x20);
    for (uint32_t bit = 1; bit <= bits; bit <<= 1) {
        if (!(bits & bit)) continue;
        uint32_t st = arc_stage(bit); void *cb = CTX_CB(ctx); uint64_t a = *(const uint64_t *)(obj + 0x40);
        uint64_t n = GR_GFN(0x42f04a0, uint64_t (*)(void *))(nb);
        grc_buf *g = gr_nvn_put(cb, GRC_STORAGE_BUFFER, sizeof *g);
        if (g) *g = (grc_buf){ slot, (int32_t)st, a, n };
        else GR_GFN(0x42f0c38, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, n);   // nvnCommandBufferBindStorageBuffer
        if (bit == 0x80000000u) break;
    }
}
// main+0x2a9cf4c: a texture with its sampler. The IDs are cached back through tid / sid (negative: not yet; the sampler's only when the texture entry is valid);
//   the handle is 0 when either ID is still negative; then BindTexture for each stage in the mask
void arc_bind_texture(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *tex, const uint8_t *smp, int32_t *tid, int32_t *sid) {
    if (tex[0]) {
        if (*tid < 0) { const uint8_t *o = *(const uint8_t *const *)(tex + 8); if (o) *tid = *(const int32_t *)(o + 0x80); }
        if (*sid < 0 && smp[0]) { const uint8_t *o = *(const uint8_t *const *)(smp + 8); if (o) *sid = *(const int32_t *)(o + 0x68); }
    }
    uint64_t h = 0;
    if (*tid >= 0 && *sid >= 0) h = GR_GFN(0x42f0080, uint64_t (*)(const void *, int32_t, int32_t))(*(const uint8_t *const *)ctx + 0x10, *tid, *sid);   // nvnDeviceGetTextureHandle
    for (uint32_t bit = 1; bits && bit <= bits; bit <<= 1) {
        if (!(bits & bit)) continue;
        uint32_t st = arc_stage(bit); void *cb = CTX_CB(ctx);
        grc_tex *g = gr_nvn_put(cb, GRC_TEXTURE, sizeof *g);
        if (g) *g = (grc_tex){ slot, (int32_t)st, h };
        else GR_GFN(0x42f0c48, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);   // nvnCommandBufferBindTexture
        if (bit == 0x80000000u) break;
    }
}
// main+0x2a9d08c: an image (its ID at obj+0x84) for each stage in the mask
void arc_bind_image(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *img) {
    if (!img[0]) return;
    const uint8_t *o = *(const uint8_t *const *)(img + 8);
    uint64_t h = GR_GFN(0x42f0090, uint64_t (*)(const void *, int32_t))(*(const uint8_t *const *)ctx + 0x10, *(const int32_t *)(o + 0x84));   // nvnDeviceGetImageHandle
    for (uint32_t bit = 1; bits && bit <= bits; bit <<= 1) {
        if (!(bits & bit)) continue;
        uint32_t st = arc_stage(bit); void *cb = CTX_CB(ctx);
        grc_tex *g = gr_nvn_put(cb, GRC_IMAGE, sizeof *g);
        if (g) *g = (grc_tex){ slot, (int32_t)st, h };
        else GR_GFN(0x42f0c58, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);   // nvnCommandBufferBindImage
        if (bit == 0x80000000u) break;
    }
}

// ---------- The pass begin (main+0x2ab0408) and its clears (main+0x2ab06f0), read from the instructions. ps: the pass's description; one function for both stages
//   (gr's commands when the command buffer records into gr, else the NVN calls the game made). GF's NVN table is in the SDK's order (slot 0xb30 + 8 x (n - 1)):
//   0xcf8 ClearColor, 0xd10 ClearDepthStencil, 0xd30 SetViewports, 0xd48 SetScissors, 0xd50 SetDepthRange ----------
// the clears: ps+0x88..+0x90 colour entries of 20 bytes {index; rgba}, each ClearColor(index, rgba, 0xf); then ClearDepthStencil when ps+0xc0 (depth: ps+0xc4) or the
//   stencil mask ps+0xcc (value ps+0xc8) is set: (depth or 0, depth on, stencil or 0, mask)
void arc_pass_clear(const uint8_t *ps, uint8_t *ctx) {
    for (const uint8_t *e = *(const uint8_t *const *)(ps + 0x88), *end = *(const uint8_t *const *)(ps + 0x90); e != end; e += 0x14) {
        void *cb = CTX_CB(ctx); float rgba[4]; memcpy(rgba, e + 4, 16); int32_t idx = *(const int32_t *)e;
        grc_clear_bound *g = gr_nvn_put(cb, GRC_CLEAR_BOUND, sizeof *g);
        if (g) { g->index = idx; g->mask = 0xf; memcpy(g->rgba, rgba, 16); }
        else GR_GFN(0x42f0cf8, void (*)(void *, int32_t, const float *, int32_t))(cb, idx, rgba, 0xf);   // nvnCommandBufferClearColor
    }
    int dep = ps[0xc0] != 0; int32_t sm = *(const int32_t *)(ps + 0xcc);
    if (!dep && !sm) return;
    float d = dep ? *(const float *)(ps + 0xc4) : 0.0f; int32_t sv = sm ? *(const int32_t *)(ps + 0xc8) : 0;
    void *cb = CTX_CB(ctx);
    grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) *g = (grc_clear_bound_ds){ d, dep, sv, sm };
    else GR_GFN(0x42f0d10, void (*)(void *, float, uint32_t, int32_t, int32_t))(cb, d, (uint32_t)dep, sv, sm);   // nvnCommandBufferClearDepthStencil
}
// the begin: the render targets (main+0x2ab04cc, the game's: it also fills each target's full-size viewport and scissor in ctx), then ps+0x50..+0x58 viewport entries
//   of 20 bytes {index; x, y, w, h} copied to ctx+0xac + 16 x index, n = the highest index + 1; SetViewports(0, n, ctx+0xac), SetScissors(0, n, ctx+0x12c),
//   SetDepthRange(ps+0xd0, ps+0xd4); then the clears. As gr's commands: the viewports with the depth range in each (gr, as nr, reads index 0 of each)
void arc_pass_begin(const uint8_t *ps, void *unused, uint8_t *ctx) {
    (void)unused;
    GR_FN(0x2ab04cc, void (*)(const uint8_t *, uint8_t *))(ps, ctx);
    uint32_t n = 1;
    for (const uint8_t *e = *(const uint8_t *const *)(ps + 0x50), *end = *(const uint8_t *const *)(ps + 0x58); e != end; e += 0x14) {
        uint32_t i = *(const uint32_t *)e; memcpy(ctx + 0xac + 16 * (uint64_t)i, e + 4, 16);
        if (i >= n) n = i + 1;
    }
    float dn = *(const float *)(ps + 0xd0), df = *(const float *)(ps + 0xd4);
    void *cb = CTX_CB(ctx);
    grc_viewports *v = n <= 16 ? gr_nvn_put(cb, GRC_VIEWPORTS, sizeof *v) : NULL;
    grc_scissors *s = v ? gr_nvn_put(cb, GRC_SCISSORS, sizeof *s) : NULL;
    if (v && s) {
        v->first = 0; v->n = (int32_t)n; s->first = 0; s->n = (int32_t)n;
        for (uint32_t i = 0; i < n; i++) { memcpy(v->v[i], ctx + 0xac + 16 * i, 16); v->v[i][4] = dn; v->v[i][5] = df; memcpy(s->r[i], ctx + 0x12c + 16 * i, 16); }
    } else {
        if (v) { v->first = 0; v->n = 0; }   // (put but no room for the scissors: an empty command, and the NVN calls)
        GR_GFN(0x42f0d30, void (*)(void *, int32_t, int32_t, const void *))(cb, 0, (int32_t)n, ctx + 0xac);    // nvnCommandBufferSetViewports
        GR_GFN(0x42f0d48, void (*)(void *, int32_t, int32_t, const void *))(cb, 0, (int32_t)n, ctx + 0x12c);   // nvnCommandBufferSetScissors
        GR_GFN(0x42f0d50, void (*)(void *, float, float))(cb, dn, df);                                         // nvnCommandBufferSetDepthRange
    }
    arc_pass_clear(ps, ctx);
}

// ---------- The material draw (main+0x2aaa398) and its transform-feedback version (main+0x2aaa488), read from the instructions; one function for both stages.
//   ps: the draw's description (as main+0x2aaa8b0's d); slots: 0xc00 BindProgram, 0xc28 BindTransformFeedbackBuffer, 0xc88 / 0xc90 Begin / EndTransformFeedback,
//   0xca8 DrawTransformFeedback, 0xde0 SetRasterizerDiscard. The draw itself goes through main+0x2aaa8b0's entry (hooked: arc_draw / arcl_draw) ----------
// a ring object's entry for this frame (the device's frame counter +0x98 -> +0x138 modulo the count at +0xa0, a mask for 1 or 2; resolved by main+0x2ac0470)
static const uint8_t *arc_ring(const uint8_t *obj) {
    uint64_t fc = *(const uint64_t *)(*(const uint8_t *const *)(obj + 0x98) + 0x138); uint32_t rn = *(const uint32_t *)(obj + 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    return GR_FN(0x2ac0470, const uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)i, obj + 0x58);
}
static void arc_put_program(uint8_t *ctx, const void *prog, int32_t stages) {
    void *cb = CTX_CB(ctx); grc_program *g = gr_nvn_put(cb, GRC_PROGRAM, sizeof *g);
    if (g) { g->prog = prog; g->stages = stages; }
    else GR_GFN(0x42f0c00, void (*)(void *, const void *, int32_t))(cb, prog, stages);   // nvnCommandBufferBindProgram
}
static void arc_put_rast_discard(uint8_t *ctx, uint8_t on) {
    void *cb = CTX_CB(ctx); grc_rast_discard *g = gr_nvn_put(cb, GRC_RAST_DISCARD, sizeof *g);
    if (g) g->on = on != 0;
    else GR_GFN(0x42f0de0, void (*)(void *, uint32_t))(cb, on);   // nvnCommandBufferSetRasterizerDiscard
}
static void arc_put_tf_state(uint8_t *ctx, int32_t what, uint64_t ctl) {
    void *cb = CTX_CB(ctx); grc_tf_state *g = gr_nvn_put(cb, GRC_TF_STATE, sizeof *g);
    if (g) *g = (grc_tf_state){ what, 0, ctl };
    else GR_GFN(what ? 0x42f0c90 : 0x42f0c88, void (*)(void *, uint64_t))(cb, ctl);   // nvnCommandBufferEnd / BeginTransformFeedback
}
// the programs: ps+0x00..+0x08 entries of 48 bytes {stage mask or 0; ...; +8 a program reference (byte: valid)}. Not valid: BindProgram(NULL, mask or 0x3f); valid: the
//   program main+0x2a80638(*(*ctx + 0x6120), entry + 8) gives {program; ...; +0x10 its stage mask}, bound for the entry's mask or else its own. Then ps+0x38 (a capture):
//   main+0x2aaa488, else the draw
void arc_material_draw(const uint8_t *ps, uint8_t *ctx) {
    for (const uint8_t *e = *(const uint8_t *const *)ps, *end = *(const uint8_t *const *)(ps + 8); e != end; e += 0x30) {
        int32_t st = *(const int32_t *)e;
        if (!e[8]) { arc_put_program(ctx, NULL, st ? st : 0x3f); continue; }
        const uint8_t *r = GR_FN(0x2a80638, const uint8_t *(*)(void *, const uint8_t *))(*(void *const *)(*(const uint8_t *const *)ctx + 0x6120), e + 8);
        arc_put_program(ctx, *(void *const *)r, st ? st : *(const int32_t *)(r + 0x10));
    }
    if (*(const void *const *)(ps + 0x38)) GR_FN(0x2aaa488, void (*)(const uint8_t *, uint8_t *))(ps, ctx);
    else GR_FN(0x2aaa8b0, void (*)(const uint8_t *, uint8_t *))(ps, ctx);
}
// the capture: tfo = ps+0x38. Its control buffer (ring object tfo+0x20; cached in ctx+0x2e0 {valid; entry}, the address at ctx+0x2f0 = entry+0x40) taken anew when its
//   entry is valid and not the cached one. tfo+0x28 set: DrawTransformFeedback(ctx+0x358, ctl) and nothing more. Else the buffers tfo+0x00..+0x18 (ring objects; cached
//   in ctx+0x2f8 + 16 x k): when the entry differs from the cache (both valid and another object, or one of them valid), BindTransformFeedbackBuffer(k, entry+0x40,
//   size of the NVN buffer entry+0x20) if the entry is valid, and the cache takes the entry; then rasterizer discard tfo+0x29, begin, the draw, end, discard off
void arc_tf_draw(const uint8_t *ps, uint8_t *ctx) {
    const uint8_t *tfo = *(const uint8_t *const *)(ps + 0x38);
    const uint8_t *r = arc_ring(*(const uint8_t *const *)(tfo + 0x20));
    if (r[0] && !(ctx[0x2e0] && *(const uint64_t *)(ctx + 0x2e8) == *(const uint64_t *)(r + 8))) {
        *(uint64_t *)(ctx + 0x2f0) = *(const uint64_t *)(*(const uint8_t *const *)(r + 8) + 0x40); memcpy(ctx + 0x2e0, r, 16); }
    if (tfo[0x28]) {   // (never seen called: the host's NVN draws nothing for it either)
        GR_GFN(0x42f0ca8, void (*)(void *, uint32_t, uint64_t))(CTX_CB(ctx), *(const uint32_t *)(ctx + 0x358), *(const uint64_t *)(ctx + 0x2f0)); return; }
    for (int k = 0; k < 4; k++) {
        const uint8_t *buf = *(const uint8_t *const *)(tfo + 8 * k); if (!buf) continue;
        const uint8_t *e = arc_ring(buf); uint8_t *c = ctx + 0x2f8 + 16 * k;
        int upd = c[0] && e[0] ? *(const uint64_t *)(c + 8) != *(const uint64_t *)(e + 8) : (c[0] | e[0]) != 0;
        if (!upd) continue;
        if (e[0]) {
            const uint8_t *o = *(const uint8_t *const *)(e + 8); uint64_t a = *(const uint64_t *)(o + 0x40);
            uint64_t n = GR_GFN(0x42f04a0, uint64_t (*)(void *))(*(void *const *)(o + 0x20));   // (nvnBufferGetSize: a query)
            void *cb = CTX_CB(ctx); grc_tf_bind *g = gr_nvn_put(cb, GRC_TF_BIND, sizeof *g);
            if (g) *g = (grc_tf_bind){ k, 0, a, n };
            else GR_GFN(0x42f0c28, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, k, a, n);   // nvnCommandBufferBindTransformFeedbackBuffer
        }
        memcpy(c, e, 16);
    }
    uint64_t ctl = *(const uint64_t *)(ctx + 0x2f0);
    arc_put_rast_discard(ctx, tfo[0x29]);
    arc_put_tf_state(ctx, 0, ctl);
    GR_FN(0x2aaa8b0, void (*)(const uint8_t *, uint8_t *))(ps, ctx);
    arc_put_tf_state(ctx, 1, *(const uint64_t *)(ctx + 0x2f0));
    arc_put_rast_discard(ctx, 0);
}

// ---------- The vertex input (main+0x2ab91c0), read from the instructions; one function for both stages. vd = obj+0x1b0: +0x00 the attribute states' reference
//   {byte valid; +8 key}, cached in ctx+0x338; +0x10 the stream states' reference, cached in ctx+0x348; +0x20..+0x28 vertex buffers of 16 bytes {index; ring object},
//   each cached in ctx+0x1b8 + 16 x index. A reference is bound when it differs from its cache (both valid and another key, or only one valid); the cache takes it.
//   Slots: 0xbf0 BindVertexAttribState, 0xbf8 BindVertexStreamState, 0xc08 BindVertexBuffer; 0x4a0 nvnBufferGetSize (a query) ----------
static int arc_differs(const uint8_t *c, const uint8_t *e) { return c[0] && e[0] ? *(const uint64_t *)(c + 8) != *(const uint64_t *)(e + 8) : (c[0] | e[0]) != 0; }
void arc_vertex(const uint8_t *obj, uint8_t *ctx) {
    const uint8_t *vd = *(const uint8_t *const *)(obj + 0x1b0);
    for (int k = 0; k < 2; k++) {   // the attribute states (main+0x2a7fad8: 4 bytes each), then the stream states (main+0x2a7fc44: 8 bytes each)
        const uint8_t *ref = vd + 0x10 * k; uint8_t *c = ctx + 0x338 + 0x10 * k;
        if (!arc_differs(c, ref)) continue;
        memcpy(c, ref, 16);
        if (!ref[0]) continue;
        const uint8_t *const *v = GR_FN(k ? 0x2a7fc44 : 0x2a7fad8, const uint8_t *const *(*)(void *, const uint8_t *))(*(void *const *)ctx, ref);
        const uint8_t *st = v[0]; int32_t n = (int32_t)((v[1] - v[0]) >> (k ? 3 : 2));
        void *cb = CTX_CB(ctx);
        void *g = n >= 0 && n <= 16 ? gr_nvn_put(cb, k ? GRC_VERTEX_STREAMS : GRC_VERTEX_ATTRIBS, 8 + (uint32_t)n * (k ? 8 : 4)) : NULL;
        if (g) { ((int32_t *)g)[0] = 0; ((int32_t *)g)[1] = n; memcpy((uint8_t *)g + 8, st, (size_t)n * (k ? 8 : 4)); }
        else GR_GFN(k ? 0x42f0bf8 : 0x42f0bf0, void (*)(void *, int32_t, const void *))(cb, n, st);   // nvnCommandBufferBindVertexStreamState / AttribState
    }
    for (const uint8_t *e = *(const uint8_t *const *)(vd + 0x20), *end = *(const uint8_t *const *)(vd + 0x28); e != end; e += 0x10) {
        uint32_t idx = *(const uint32_t *)e;
        const uint8_t *r = arc_ring(*(const uint8_t *const *)(e + 8)); uint8_t *c = ctx + 0x1b8 + 16 * (uint64_t)idx;
        if (!arc_differs(c, r)) continue;
        if (r[0]) {
            const uint8_t *o = *(const uint8_t *const *)(r + 8); uint64_t a = *(const uint64_t *)(o + 0x40);
            uint64_t n = GR_GFN(0x42f04a0, uint64_t (*)(void *))(*(void *const *)(o + 0x20));
            void *cb = CTX_CB(ctx); grc_vbuf *g = idx < 16 ? gr_nvn_put(cb, GRC_VERTEX_BUFFER, sizeof *g) : NULL;
            if (g) *g = (grc_vbuf){ (int32_t)idx, 0, a, n };
            else GR_GFN(0x42f0c08, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, (int32_t)idx, a, n);   // nvnCommandBufferBindVertexBuffer
        }
        memcpy(c, r, 16);
    }
}
