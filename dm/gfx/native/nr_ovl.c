// Native renderer: the touch controls over the picture (nvn_ovl.h: front_overlay says what, in window pixels), drawn into the swapchain image after the game's picture,
// the way the older engine draws them (nvn_vk.c ovl_*): the same shaders (overlay/ovl_spv.h), label atlas (overlay/ovl_font.h) and push constants, one quad per control
#include "nr.h"
#include "nvn_ovl.h"
#include "overlay/ovl_spv.h"
#include "overlay/ovl_font.h"

int front_overlay(dm_ovl_item *it, int max, int width, int height) __attribute__((weak));   // (android_main.c; none in golden_play)
typedef struct { float rect[4], color[4], shape[4], glyph[4], target[2], rot; } ovl_pc;
static struct {
    VkFormat fmt[2]; VkPipeline pipe[2]; VkRenderPass rp[2]; int npipe;   // (rp: GPUs without dynamic rendering, N.dynren 0: a render pass per format)
    VkPipelineLayout pl; VkDescriptorSetLayout dsl; VkDescriptorPool dp; VkDescriptorSet ds; VkSampler samp;
    VkImage font; VkImageView fview; VkBuffer stage; int font_ready, failed;
    struct { VkImage img; VkImageView v; VkFramebuffer fb; VkExtent2D ext; } views[16]; int nv;
} O;
static VkRenderPass ovl_rp(VkFormat fmt) {   // the picture kept (load), the controls blended over it, left in the layout the barriers around expect
    VkAttachmentDescription a = { .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference r = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &r };
    VkRenderPassCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &a, .subpassCount = 1, .pSubpasses = &sp };
    VkRenderPass rp = VK_NULL_HANDLE; if (nrv.vkCreateRenderPass(N.dev, &ci, NULL, &rp)) return VK_NULL_HANDLE; return rp;
}

