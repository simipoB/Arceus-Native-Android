// Native renderer: the game picture's upscaler at present (nr_api.c nr_present), the older engine's (nvn_vk.c scale_draw) on nr: the same shaders and choices.
//   DM_SCALER / the in-game menu (dm_scaler_mode, dm_scaler_sharpness, dm_color_mode; android_main.c sets them live): sharp (default: bilinear plus contrast-adaptive
//   sharpening, overlay/scale.frag), sgsr (Snapdragon Game Super Resolution 1, Qualcomm, BSD-3-Clause: dm/third_party/sgsr; overlay/sgsr_spv.h), smooth (the plain
//   stretch, the blit). FSR 1 (two passes through an image of its own) is not carried over yet: "fsr" draws with the sharp upscaler here.
// Before this file nr always blitted, so a 720p / 1080p game frame was stretched to the phone's screen with a plain linear filter whatever the menu said.
// No push descriptors are needed (Vulkan 1.0 baseline): a set per present slot and picture, written after that slot's fence was waited on. Without dynamic
// rendering the pass is a render pass with a framebuffer per swapchain view, as nr_ovl.c does.
#include "nr.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "overlay/scale_spv.h"
#include "overlay/sgsr_spv.h"

extern volatile int dm_scaler_mode __attribute__((weak));        // (nvn_vk.c; android_main.c sets them from the menu. Absent (golden_play_native): DM_SCALER)
extern volatile float dm_scaler_sharpness __attribute__((weak));
extern volatile int dm_color_mode __attribute__((weak));

static int scaler_mode(void) {   // 0 sharp, 1 SGSR, 2 smooth, 3 FSR 1 (sharp here)
    if (&dm_scaler_mode && dm_scaler_mode >= 0) return dm_scaler_mode;
    const char *e = getenv("DM_SCALER"); int m = e && !strcmp(e, "sgsr") ? 1 : e && !strcmp(e, "fsr") ? 3 : e && (!strcmp(e, "smooth") || !strcmp(e, "off")) ? 2 : 0;
    if (&dm_scaler_mode) dm_scaler_mode = m;
    return m;
}
static float scale_sharpness(void) {   // -1: off (smooth)
    if (&dm_scaler_sharpness && dm_scaler_sharpness > -2) return dm_scaler_sharpness;
    const char *e = getenv("DM_SCALER");
    float s = !e || !*e || !strcmp(e, "sharp") || !strcmp(e, "fsr") || !strcmp(e, "sgsr") ? 0.7f : !strcmp(e, "smooth") || !strcmp(e, "off") ? -1.0f : fminf(2.0f, fmaxf(0.0f, (float)atof(e)));
    if (&dm_scaler_sharpness) dm_scaler_sharpness = s;
    return s;
}
static int color_mode(void) {
    if (&dm_color_mode && dm_color_mode >= 0) return dm_color_mode;
    const char *e = getenv("DM_COLOR"); int m = e && !strcmp(e, "vibrant") ? 1 : e && !strcmp(e, "cinematic") ? 2 : 0;
    if (&dm_color_mode) dm_color_mode = m;
    return m;
}

enum { NSETS = 16 };   // (present slots x pictures a present shows: nr_api.c NSLOT 3 x 4)
typedef struct { float p0[4], p1[4], box[4], rot[4]; } scale_pc;   // sharp: crop uv, (1/w, 1/h, sharpness, colour); SGSR: ViewportInfo (1/w, 1/h, w, h), crop uv
static struct {
    VkPipelineLayout pl; VkDescriptorSetLayout dsl; VkDescriptorPool dp; VkDescriptorSet ds[NSETS]; VkSampler samp; int failed;
    struct { VkFormat fmt; VkPipeline p; VkRenderPass rp; int bad; } pipe[2][2];   // [which: 0 sharp, 1 SGSR][two swapchain formats at most]
    struct { VkImage img; VkImageView v; VkFramebuffer fb; VkRenderPass rp; VkExtent2D ext; VkFormat fmt; } views[16]; int nv;
} S;

