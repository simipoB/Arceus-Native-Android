// The compute route of transform feedback captures (nvn_spv.c spv_tf_compute, nr_tfc.c) against the vertex route (spv_tf_variant) on a real Vulkan driver:
//   t_tf_compute_vk <vs_f.spv> <vs_u.spv> <vs_i.spv> <vs_n.spv>   (t_tf_compute.sh's vertex shaders: four inputs at locations 0-3 copied to four outputs, float /
//   uint / int vec4s, and float inputs of 1-4 components; every output captured, buffer b = location b, 4 components)
// Each case draws its vertices with the vertex route (the driver's own vertex fetch, vertex shader stores: needs vertexPipelineStoresAndAtomics, lavapipe has it)
//   and dispatches the compute route over the same vertex buffers bound as storage buffers, and the four capture buffers must be the same bytes. The cases cover
//   the formats spv_tf_compute decodes (8 / 16 / 32-bit unorm, snorm, uscaled, sscaled, uint, sint, float, 2-10-10-10), fewer components than the input and more,
//   8-bit attributes at odd offsets (words combined), a first vertex past 0, a vertex buffer bound at an unaligned offset, two streams, a per-instance attribute
//   (firstInstance 5) and an unbound one (zeros); the vertex data random (finite floats). A case whose formats this driver cannot fetch is skipped. Then the check is
//   shown to see a wrong decode: one case with a format told wrong to the compute route must differ. Exit 1 on a failure
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "nvn_spv.h"
#define VK(x) do { VkResult r_ = (x); if (r_) { printf("FAIL %s: %d\n", #x, r_); exit(1); } } while (0)
enum { TFB = 320, VBB = 324 };
static VkDevice dev; static VkPhysicalDevice pd; static VkQueue queue; static uint32_t qf; static VkPhysicalDeviceProperties pp;
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    printf("FAIL no memory type\n"); exit(1);
}
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; VkDeviceSize n; } buf;
static buf mkbuf(VkDeviceSize n) {
    buf r = { .n = n }; VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VK(vkCreateBuffer(dev, &bi, NULL, &r.b)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(dev, r.b, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VK(vkAllocateMemory(dev, &ai, NULL, &r.m)); VK(vkBindBufferMemory(dev, r.b, r.m, 0)); VK(vkMapMemory(dev, r.m, 0, n, 0, &r.p)); memset(r.p, 0, n);
    return r;
}
static void rmbuf(buf *b) { vkDestroyBuffer(dev, b->b, NULL); vkFreeMemory(dev, b->m, NULL); }
static uint32_t *load(const char *p, size_t *nw) {
    FILE *f = fopen(p, "rb"); if (!f) { printf("FAIL no %s\n", p); exit(1); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *c = malloc((size_t)n); if (fread(c, 1, (size_t)n, f) != (size_t)n) exit(1); fclose(f);
    *nw = (size_t)n / 4; return c;
}
static uint32_t rng = 0x2545f491u; static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
// a case: up to 4 attributes { location, format, offset, binding (0 / 1; 2: unbound, zeros) }, the two streams' strides and bind offsets, stream 1 per instance or not
typedef struct { const char *name; int sh; int na; struct { uint32_t loc, fmt, off, bind; } a[4]; uint32_t stride[2], vbo[2]; int inst1, first, count, bi; } tcase;
static const tcase cases[] = {
    { "8-bit unorm / snorm / uscaled / sscaled", 0, 4, { { 0, VK_FORMAT_R8G8B8A8_UNORM, 0, 0 }, { 1, VK_FORMAT_R8G8B8A8_SNORM, 4, 0 }, { 2, VK_FORMAT_R8G8_USCALED, 9, 0 }, { 3, VK_FORMAT_R8G8B8_SSCALED, 13, 0 } }, { 20, 0 }, { 0, 0 }, 0, 0, 1000, 0 },
    { "16-bit unorm / snorm / float / sscaled", 0, 4, { { 0, VK_FORMAT_R16G16B16A16_UNORM, 0, 0 }, { 1, VK_FORMAT_R16G16B16A16_SNORM, 8, 0 }, { 2, VK_FORMAT_R16G16B16A16_SFLOAT, 16, 0 }, { 3, VK_FORMAT_R16G16_SSCALED, 24, 0 } }, { 28, 0 }, { 52, 0 }, 0, 7, 777, 0 },
    { "32-bit float 1-4 components, 16-bit float 1 and 3", 0, 4, { { 0, VK_FORMAT_R32G32B32_SFLOAT, 0, 0 }, { 1, VK_FORMAT_R32_SFLOAT, 12, 0 }, { 2, VK_FORMAT_R16_SFLOAT, 16, 0 }, { 3, VK_FORMAT_R16G16B16_SFLOAT, 18, 0 } }, { 24, 0 }, { 4, 0 }, 0, 3, 513, 0 },
    { "2-10-10-10 unorm / snorm, RG32 float, R8 unorm", 0, 4, { { 0, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 0, 0 }, { 1, VK_FORMAT_A2B10G10R10_SNORM_PACK32, 4, 0 }, { 2, VK_FORMAT_R32G32_SFLOAT, 8, 0 }, { 3, VK_FORMAT_R8_UNORM, 17, 0 } }, { 20, 0 }, { 0, 0 }, 0, 0, 300, 0 },
    { "uint 8 / 16 / 32, 2-10-10-10 uint; vertex and instance index", 1, 4, { { 0, VK_FORMAT_R8G8B8A8_UINT, 0, 0 }, { 1, VK_FORMAT_R16G16_UINT, 4, 0 }, { 2, VK_FORMAT_R32G32B32A32_UINT, 8, 0 }, { 3, VK_FORMAT_A2B10G10R10_UINT_PACK32, 24, 0 } }, { 28, 0 }, { 8, 0 }, 0, 11, 1031, 4 },
    { "sint 8 / 16 / 32 (8-bit at an odd offset)", 2, 4, { { 0, VK_FORMAT_R8G8B8A8_SINT, 0, 0 }, { 1, VK_FORMAT_R16G16B16A16_SINT, 4, 0 }, { 2, VK_FORMAT_R32G32_SINT, 12, 0 }, { 3, VK_FORMAT_R8G8_SINT, 21, 0 } }, { 24, 0 }, { 0, 0 }, 0, 0, 640, 0 },
    { "2-10-10-10 sint", 2, 4, { { 0, VK_FORMAT_A2B10G10R10_SINT_PACK32, 0, 0 }, { 1, VK_FORMAT_R8G8B8A8_SINT, 4, 0 }, { 2, VK_FORMAT_R32G32B32A32_SINT, 0, 2 }, { 3, VK_FORMAT_R16G16_SINT, 8, 0 } }, { 12, 0 }, { 0, 0 }, 0, 0, 640, 0 },
    { "2-10-10-10 uscaled / sscaled, 16-bit uscaled, 8-bit uscaled", 0, 4, { { 0, VK_FORMAT_A2B10G10R10_USCALED_PACK32, 0, 0 }, { 1, VK_FORMAT_A2B10G10R10_SSCALED_PACK32, 4, 0 }, { 2, VK_FORMAT_R16G16B16A16_USCALED, 8, 0 }, { 3, VK_FORMAT_R8G8B8A8_USCALED, 16, 0 } }, { 20, 0 }, { 0, 0 }, 0, 0, 640, 0 },
    { "float inputs of 1-4 components from 4 / 1 / 2 / 3-component formats", 3, 4, { { 0, VK_FORMAT_R16G16B16A16_UNORM, 0, 0 }, { 1, VK_FORMAT_R32_SFLOAT, 8, 0 }, { 2, VK_FORMAT_R8G8_SNORM, 12, 0 }, { 3, VK_FORMAT_R32G32B32_SFLOAT, 16, 0 } }, { 28, 0 }, { 0, 0 }, 0, 2, 400, 0 },
    { "two streams, one per instance (firstInstance 5), one attribute unbound", 0, 4, { { 0, VK_FORMAT_R32G32B32_SFLOAT, 0, 0 }, { 1, VK_FORMAT_R8G8B8A8_UNORM, 4, 1 }, { 2, VK_FORMAT_R32G32B32A32_SFLOAT, 0, 2 }, { 3, VK_FORMAT_R16G16B16A16_SNORM, 12, 0 } }, { 20, 8 }, { 36, 12 }, 1, 5, 333, 5 },
    { "the Legends: Arceus skinning capture's formats (RGB32F, RGBA16F x2, RGBA8UI, RGBA16 unorm; stride 48)", 0, 4, { { 0, VK_FORMAT_R32G32B32_SFLOAT, 0, 0 }, { 1, VK_FORMAT_R16G16B16A16_SFLOAT, 12, 0 }, { 2, VK_FORMAT_R16G16B16A16_SFLOAT, 20, 0 }, { 3, VK_FORMAT_R16G16B16A16_UNORM, 40, 0 } }, { 48, 0 }, { 0, 0 }, 0, 0, 1038, 0 },
};
static int fmt_float_bits(uint32_t f) { return f >= VK_FORMAT_R32_SFLOAT && f <= VK_FORMAT_R32G32B32A32_SFLOAT && (f - VK_FORMAT_R32_SFLOAT) % 3 == 0 ? 32 : (f == VK_FORMAT_R16_SFLOAT || f == VK_FORMAT_R16G16_SFLOAT || f == VK_FORMAT_R16G16B16_SFLOAT || f == VK_FORMAT_R16G16B16A16_SFLOAT) ? 16 : 0; }
static int fmt_ncomp(uint32_t f) { int b, n, k; (void)b; (void)k;
    switch (f) { case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R16_SFLOAT: return 1; case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R16G16_SFLOAT: return 2; case VK_FORMAT_R32G32B32_SFLOAT: case VK_FORMAT_R16G16B16_SFLOAT: return 3; default: n = 4; }
    return n; }
// finite random floats where an attribute is float (NaN bits may be quieted differently by a driver's fetch and a bitcast)
static void fill(uint8_t *d, size_t n, const tcase *c, int stream, int nvert) {
    for (size_t i = 0; i < n; i++) d[i] = (uint8_t)rnd();
    for (int a = 0; a < c->na; a++) { int fb = fmt_float_bits(c->a[a].fmt); if (!fb || (int)c->a[a].bind != stream) continue;
        for (int v = 0; v < nvert; v++) { uint8_t *p = d + c->vbo[stream] + (size_t)v * c->stride[stream] + c->a[a].off;
            for (int k = 0; k < fmt_ncomp(c->a[a].fmt); k++) {
                if (fb == 32) { float f = (float)((int32_t)rnd()) / (float)(1 + (rnd() & 0xffff)); memcpy(p + 4 * k, &f, 4); }
                else { uint16_t h = (uint16_t)(rnd() & 0xffff); if ((h >> 10 & 31) == 31) h &= 0xbfff; memcpy(p + 2 * k, &h, 2); } } } }
}
static VkDescriptorSetLayout dsl; static VkPipelineLayout pl; static VkRenderPass rp; static VkFramebuffer fb; static VkCommandPool cp; static VkDescriptorPool dp;
static void setup(void) {
    VkDescriptorSetLayoutBinding lb[6]; for (int i = 0; i < 4; i++) lb[i] = (VkDescriptorSetLayoutBinding){ TFB + (uint32_t)i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    for (int i = 0; i < 2; i++) lb[4 + i] = (VkDescriptorSetLayoutBinding){ VBB + (uint32_t)i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 6, .pBindings = lb }; VK(vkCreateDescriptorSetLayout(dev, &li, NULL, &dsl));
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 64 };   // (as nr_shader.c prog_for gives a capture program under the compute route)
    VkPipelineLayoutCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr }; VK(vkCreatePipelineLayout(dev, &pi, NULL, &pl));
    VkSubpassDescription sd = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS };
    VkRenderPassCreateInfo rpi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .subpassCount = 1, .pSubpasses = &sd }; VK(vkCreateRenderPass(dev, &rpi, NULL, &rp));
    VkFramebufferCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .width = 1, .height = 1, .layers = 1 }; VK(vkCreateFramebuffer(dev, &fi, NULL, &fb));
    VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf }; VK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, .maxSets = 8, .poolSizeCount = 1, .pPoolSizes = &ps }; VK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
}
static VkShaderModule module(const uint32_t *c, size_t nw) { VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = c }; VkShaderModule m; VK(vkCreateShaderModule(dev, &mi, NULL, &m)); return m; }
// one route into the capture buffers cap[4]: graphics (the vertex route) or compute (vf given)
static void route(const tcase *c, const uint32_t *code, size_t nw, const spv_vfetch *vf, int nvf, buf *vb, buf *zero, buf *cap) {
    VkShaderModule m = module(code, nw); VkPipeline p;
    if (!vf) {
        VkVertexInputBindingDescription bd[3]; VkVertexInputAttributeDescription ad[4]; uint32_t nb = 0, na = 0, have = 0;
        for (int a = 0; a < c->na; a++) { uint32_t b = c->a[a].bind;
            ad[na++] = (VkVertexInputAttributeDescription){ c->a[a].loc, b, c->a[a].fmt, b == 2 ? 0 : c->a[a].off };
            if (have >> b & 1) continue;
            have |= 1u << b;
            bd[nb++] = (VkVertexInputBindingDescription){ b, b == 2 ? 0 : c->stride[b], b == 1 && c->inst1 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX }; }
        if (have & 4) for (int a = 0; a < c->na; a++) if (c->a[a].bind == 2) ad[a].format = c->sh == 1 ? VK_FORMAT_R32G32B32A32_UINT : c->sh == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;   // (as nr: the zero buffer, a 32-bit format of the input's kind)
        VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = nb, .pVertexBindingDescriptions = bd, .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = ad };
        VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST };
        VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .rasterizerDiscardEnable = VK_TRUE, .lineWidth = 1 };
        VkPipelineShaderStageCreateInfo st = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m, .pName = "main" };
        VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pRasterizationState = &rs, .layout = pl, .renderPass = rp };
        VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p));
    } else {
        VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" }, .layout = pl };
        VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p)); }
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dsl }; VkDescriptorSet ds; VK(vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi[6]; VkWriteDescriptorSet w[6]; uint32_t nwr = 0, pc[16] = { (uint32_t)c->first };
    for (int b = 0; b < 4; b++) { dbi[nwr] = (VkDescriptorBufferInfo){ cap[b].b, 0, VK_WHOLE_SIZE }; w[nwr] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = TFB + (uint32_t)b, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi[nwr] }; nwr++; }
    VkDeviceSize al = pp.limits.minStorageBufferOffsetAlignment ? pp.limits.minStorageBufferOffsetAlignment : 1;
    if (vf) { pc[5] = (uint32_t)c->count; pc[6] = (uint32_t)c->bi;
        for (int s = 0; s < 2; s++) { VkDeviceSize a = c->vbo[s] & ~(al - 1); pc[7 + s] = (uint32_t)(c->vbo[s] - a);   // (bound from the alignment below, as nr_tfc_vb does)
            dbi[nwr] = (VkDescriptorBufferInfo){ vb[s].b, a, VK_WHOLE_SIZE }; w[nwr] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = VBB + (uint32_t)s, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi[nwr] }; nwr++; } }
    vkUpdateDescriptorSets(dev, nwr, w, 0, NULL);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 }; VkCommandBuffer cb; VK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; VK(vkBeginCommandBuffer(cb, &bi));
    VkPipelineBindPoint bp = vf ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    vkCmdBindPipeline(cb, bp, p); vkCmdBindDescriptorSets(cb, bp, pl, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    if (vf) vkCmdDispatch(cb, ((uint32_t)c->count + 63) / 64, 1, 1);
    else { VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = { { 0, 0 }, { 1, 1 } } };
        vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkBuffer vbs[3] = { vb[0].b, vb[1].b, zero->b }; VkDeviceSize vos[3] = { c->vbo[0], c->vbo[1], 0 }; vkCmdBindVertexBuffers(cb, 0, 3, vbs, vos);
        vkCmdDraw(cb, (uint32_t)c->count, 1, (uint32_t)c->first, (uint32_t)c->bi); vkCmdEndRenderPass(cb); }
    VK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb }; VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); VK(vkQueueWaitIdle(queue));
    vkFreeCommandBuffers(dev, cp, 1, &cb); vkFreeDescriptorSets(dev, dp, 1, &ds); vkDestroyPipeline(dev, p, NULL); vkDestroyShaderModule(dev, m, NULL);
}
// a case through both routes: 0 same bytes, 1 differ, -1 skipped (formats the driver cannot fetch); wrong: the compute route told a wrong format for attribute 0
static int run_case(const tcase *c, uint32_t *const code[4], const size_t nw[4], int wrong, long *bytes) {
    for (int a = 0; a < c->na; a++) { if (c->a[a].bind == 2) continue; VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(pd, c->a[a].fmt, &fp);
        if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) { printf("  (skipped: format %u is no vertex format here)\n", c->a[a].fmt); return -1; } }
    int tf[4][2] = { { 0, 4 }, { 1, 4 }, { 2, 4 }, { 3, 4 } };
    size_t tw, cw; uint32_t *tc = spv_tf_variant(code[c->sh], nw[c->sh], (const int (*)[2])tf, TFB, &tw); if (!tc) { printf("  FAIL no capture variant\n"); return 1; }
    spv_vfetch vf[4]; memset(vf, 0, sizeof vf); uint8_t slot_of[2] = { 0, 1 };
    for (int a = 0; a < c->na; a++) { uint32_t b = c->a[a].bind;
        vf[a] = (spv_vfetch){ c->a[a].loc, c->a[a].fmt, c->a[a].off, b < 2 ? c->stride[b] : 0, b < 2 ? slot_of[b] : 0, b == 1 && c->inst1, b == 2, 0 }; }
    if (wrong) vf[0].fmt = vf[0].fmt == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SNORM : VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t *cc = spv_tf_compute(tc, tw, vf, c->na, TFB, VBB, 64, &cw); if (!cc) { printf("  FAIL no compute variant\n"); free(tc); return 1; }
    int nvert = c->first + c->count + 8; size_t vbn[2] = { c->vbo[0] + (size_t)nvert * c->stride[0] + 64, c->vbo[1] + (size_t)(c->inst1 ? c->bi + 2 : nvert) * (c->stride[1] ? c->stride[1] : 4) + 64 };
    buf vb[2] = { mkbuf(vbn[0]), mkbuf(vbn[1]) }, zero = mkbuf(256), A[4], B[4]; size_t capn = (size_t)c->count * 16;
    fill(vb[0].p, vbn[0], c, 0, nvert); fill(vb[1].p, vbn[1], c, 1, c->inst1 ? c->bi + 2 : nvert);
    for (int b = 0; b < 4; b++) { A[b] = mkbuf(capn); B[b] = mkbuf(capn); memset(A[b].p, 0xa5, capn); memset(B[b].p, 0x5a, capn); }
    route(c, tc, tw, NULL, 0, vb, &zero, A); route(c, cc, cw, vf, c->na, vb, &zero, B);
    int diff = 0; long first_bad = -1; for (int b = 0; b < 4; b++) for (size_t i = 0; i < capn; i++) if (((uint8_t *)A[b].p)[i] != ((uint8_t *)B[b].p)[i]) { diff = 1; if (first_bad < 0) first_bad = (long)(b * 100000000 + i); }
    int varied = 0; for (int b = 0; b < 4 && !varied; b++) varied = memcmp(A[b].p, (uint8_t *)A[b].p + 16, 16) != 0;   // (vertex 0 and 1 differ somewhere: the data reached the shader)
    if (diff && !wrong) { long b = first_bad / 100000000, i = first_bad % 100000000; uint32_t va, vb_; memcpy(&va, (uint8_t *)A[b].p + (i & ~3), 4); memcpy(&vb_, (uint8_t *)B[b].p + (i & ~3), 4);
        printf("  first difference: buffer %ld vertex %ld component %ld: vertex route %#010x, compute %#010x\n", b, i / 16, (i % 16) / 4, va, vb_); }
    if (!varied && !wrong) { printf("  FAIL the vertex route's captures do not vary: nothing checked\n"); diff = 1; }
    *bytes += 4 * (long)capn;
    for (int b = 0; b < 4; b++) { rmbuf(&A[b]); rmbuf(&B[b]); } rmbuf(&vb[0]); rmbuf(&vb[1]); rmbuf(&zero); free(tc); free(cc);
    return diff;
}
int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: t_tf_compute_vk vs_f.spv vs_u.spv vs_i.spv vs_n.spv\n"); return 2; }
    uint32_t *code[4]; size_t nw[4]; for (int i = 0; i < 4; i++) code[i] = load(argv[1 + i], &nw[i]);
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app }; VkInstance inst; VK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t one = 1; vkEnumeratePhysicalDevices(inst, &one, &pd); if (!one) { printf("FAIL no Vulkan device\n"); return 1; }
    vkGetPhysicalDeviceProperties(pd, &pp); VkPhysicalDeviceFeatures have; vkGetPhysicalDeviceFeatures(pd, &have);
    if (!have.vertexPipelineStoresAndAtomics) { printf("FAIL %s has no vertex shader stores: the vertex route cannot run here to compare with\n", pp.deviceName); return 1; }
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL); VkQueueFamilyProperties qp[16]; if (nq > 16) nq = 16; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (qf = 0; qf < nq && !((qp[qf].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qp[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)); qf++) {}
    float pri = 1; VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &pri };
    VkPhysicalDeviceFeatures want = { .vertexPipelineStoresAndAtomics = VK_TRUE };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .pEnabledFeatures = &want }; VK(vkCreateDevice(pd, &dci, NULL, &dev)); vkGetDeviceQueue(dev, qf, 0, &queue);
    setup();
    int fails = 0, ran = 0; long bytes = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) { int r = run_case(&cases[i], code, nw, 0, &bytes);
        printf("%s %s\n", r == 0 ? "✓" : r < 0 ? "-" : "✗", cases[i].name); if (r > 0) fails++; if (r == 0) ran++; }
    long dummy = 0; int w = run_case(&cases[0], code, nw, 1, &dummy);
    printf("%s a wrong format given to the compute route (unorm read as snorm) is seen\n", w == 1 ? "✓" : "✗"); if (w != 1) fails++;
    printf("%s t_tf_compute_vk on %s: %d cases identical byte for byte (%ld capture bytes), %d failed\n", !fails && ran ? "PASS" : "FAIL", pp.deviceName, ran, bytes, fails);
    return !fails && ran ? 0 : 1;
}
