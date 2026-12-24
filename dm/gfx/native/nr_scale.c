// Native renderer: the game picture's upscaler at present (nr_api.c nr_present), the older engine's (nvn_vk.c scale_draw) on nr: the same shaders and choices.
//   DM_SCALER / the in-game menu (dm_scaler_mode, dm_scaler_sharpness, dm_color_mode; android_main.c sets them live): sharp (default: bilinear plus contrast-adaptive
//   sharpening, overlay/scale.frag), sgsr (Snapdragon Game Super Resolution 1, Qualcomm, BSD-3-Clause: dm/third_party/sgsr; overlay/sgsr_spv.h), smooth (the plain
//   stretch, the blit), fsr (AMD FidelityFX Super Resolution 1, MIT: dm/third_party/fsr1; overlay/fsr_spv.h: EASU into an image of its own the box's size, then RCAS
//   onto the screen, as the older engine's fsr_draw; 12-22). Whatever FSR cannot make leaves the sharp upscaler to draw.
// Before this file nr always blitted, so a 720p / 1080p game frame was stretched to the phone's screen with a plain linear filter whatever the menu said.
// No push descriptors are needed (Vulkan 1.0 baseline): a set per present slot and picture, written after that slot's fence was waited on. Without dynamic
// rendering the pass is a render pass with a framebuffer per swapchain view, as nr_ovl.c does.
#include "nr.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "overlay/scale_spv.h"
#include "overlay/sgsr_spv.h"
#include "overlay/fsr_spv.h"
#include "overlay/steady_spv.h"
#include <time.h>

extern volatile int dm_scaler_mode __attribute__((weak));        // (nvn_vk.c; android_main.c sets them from the menu. Absent (golden_play_native): DM_SCALER)
extern volatile float dm_scaler_sharpness __attribute__((weak));
extern volatile int dm_color_mode __attribute__((weak));
extern volatile float dm_scaler_aa __attribute__((weak));   // (gfx_state.c: the menu's Edge smoothing; nvn_vk.c scale_aa)

static int scaler_mode(void) {   // 0 sharp, 1 SGSR, 2 smooth, 3 FSR 1
    if (&dm_scaler_mode && dm_scaler_mode >= 0) return dm_scaler_mode;
    const char *e = getenv("DM_SCALER"); int m = e && !strcmp(e, "sgsr") ? 1 : e && !strcmp(e, "fsr") ? 3 : e && (!strcmp(e, "smooth") || !strcmp(e, "off")) ? 2 : 0;
    if (&dm_scaler_mode) dm_scaler_mode = m;
    return m;
}
static float scale_sharpness(void) {   // -1: off (smooth)
    if (&dm_scaler_sharpness && dm_scaler_sharpness > -2) return dm_scaler_sharpness;
    const char *e = getenv("DM_SCALER");
    // the menu's Sharpness slider (DM_SCALER_SHARPNESS, 0 to 2; Sharp and FSR): before it, a saved value was set live only and every start went back to 0.7
    { const char *ss = getenv("DM_SCALER_SHARPNESS"); if (ss && *ss && !(e && (!strcmp(e, "smooth") || !strcmp(e, "off")))) { float v = (float)atof(ss); if (v >= 0 && v <= 2) {if (&dm_scaler_sharpness) dm_scaler_sharpness = v; return v; } } }
    float s = !e || !*e || !strcmp(e, "sharp") || !strcmp(e, "fsr") || !strcmp(e, "sgsr") ? 0.7f : !strcmp(e, "smooth") || !strcmp(e, "off") ? -1.0f : fminf(2.0f, fmaxf(0.0f, (float)atof(e)));
    if (&dm_scaler_sharpness) dm_scaler_sharpness = s;
    return s;
}
static float scale_aa(void) {   // edge smoothing: 0 off, else its strength (light 0.6, strong 1); scale.frag smooths when given it negated
    if (&dm_scaler_aa && dm_scaler_aa >= 0) return dm_scaler_aa;
    const char *e = getenv("DM_SCALER_AA"); float a = !e || !*e ? 0 : !strcmp(e, "light") ? 0.6f : !strcmp(e, "strong") ? 1.0f : fminf(1.0f, fmaxf(0.0f, (float)atof(e)));
    if (&dm_scaler_aa) dm_scaler_aa = a;
    return a;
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
    struct { VkFormat fmt; VkPipeline p; VkRenderPass rp; int bad; } pipe[3][2];   // [which: 0 sharp, 1 SGSR, 2 Steady picture][two swapchain formats at most]
    struct { VkImage img; VkImageView v; VkFramebuffer fb; VkRenderPass rp; VkExtent2D ext; VkFormat fmt; } views[16]; int nv;
} S;

