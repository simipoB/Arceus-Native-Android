// The game renderer for Scarlet / Violet 4.0.0 (one program: every address is the same in both mains). Their graphics code is Nintendo's nn::gfx 13.3.13 NVN backend
//   (CommandBufferImpl<NvnApi>: the NVNcommandBuffer at +0xb0, where Sword / Shield's nn::gfx 7.3.2 has it at +0xb8), calling NVN through the SDK's global function
//   pointers (main+0x46ff600..0x4700698, filled at boot by main+0xbe1110..; each a plain pointer: ADRP / LDR X8, [X8, #got] / LDR X8, [X8] / BR X8 through the GOT at
//   main+0x46d2xxx). Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000), not the decompile. One host function per game function for both
//   stages: gr's own commands when the command buffer records into a gr list (DM_GR=2, gr_rec.c gr_nvn_put), else the NVN call the game made.
// The game's conversions are called as they are (pure functions): main+0x8f1388 the primitive, +0x8f13dc the index format, +0x8f13fc a GpuAddress {u64; u64} to an NVN
//   buffer address, +0x8f1398 the shader stage, +0x8f13a8 the stage bits.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload); int gr_nvn_recording(void *cb);

#define PAL_CB(o) (*(void **)((uint8_t *)(o) + 0xb0))
// the NVN function pointers (the variables the GOT points at)
enum {
    PV_DISPATCH = 0x4700308, PV_DRAW_ARRAYS = 0x47002a0, PV_DRAW_ARRAYS_INST = 0x47002b8, PV_DRAW_ELEM_BV = 0x47002b0, PV_DRAW_ELEM_INST = 0x47002c0,
    PV_VATTR = 0x47001c0, PV_VSTREAM = 0x47001c8, PV_VIEWPORTS = 0x4700320, PV_SCISSORS = 0x4700338, PV_DEPTH_RANGE = 0x4700340, PV_DEPTH_RANGES = 0x4700350,
    PV_BIND_PROGRAM = 0x47001d0, PV_BIND_VBUF = 0x47001d8, PV_TEX_HANDLE = 0x46ff650, PV_BIND_TEX = 0x4700228, PV_BIND_UBO = 0x47001e8, PV_BIND_SSBO = 0x4700210,
};
static uint32_t pal_prim(int32_t p) { return GR_FN(0x8f1388, uint32_t (*)(int32_t))(p); }
static uint32_t pal_itype(int32_t f) { return GR_FN(0x8f13dc, uint32_t (*)(int32_t))(f); }
static uint64_t pal_addr(const uint64_t *ga) { return GR_FN(0x8f13fc, uint64_t (*)(uint64_t, uint64_t))(ga[0], ga[1]); }
static uint32_t pal_stage(int32_t s) { return GR_FN(0x8f1398, uint32_t (*)(int32_t))(s); }

