// The game renderer for Scarlet / Violet 4.0.0 (one program: every address is the same in both mains). Their graphics code is Nintendo's nn::gfx 13.3.13 NVN backend
//   (CommandBufferImpl<NvnApi>: the NVNcommandBuffer at +0xb0, where Sword / Shield's nn::gfx 7.3.2 has it at +0xb8), calling NVN through the SDK's global function
//   pointers (main+0x46ff600..0x4700698, filled at boot by main+0xbe1110..; each a plain pointer: ADRP / LDR X8, [X8, #got] / LDR X8, [X8] / BR X8 through the GOT at
//   main+0x46d2xxx). Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000), not the decompile. One host function per game function for both
//   stages: gr's own commands when the command buffer records into a gr list (DM_GR=2, gr_rec.c gr_nvn_put), else the NVN call the game made.
// The game's conversions are called as they are (pure functions): main+0x7f1388 the primitive, +0x7f13dc the index format, +0x7f13fc a GpuAddress {u64; u64} to an NVN
//   buffer address, +0x7f1398 the shader stage, +0x7f13a8 the stage bits.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload); int gr_nvn_recording(void *cb);

#define PAL_CB(o) (*(void **)((uint8_t *)(o) + 0xb0))
// the NVN function pointers (the variables the GOT points at)
enum {
    PV_DISPATCH = 0x4700308, PV_DRAW_ARRAYS = 0x47002a0, PV_DRAW_ARRAYS_INST = 0x47002b8, PV_DRAW_ELEM_BV = 0x47002b0, PV_DRAW_ELEM_INST = 0x47002c0,
    PV_VATTR = 0x47001c0, PV_VSTREAM = 0x47001c8, PV_VIEWPORTS = 0x4700320, PV_SCISSORS = 0x4700338, PV_DEPTH_RANGE = 0x4700340, PV_DEPTH_RANGES = 0x4700350,
    PV_POLY = 0x47001b0, PV_POLY_OFFSET = 0x47003c8, PV_MS = 0x47001a8, PV_SAMPLE_MASK = 0x47003d8, PV_DEPTH_CLAMP = 0x47003e8, PV_RAST_DISCARD = 0x47003e0,
    PV_CONSERVATIVE = 0x47003f0, PV_BLEND = 0x4700190, PV_CHMASK = 0x4700198, PV_COLOR = 0x47001a0, PV_BLEND_COLOR = 0x47003b0, PV_DS = 0x47001b8,
    PV_ST_VMASK = 0x4700398, PV_ST_WMASK = 0x47003a0, PV_ST_REF = 0x47003a8, PV_DEPTH_BOUNDS = 0x4700348,
    PV_BIND_PROGRAM = 0x47001d0, PV_BIND_VBUF = 0x47001d8, PV_TEX_HANDLE = 0x46ff650, PV_BIND_TEX = 0x4700228, PV_BIND_UBO = 0x47001e8, PV_BIND_SSBO = 0x4700210,
};
static uint32_t pal_prim(int32_t p) { return GR_FN(0x7f1388, uint32_t (*)(int32_t))(p); }
static uint32_t pal_itype(int32_t f) { return GR_FN(0x7f13dc, uint32_t (*)(int32_t))(f); }
static uint64_t pal_addr(const uint64_t *ga) { return GR_FN(0x7f13fc, uint64_t (*)(uint64_t, uint64_t))(ga[0], ga[1]); }
static uint32_t pal_stage(int32_t s) { return GR_FN(0x7f1398, uint32_t (*)(int32_t))(s); }

