// Transform feedback captures as points: for drivers whose vertex shaders cannot store into buffers.
//
// Legends: Arceus skins its characters and sways its trees with transform feedback (Z-A too). nr captures it with the vertex shader storing its outputs into
// buffers (spv_tf_variant, nr_exec.c tf_draw / gr_vk.c gr_vk_tf_draw), which needs vertexPipelineStoresAndAtomics. Arm's own Mali driver lacks it (Mali-G610 r42)
// or writes nothing through it while its compute shaders do write (the old engine's self-test), and the player, Pokemon and NPCs vanish (Arceus-Native-Android
// #10 #11 #13 #24 #27 #29 #36 #38 #42 #47 #51 #54 #57 #58). Here each captured vertex is drawn instead as a point on a pixel of its own in TFP_W-wide RGBA32UI
// colour targets, one per capture buffer, the outputs as their bits (spv_tf_points_variant, the old engine's tf_points.frag), and a compute shader copies each
// target into its capture buffer at the right stride and offset (tf_repack.comp). The same route the old engine took (dm/gfx/nvn/tf_points.h), on nr's passes.
//
// On when: DM_NR_TF_POINTS=0 / 1 decides on any GPU; else when the driver has no vertex shader stores, or it is Arm's own driver (where they may write nothing).
// Since the compute route (nr_tfc.c, the default on every GPU) it draws only the captures that route does not take, or all of them with DM_NR_TF_COMPUTE=0.
#include "nr.h"
#include "../nvn/tf_points_spv.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { TFP_W = 256, TFP_H = 256 };   // up to 65,536 vertices a capture
static int g_on = -1, g_ready;
static nr_img g_t[4]; static VkImageView g_v[4]; static VkDeviceMemory g_m[4];
static VkShaderModule g_fs[4], g_csm; static VkDescriptorSetLayout g_dsl; static VkPipelineLayout g_pl; static VkPipeline g_cs;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int arm_own_driver(void) {
    if (N.props.vendorID != 0x13B5) return 0;
    if (N.props.apiVersion >= VK_API_VERSION_1_2 && nrv.vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceDriverProperties dp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp };
        nrv.vkGetPhysicalDeviceProperties2(N.pd, &p2);
        if (dp.driverID) return dp.driverID == VK_DRIVER_ID_ARM_PROPRIETARY;
    }
    return !strstr(N.props.deviceName, "Panfrost") && !strstr(N.props.deviceName, "PanVK");   // (PanVK names its devices so)
}
int nr_tfp_on(void) {
    if (g_on >= 0) return g_on;
    const char *e = getenv("DM_NR_TF_POINTS"); int arm = arm_own_driver();
    g_on = e && *e ? atoi(e) > 0 : !N.vstores || arm;
    if (g_on) NLOG("transform feedback captures: as points into colour targets, copied by a compute shader (%s)",
                   e && *e ? "DM_NR_TF_POINTS" : !N.vstores ? "this driver has no vertex shader stores" : "Arm's own driver: its vertex shader stores may write nothing");
    return g_on;
}

static int init_locked(void) {
    for (int i = 0; i < 4; i++) {
        nr_img *x = &g_t[i]; memset(x, 0, sizeof *x);
        x->fmt = VK_FORMAT_R32G32B32A32_UINT; x->aspect = VK_IMAGE_ASPECT_COLOR_BIT; x->w = TFP_W; x->h = TFP_H; x->depth = 1; x->layers = 1; x->levels = 1; x->samples = 1;
        x->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT; x->gpu = 1;
        VkImageCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = x->fmt, .extent = { TFP_W, TFP_H, 1 },
            .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = x->usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
        if (nrv.vkCreateImage(N.dev, &ic, NULL, &x->img)) return 0;
        VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, x->img, &rq);
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &g_m[i]) || nrv.vkBindImageMemory(N.dev, x->img, g_m[i], 0)) return 0;
        x->dmem = g_m[i];
        VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = x->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = x->fmt,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        if (nrv.vkCreateImageView(N.dev, &vi, NULL, &g_v[i])) return 0;
    }
    const uint32_t *fs[4] = { tf_pts1_spv, tf_pts2_spv, tf_pts3_spv, tf_pts4_spv }; size_t fl[4] = { sizeof tf_pts1_spv, sizeof tf_pts2_spv, sizeof tf_pts3_spv, sizeof tf_pts4_spv };
    for (int i = 0; i < 4; i++) { VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = fl[i], .pCode = fs[i] };
        if (nrv.vkCreateShaderModule(N.dev, &mi, NULL, &g_fs[i])) return 0; }
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof tf_repack_spv, .pCode = tf_repack_spv };
    if (nrv.vkCreateShaderModule(N.dev, &mi, NULL, &g_csm)) return 0;
    VkDescriptorSetLayoutBinding lb[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }, { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb };
    if (nrv.vkCreateDescriptorSetLayout(N.dev, &li, NULL, &g_dsl)) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (nrv.vkCreatePipelineLayout(N.dev, &pi, NULL, &g_pl)) return 0;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = g_csm, .pName = "main" }, .layout = g_pl };
    if (nrv.vkCreateComputePipelines(N.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_cs)) return 0;
    return 1;
}
static int ready(void) {
    if (g_ready) return g_ready > 0;
    pthread_mutex_lock(&g_mu);
    if (!g_ready) { g_ready = init_locked() ? 1 : -1;
        if (g_ready > 0) NLOG("transform feedback captures as points: %d x %d targets ready", TFP_W, TFP_H);
        else NLOG("[RED] transform feedback captures as points: the targets or shaders could not be made: nothing captured"); }
    pthread_mutex_unlock(&g_mu);
    return g_ready > 0;
}
VkShaderModule nr_tfp_frag(int n) { return n >= 1 && n <= 4 && ready() ? g_fs[n - 1] : VK_NULL_HANDLE; }
uint32_t nr_tfp_width(void) { return TFP_W; }

