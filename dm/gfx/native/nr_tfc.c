// Transform feedback captures as compute: the route every GPU can take.
//
// Legends: Arceus skins its characters and sways its trees with transform feedback (Z-A too): a draw with rasterizer discard whose vertex shader's outputs are
// captured into buffers that the next draws read as vertex input. nr had two routes for it: the vertex shader storing its outputs into storage buffers
// (spv_tf_variant), which needs vertexPipelineStoresAndAtomics, and on Arm's own Mali driver (none, or stores that write nothing: the player, Pokemon and NPCs
// vanished) each vertex drawn as a point into colour targets copied out by a compute shader (nr_tfp.c). Both are vendor-dependent; a compute shader storing into a
// storage buffer is core Vulkan on every device. Here the capture variant is made into a compute shader (spv_tf_compute): invocation i runs the vertex shader
// for vertex first + i, its vertex inputs fetched from the draw's vertex buffers, bound as storage buffers, and decoded by their formats in the shader (the
// pipeline's vertex input state is known at the draw: the variant is made per program and fetch list, nr_shader.c nr_tfc_pso), and stores what the capture
// stores. One dispatch on the primary in place of the capture's draw, outside any pass, between full barriers (the next draws read the buffers as vertex input).
//
// On when: DM_NR_TF_COMPUTE=0 / 1 decides; unset, on (every GPU). A capture it cannot take (more than NR_TFC_NVB vertex streams, a format spv_tf_compute does not
// decode, a variant that cannot be made) goes the vertex route (points where nr_tfp_on, else stores), logged once.
#include "nr.h"
#include <stdlib.h>
#include <string.h>

static int g_on = -1;
int nr_tfc_on(void) {
    if (g_on >= 0) return g_on;
    const char *e = getenv("DM_NR_TF_COMPUTE");
    g_on = e && *e ? atoi(e) > 0 : 1;
    NLOG("transform feedback captures: %s (%s)", g_on ? "as compute dispatches, the vertex inputs fetched from storage buffers" : "drawn by the vertex shader's capture variant",
         e && *e ? "DM_NR_TF_COMPUTE" : "the default");
    return g_on;
}
// the fetch list of a capture's pipeline key (before nr_exec.c const_bind moves its constant attributes): each used location's format, offset, stride and stream slot;
// a location on the constant binding (16) reads zeros. 0: more streams than NR_TFC_NVB
int nr_tfc_prep(const nr_pkey *k, nr_tfc_fetch *f) {
    memset(f, 0, sizeof *f);
    for (uint32_t loc = 0; loc < 32; loc++) { if (!k->attr[loc].used) continue;
        spv_vfetch *v = &f->vf[f->nvf++]; v->loc = loc; v->fmt = k->attr[loc].fmt;
        uint32_t b = k->attr[loc].bind; if (b >= 16) { v->zero = 1; continue; }
        int s = 0; while (s < f->nslot && f->stream[s] != b) s++;
        if (s == f->nslot) { if (f->nslot >= NR_TFC_NVB) { NRED_ONCE(155, "a capture reading more than %d vertex streams: the vertex route", NR_TFC_NVB); return 0; } f->stream[f->nslot++] = (uint8_t)b; }
        v->slot = (uint8_t)s; v->off = k->attr[loc].off; v->stride = k->stride[b]; v->inst = k->attr[loc].inst; }
    return 1;
}
// a vertex stream as a storage buffer: its pool buffer from the storage alignment below its address, to the pool's end (at most maxStorageBufferRange); *vbase: the
// byte of that range where the stream starts. An address in no pool reads the zero buffer (as the vertex route binds it)
void nr_tfc_vb(uint64_t addr, VkDescriptorBufferInfo *bi, uint32_t *vbase) {
    VkBuffer b; VkDeviceSize o, left;
    VkDeviceSize al = N.props.limits.minStorageBufferOffsetAlignment ? N.props.limits.minStorageBufferOffsetAlignment : 256, mx = N.props.limits.maxStorageBufferRange;
    if (!addr || !nr_pool_buf(addr, &b, &o, &left)) { *bi = (VkDescriptorBufferInfo){ N.zero_buf, 0, 65536 }; *vbase = 0; return; }
    VkDeviceSize a = o & ~(al - 1), r = left + (o - a); if (mx && r > mx) r = mx; r &= ~(VkDeviceSize)3; if (!r) r = 4;
    *bi = (VkDescriptorBufferInfo){ b, a, r }; *vbase = (uint32_t)(o - a);
}