// main+0x7f09b4 Dispatch(x, y, z)
void pal_dispatch(uint8_t *o, uint32_t x, uint32_t y, uint32_t z) {
    void *cb = PAL_CB(o); grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g);
    if (g) *g = (grc_dispatch){ (int32_t)x, (int32_t)y, (int32_t)z };
    else GR_GFN(PV_DISPATCH, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, x, y, z);   // nvnCommandBufferDispatchCompute
}
// main+0xc8d0f0 Draw(primitive, vertex count, first vertex)
void pal_draw(uint8_t *o, int32_t prim, int32_t count, int32_t first) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim); grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) *g = (grc_draw){ (int32_t)p, count, first, 1, 0 };
    else GR_GFN(PV_DRAW_ARRAYS, void (*)(void *, uint32_t, int32_t, int32_t))(cb, p, first, count);   // nvnCommandBufferDrawArrays
}
// main+0x7f09c8 Draw(primitive, vertex count, first vertex, instance count, base instance)
void pal_draw_instanced(uint8_t *o, int32_t prim, int32_t count, int32_t first, int32_t inst, int32_t base_inst) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim); grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) *g = (grc_draw){ (int32_t)p, count, first, inst, base_inst };
    else GR_GFN(PV_DRAW_ARRAYS_INST, void (*)(void *, uint32_t, int32_t, int32_t, int32_t, int32_t))(cb, p, first, count, base_inst, inst);   // nvnCommandBufferDrawArraysInstanced
}
// main+0x7f0a30 DrawIndexed(primitive, index format, index buffer, index count, base vertex)
void pal_draw_indexed(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim), t = pal_itype(fmt); uint64_t a = pal_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, 1, 0, a };
    else GR_GFN(PV_DRAW_ELEM_BV, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t))(cb, p, t, count, a, base_vertex);   // nvnCommandBufferDrawElementsBaseVertex
}
// main+0x7f0ab0 DrawIndexed(primitive, index format, index buffer, index count, base vertex, instance count, base instance)
void pal_draw_indexed_instanced(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex, int32_t inst, int32_t base_inst) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim), t = pal_itype(fmt); uint64_t a = pal_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, inst, base_inst, a };
    else GR_GFN(PV_DRAW_ELEM_INST, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t, int32_t, int32_t))(cb, p, t, count, a, base_vertex, base_inst, inst);   // nvnCommandBufferDrawElementsInstanced
}
// main+0x7f0b9c SetVertexBuffer(slot, address, stride, size): the stride is the vertex state's (not passed to NVN)
void pal_set_vertex_buffer(uint8_t *o, int32_t slot, const uint64_t *ga, uint64_t stride, uint64_t size) {
    (void)stride; void *cb = PAL_CB(o); uint64_t a = pal_addr(ga);
    grc_vbuf *g = slot >= 0 && slot < 16 ? gr_nvn_put(cb, GRC_VERTEX_BUFFER, sizeof *g) : NULL;
    if (g) *g = (grc_vbuf){ slot, 0, a, size };
    else GR_GFN(PV_BIND_VBUF, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, slot, a, size);   // nvnCommandBufferBindVertexBuffer
}
// main+0x7f1150 / +0x7f11bc SetConstantBuffer / SetUnorderedAccessBuffer(slot, stage, address, size)
static void pal_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size, int storage) {
    void *cb = PAL_CB(o); uint32_t st = pal_stage(stage); uint64_t a = pal_addr(ga);
    grc_buf *g = gr_nvn_put(cb, storage ? GRC_STORAGE_BUFFER : GRC_CONSTANT_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, size };
    else GR_GFN(storage ? PV_BIND_SSBO : PV_BIND_UBO, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, size);   // nvnCommandBufferBindUniform / StorageBuffer
}
void pal_set_constant_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) { pal_buffer(o, slot, stage, ga, size, 0); }
void pal_set_storage_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) { pal_buffer(o, slot, stage, ga, size, 1); }
// main+0xb5afc0 SetTexture(slot, stage, texture descriptor slot, sampler descriptor slot): the handle from the device (*(o+8))'s NVNdevice
void pal_set_texture(uint8_t *o, int32_t slot, int32_t stage, const uint32_t *tex, const uint32_t *smp) {
    uint64_t h = GR_GFN(PV_TEX_HANDLE, uint64_t (*)(void *, uint32_t, uint32_t))(**(void **const *)(o + 8), *tex, *smp);   // nvnDeviceGetTextureHandle (a query)
    void *cb = PAL_CB(o); uint32_t st = pal_stage(stage);
    grc_tex *g = gr_nvn_put(cb, GRC_TEXTURE, sizeof *g);
    if (g) *g = (grc_tex){ slot, (int32_t)st, h };
    else GR_GFN(PV_BIND_TEX, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);   // nvnCommandBufferBindTexture
}
// main+0xc8d140 SetShader(shader, stage bits): NULL unbinds the stages; else the shader's NVNprogram (+8) for its own stages (+4) unless its flag byte +1 bit 0 asks for
//   the stages given
void pal_set_shader(uint8_t *o, const uint8_t *sh, int32_t bits) {
    const void *prog = NULL; uint32_t stages;
    if (sh && !(sh[1] & 1)) { prog = *(void *const *)(sh + 8); stages = *(const uint32_t *)(sh + 4); }
    else { if (sh) prog = *(void *const *)(sh + 8); stages = GR_FN(0x7f13a8, uint32_t (*)(int32_t))(bits); }
    void *cb = PAL_CB(o); grc_program *g = gr_nvn_put(cb, GRC_PROGRAM, sizeof *g);
    if (g) { g->prog = prog; g->stages = (int32_t)stages; }
    else GR_GFN(PV_BIND_PROGRAM, void (*)(void *, const void *, uint32_t))(cb, prog, stages);   // nvnCommandBufferBindProgram
}