static int sc_base(void) {
    if (S.pl) return 1;
    if (S.failed) return 0;
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f };
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b };
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NSETS + 1 };   // (+1: FSR's RCAS reads its EASU image through a set of its own)
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NSETS + 1, .poolSizeCount = 1, .pPoolSizes = &ps };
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
static VkPipelineLayout t_layout(void); static int t_counting(void);   // (Steady picture, below)
static int sc_pipe(int which, VkFormat fmt, VkPipeline *pp, VkRenderPass *rpp) {
    for (int i = 0; i < 2; i++) if (S.pipe[which][i].fmt == fmt && (S.pipe[which][i].p || S.pipe[which][i].bad)) { *pp = S.pipe[which][i].p; *rpp = S.pipe[which][i].rp; return !!*pp; }
    int i = !S.pipe[which][0].fmt ? 0 : !S.pipe[which][1].fmt ? 1 : -1; if (i < 0) return 0;
    S.pipe[which][i].fmt = fmt;
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = which ? sizeof sgsr_vert_spv : sizeof scale_vert_spv, .pCode = which ? sgsr_vert_spv : scale_vert_spv }, mf = mv;
    mf.codeSize = which ? sizeof sgsr_frag_spv : sizeof scale_frag_spv; mf.pCode = which ? sgsr_frag_spv : scale_frag_spv;
    if (which == 2) { mv.codeSize = sizeof scale_vert_spv; mv.pCode = scale_vert_spv; mf.codeSize = t_counting() ? sizeof steady_count_frag_spv : sizeof steady_frag_spv; mf.pCode = t_counting() ? steady_count_frag_spv : steady_frag_spv; }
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
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = which == 2 ? t_layout() : S.pl, .renderPass = rp };
    VkPipeline p = VK_NULL_HANDLE; VkResult r = (!N.dynren && !rp) || !vm || !fm ? VK_ERROR_INITIALIZATION_FAILED : nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    if (vm) nrv.vkDestroyShaderModule(N.dev, vm, NULL); if (fm) nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    if (r) { S.pipe[which][i].bad = 1; NRED_ONCE(191, "upscaler %s: pipeline not made (%d): %s", which == 2 ? "Steady picture" : which ? "SGSR" : "sharp", r, which ? "the sharp one instead" : "the plain stretch"); return 0; }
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

// ---------- FSR 1 (DM_SCALER=fsr): EASU upscales the game frame into FS.img (the box's size, the swapchain's format, made again when that changes), RCAS sharpens it
//   onto the swapchain image's box (sharpness 0.7 -> 0.2 stops, AMD's default). Both draw with scale.vert (crop 0..1: uv is the place inside the box); push constants:
//   scale.vert's 64 bytes, then FSR's four constant words (128, every GPU's minimum). From the older engine's nvn_vk.c fsr_*; RCAS also grades (DM_COLOR)
typedef struct { float src[4], outsz[4], box[4], rot[4]; uint32_t con[4][4]; } fsr_pc;
static struct { VkPipelineLayout pl; VkDescriptorSet ds; VkPipeline pipe[2]; VkRenderPass rp; VkFormat fmt; int failed;
                VkImage img; VkImageView view; VkDeviceMemory mem; VkFramebuffer fb; uint32_t w, h; } FS;
static VkPipeline fsr_pipe(VkFormat fmt, const uint32_t *fs, size_t fsz, VkRenderPass rp) {
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE; VkPipeline p = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof scale_vert_spv, .pCode = scale_vert_spv }, mf = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = fsz, .pCode = fs };
    if (nrv.vkCreateShaderModule(N.dev, &mv, NULL, &vm) || nrv.vkCreateShaderModule(N.dev, &mf, NULL, &fm)) goto out;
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
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = FS.pl, .renderPass = rp };
    if (nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p)) p = VK_NULL_HANDLE;