static int ovl_base(void) {   // the layout, the label atlas and its sampler, once
    if (O.pl) return 1;
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f };
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UNORM, .extent = { ovl_font_w, ovl_font_h, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (nrv.vkCreateSampler(N.dev, &sci, NULL, &O.samp) || nrv.vkCreateImage(N.dev, &ci, NULL, &O.font)) return 0;
    VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, O.font, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory m; if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &m) || nrv.vkBindImageMemory(N.dev, O.font, m, 0)) return 0;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = O.font, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (nrv.vkCreateImageView(N.dev, &vci, NULL, &O.fview)) return 0;
    void *map; O.stage = nr_buf_make(sizeof ovl_font, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &map, NULL);
    if (!O.stage) return 0; memcpy(map, ovl_font, sizeof ovl_font);
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b }; nrv.vkCreateDescriptorSetLayout(N.dev, &dli, NULL, &O.dsl);
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps }; nrv.vkCreateDescriptorPool(N.dev, &dpi, NULL, &O.dp);
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = O.dp, .descriptorSetCount = 1, .pSetLayouts = &O.dsl };
    if (nrv.vkAllocateDescriptorSets(N.dev, &dai, &O.ds)) return 0;
    VkDescriptorImageInfo ii = { O.samp, O.fview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = O.ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
    nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ovl_pc) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &O.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    return nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &O.pl) == VK_SUCCESS;
}
static VkPipeline ovl_pipe(VkFormat fmt) {   // one per swapchain format (two at most: the sRGB and the plain one)
    for (int i = 0; i < O.npipe; i++) if (O.fmt[i] == fmt) return O.pipe[i];
    if (O.npipe == 2) return VK_NULL_HANDLE;
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof ovl_vert_spv, .pCode = ovl_vert_spv }, mf = mv; mf.codeSize = sizeof ovl_frag_spv; mf.pCode = ovl_frag_spv;
    nrv.vkCreateShaderModule(N.dev, &mv, NULL, &vm); nrv.vkCreateShaderModule(N.dev, &mf, NULL, &fm);
    VkPipelineShaderStageCreateInfo st[2] = { { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
                                              { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkPipelineRenderingCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
    VkRenderPass rp = N.dynren ? VK_NULL_HANDLE : ovl_rp(fmt);
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = O.pl, .renderPass = rp };
    VkPipeline p = VK_NULL_HANDLE; VkResult r = !N.dynren && !rp ? VK_ERROR_INITIALIZATION_FAILED : nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    nrv.vkDestroyShaderModule(N.dev, vm, NULL); nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    if (r) { NRED_ONCE(130, "touch overlay: pipeline not made (%d)", r); return VK_NULL_HANDLE; }
    O.fmt[O.npipe] = fmt; O.rp[O.npipe] = rp; O.pipe[O.npipe++] = p; NLOG("touch overlay ready (format %d%s)", fmt, rp ? ", a render pass" : "");
    return p;
}
static VkImageView ovl_view(VkImage img, VkFormat fmt) {   // a view of a swapchain image (kept: the swapchain's images are few)
    for (int i = 0; i < O.nv; i++) if (O.views[i].img == img) return O.views[i].v;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v; if (nrv.vkCreateImageView(N.dev, &vci, NULL, &v)) return VK_NULL_HANDLE;
    int i = O.nv < 16 ? O.nv++ : 0;   // (a new swapchain's images: the oldest slot reused, its framebuffer dropped)
    if (O.views[i].fb) { nrv.vkDestroyFramebuffer(N.dev, O.views[i].fb, NULL); O.views[i].fb = VK_NULL_HANDLE; }
    O.views[i].img = img; O.views[i].v = v;
    return v;
}
static VkFramebuffer ovl_fb(VkImageView v, VkRenderPass rp, VkExtent2D ext) {   // (render-pass route: the view's framebuffer, kept with it)
    for (int i = 0; i < O.nv; i++) if (O.views[i].v == v) {
        if (O.views[i].fb && O.views[i].ext.width == ext.width && O.views[i].ext.height == ext.height) return O.views[i].fb;
        if (O.views[i].fb) nrv.vkDestroyFramebuffer(N.dev, O.views[i].fb, NULL);
        VkFramebufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1, .pAttachments = &v, .width = ext.width, .height = ext.height, .layers = 1 };
        O.views[i].fb = VK_NULL_HANDLE; if (nrv.vkCreateFramebuffer(N.dev, &ci, NULL, &O.views[i].fb)) O.views[i].fb = VK_NULL_HANDLE;
        O.views[i].ext = ext; return O.views[i].fb; }
    return VK_NULL_HANDLE;
}
// The controls drawn over img (ext, fmt), which is in TRANSFER_DST layout and stays so. 0: nothing to draw
int nr_ovl_draw(VkCommandBuffer cb, VkImage img, VkFormat fmt, VkExtent2D ext) {
    if (!front_overlay || O.failed) return 0;
    dm_ovl_item it[128]; int n = front_overlay(it, 128, (int)ext.width, (int)ext.height); if (n <= 0) return 0;
    if (!ovl_base()) { O.failed = 1; NRED_ONCE(131, "touch overlay: its atlas or layout not made"); return 0; }
    VkPipeline p = ovl_pipe(fmt); VkImageView view = ovl_view(img, fmt); if (!p || !view) return 0;
    VkRenderPass rp = VK_NULL_HANDLE; for (int i = 0; i < O.npipe; i++) if (O.fmt[i] == fmt) rp = O.rp[i];
    VkFramebuffer fbuf = rp ? ovl_fb(view, rp, ext) : VK_NULL_HANDLE; if (rp && !fbuf) return 0;
    if (!O.font_ready) {   // the label atlas, once, in this same command buffer
        VkImageMemoryBarrier fb = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = O.font, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &fb);
        VkBufferImageCopy bc = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { ovl_font_w, ovl_font_h, 1 } };
        nrv.vkCmdCopyBufferToImage(cb, O.stage, O.font, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc);
        fb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; fb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; fb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; fb.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &fb);
        O.font_ready = 1;
    }
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, ext }, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
    if (rp) { VkRenderPassBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fbuf, .renderArea = { { 0, 0 }, ext } };
              nrv.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); }
    else nrv.vkCmdBeginRendering(cb, &ri);
    VkViewport v = { 0, 0, (float)ext.width, (float)ext.height, 0, 1 }; VkRect2D sc = { { 0, 0 }, ext };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, O.pl, 0, 1, &O.ds, 0, NULL);
    for (int i = 0; i < n; i++) {
        const dm_ovl_item *q = &it[i];
        ovl_pc pc = { { q->x, q->y, q->w, q->h }, { q->r, q->g, q->b, q->a }, { (float)q->shape, q->ring, q->radius, q->h > 0 ? q->w / q->h : 1 },
                      { (float)q->glyph, q->gscale > 0 ? q->gscale : 0.5f, q->galpha, q->gdark }, { (float)ext.width, (float)ext.height }, 0 };
        nrv.vkCmdPushConstants(cb, O.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        nrv.vkCmdDraw(cb, 6, 1, 0, 0);
    }
    if (rp) nrv.vkCmdEndRenderPass(cb); else nrv.vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    return 1;
}