// main+0x7f0b48 SetVertexState(state): +4 the stream count, +0x10 the NVNvertexStreamStates; +8 the attribute count, +0x18 the NVNvertexAttribStates (attributes first)
void pal_set_vertex_state(uint8_t *o, const uint8_t *vs) {
    for (int k = 0; k < 2; k++) {
        int32_t n = *(const int32_t *)(vs + (k ? 4 : 8)); const void *st = *(const void *const *)(vs + (k ? 0x10 : 0x18)); void *cb = PAL_CB(o);
        void *g = n >= 0 && n <= 16 ? gr_nvn_put(cb, k ? GRC_VERTEX_STREAMS : GRC_VERTEX_ATTRIBS, 8 + (uint32_t)n * (k ? 8 : 4)) : NULL;
        if (g) { ((int32_t *)g)[0] = 0; ((int32_t *)g)[1] = n; memcpy((uint8_t *)g + 8, st, (size_t)n * (k ? 8 : 4)); }
        else GR_GFN(k ? PV_VSTREAM : PV_VATTR, void (*)(void *, int32_t, const void *))(cb, n, st);   // nvnCommandBufferBindVertexStreamState / AttribState
    }
}
// the host's NVN keeps scissor and depth range index 0 only (hle_nvn.c SetScissors / SetDepthRanges): gr's commands do the same
static void pal_put_viewports(void *cb, int32_t first, int32_t n, const float *xywh, size_t stride) {   // (xywh: 4 floats every stride floats)
    grc_viewports_xywh *g = n >= 0 && first >= 0 && first + n <= 16 ? gr_nvn_put(cb, GRC_VIEWPORTS_XYWH, sizeof *g) : NULL;
    if (g) { memset(g, 0, sizeof *g); g->first = first; g->n = n; for (int i = 0; i < n; i++) memcpy(g->v[i], xywh + stride * i, 16); return; }
    float t[16 * 4]; int m = n < 0 ? 0 : n > 16 ? 16 : n; for (int i = 0; i < m; i++) memcpy(t + 4 * i, xywh + stride * i, 16);
    GR_GFN(PV_VIEWPORTS, void (*)(void *, int32_t, int32_t, const float *))(cb, first, n, t);   // nvnCommandBufferSetViewports
}
static void pal_put_scissors(void *cb, int32_t first, int32_t n, const int32_t *r, size_t stride) {   // (r: 4 ints every stride ints)
    grc_scissor *g = first == 0 && n >= 1 ? gr_nvn_put(cb, GRC_SCISSOR, sizeof *g) : NULL;
    if (g) { memcpy(g, r, 16); return; }
    if (gr_nvn_recording(cb)) return;   // (recording into gr: nothing the host would keep)
    int32_t t[16 * 4]; int m = n < 0 ? 0 : n > 16 ? 16 : n; for (int i = 0; i < m; i++) memcpy(t + 4 * i, r + stride * i, 16);
    GR_GFN(PV_SCISSORS, void (*)(void *, int32_t, int32_t, const int32_t *))(cb, first, n, t);   // nvnCommandBufferSetScissors
}
static void pal_put_depth_ranges(void *cb, int32_t first, int32_t n, const float *r, size_t stride) {   // (r: 2 floats every stride floats)
    grc_depth_range *g = first == 0 && n >= 1 ? gr_nvn_put(cb, GRC_DEPTH_RANGE, sizeof *g) : NULL;
    if (g) { g->n = r[0]; g->f = r[1]; return; }
    if (gr_nvn_recording(cb)) return;
    float t[16 * 2]; int m = n < 0 ? 0 : n > 16 ? 16 : n; for (int i = 0; i < m; i++) memcpy(t + 2 * i, r + stride * i, 8);
    GR_GFN(PV_DEPTH_RANGES, void (*)(void *, int32_t, int32_t, const float *))(cb, first, n, t);   // nvnCommandBufferSetDepthRanges
}
// main+0xb6cf4c SetScissors(first, n, ScissorStateInfo[]: x, y at +0, w, h at +8, 0x20 bytes each)
void pal_set_scissors(uint8_t *o, int32_t first, int32_t n, const uint8_t *s) { pal_put_scissors(PAL_CB(o), first, n, (const int32_t *)s, 8); }
// main+0xb6d064 SetViewports(first, n, ViewportStateInfo[]: x, y, w, h, min / max depth, 0x30 bytes each): the viewports, then the depth ranges
void pal_set_viewports(uint8_t *o, int32_t first, int32_t n, const uint8_t *v) {
    pal_put_viewports(PAL_CB(o), first, n, (const float *)v, 12);
    pal_put_depth_ranges(PAL_CB(o), first, n, (const float *)(v + 0x10), 12);
}
// main+0xc8d198 SetViewportScissorState(state): SetDepthRange(+0x20, +0x28 as doubles), viewport 0 at +0x10, scissor 0 at +0x30; then for a count +8 above 1 the
//   others from the array *(+0): n - 1 viewports {x, y, w, h}, then n - 1 depth ranges {min, max}, then n - 1 scissors {x, y, w, h}
void pal_set_viewport_scissor(uint8_t *o, const uint8_t *st) {
    void *cb = PAL_CB(o);
    float dn = (float)*(const double *)(st + 0x20), df = (float)*(const double *)(st + 0x28);
    grc_depth_range *g = gr_nvn_put(cb, GRC_DEPTH_RANGE, sizeof *g);
    if (g) { g->n = dn; g->f = df; } else GR_GFN(PV_DEPTH_RANGE, void (*)(void *, float, float))(cb, dn, df);   // nvnCommandBufferSetDepthRange
    pal_put_viewports(cb, 0, 1, (const float *)(st + 0x10), 4);
    pal_put_scissors(cb, 0, 1, (const int32_t *)(st + 0x30), 4);
    int32_t n = *(const int32_t *)(st + 8);
    if (n < 2) return;
    uint32_t m = (uint32_t)n - 1; const uint8_t *a = *(const uint8_t *const *)st, *dr = a + 16 * (uint64_t)m, *sc = dr + 8 * (uint64_t)m;
    pal_put_viewports(cb, 1, (int32_t)m, (const float *)a, 4);
    pal_put_depth_ranges(cb, 1, (int32_t)m, (const float *)dr, 2);
    pal_put_scissors(cb, 1, (int32_t)m, (const int32_t *)sc, 4);
}