out:
    if (vm) nrv.vkDestroyShaderModule(N.dev, vm, NULL); if (fm) nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    return p;
}
static int fsr_setup(VkFormat fmt) {
    if (FS.failed || !sc_base()) return 0;
    if (FS.pipe[0] && FS.pipe[1] && FS.fmt == fmt) return 1;
    if (FS.fmt && FS.fmt != fmt) { FS.failed = 1; NRED_ONCE(193, "FSR: a second swapchain format: the sharp upscaler from now on"); return 0; }   // (one format a run in practice)
    if (!FS.pl) {
        VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fsr_pc) };
        VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = S.dp, .descriptorSetCount = 1, .pSetLayouts = &S.dsl };
        if (N.props.limits.maxPushConstantsSize < sizeof(fsr_pc) || nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &FS.pl) || nrv.vkAllocateDescriptorSets(N.dev, &dai, &FS.ds)) {
            FS.failed = 1; NRED_ONCE(193, "FSR: no pipeline layout or set: the sharp upscaler instead"); return 0; }
    }
    FS.fmt = fmt;
    FS.rp = N.dynren ? VK_NULL_HANDLE : sc_rp(fmt);   // (no dynamic rendering: the sharp upscaler's kind of render pass, for both the EASU image and the swapchain's)
    if (!N.dynren && !FS.rp) { FS.failed = 1; NRED_ONCE(193, "FSR: no render pass: the sharp upscaler instead"); return 0; }
    FS.pipe[0] = fsr_pipe(fmt, fsr_easu_frag_spv, sizeof fsr_easu_frag_spv, FS.rp); FS.pipe[1] = fsr_pipe(fmt, fsr_rcas_frag_spv, sizeof fsr_rcas_frag_spv, FS.rp);
    if (!FS.pipe[0] || !FS.pipe[1]) { FS.failed = 1; NRED_ONCE(193, "FSR: its pipelines failed on this driver: the sharp upscaler instead"); return 0; }
    NLOG("upscaler FSR 1 (EASU + RCAS) ready (format %d%s)", fmt, FS.rp ? ", render passes" : "");
    return 1;
}
static void fsr_target_free(void) {
    if (FS.fb) nrv.vkDestroyFramebuffer(N.dev, FS.fb, NULL); if (FS.view) nrv.vkDestroyImageView(N.dev, FS.view, NULL);
    if (FS.img) nrv.vkDestroyImage(N.dev, FS.img, NULL); if (FS.mem) nrv.vkFreeMemory(N.dev, FS.mem, NULL);
    FS.fb = VK_NULL_HANDLE; FS.view = VK_NULL_HANDLE; FS.img = VK_NULL_HANDLE; FS.mem = VK_NULL_HANDLE; FS.w = FS.h = 0;
}
static int fsr_target(uint32_t w, uint32_t h) {   // the EASU image, w x h in FS.fmt; its RCAS set written when it is made
    if (FS.img && FS.w == w && FS.h == h) return 1;
    if (FS.img) { pthread_mutex_lock(&g_nr_qmu); nrv.vkDeviceWaitIdle(N.dev); pthread_mutex_unlock(&g_nr_qmu); fsr_target_free(); }   // (a new size: the window changed; the old one's frames done first)
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = FS.fmt, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT };
    if (nrv.vkCreateImage(N.dev, &ci, NULL, &FS.img)) { FS.img = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, FS.img, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = FS.fmt, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &FS.mem)) { FS.mem = VK_NULL_HANDLE; goto fail; }
    if (nrv.vkBindImageMemory(N.dev, FS.img, FS.mem, 0)) goto fail;
    vi.image = FS.img; if (nrv.vkCreateImageView(N.dev, &vi, NULL, &FS.view)) { FS.view = VK_NULL_HANDLE; goto fail; }
    if (FS.rp) { VkFramebufferCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = FS.rp, .attachmentCount = 1, .pAttachments = &FS.view, .width = w, .height = h, .layers = 1 };
                 if (nrv.vkCreateFramebuffer(N.dev, &fi, NULL, &FS.fb)) { FS.fb = VK_NULL_HANDLE; goto fail; } }
    { VkDescriptorImageInfo di = { S.samp, FS.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
      VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = FS.ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di };
      nrv.vkUpdateDescriptorSets(N.dev, 1, &wr, 0, NULL); }
    FS.w = w; FS.h = h;
    return 1;