static int sc_base(void) {
    if (S.pl) return 1;
    if (S.failed) return 0;
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f };
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b };
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NSETS };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NSETS, .poolSizeCount = 1, .pPoolSizes = &ps };
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(scale_pc) };
    if (nrv.vkCreateSampler(N.dev, &sci, NULL, &S.samp) || nrv.vkCreateDescriptorSetLayout(N.dev, &dli, NULL, &S.dsl) || nrv.vkCreateDescriptorPool(N.dev, &dpi, NULL, &S.dp)) goto fail;
    VkDescriptorSetLayout l[NSETS]; for (int i = 0; i < NSETS; i++) l[i] = S.dsl;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = S.dp, .descriptorSetCount = NSETS, .pSetLayouts = l };
    if (nrv.vkAllocateDescriptorSets(N.dev, &dai, S.ds)) goto fail;
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &S.pl)) { S.pl = VK_NULL_HANDLE; goto fail; }
    return 1;
fail:
    S.failed = 1; NRED_ONCE(190, "upscaler: its sampler / sets / layout not made: the plain stretch"); return 0;
}
static VkRenderPass sc_rp(VkFormat fmt) {   // (no dynamic rendering) the black around the box kept (load), left in the layout the barriers around expect
    VkAttachmentDescription a = { .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference r = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &r };
    VkRenderPassCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &a, .subpassCount = 1, .pSubpasses = &sp };
    VkRenderPass rp = VK_NULL_HANDLE; if (nrv.vkCreateRenderPass(N.dev, &ci, NULL, &rp)) return VK_NULL_HANDLE; return rp;
}
static int sc_pipe(int which, VkFormat fmt, VkPipeline *pp, VkRenderPass *rpp) {
    for (int i = 0; i < 2; i++) if (S.pipe[which][i].fmt == fmt && (S.pipe[which][i].p || S.pipe[which][i].bad)) { *pp = S.pipe[which][i].p; *rpp = S.pipe[which][i].rp; return !!*pp; }
    int i = !S.pipe[which][0].fmt ? 0 : !S.pipe[which][1].fmt ? 1 : -1; if (i < 0) return 0;
    S.pipe[which][i].fmt = fmt;
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = which ? sizeof sgsr_vert_spv : sizeof scale_vert_spv, .pCode = which ? sgsr_vert_spv : scale_vert_spv }, mf = mv;
    mf.codeSize = which ? sizeof sgsr_frag_spv : sizeof scale_frag_spv; mf.pCode = which ? sgsr_frag_spv : scale_frag_spv;
    nrv.vkCreateShaderModule(N.dev, &mv, NULL, &vm); nrv.vkCreateShaderModule(N.dev, &mf, NULL, &fm);
    VkPipelineShaderStageCreateInfo st[2] = { { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
                                              { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkPipelineRenderingCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
    VkRenderPass rp = N.dynren ? VK_NULL_HANDLE : sc_rp(fmt);
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = S.pl, .renderPass = rp };
    VkPipeline p = VK_NULL_HANDLE; VkResult r = (!N.dynren && !rp) || !vm || !fm ? VK_ERROR_INITIALIZATION_FAILED : nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    if (vm) nrv.vkDestroyShaderModule(N.dev, vm, NULL); if (fm) nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    if (r) { S.pipe[which][i].bad = 1; NRED_ONCE(191, "upscaler %s: pipeline not made (%d): %s", which ? "SGSR" : "sharp", r, which ? "the sharp one instead" : "the plain stretch"); return 0; }
    S.pipe[which][i].p = p; S.pipe[which][i].rp = rp; *pp = p; *rpp = rp;
    NLOG("upscaler %s ready (format %d%s)", which ? "SGSR" : "sharp", fmt, rp ? ", a render pass" : "");
    return 1;
}
static VkImageView sc_view(VkImage img, VkFormat fmt) {   // a view of a swapchain image, kept (a new swapchain's images reuse the oldest slots)
    for (int i = 0; i < S.nv; i++) if (S.views[i].img == img && S.views[i].fmt == fmt) return S.views[i].v;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v; if (nrv.vkCreateImageView(N.dev, &vci, NULL, &v)) return VK_NULL_HANDLE;
    static int next; int i = S.nv < 16 ? S.nv++ : (next++ & 15);
    if (S.views[i].fb) nrv.vkDestroyFramebuffer(N.dev, S.views[i].fb, NULL);
    if (S.views[i].v) nrv.vkDestroyImageView(N.dev, S.views[i].v, NULL);   // (an old swapchain's: its presents finished before the swapchain was remade)
    memset(&S.views[i], 0, sizeof S.views[i]); S.views[i].img = img; S.views[i].v = v; S.views[i].fmt = fmt;
    return v;
}
// The kept views of swapchain images go with their swapchain (nr_api.c swap_destroy_now, the queues idle): Arm's driver gives a new swapchain's images the old
//   ones' handles, so a view kept by handle drew into freed memory and the GPU was lost (Galar #146 #430 #432 #436: Mali-G610 / G615, r44p1, after quick remakes)
void nr_scale_sc_drop(void) {
    for (int i = 0; i < S.nv; i++) { if (S.views[i].fb) nrv.vkDestroyFramebuffer(N.dev, S.views[i].fb, NULL); if (S.views[i].v) nrv.vkDestroyImageView(N.dev, S.views[i].v, NULL); }
    memset(S.views, 0, sizeof S.views); S.nv = 0;
}
static VkFramebuffer sc_fb(VkImageView v, VkRenderPass rp, VkExtent2D ext) {
    for (int i = 0; i < S.nv; i++) if (S.views[i].v == v) {
        if (S.views[i].fb && S.views[i].rp == rp && S.views[i].ext.width == ext.width && S.views[i].ext.height == ext.height) return S.views[i].fb;
        if (S.views[i].fb) nrv.vkDestroyFramebuffer(N.dev, S.views[i].fb, NULL);
        VkFramebufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1, .pAttachments = &v, .width = ext.width, .height = ext.height, .layers = 1 };
        S.views[i].fb = VK_NULL_HANDLE; if (nrv.vkCreateFramebuffer(N.dev, &ci, NULL, &S.views[i].fb)) S.views[i].fb = VK_NULL_HANDLE;
        S.views[i].rp = rp; S.views[i].ext = ext; return S.views[i].fb; }
    return VK_NULL_HANDLE;
}