// ---------- The state objects: nn::gfx 13.3.13's layouts are 7.3.2's (gr_exec.c apply_raster / apply_blend / apply_ds read them, as for Sword / Shield), but the game
//   changes a bound object right after binding it (main+0x7a57b0's alpha test), so they are recorded by value, as NVN's binds (NVNCALL). What the game also sets and the host's NVN does not keep (sample mask, conservative raster, depth
//   bounds) is left out as there ----------
// main+0xb6d118 SetRasterizerState: BindPolygonState(+0), SetPolygonOffsetClamp(+0x28 factor, +0x20 units, +0x24 clamp), BindMultisampleState(+4), SetSampleMask(+0x1c)
//   when +0x2d bit 0, SetDepthClamp(!(+0x2d bit 1)), SetRasterizerDiscard(!(+0x2d bit 2)), SetConservativeRasterEnable(+0x2d bit 3) when the command buffer's +1 bit 1
void pal_set_rasterizer(uint8_t *o, const uint8_t *rs) {
    void *cb = PAL_CB(o);
    NVNCALL(PV_POLY, nvnCommandBufferBindPolygonState, void (*)(void *, const void *))(cb, rs);
    NVNCALL(PV_POLY_OFFSET, nvnCommandBufferSetPolygonOffsetClamp, void (*)(void *, float, float, float))(cb, *(const float *)(rs + 0x28), *(const float *)(rs + 0x20), *(const float *)(rs + 0x24));
    NVNCALL(PV_MS, nvnCommandBufferBindMultisampleState, void (*)(void *, const void *))(cb, rs + 4);
    if (rs[0x2d] & 1) NVNCALL(PV_SAMPLE_MASK, nvnCommandBufferSetSampleMask, void (*)(void *, uint32_t))(cb, *(const uint32_t *)(rs + 0x1c));
    NVNCALL(PV_DEPTH_CLAMP, nvnCommandBufferSetDepthClamp, void (*)(void *, uint32_t))(cb, !(rs[0x2d] & 2));
    NVNCALL(PV_RAST_DISCARD, nvnCommandBufferSetRasterizerDiscard, void (*)(void *, uint32_t))(cb, !(rs[0x2d] & 4));
    if (o[1] & 2) NVNCALL(PV_CONSERVATIVE, nvnCommandBufferSetConservativeRasterEnable, void (*)(void *, uint32_t))(cb, (rs[0x2d] >> 3) & 1);
}
// main+0xb5b260 SetBlendState: BindBlendState for each of the +0x25 states at *(+0) (8 bytes each), BindChannelMaskState(+0xc), BindColorState(+8), SetBlendColor(+0x10)
void pal_set_blend(uint8_t *o, const uint8_t *bs) {
    void *cb = PAL_CB(o);
    const uint8_t *b = *(const uint8_t *const *)bs;
    for (int i = 0; i < bs[0x25]; i++) NVNCALL(PV_BLEND, nvnCommandBufferBindBlendState, void (*)(void *, const void *))(cb, b + 8 * i);
    NVNCALL(PV_CHMASK, nvnCommandBufferBindChannelMaskState, void (*)(void *, const void *))(cb, bs + 0xc);
    NVNCALL(PV_COLOR, nvnCommandBufferBindColorState, void (*)(void *, const void *))(cb, bs + 8);
    NVNCALL(PV_BLEND_COLOR, nvnCommandBufferSetBlendColor, void (*)(void *, const void *))(cb, bs + 0x10);
}
// main+0xb5b0c4 SetDepthStencilState: BindDepthStencilState(+0), SetStencilValueMask(both, +8), SetStencilMask(both, +0xc), SetStencilRef(back, +0x10), SetStencilRef(front,
//   +0x14), SetDepthBounds(off, 0, 1) unless +0x1a bit 3
void pal_set_depth_stencil(uint8_t *o, const uint8_t *ds) {
    void *cb = PAL_CB(o);
    NVNCALL(PV_DS, nvnCommandBufferBindDepthStencilState, void (*)(void *, const void *))(cb, ds);
    NVNCALL(PV_ST_VMASK, nvnCommandBufferSetStencilValueMask, void (*)(void *, uint32_t, uint32_t))(cb, 3, *(const uint32_t *)(ds + 8));
    NVNCALL(PV_ST_WMASK, nvnCommandBufferSetStencilMask, void (*)(void *, uint32_t, uint32_t))(cb, 3, *(const uint32_t *)(ds + 0xc));
    NVNCALL(PV_ST_REF, nvnCommandBufferSetStencilRef, void (*)(void *, uint32_t, uint32_t))(cb, 2, *(const uint32_t *)(ds + 0x10));
    NVNCALL(PV_ST_REF, nvnCommandBufferSetStencilRef, void (*)(void *, uint32_t, uint32_t))(cb, 1, *(const uint32_t *)(ds + 0x14));
    if (!(ds[0x1a] & 8)) NVNCALL(PV_DEPTH_BOUNDS, nvnCommandBufferSetDepthBounds, void (*)(void *, uint32_t, float, float))(cb, 0, 0.0f, 1.0f);
}

// ---------- Game Freak's engine renderer (main+0xb4f000..0xb61000, Legends: Arceus's grown up): it calls NVN through its own GOT (main+0x46e0bd0..) into the SDK's
//   direct table (main+0x475ca10..: each slot holds the function), so GR_GFN(slot). The record context ctx: +0x28 the NVNcommandBuffer, +0x2e0 the index buffer's
//   resource entry (16 bytes, cached), +0x2f8 its GPU address, +0x2f0 the NVN index type, +0x2d8 the index size, +0x378 the current primitive. A resource reference r
//   (an object with +0x70 its owner, +0x30 its key) resolves to an entry {u8 valid; obj} by main+0xbcbbb0(*(owner + 0x110), r + 0x30); obj+0x20 is the NVNbuffer ----------
#define PALE_CB(ctx) (*(void **)((uint8_t *)(ctx) + 0x28))
enum {
    PS_DRAW_ARRAYS = 0x475d6b0, PS_DRAW_ELEM = 0x475d6b8, PS_DRAW_ELEM_BV = 0x475d6c0, PS_DRAW_ARRAYS_INST = 0x475d6c8, PS_DRAW_ELEM_INST = 0x475d6d0,
    PS_DRAW_ELEM_IND = 0x475d6e0, PS_DISPATCH = 0x475d718, PS_POINT_SIZE = 0x475d7c8, PS_LINE_WIDTH = 0x475d7d0, PS_REPORT_COUNTER = 0x475d860,
    PS_RESET_COUNTER = 0x475d868, PS_BUF_ADDRESS = 0x475ce50, PS_BUF_SIZE = 0x475ce78, PS_BIND_UBO = 0x475d5f8, PS_BIND_SSBO = 0x475d620, PS_BIND_TEX = 0x475d638,
    PS_VIEWPORTS = 0x475d730, PS_SCISSORS = 0x475d748, PS_DEPTH_RANGE = 0x475d750, PS_CLEAR_COLOR = 0x475d6f8, PS_CLEAR_DS = 0x475d710,
    PS_BIND_IMG = 0x475d650, PS_TEX_HANDLE = 0x475ca60, PS_IMG_HANDLE = 0x475ca70, PS_VATTR = 0x475d5d0, PS_VSTREAM = 0x475d5d8, PS_BIND_VBUF = 0x475d5e8,
};
static const uint8_t *pale_res(const uint8_t *r) {
    return GR_FN(0xbcbbb0, const uint8_t *(*)(void *, const uint8_t *))(*(void *const *)(*(const uint8_t *const *)(r + 0x70) + 0x110), r + 0x30);
}
static uint64_t pale_buf_address(const uint8_t *obj) { return GR_GFN(PS_BUF_ADDRESS, uint64_t (*)(void *))(*(void *const *)(obj + 0x20)); }   // nvnBufferGetAddress (a query)