int nr_tfp_fit(const nr_shader *vs, int count) {
    int n = 0;
    for (int b = 0; b < 4; b++) if (vs->tf_stride[b]) {   // (the buffers numbered from 0, each vertex's components packed: stride = components x 4)
        if (b != n || vs->tf_stride[b] != 4u * (uint32_t)vs->tf[b][1]) { n = -1; break; } n++; }
    if (n <= 0 || count > TFP_W * TFP_H || !vs->ptsmod || !ready()) {
        NRED_ONCE(150, "transform feedback as points: vertex %s's capture (%d vertices) does not fit the targets: not captured", vs->hex, count); return 0; }
    return n;
}
void nr_tfp_key(nr_pkey *k, int n) {
    k->tfcap = 2; k->pad_[0] = (uint8_t)n; k->discard = 0;
    for (int b = 0; b < n; b++) { k->cfmt[b] = VK_FORMAT_R32G32B32A32_UINT; k->chmask |= 0xfu << (4 * b); }
}
static uint32_t rt_rows(uint32_t rows) { uint32_t r = 1; while (r < rows) r <<= 1; return r; }   // (the pass's height: a power of two, few framebuffers)
static __thread int t_rp;   // (whether this thread's open capture began a render pass: nr_tfp_end ends the same kind)
int nr_tfp_begin(VkCommandBuffer cb, int n, int count, uint32_t *rows_out) {
    uint32_t rows = ((uint32_t)count + TFP_W - 1) / TFP_W, h = rt_rows(rows);
    VkImageMemoryBarrier ib[4]; VkRenderingAttachmentInfo ca[4]; uint32_t cf[8] = { 0 };
    nr_img *ax[9] = { 0 }; uint32_t aw[9] = { 0 }, ah[9] = { 0 }, al[9] = { 0 };
    for (int b = 0; b < n; b++) {
        ib[b] = (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = g_t[b].img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        ca[b] = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_v[b], .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        cf[b] = VK_FORMAT_R32G32B32A32_UINT; ax[b] = &g_t[b]; aw[b] = TFP_W; ah[b] = TFP_H; al[b] = 1; }
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, (uint32_t)n, ib);
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { TFP_W, h } }, .layerCount = 1, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca };
    t_rp = nr_rp_on();
    if (t_rp && !nr_rp_begin(cb, &ri, cf, 0, 1, ax, aw, ah, al, VK_SUBPASS_CONTENTS_INLINE)) { NRED_ONCE(151, "a capture as points: its render pass could not begin: left out"); return 0; }
    if (!t_rp) nrv.vkCmdBeginRendering(cb, &ri);
    VkViewport v = { 0, 0, (float)TFP_W, (float)rows, 0, 1 }; VkRect2D sc = { { 0, 0 }, { TFP_W, rows } };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    *rows_out = rows;
    return 1;
}
// After the draw: the pass ends, each target goes into its capture buffer (count vertices, components words each, from word base[b] of the bound range), then visible
void nr_tfp_end(VkCommandBuffer cb, int n, int count, const nr_shader *vs, const VkBuffer *tb, const VkDeviceSize *to, const VkDeviceSize *tr, const uint32_t *base) {
    if (t_rp) nr_rp_end(cb); else nrv.vkCmdEndRendering(cb);
    VkImageMemoryBarrier ib[4];
    for (int b = 0; b < n; b++) ib[b] = (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g_t[b].img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, (uint32_t)n, ib);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cs);
    static int nocopy = -1; if (nocopy < 0) nocopy = getenv("DM_NR_TFP_NOCOPY") != NULL;   // (diagnosis: the copy-out left out, the capture buffers keep what was there)
    for (int b = 0; b < n && !nocopy; b++) { if (!tb[b]) continue;
        VkDescriptorSet ds = nr_desc_alloc(g_dsl); if (!ds) continue;
        VkDescriptorImageInfo ii = { VK_NULL_HANDLE, g_v[b], VK_IMAGE_LAYOUT_GENERAL }; VkDescriptorBufferInfo bi = { tb[b], to[b], tr[b] };
        VkWriteDescriptorSet w[2] = { { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii },
                                      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi } };
        nrv.vkUpdateDescriptorSets(N.dev, 2, w, 0, NULL);
        nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pl, 0, 1, &ds, 0, NULL);
        uint32_t pc[4] = { (uint32_t)count, TFP_W, (uint32_t)vs->tf[b][1], base[b] };
        nrv.vkCmdPushConstants(cb, g_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        nrv.vkCmdDispatch(cb, ((uint32_t)count + 63) / 64, 1, 1); }
    { static _Atomic int once; if (!once++) NLOG("transform feedback: first capture as points (vertex %s, %d vertices, %d targets)", vs->hex, count, n); }
    // (the caller's nr_barrier_all makes the buffers' new content visible to what reads them)
}