int nr_scale_ready(VkFormat fmt) { VkPipeline p; VkRenderPass rp; return sc_base() && sc_pipe(0, fmt, &p, &rp); }
// The picture src (crop cx cy cw ch in its pixels, flipped when its origin is lower left) drawn into box (x y w h) of swapchain image dst (fmt, ext), which is in
// TRANSFER_DST layout (cleared black) and is left so. set: which of the NSETS descriptor sets (its slot's fence waited on). 0: nothing recorded, the caller blits
int nr_scale_draw(VkCommandBuffer cb, nr_img *src, int32_t cx, int32_t cy, int32_t cw, int32_t ch, int flip, VkImage dst, VkFormat fmt, VkExtent2D ext, const int32_t box[4], int set) {
    int mode = scaler_mode(); float sh = scale_sharpness(); int col = color_mode();
    int up = box[2] > cw && box[3] > ch, rot = nr_sc_rot();
    if (!col && !rot && (mode == 2 || sh < 0 || !up)) return 0;   // the plain stretch chosen, or not scaling up (with a colour chosen the sharp shader always runs: it grades; a turned swapchain always draws here: a blit cannot turn)
    if (!src || !src->img || src->is3d || !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(src->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || set < 0 || set >= NSETS) return 0;
    if (!sc_base()) return 0;
    VkImageView sv = nr_view_get(src, VK_IMAGE_VIEW_TYPE_2D, src->fmt, 0, 1, 0, 1, NULL, VK_IMAGE_ASPECT_COLOR_BIT); if (!sv) return 0;
    int which = mode == 1 && !col && up ? 1 : 0;   // (SGSR has no colour grade: with one chosen, the sharp upscaler)
    VkPipeline p; VkRenderPass rp;
    if (!sc_pipe(which, fmt, &p, &rp)) { if (!which || !sc_pipe(0, fmt, &p, &rp)) return 0; which = 0; }
    VkImageView view = sc_view(dst, fmt); if (!view) return 0;
    VkFramebuffer fbuf = rp ? sc_fb(view, rp, ext) : VK_NULL_HANDLE; if (rp && !fbuf) return 0;
    if (mode == 2 || sh < 0 || mode == 1) sh = mode == 1 ? 0.7f : 0;   // (graded but smooth: plain bilinear; SGSR chosen with a colour: the sharp default)
    if (rot && !col && (mode == 2 || !up)) sh = 0;   // (only here for the turn: the plain picture)
    VkDescriptorImageInfo di = { S.samp, sv, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S.ds[set], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di };
    nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = dst, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    if (rp) { VkRenderPassBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fbuf, .renderArea = { { 0, 0 }, ext } };
              nrv.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); }
    else { VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };   // (LOAD: the black around the box stays)
           VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, ext }, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
           nrv.vkCmdBeginRendering(cb, &ri); }
    // the whole image is the viewport and the box is in the vertices (one triangle twice the box's size), so the scissor is the box (nvn_vk.c scale_rec)
    //   (box is in the window's unturned layout, lw x lh; turned, the scissor turns with it: the box is centred, so either quarter turn lands the same)
    float lw = (float)(rot & 1 ? ext.height : ext.width), lh = (float)(rot & 1 ? ext.width : ext.height);
    int32_t bx = box[0], by = box[1], bw = box[2], bh = box[3];
    if (rot & 1) { int32_t t = bx; bx = by; by = t; t = bw; bw = bh; bh = t; }
    if (rot == 2) { bx = (int32_t)ext.width - bx - bw; by = (int32_t)ext.height - by - bh; }
    if (bx < 0) { bw += bx; bx = 0; } if (by < 0) { bh += by; by = 0; }
    if (bx + bw > (int32_t)ext.width) bw = (int32_t)ext.width - bx; if (by + bh > (int32_t)ext.height) bh = (int32_t)ext.height - by;
    VkViewport v = { 0, 0, (float)ext.width, (float)ext.height, 0, 1 }; VkRect2D sc = { { bx, by }, { (uint32_t)(bw > 0 ? bw : 0), (uint32_t)(bh > 0 ? bh : 0) } };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, S.pl, 0, 1, &S.ds[set], 0, NULL);
    float tw = (float)src->w, th = (float)src->h;
    float u0 = cx / tw, u1 = (cx + cw) / tw, v0 = cy / th, v1 = (cy + ch) / th;
    scale_pc pc = { { 0 }, { 0 }, { box[0] / lw * 2 - 1, box[1] / lh * 2 - 1, (box[0] + box[2]) / lw * 2 - 1, (box[1] + box[3]) / lh * 2 - 1 }, { (float)rot, 0, 0, 0 } };
    float uv[4] = { u0, flip ? v1 : v0, u1, flip ? v0 : v1 };
    if (which) { float vi[4] = { 1.0f / tw, 1.0f / th, tw, th }; memcpy(pc.p0, vi, sizeof vi); memcpy(pc.p1, uv, sizeof uv); }
    else { float t[4] = { 1.0f / tw, 1.0f / th, sh, (float)col }; memcpy(pc.p0, uv, sizeof uv); memcpy(pc.p1, t, sizeof t); }
    nrv.vkCmdPushConstants(cb, S.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    nrv.vkCmdDraw(cb, 3, 1, 0, 0);
    if (rp) nrv.vkCmdEndRenderPass(cb); else nrv.vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    static int said[2]; if (!said[which]++) NLOG("upscaler %s: %dx%d -> %dx%d", which ? "SGSR" : "sharp", cw, ch, box[2], box[3]);
    return 1;
}