// main+0xb51ef8: the draw executor. d: the draw (+0x58 index buffer reference, +0x60 index bits, +0x64 the NVN primitive, +0x68 point size, +0x6c line width, +0x70 count,
//   +0x74 instances, +0x78 first vertex / base vertex, +0x7c first index, +0x80 base instance; +0x88 an indirect buffer reference with +0x90 its offset, +0x98 a count
//   buffer reference with +0xa0 / +0xa8 / +0xac (the multi-draw helpers main+0xb5a258 / +0xb5a3d8 / +0x260b0c4 take them); +0xb0 a list of +0x74 instance indices
//   with +0xb8 a counter buffer reference and +0xc0 the counter; +0xd0 compute with +0xc4.. its groups). Read from the instructions. With DM_GR=2 the plain draws and the
//   dispatch are gr's commands; the indirect and counter paths stay the game's NVN calls (records in the same list); point size and line width are left out there (the
//   host's NVN does nothing with them)
void pale_draw(const uint8_t *d, uint8_t *ctx) {
    void *cb = PALE_CB(ctx); int rec = gr_nvn_recording(cb);
    if (d[0xd0]) {
        int32_t x = *(const int32_t *)(d + 0xc4), y = *(const int32_t *)(d + 0xc8), z = *(const int32_t *)(d + 0xcc);
        grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g);
        if (g) *g = (grc_dispatch){ x, y, z }; else GR_GFN(PS_DISPATCH, void (*)(void *, int32_t, int32_t, int32_t))(cb, x, y, z);
        return;
    }
    uint32_t prim = *(const uint32_t *)(d + 0x64); *(uint32_t *)(ctx + 0x378) = prim;
    if (!rec) {
        if (prim == 0) { float ps = *(const float *)(d + 0x68); GR_GFN(PS_POINT_SIZE, void (*)(void *, float))(cb, ps >= 0.0f ? ps : 1.0f); goto widths_done; }
        if (prim <= 0xb && ((1u << prim) & 0xc0eu)) { float lw = *(const float *)(d + 0x6c); GR_GFN(PS_LINE_WIDTH, void (*)(void *, float))(cb, lw < 0.0f ? 1.0f : lw); }
        { float lw = *(const float *)(d + 0x6c); if (lw >= 0.0f) GR_GFN(PS_LINE_WIDTH, void (*)(void *, float))(cb, lw); }
    }
widths_done:;
    const uint8_t *ib = *(const uint8_t *const *)(d + 0x58);
    const uint8_t *ind = *(const uint8_t *const *)(d + 0x88);
    uint32_t count = *(const uint32_t *)(d + 0x70), inst = *(const uint32_t *)(d + 0x74), v0 = *(const uint32_t *)(d + 0x78), bi = *(const uint32_t *)(d + 0x80);
    prim = *(const uint32_t *)(ctx + 0x378);
    if (!ib) {
        if (ind) {
            const uint8_t *r = pale_res(ind); uint64_t off = *(const uint64_t *)(d + 0x90); const uint8_t *cr = *(const uint8_t *const *)(d + 0x98);
            if (!cr) { GR_FN(0x260b0c4, void (*)(uint8_t *, const uint8_t *, uint64_t))(ctx, r, off); return; }
            GR_FN(0xb5a258, void (*)(uint8_t *, const uint8_t *, uint64_t, const uint8_t *, uint64_t, uint32_t, uint32_t))(ctx, r, off, pale_res(cr),
                *(const uint64_t *)(d + 0xa0), *(const uint32_t *)(d + 0xa8), *(const uint32_t *)(d + 0xac));
            return;
        }
        grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
        if (g) { *g = inst >= 2 ? (grc_draw){ (int32_t)prim, (int32_t)count, (int32_t)v0, (int32_t)inst, (int32_t)bi } : (grc_draw){ (int32_t)prim, (int32_t)count, (int32_t)v0, 1, 0 }; return; }
        if (inst >= 2) GR_GFN(PS_DRAW_ARRAYS_INST, void (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))(cb, prim, v0, count, bi, inst);
        else GR_GFN(PS_DRAW_ARRAYS, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, prim, v0, count);
        return;
    }
    // the index buffer: taken anew when its entry is valid and not the cached one
    const uint8_t *r = pale_res(ib); uint32_t bits = *(const uint32_t *)(d + 0x60);
    if (r[0] && !(ctx[0x2e0] && *(const uint64_t *)(ctx + 0x2e8) == *(const uint64_t *)(r + 8))) {
        *(uint64_t *)(ctx + 0x2f8) = pale_buf_address(*(const uint8_t *const *)(r + 8));
        memcpy(ctx + 0x2e0, r, 16);
        if (bits == 16) *(uint32_t *)(ctx + 0x2f0) = 1; else if (bits == 32) *(uint32_t *)(ctx + 0x2f0) = 2; else if (bits == 8) *(uint32_t *)(ctx + 0x2f0) = 0;
        *(uint32_t *)(ctx + 0x2d8) = bits >> 3;
    }
    uint32_t t = *(const uint32_t *)(ctx + 0x2f0); uint64_t ia = *(const uint64_t *)(ctx + 0x2f8);
    if (ind) {
        const uint8_t *ir = pale_res(ind); uint64_t off = *(const uint64_t *)(d + 0x90); const uint8_t *cr = *(const uint8_t *const *)(d + 0x98);
        if (cr) { GR_FN(0xb5a3d8, void (*)(uint8_t *, const uint8_t *, uint64_t, const uint8_t *, uint64_t, uint32_t, uint32_t))(ctx, ir, off, pale_res(cr),
                *(const uint64_t *)(d + 0xa0), *(const uint32_t *)(d + 0xa8), *(const uint32_t *)(d + 0xac)); return; }
        uint64_t a = pale_buf_address(ir[0] ? *(const uint8_t *const *)(ir + 8) : NULL);
        GR_GFN(PS_DRAW_ELEM_IND, void (*)(void *, uint32_t, uint32_t, uint64_t, uint64_t))(cb, prim, t, ia, a + off);   // nvnCommandBufferDrawElementsIndirect
        return;
    }
    const uint8_t *cnt = *(const uint8_t *const *)(d + 0xb8);
    if (cnt) {   // one instance per listed index, each between a counter reset and report (the counter's results at its buffer + index x 16)
        const uint32_t *list = *(const uint32_t *const *)(d + 0xb0); const uint8_t *cr = pale_res(cnt);
        if (!list || !*(const void *const *)(cr + 8) || !cr[0]) return;
        uint32_t ctr = *(const uint32_t *)(d + 0xc0); uint64_t base = pale_buf_address(*(const uint8_t *const *)(cr + 8));
        for (uint32_t k = 0; k < inst; k++) {
            uint32_t idx = list[k];
            GR_GFN(PS_RESET_COUNTER, void (*)(void *, uint32_t))(cb, ctr);
            grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
            if (g) *g = (grc_draw_indexed){ (int32_t)prim, (int32_t)t, (int32_t)count, 0, 1, (int32_t)idx, ia };
            else GR_GFN(PS_DRAW_ELEM_INST, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t, int32_t, uint32_t, uint32_t))(cb, prim, t, count, ia, 0, idx, 1);
            GR_GFN(PS_REPORT_COUNTER, void (*)(void *, uint32_t, uint64_t))(cb, ctr, base + 16 * (uint64_t)idx);
        }
        return;
    }
    uint64_t a = ia + (uint64_t)(*(const uint32_t *)(ctx + 0x2d8) * *(const uint32_t *)(d + 0x7c));
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) { *g = inst >= 2 ? (grc_draw_indexed){ (int32_t)prim, (int32_t)t, (int32_t)count, (int32_t)v0, (int32_t)inst, (int32_t)bi, a }
                            : (grc_draw_indexed){ (int32_t)prim, (int32_t)t, (int32_t)count, (int32_t)v0, 1, 0, a }; return; }
    if (inst >= 2) GR_GFN(PS_DRAW_ELEM_INST, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t, int32_t, uint32_t, uint32_t))(cb, prim, t, count, a, (int32_t)v0, bi, inst);
    else if (v0) GR_GFN(PS_DRAW_ELEM_BV, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t, int32_t))(cb, prim, t, count, a, (int32_t)v0);
    else GR_GFN(PS_DRAW_ELEM, void (*)(void *, uint32_t, uint32_t, uint32_t, uint64_t))(cb, prim, t, count, a);
}