// main+0x8f09b4 Dispatch(x, y, z)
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
// main+0x8f09c8 Draw(primitive, vertex count, first vertex, instance count, base instance)
void pal_draw_instanced(uint8_t *o, int32_t prim, int32_t count, int32_t first, int32_t inst, int32_t base_inst) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim); grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) *g = (grc_draw){ (int32_t)p, count, first, inst, base_inst };
    else GR_GFN(PV_DRAW_ARRAYS_INST, void (*)(void *, uint32_t, int32_t, int32_t, int32_t, int32_t))(cb, p, first, count, base_inst, inst);   // nvnCommandBufferDrawArraysInstanced
}
// main+0x8f0a30 DrawIndexed(primitive, index format, index buffer, index count, base vertex)
void pal_draw_indexed(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim), t = pal_itype(fmt); uint64_t a = pal_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, 1, 0, a };
    else GR_GFN(PV_DRAW_ELEM_BV, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t))(cb, p, t, count, a, base_vertex);   // nvnCommandBufferDrawElementsBaseVertex
}
// main+0x8f0ab0 DrawIndexed(primitive, index format, index buffer, index count, base vertex, instance count, base instance)
void pal_draw_indexed_instanced(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex, int32_t inst, int32_t base_inst) {
    void *cb = PAL_CB(o); uint32_t p = pal_prim(prim), t = pal_itype(fmt); uint64_t a = pal_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, inst, base_inst, a };
    else GR_GFN(PV_DRAW_ELEM_INST, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t, int32_t, int32_t))(cb, p, t, count, a, base_vertex, base_inst, inst);   // nvnCommandBufferDrawElementsInstanced
}
// main+0x8f0b9c SetVertexBuffer(slot, address, stride, size): the stride is the vertex state's (not passed to NVN)
void pal_set_vertex_buffer(uint8_t *o, int32_t slot, const uint64_t *ga, uint64_t stride, uint64_t size) {
    (void)stride; void *cb = PAL_CB(o); uint64_t a = pal_addr(ga);
    grc_vbuf *g = slot >= 0 && slot < 16 ? gr_nvn_put(cb, GRC_VERTEX_BUFFER, sizeof *g) : NULL;
    if (g) *g = (grc_vbuf){ slot, 0, a, size };
    else GR_GFN(PV_BIND_VBUF, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, slot, a, size);   // nvnCommandBufferBindVertexBuffer
}
// main+0x8f1150 / +0x8f11bc SetConstantBuffer / SetUnorderedAccessBuffer(slot, stage, address, size)
static void pal_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size, int storage) {
    void *cb = PAL_CB(o); uint32_t st = pal_stage(stage); uint64_t a = pal_addr(ga);
    grc_buf *g = gr_nvn_put(cb, storage ? GRC_STORAGE_BUFFER : GRC_CONSTANT_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, size };
    else GR_GFN(storage ? PV_BIND_SSBO : PV_BIND_UBO, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, size);   // nvnCommandBufferBindUniform / StorageBuffer
}
void pal_set_constant_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) { pal_buffer(o, slot, stage, ga, size, 0); }
void pal_set_storage_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) { pal_buffer(o, slot, stage, ga, size, 1); }
// main+0xc5afc0 SetTexture(slot, stage, texture descriptor slot, sampler descriptor slot): the handle from the device (*(o+8))'s NVNdevice
void pal_set_texture(uint8_t *o, int32_t slot, int32_t stage, const uint32_t *tex, const uint32_t *smp) {
    uint64_t h = GR_GFN(PV_TEX_HANDLE, uint64_t (*)(void *, uint32_t, uint32_t))(**(void **const *)(o + 8), *tex, *smp);   // nvnDeviceGetTextureHandle (a query)
    void *cb = PAL_CB(o); uint32_t st = pal_stage(stage);
    grc_tex *g = gr_nvn_put(cb, GRC_TEXTURE, sizeof *g);
    if (g) *g = (grc_tex){ slot, (int32_t)st, h };
    else GR_GFN(PV_BIND_TEX, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);   // nvnCommandBufferBindTexture
}
// main+0xd8d140 SetShader(shader, stage bits): NULL unbinds the stages; else the shader's NVNprogram (+8) for its own stages (+4) unless its flag byte +1 bit 0 asks for
//   the stages given
void pal_set_shader(uint8_t *o, const uint8_t *sh, int32_t bits) {
    const void *prog = NULL; uint32_t stages;
    if (sh && !(sh[1] & 1)) { prog = *(void *const *)(sh + 8); stages = *(const uint32_t *)(sh + 4); }
    else { if (sh) prog = *(void *const *)(sh + 8); stages = GR_FN(0x8f13a8, uint32_t (*)(int32_t))(bits); }
    void *cb = PAL_CB(o); grc_program *g = gr_nvn_put(cb, GRC_PROGRAM, sizeof *g);
    if (g) { g->prog = prog; g->stages = (int32_t)stages; }
    else GR_GFN(PV_BIND_PROGRAM, void (*)(void *, const void *, uint32_t))(cb, prog, stages);   // nvnCommandBufferBindProgram
}

// main+0x8f0b48 SetVertexState(state): +4 the stream count, +0x10 the NVNvertexStreamStates; +8 the attribute count, +0x18 the NVNvertexAttribStates (attributes first)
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
// main+0xc6cf4c SetScissors(first, n, ScissorStateInfo[]: x, y at +0, w, h at +8, 0x20 bytes each)
void pal_set_scissors(uint8_t *o, int32_t first, int32_t n, const uint8_t *s) { pal_put_scissors(PAL_CB(o), first, n, (const int32_t *)s, 8); }
// main+0xc6d064 SetViewports(first, n, ViewportStateInfo[]: x, y, w, h, min / max depth, 0x30 bytes each): the viewports, then the depth ranges
void pal_set_viewports(uint8_t *o, int32_t first, int32_t n, const uint8_t *v) {
    pal_put_viewports(PAL_CB(o), first, n, (const float *)v, 12);
    pal_put_depth_ranges(PAL_CB(o), first, n, (const float *)(v + 0x10), 12);
}
// main+0xd8d198 SetViewportScissorState(state): SetDepthRange(+0x20, +0x28 as doubles), viewport 0 at +0x10, scissor 0 at +0x30; then for a count +8 above 1 the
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