fail:
    fsr_target_free(); FS.failed = 1; NRED_ONCE(193, "FSR: its %ux%u image not made: the sharp upscaler instead", w, h); return 0;
}
// EASU: the game frame (view sv of src, crop cx cy cw ch) into the whole of FS.img, left in SHADER_READ_ONLY for RCAS; recorded outside any pass. set: the slot's set
static int fsr_easu(VkCommandBuffer cb, nr_img *src, VkImageView sv, int32_t cx, int32_t cy, int32_t cw, int32_t ch, int flip, const int32_t box[4], int set, VkFormat fmt) {
    uint32_t ow = (uint32_t)box[2], oh = (uint32_t)box[3];
    if (!ow || !oh || !fsr_setup(fmt) || !fsr_target(ow, oh)) return 0;
    VkDescriptorImageInfo di = { S.samp, sv, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S.ds[set], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di };
    nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = FS.img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);   // (the last frame's RCAS read it: done before this overwrites)
    if (FS.rp) { VkRenderPassBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = FS.rp, .framebuffer = FS.fb, .renderArea = { { 0, 0 }, { ow, oh } } };
                 nrv.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); }
    else { VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = FS.view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
           VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { ow, oh } }, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
           nrv.vkCmdBeginRendering(cb, &ri); }
    VkViewport v = { 0, 0, (float)ow, (float)oh, 0, 1 }; VkRect2D sc = { { 0, 0 }, { ow, oh } };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, FS.pipe[0]);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, FS.pl, 0, 1, &S.ds[set], 0, NULL);
    fsr_pc pc = { { 0, 0, 1, 1 }, { (float)ow, (float)oh, 0, 0 }, { -1, -1, 1, 1 }, { 0, 0, 0, 0 } };
    { float iw = (float)src->w, ih = (float)src->h, vw = (float)cw, vh = (float)ch, fw = (float)ow, fh = (float)oh;   // (FsrEasuConOffset, ffx_fsr1.h, on the CPU)
      float c[4][4] = { { vw / fw, vh / fh, 0.5f * vw / fw - 0.5f + (float)cx, 0.5f * vh / fh - 0.5f + (float)cy }, { 1.0f / iw, 1.0f / ih, 1.0f / iw, -1.0f / ih },
                        { -1.0f / iw, 2.0f / ih, 1.0f / iw, 2.0f / ih }, { 0.0f, 4.0f / ih, 0, 0 } };
      memcpy(pc.con, c, sizeof c); pc.con[3][2] = flip ? 1u : 0u; pc.con[3][3] = 0; }
    nrv.vkCmdPushConstants(cb, FS.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    nrv.vkCmdDraw(cb, 3, 1, 0, 0);
    if (FS.rp) nrv.vkCmdEndRenderPass(cb); else nrv.vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    return 1;
}

// ---------- Steady picture (overlay/steady.frag; DM_STEADY=on, ☰ → Display → Steady picture, live) ----------
// As nvn_vk.c steady_*: the sharp upscaler with a flicker guard, the frame compared with copies of the three before it (T.img, a ring), a spot that swaps between two
//   looks every frame shown as their average; the log says every 10 s how much of the picture it held steady and where (with stores from fragment shaders).
//   Its own sets (the frame, the three copies, the count): one per present slot and picture, as S.ds
extern volatile int dm_steady __attribute__((weak));   // (gfx_state.c; android_main.c sets it from the menu)
static int steady_on(void) {
    if (&dm_steady && dm_steady >= 0) return dm_steady;
    const char *e = getenv("DM_STEADY"); int v = e && (!strcmp(e, "on") || !strcmp(e, "1")); if (&dm_steady) dm_steady = v; return v;
}
static struct { VkDescriptorSetLayout dsl; VkDescriptorPool dp; VkDescriptorSet ds[NSETS]; VkPipelineLayout pl; int failed, count, laid, next, have;
    VkImage img[3]; VkImageView view[3]; VkDeviceMemory mem[3]; uint32_t w, h; VkFormat fmt;
    VkBuffer buf; VkDeviceMemory bmem; volatile uint32_t *tile; uint32_t seen[64]; uint64_t t_log, frames, samples; } T;