// ---------- The engine's binds, read from the instructions (one host function for both stages). A stage bit maps to the NVN stage as the game's code does: 1 vertex 0,
//   2 fragment 1, 4 geometry 2, 8 tess control 3, 0x10 tess evaluation 4, 0x20 compute 5, any other 1 (its table main+0x3bbf080 = 2, 3, 1, 4, 1, 1, 1, 5 by (bit - 4) / 4) ----------
static uint32_t pale_stage(uint32_t bit) {
    switch (bit) { case 1: return 0; case 4: return 2; case 8: return 3; case 0x10: return 4; case 0x20: return 5; default: return 1; }
}
static uint64_t pale_buf_size(const uint8_t *obj) { return GR_GFN(PS_BUF_SIZE, uint64_t (*)(void *))(*(void *const *)(obj + 0x20)); }   // nvnBufferGetSize (a query)
static void pale_put_buf(uint8_t *ctx, int storage, uint32_t st, int32_t slot, uint64_t a, uint64_t n) {
    void *cb = PALE_CB(ctx); grc_buf *g = gr_nvn_put(cb, storage ? GRC_STORAGE_BUFFER : GRC_CONSTANT_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, n };
    else GR_GFN(storage ? PS_BIND_SSBO : PS_BIND_UBO, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, n);   // nvnCommandBufferBindStorage / UniformBuffer
}
static void pale_put_handle(uint8_t *ctx, int image, uint32_t st, int32_t slot, uint64_t h) {
    void *cb = PALE_CB(ctx); grc_tex *g = gr_nvn_put(cb, image ? GRC_IMAGE : GRC_TEXTURE, sizeof *g);
    if (g) *g = (grc_tex){ slot, (int32_t)st, h };
    else GR_GFN(image ? PS_BIND_IMG : PS_BIND_TEX, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);   // nvnCommandBufferBindImage / Texture
}
// main+0xb537f0: a storage buffer (entry e {u8 valid; obj}) for each stage bit
void pale_bind_ssbo(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *e) {
    if (!e[0] || !bits) return;
    const uint8_t *obj = *(const uint8_t *const *)(e + 8);
    for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) pale_put_buf(ctx, 1, pale_stage(bit), slot, pale_buf_address(obj), pale_buf_size(obj));
}
// main+0xb507dc: the material's uniform buffers (mat+0x68..+0x70, 16 bytes {bits; slot; reference}), then its storage buffers (mat+0xa0..+0xa8, the same, main+0xb537f0)
void pale_bind_ubos(const uint8_t *mat, uint8_t *ctx) {
    for (const uint8_t *e = *(const uint8_t *const *)(mat + 0x68), *end = *(const uint8_t *const *)(mat + 0x70); e != end; e += 16) {
        uint32_t bits = *(const uint32_t *)e; int32_t slot = *(const int32_t *)(e + 4);
        const uint8_t *r = pale_res(*(const uint8_t *const *)(e + 8));
        if (!r[0] || !bits) continue;
        const uint8_t *obj = *(const uint8_t *const *)(r + 8);
        for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) pale_put_buf(ctx, 0, pale_stage(bit), slot, pale_buf_address(obj), pale_buf_size(obj));
    }
    for (const uint8_t *e = *(const uint8_t *const *)(mat + 0xa0), *end = *(const uint8_t *const *)(mat + 0xa8); e != end; e += 16)
        pale_bind_ssbo(ctx, *(const uint32_t *)e, *(const int32_t *)(e + 4), pale_res(*(const uint8_t *const *)(e + 8)));
}
// main+0xb60e30: a texture with its sampler: the IDs cached back through tid / sid (negative: not yet; the texture's +0x88, the sampler's +0x68, taken when the texture
//   entry is valid); the handle (nvnDeviceGetTextureHandle on *ctx + 0x10) is 0 while either is negative; then BindTexture for each stage bit
void pale_bind_texture(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *tex, const uint8_t *smp, int32_t *tid, int32_t *sid) {
    if (tex[0]) {
        if (*tid < 0 && *(const void *const *)(tex + 8)) *tid = *(const int32_t *)(*(const uint8_t *const *)(tex + 8) + 0x88);
        if (*sid < 0 && smp[0] && *(const void *const *)(smp + 8)) *sid = *(const int32_t *)(*(const uint8_t *const *)(smp + 8) + 0x68);
    }
    uint64_t h = 0;
    if (*tid >= 0 && *sid >= 0) h = GR_GFN(PS_TEX_HANDLE, uint64_t (*)(const void *, int32_t, int32_t))(*(const uint8_t *const *)ctx + 0x10, *tid, *sid);
    for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) pale_put_handle(ctx, 0, pale_stage(bit), slot, h);
}
// main+0xb50644: the material's textures (mat+0xd8..+0xe0, 32 bytes {bits; slot; reference; sampler entry at +0x10 when its byte is set, else the context's default at
//   *ctx + 0x62a0}): no reference binds handle 0 for each stage bit
void pale_bind_textures(const uint8_t *mat, uint8_t *ctx) {
    for (const uint8_t *e = *(const uint8_t *const *)(mat + 0xd8), *end = *(const uint8_t *const *)(mat + 0xe0); e != end; e += 32) {
        uint32_t bits = *(const uint32_t *)e; int32_t slot = *(const int32_t *)(e + 4); const uint8_t *ref = *(const uint8_t *const *)(e + 8);
        if (!ref) { for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) pale_put_handle(ctx, 0, pale_stage(bit), slot, 0); continue; }
        const uint8_t *r = pale_res(ref); uint8_t smp[16];
        memcpy(smp, e[0x10] ? e + 0x10 : *(const uint8_t *const *)ctx + 0x62a0, 16);
        int32_t tid = -1, sid = -1;
        pale_bind_texture(ctx, bits, slot, r, smp, &tid, &sid);
    }
}
// main+0xb578d0: an image (entry e: its ID at obj+0x8c; nvnDeviceGetImageHandle on *ctx + 0x10) for each stage bit
void pale_bind_image(uint8_t *ctx, uint32_t bits, int32_t slot, const uint8_t *e) {
    if (!e[0]) return;
    uint64_t h = GR_GFN(PS_IMG_HANDLE, uint64_t (*)(const void *, int32_t))(*(const uint8_t *const *)ctx + 0x10, *(const int32_t *)(*(const uint8_t *const *)(e + 8) + 0x8c));
    for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) pale_put_handle(ctx, 1, pale_stage(bit), slot, h);
}
// main+0xb51920: the vertex input. vd = mat+0x1a0: +0x00 the attribute states' reference {u8 valid; key} cached in ctx+0x358 (main+0xb53224(*ctx, vd): 4 bytes each);
//   +0x10 the stream states' reference cached in ctx+0x368 (main+0xb533c4(*ctx, vd + 0x10): 8 bytes each); +0x20..+0x28 vertex buffers {index; reference}, each cached
//   in ctx+0x1d8 + 16 x index. A reference differing from its cache (both valid and another key, or only one valid) goes into the cache and, when valid, is bound
static int pale_differs(const uint8_t *c, const uint8_t *e) { return c[0] && e[0] ? *(const uint64_t *)(c + 8) != *(const uint64_t *)(e + 8) : (c[0] | e[0]) != 0; }
void pale_vertex(const uint8_t *mat, uint8_t *ctx) {
    const uint8_t *vd = *(const uint8_t *const *)(mat + 0x1a0);
    for (int k = 0; k < 2; k++) {
        const uint8_t *ref = vd + 0x10 * k; uint8_t *c = ctx + 0x358 + 0x10 * k;
        if (!pale_differs(c, ref)) continue;
        memcpy(c, ref, 16);
        if (!ref[0]) continue;
        const uint8_t *const *v = GR_FN(k ? 0xb533c4 : 0xb53224, const uint8_t *const *(*)(void *, const uint8_t *))(*(void *const *)ctx, ref);
        const uint8_t *st = v[0]; int32_t n = (int32_t)((v[1] - v[0]) >> (k ? 3 : 2));
        void *cb = PALE_CB(ctx);
        void *g = n >= 0 && n <= 16 ? gr_nvn_put(cb, k ? GRC_VERTEX_STREAMS : GRC_VERTEX_ATTRIBS, 8 + (uint32_t)n * (k ? 8 : 4)) : NULL;
        if (g) { ((int32_t *)g)[0] = 0; ((int32_t *)g)[1] = n; memcpy((uint8_t *)g + 8, st, (size_t)n * (k ? 8 : 4)); }
        else GR_GFN(k ? PS_VSTREAM : PS_VATTR, void (*)(void *, int32_t, const void *))(cb, n, st);   // nvnCommandBufferBindVertexStreamState / AttribState
    }
    for (const uint8_t *e = *(const uint8_t *const *)(vd + 0x20), *end = *(const uint8_t *const *)(vd + 0x28); e != end; e += 16) {
        uint32_t idx = *(const uint32_t *)e;
        const uint8_t *r = pale_res(*(const uint8_t *const *)(e + 8)); uint8_t *c = ctx + 0x1d8 + 16 * (uint64_t)idx;
        if (!pale_differs(c, r)) continue;
        if (r[0]) {
            const uint8_t *o = *(const uint8_t *const *)(r + 8); uint64_t a = pale_buf_address(o), n = pale_buf_size(o);
            void *cb = PALE_CB(ctx); grc_vbuf *g = idx < 16 ? gr_nvn_put(cb, GRC_VERTEX_BUFFER, sizeof *g) : NULL;
            if (g) *g = (grc_vbuf){ (int32_t)idx, 0, a, n };
            else GR_GFN(PS_BIND_VBUF, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, (int32_t)idx, a, n);   // nvnCommandBufferBindVertexBuffer
        }
        memcpy(c, r, 16);
    }
}

