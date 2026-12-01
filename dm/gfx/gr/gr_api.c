// The game renderer, stage 1: host versions of the game's own graphics functions (main+0x189c000.., Nintendo's nn::gfx 7.3.2, its NVN backend), each doing exactly what the
//   game's did (decompiled, galar-re/ghidra-out/nvn-wrappers-dec.c), through the game's NVN slots. Names: what each does; the comment gives the game's address.
//
// The command buffer object (nn::gfx CommandBufferImpl at +0 of Game Freak's 0x170-byte object; callers index arrays of them by the buffered-frame index): +0 state (2 recording, 1 recorded), +8 the device (its first
//   word is the NVN device), +0xb8 the NVNcommandBuffer, +0xc0 the command handle of the last recording (0 = none), +0x168 a pending-barrier flag (callers)
#include "gr_api.h"

struct gr_range { uint64_t addr, size; };
#define CB(o) (*(void **)((uint8_t *)(o) + 0xb8))

// main+0x18a2330 / +0x18a2390 / +0x18a23b0 / +0x18a2340: the game's translations (primitive, index type, a buffer range to its GPU address, shader stage)
#define PRIM(p)     GR_FN(0x18a2330, uint32_t (*)(uint32_t))(p)
#define IDXTYPE(t)  GR_FN(0x18a2390, uint32_t (*)(uint32_t))(t)
#define ADDR(r)     GR_FN(0x18a23b0, uint64_t (*)(uint64_t, uint64_t))((r)->addr, (r)->size)
#define STAGE(s)    GR_FN(0x18a2340, uint32_t (*)(uint32_t))(s)

// main+0x189c8e0: a buffer object's GPU address as a range (size 0)
void gr_buffer_range(const void *buf, gr_range *out) {
    out->addr = NVNCALL_GOT(0x2614668, nvnBufferGetAddress, uint64_t (*)(void *))(*(void *const *)((const uint8_t *)buf + 8)); out->size = 0;
}
// main+0x189cbf0: begin recording (the last recording's handle, if any, is finalized first)
void gr_cmd_begin(uint8_t *o) {
    uint64_t h = *(uint64_t *)(o + 0xc0);   // (nvnDeviceFinalizeCommandHandle(device, handle): Ghidra shows one argument, the code loads X1 = the handle first)
    if (h) { NVNCALL_GOT(0x2631360, nvnDeviceFinalizeCommandHandle, void (*)(void *, uint64_t))(**(void ***)(o + 8), h); *(uint64_t *)(o + 0xc0) = 0; }
    NVNCALL_GOT(0x2614748, nvnCommandBufferBeginRecording, void (*)(void *))(CB(o)); o[0] = 2;
}
// main+0x189cc50: end recording; the handle is kept in the object
void gr_cmd_end(uint8_t *o) {
    *(uint64_t *)(o + 0xc0) = NVNCALL_GOT(0x26146f0, nvnCommandBufferEndRecording, uint64_t (*)(void *))(CB(o)); o[0] = 1;
}
// main+0x189cd70: indexed draw with a base vertex
void gr_draw_indexed(void *o, uint32_t prim, uint32_t itype, const gr_range *ib, int32_t count, int32_t base_vertex) {
    void *cb = CB(o); uint32_t p = PRIM(prim), t = IDXTYPE(itype); uint64_t a = ADDR(ib);
    NVNCALL_GOT(0x2614918, nvnCommandBufferDrawElementsBaseVertex, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t))(cb, p, t, count, a, base_vertex);
}
// main+0x189cdf0: indexed, instanced draw (the game passes base instance before the instance count; NVN takes them the other way round)
void gr_draw_indexed_instanced(void *o, uint32_t prim, uint32_t itype, const gr_range *ib, int32_t count, int32_t base_vertex, int32_t instances, int32_t base_instance) {
    void *cb = CB(o); uint32_t p = PRIM(prim), t = IDXTYPE(itype); uint64_t a = ADDR(ib);
    NVNCALL_GOT(0x2614920, nvnCommandBufferDrawElementsInstanced, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t, int32_t, int32_t))(cb, p, t, count, a, base_vertex, base_instance, instances);
}
// main+0x189d120: vertex layout (a state object: +4 / +0x10 the attribute states, +8 / +0x18 the stream states)
void gr_bind_vertex_layout(void *o, const uint8_t *st) {
    NVNCALL_GOT(0x2614798, nvnCommandBufferBindVertexAttribState, void (*)(void *, int32_t, const void *))(CB(o), *(const int32_t *)(st + 8), *(void *const *)(st + 0x18));
    NVNCALL_GOT(0x2614790, nvnCommandBufferBindVertexStreamState, void (*)(void *, int32_t, const void *))(CB(o), *(const int32_t *)(st + 4), *(void *const *)(st + 0x10));
}
// main+0x189d290: one vertex buffer
void gr_bind_vertex_buffer(void *o, int32_t index, const gr_range *r, uint64_t stride, uint64_t size) {
    (void)stride; uint64_t a = ADDR(r);
    NVNCALL_GOT(0x26313a0, nvnCommandBufferBindVertexBuffer, void (*)(void *, int32_t, uint64_t, uint64_t))(CB(o), index, a, size);
}
// main+0x189def0: a barrier when the game's access bits need one
void gr_barrier(void *o, uint32_t bits) { if (bits & 0x49c0) NVNCALL_GOT(0x2614810, nvnCommandBufferBarrier, void (*)(void *, int32_t))(CB(o), 1); }
// main+0x189df70: call another object's last recording
void gr_cmd_call(void *o, const uint8_t *other) {
    uint64_t h = *(const uint64_t *)(other + 0xc0);
    NVNCALL_GOT(0x26313f0, nvnCommandBufferCallCommands, void (*)(void *, int32_t, const uint64_t *))(CB(o), 1, &h);
}
// main+0x189dfb0: the texture (kind 1) or sampler (kind 2) pool, from a pool object (+1 kind, +0x10 the NVN pool)
void gr_set_pool(void *o, const uint8_t *pool) {
    if (pool[1] == 2) NVNCALL_GOT(0x26149a0, nvnCommandBufferSetSamplerPool, void (*)(void *, const void *))(CB(o), *(void *const *)(pool + 0x10));
    else if (pool[1] == 1) NVNCALL_GOT(0x2614998, nvnCommandBufferSetTexturePool, void (*)(void *, const void *))(CB(o), *(void *const *)(pool + 0x10));
}
// main+0x189e1b0: a uniform buffer (r points at {address, size})
void gr_bind_uniform_buffer(void *o, int32_t slot, uint32_t stage, const gr_range *const *r) {
    uint64_t a = (*r)->addr, n = (*r)->size; uint32_t s = STAGE(stage);
    NVNCALL_GOT(0x26147f0, nvnCommandBufferBindUniformBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(CB(o), s, slot, a, n);
}