static int t_base(void) {
    if (T.pl) return 1;
    if (T.failed || !sc_base()) return 0;
    VkPhysicalDeviceFeatures pf; nrv.vkGetPhysicalDeviceFeatures(N.pd, &pf); T.count = pf.fragmentStoresAndAtomics != 0;   // (the device has every feature the GPU has: nr_core.c)
    if (T.count) { void *map = NULL; T.buf = nr_buf_make(64 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &map, &T.bmem);
        if (!T.buf || !map) T.count = 0; else { T.tile = (volatile uint32_t *)map; memset(map, 0, 64 * 4); } }
    VkDescriptorSetLayoutBinding b[5];
    for (int i = 0; i < 5; i++) b[i] = (VkDescriptorSetLayoutBinding){ (uint32_t)i, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = T.count ? 5 : 4, .pBindings = b };
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NSETS * 4 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NSETS } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NSETS, .poolSizeCount = T.count ? 2 : 1, .pPoolSizes = ps };
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(scale_pc) };
    if (nrv.vkCreateDescriptorSetLayout(N.dev, &dli, NULL, &T.dsl) || nrv.vkCreateDescriptorPool(N.dev, &dpi, NULL, &T.dp)) goto fail;
    { VkDescriptorSetLayout l[NSETS]; for (int i = 0; i < NSETS; i++) l[i] = T.dsl;
      VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = T.dp, .descriptorSetCount = NSETS, .pSetLayouts = l };
      if (nrv.vkAllocateDescriptorSets(N.dev, &dai, T.ds)) goto fail; }
    { VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &T.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
      if (nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &T.pl)) { T.pl = VK_NULL_HANDLE; goto fail; } }
    NLOG("Steady picture: ready%s", T.count ? " (counting the spots it holds steady)" : "");
    return 1;