// ---------- The pass begin (main+0xb515a4) and its clears (main+0xb53564), read from the instructions; Legends: Arceus's with the context's offsets moved ----------
// the clears: ps+0x88..+0x90 colour entries of 20 bytes {index; rgba}, each ClearColor(index, rgba, 0xf). Then by ps+0xc0 (depth on; ps+0xc4 the depth) and the stencil
//   mask ps+0xcc (ps+0xc8 the value): depth on: ClearDepthStencil(depth, 1, value or 0, mask or 0), only when ctx+0xb0 (a depth target) is set; depth off with a mask:
//   main+0xb59d74(ctx, value, mask), the game's stencil-only clear (left to it)
void pale_pass_clear(const uint8_t *ps, uint8_t *ctx) {
    for (const uint8_t *e = *(const uint8_t *const *)(ps + 0x88), *end = *(const uint8_t *const *)(ps + 0x90); e != end; e += 0x14) {
        void *cb = PALE_CB(ctx); float rgba[4]; memcpy(rgba, e + 4, 16); int32_t idx = *(const int32_t *)e;
        grc_clear_bound *g = gr_nvn_put(cb, GRC_CLEAR_BOUND, sizeof *g);
        if (g) { g->index = idx; g->mask = 0xf; memcpy(g->rgba, rgba, 16); }
        else GR_GFN(PS_CLEAR_COLOR, void (*)(void *, int32_t, const float *, int32_t))(cb, idx, rgba, 0xf);   // nvnCommandBufferClearColor
    }
    int32_t sm = *(const int32_t *)(ps + 0xcc);
    if (!ps[0xc0]) { if (sm) { void paleg_stencil_clear(uint8_t *, int32_t, int32_t); paleg_stencil_clear(ctx, *(const int32_t *)(ps + 0xc8), sm); } return; }   // (main+0xb59d74 ported: gr_api_pal_eng.c; it starts with no prologue, so it is reached from here)
    if (!*(const void *const *)(ctx + 0xb0)) return;
    float d = *(const float *)(ps + 0xc4); int32_t sv = sm ? *(const int32_t *)(ps + 0xc8) : 0;
    void *cb = PALE_CB(ctx); grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) *g = (grc_clear_bound_ds){ d, 1, sv, sm };
    else GR_GFN(PS_CLEAR_DS, void (*)(void *, float, uint32_t, int32_t, int32_t))(cb, d, 1u, sv, sm);   // nvnCommandBufferClearDepthStencil
}
// the begin: the render targets (main+0xb53978, the game's: it also fills each target's full-size viewport and scissor in ctx), then ps+0x50..+0x58 viewport entries of
//   20 bytes {index; x, y, w, h} copied to ctx+0xc4 + 16 x index, n = the highest index + 1 (1 when none); SetViewports(0, n, ctx+0xc4), SetScissors(0, n, ctx+0x144),
//   SetDepthRange(ps+0xd0, ps+0xd4); then the clears. As gr's commands with NVN's meaning (the host keeps scissor 0 only)
void pale_pass_begin(const uint8_t *ps, void *unused, uint8_t *ctx) {
    (void)unused;
    GR_FN(0xb53978, void (*)(const uint8_t *, uint8_t *))(ps, ctx);
    uint32_t n = 1;
    for (const uint8_t *e = *(const uint8_t *const *)(ps + 0x50), *end = *(const uint8_t *const *)(ps + 0x58); e != end; e += 0x14) {
        uint32_t i = *(const uint32_t *)e; memcpy(ctx + 0xc4 + 16 * (uint64_t)i, e + 4, 16);
        if (e == *(const uint8_t *const *)(ps + 0x50)) n = i + 1; else if (i >= n) n = i + 1;
    }
    void *cb = PALE_CB(ctx); float dn = *(const float *)(ps + 0xd0), df = *(const float *)(ps + 0xd4);
    if (gr_nvn_recording(cb) && n <= 16) {
        pal_put_viewports(cb, 0, (int32_t)n, (const float *)(ctx + 0xc4), 4);
        pal_put_scissors(cb, 0, (int32_t)n, (const int32_t *)(ctx + 0x144), 4);
        grc_depth_range *g = gr_nvn_put(cb, GRC_DEPTH_RANGE, sizeof *g); if (g) { g->n = dn; g->f = df; }
    } else {
        GR_GFN(PS_VIEWPORTS, void (*)(void *, int32_t, int32_t, const void *))(cb, 0, (int32_t)n, ctx + 0xc4);    // nvnCommandBufferSetViewports
        GR_GFN(PS_SCISSORS, void (*)(void *, int32_t, int32_t, const void *))(cb, 0, (int32_t)n, ctx + 0x144);    // nvnCommandBufferSetScissors
        GR_GFN(PS_DEPTH_RANGE, void (*)(void *, float, float))(cb, dn, df);                                       // nvnCommandBufferSetDepthRange
    }
    pale_pass_clear(ps, ctx);
}
