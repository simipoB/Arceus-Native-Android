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