fail:
    T.failed = 1; NRED_ONCE(905, "Steady picture: its sets / layout not made on this GPU: the picture as before"); return 0;
}
static int t_target(nr_img *x) {   // the three copies, in the frame's size and format (made again, and the guard paused three frames, when either changes)
    if (!(x->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || x->samples > 1 || x->is3d || x->layers > 1) return 0;
    if (T.img[0] && T.w == x->w && T.h == x->h && T.fmt == x->fmt) return 1;
    if (T.img[0]) { pthread_mutex_lock(&g_nr_qmu); nrv.vkDeviceWaitIdle(N.dev); pthread_mutex_unlock(&g_nr_qmu); for (int i = 0; i < 3; i++) { nrv.vkDestroyImageView(N.dev, T.view[i], NULL); nrv.vkDestroyImage(N.dev, T.img[i], NULL); nrv.vkFreeMemory(N.dev, T.mem[i], NULL); T.img[i] = VK_NULL_HANDLE; T.view[i] = VK_NULL_HANDLE; T.mem[i] = VK_NULL_HANDLE; } }
    for (int i = 0; i < 3; i++) {
        VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = x->fmt, .extent = { x->w, x->h, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT };
        int ok = !nrv.vkCreateImage(N.dev, &ci, NULL, &T.img[i]);
        if (ok) { VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, T.img[i], &rq);
            VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
            ok = !nrv.vkAllocateMemory(N.dev, &ai, NULL, &T.mem[i]) && !nrv.vkBindImageMemory(N.dev, T.img[i], T.mem[i], 0); }
        VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = T.img[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = x->fmt, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        if (ok) ok = !nrv.vkCreateImageView(N.dev, &vi, NULL, &T.view[i]);
        if (!ok) { for (int j = 0; j <= i; j++) { if (T.view[j]) nrv.vkDestroyImageView(N.dev, T.view[j], NULL); if (T.img[j]) nrv.vkDestroyImage(N.dev, T.img[j], NULL); if (T.mem[j]) nrv.vkFreeMemory(N.dev, T.mem[j], NULL);
                T.img[j] = VK_NULL_HANDLE; T.view[j] = VK_NULL_HANDLE; T.mem[j] = VK_NULL_HANDLE; }
            NRED_ONCE(906, "Steady picture: no memory for its copies of a %ux%u frame (format %d): the picture as before", x->w, x->h, x->fmt); return 0; }
    }
    T.w = x->w; T.h = x->h; T.fmt = x->fmt; T.laid = 0; T.have = 0; T.next = 0;
    return 1;
}
static void t_copy(VkCommandBuffer cb, nr_img *x) {   // after the frame is drawn: copied over the oldest copy (nvn_vk.c steady_copy)
    VkImageMemoryBarrier lb[3]; int nl = 0;
    if (!T.laid) { for (int i = 0; i < 3; i++) { lb[nl++] = (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = T.img[i], .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } }; } T.laid = 1; }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, (uint32_t)nl, lb);
    VkImageCopy rc = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { x->w, x->h, 1 } };
    nrv.vkCmdCopyImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, T.img[T.next], VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    T.next = (T.next + 1) % 3; if (T.have < 3) T.have++;
}
static void t_log(int32_t bw, int32_t bh) {   // every 10 s: how much of the picture was held steady, and where (nvn_vk.c steady_log)
    T.frames++; T.samples += (uint64_t)((bw + 7) / 8) * (uint64_t)((bh + 7) / 8);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (!T.t_log) { T.t_log = now; return; }
    if (now - T.t_log < 10000000000ull) return;
    T.t_log = now;
    if (!T.count || !T.tile) { NLOG("Steady picture: on, %llu frames in the last 10 s (this GPU cannot count what it holds steady)", (unsigned long long)T.frames); T.frames = T.samples = 0; return; }
    uint32_t reg[9] = {0}; uint64_t held = 0;
    for (int i = 0; i < 64; i++) { uint32_t v = T.tile[i], d = v - T.seen[i]; T.seen[i] = v; held += d; reg[(i / 8) * 3 / 8 * 3 + (i % 8) * 3 / 8] += d; }
    static const char *nm[9] = { "top left", "top", "top right", "left", "centre", "right", "bottom left", "bottom", "bottom right" };
    if (held) { char where[96] = ""; size_t o = 0;
        for (int k = 0; k < 3; k++) { int best = -1; for (int r = 0; r < 9; r++) if (reg[r] && (best < 0 || reg[r] > reg[best])) best = r; if (best < 0) break;
            o += (size_t)snprintf(where + o, sizeof where - o, "%s%s %u%%", k ? ", " : "", nm[best], (unsigned)(reg[best] * 100 / held)); reg[best] = 0; if (o >= sizeof where) break; }
        NLOG("Steady picture: held %.2f%% of the picture steady over the last 10 s (%llu frames); where: %s", T.samples ? 100.0 * (double)held / (double)T.samples : 0.0, (unsigned long long)T.frames, where); }
    else { static int quiet; if (!quiet++) NLOG("Steady picture: no flicker found in the last 10 s (%llu frames)", (unsigned long long)T.frames); }
    T.frames = T.samples = 0;
}
static VkPipelineLayout t_layout(void) { return T.pl; }
static int t_counting(void) { return T.count; }
int nr_scale_ready(VkFormat fmt) { VkPipeline p; VkRenderPass rp; return sc_base() && sc_pipe(0, fmt, &p, &rp); }
// The picture src (crop cx cy cw ch in its pixels, flipped when its origin is lower left) drawn into box (x y w h) of swapchain image dst (fmt, ext), which is in
// TRANSFER_DST layout (cleared black) and is left so. set: which of the NSETS descriptor sets (its slot's fence waited on). 0: nothing recorded, the caller blits
// The present's one pass (12-22; nr_api.c sets nr_scale_merge for the next call, nr_scale_merged says what was done): 1 = the black around the box made here (the
//   pass's clear, or nothing to clear when the box fills the screen) instead of a vkCmdClearColorImage of the whole image before; 2 = the touch controls drawn in this
//   pass (nr_ovl_draw_in) instead of a pass of their own. On a tiler the swapchain image was cleared, then loaded and stored twice (3120x1440 with Quality: ~90 MB a
//   frame); now it is stored once. Render passes (no dynamic rendering): the clear made here before the pass, the controls left to their own pass, as before
int nr_scale_merge, nr_scale_merged;
int nr_scale_draw(VkCommandBuffer cb, nr_img *src, int32_t cx, int32_t cy, int32_t cw, int32_t ch, int flip, VkImage dst, VkFormat fmt, VkExtent2D ext, const int32_t box[4], int set) {
    int mg = nr_scale_merge; nr_scale_merge = 0; nr_scale_merged = 0;
    int mode = scaler_mode(); float sh = scale_sharpness(); int col = color_mode(); float aa = scale_aa();
    int up = box[2] > cw && box[3] > ch, rot = nr_sc_rot();
    int sty = steady_on() && src && src->img && t_base() && t_target(src);   // (Steady picture: the sharp upscaler with the guard, for every frame)
    if (!sty && !col && !rot && !(aa > 0) && (mode == 2 || sh < 0 || !up)) return 0;   // the plain stretch chosen, or not scaling up (with a colour chosen the sharp shader always runs: it grades; a turned swapchain always draws here: a blit cannot turn)
    if (!src || !src->img || src->is3d || !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(src->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || set < 0 || set >= NSETS) return 0;
    if (!sc_base()) return 0;
    VkImageView sv = nr_view_get(src, VK_IMAGE_VIEW_TYPE_2D, src->fmt, 0, 1, 0, 1, NULL, VK_IMAGE_ASPECT_COLOR_BIT); if (!sv) return 0;
    int which = sty ? 2 : mode == 1 && !col && up && !(aa > 0) ? 1 : 0;   // (SGSR has no colour grade: with one chosen, the sharp upscaler)
    // FSR 1: EASU first, outside the pass (its own image); the pass below then draws RCAS from it into the box. Anything it cannot make: the sharp upscaler
    int fsr = mode == 3 && !sty && !(aa > 0) && up && sh >= 0 && fsr_easu(cb, src, sv, cx, cy, cw, ch, flip, box, set, fmt);
    VkPipeline p; VkRenderPass rp;
    if (fsr) { p = FS.pipe[1]; rp = FS.rp; }
    else if (!sc_pipe(which, fmt, &p, &rp)) { if (!which || !sc_pipe(0, fmt, &p, &rp)) return 0; which = 0; sty = 0; }
    VkImageView view = sc_view(dst, fmt); if (!view) return 0;
    VkFramebuffer fbuf = rp ? sc_fb(view, rp, ext) : VK_NULL_HANDLE; if (rp && !fbuf) return 0;
    if (mode == 2 || sh < 0 || mode == 1) sh = mode == 1 ? 0.7f : 0;   // (graded but smooth: plain bilinear; SGSR chosen with a colour: the sharp default)
    if (rot && !col && (mode == 2 || !up)) sh = 0;   // (only here for the turn: the plain picture)
    if (aa > 0) sh = -aa;   // (edge smoothing: scale.frag smooths instead of sharpening, scaled up or not)
    // (FSR: the slot's set already holds the game frame for EASU; RCAS reads FS.ds)
    VkDescriptorImageInfo di = { S.samp, sv, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S.ds[set], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di };
    if (sty) {   // the frame, then the last, the one before and the one before that (T.next: the oldest, overwritten after this frame), and the count
        VkDescriptorImageInfo ti[4] = { di, { S.samp, T.view[(T.next + 2) % 3], VK_IMAGE_LAYOUT_GENERAL }, { S.samp, T.view[(T.next + 1) % 3], VK_IMAGE_LAYOUT_GENERAL }, { S.samp, T.view[T.next], VK_IMAGE_LAYOUT_GENERAL } };
        VkDescriptorBufferInfo tb = { T.buf, 0, 64 * 4 }; VkWriteDescriptorSet tw[5];
        for (int i = 0; i < 4; i++) tw[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = T.ds[set], .dstBinding = (uint32_t)i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ti[i] };
        tw[4] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = T.ds[set], .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &tb };
        nrv.vkUpdateDescriptorSets(N.dev, T.count ? 5 : 4, tw, 0, NULL);
    } else if (!fsr) nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    // the whole image is the viewport and the box is in the vertices (one triangle twice the box's size), so the scissor is the box (nvn_vk.c scale_rec)
    //   (box is in the window's unturned layout, lw x lh; turned, the scissor turns with it: the box is centred, so either quarter turn lands the same)
    float lw = (float)(rot & 1 ? ext.height : ext.width), lh = (float)(rot & 1 ? ext.width : ext.height);
    int32_t bx = box[0], by = box[1], bw = box[2], bh = box[3];
    if (rot & 1) { int32_t t = bx; bx = by; by = t; t = bw; bw = bh; bh = t; }
    if (rot == 2) { bx = (int32_t)ext.width - bx - bw; by = (int32_t)ext.height - by - bh; }
    if (bx < 0) { bw += bx; bx = 0; } if (by < 0) { bh += by; by = 0; }
    if (bx + bw > (int32_t)ext.width) bw = (int32_t)ext.width - bx; if (by + bh > (int32_t)ext.height) bh = (int32_t)ext.height - by;
    int covers = bx == 0 && by == 0 && bw == (int32_t)ext.width && bh == (int32_t)ext.height;   // (the box fills the screen: no black to make)
    if ((mg & 1) && rp) { VkClearColorValue black = {{ 0, 0, 0, 1 }}; VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        if (!covers) nrv.vkCmdClearColorImage(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rr); nr_scale_merged |= 1; mg &= ~1; }
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = dst, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    if (rp) { VkRenderPassBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fbuf, .renderArea = { { 0, 0 }, ext } };
              nrv.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); }
    else { VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               .loadOp = mg & 1 ? covers ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
               .clearValue = { .color = {{ 0, 0, 0, 1 }} } };   // (LOAD: the black around the box, cleared before, stays; nr_scale_merge 1: made here)
           VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, ext }, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
           nrv.vkCmdBeginRendering(cb, &ri); nr_scale_merged |= mg & 1; }
    VkViewport v = { 0, 0, (float)ext.width, (float)ext.height, 0, 1 }; VkRect2D sc = { { bx, by }, { (uint32_t)(bw > 0 ? bw : 0), (uint32_t)(bh > 0 ? bh : 0) } };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    if (fsr) {   // RCAS from the EASU image into the box (turned with the swapchain as the others: scale.vert's rot)
        nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, FS.pl, 0, 1, &FS.ds, 0, NULL);
        fsr_pc rc = { { 0, 0, 1, 1 }, { (float)box[2], (float)box[3], 0, 0 }, { box[0] / lw * 2 - 1, box[1] / lh * 2 - 1, (box[0] + box[2]) / lw * 2 - 1, (box[1] + box[3]) / lh * 2 - 1 }, { (float)rot, 0, 0, 0 } };
        rc.con[1][0] = (uint32_t)col;   // (fsr_rcas.frag: grade)
        float stops = fminf(2.0f, fmaxf(0.0f, 1.4f - 1.714f * sh)), lin = exp2f(-stops); memcpy(&rc.con[0][0], &lin, 4);   // (FsrRcasCon: stops -> linear)
        nrv.vkCmdPushConstants(cb, FS.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof rc, &rc);
    } else
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, sty ? T.pl : S.pl, 0, 1, sty ? &T.ds[set] : &S.ds[set], 0, NULL);
    float tw = (float)src->w, th = (float)src->h;
    float u0 = cx / tw, u1 = (cx + cw) / tw, v0 = cy / th, v1 = (cy + ch) / th;
    scale_pc pc = { { 0 }, { 0 }, { box[0] / lw * 2 - 1, box[1] / lh * 2 - 1, (box[0] + box[2]) / lw * 2 - 1, (box[1] + box[3]) / lh * 2 - 1 }, { (float)rot, 0, 0, 0 } };
    float uv[4] = { u0, flip ? v1 : v0, u1, flip ? v0 : v1 };
    if (which == 1) { float vi[4] = { 1.0f / tw, 1.0f / th, tw, th };   // (SGSR's layout; Steady picture (2) is scale.frag's, as nvn_vk.c steady)
    memcpy(pc.p0, vi, sizeof vi); memcpy(pc.p1, uv, sizeof uv); }
    else { float t[4] = { 1.0f / tw, 1.0f / th, sh, (float)col }; memcpy(pc.p0, uv, sizeof uv); memcpy(pc.p1, t, sizeof t); }
    if (sty) pc.rot[1] = T.have >= 3 ? 1.0f : 0.0f;   // (the guard runs once it has the three frames before this one)
    if (!fsr) nrv.vkCmdPushConstants(cb, sty ? T.pl : S.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    nrv.vkCmdDraw(cb, 3, 1, 0, 0);
    if ((mg & 2) && !rp && nr_ovl_draw_in(cb, ext)) nr_scale_merged |= 2;   // (the touch controls in this pass, nr_ovl.c)
    if (rp) nrv.vkCmdEndRenderPass(cb); else nrv.vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    if (sty) { t_copy(cb, src); t_log(box[2], box[3]); }
    { int k = fsr ? 3 : which; static int said[4]; if (!said[k]++) NLOG("upscaler %s: %dx%d -> %dx%d", fsr ? "FSR 1" : which == 2 ? "sharp with Steady picture" : which ? "SGSR" : "sharp", cw, ch, box[2], box[3]); }
    return 1;
}
