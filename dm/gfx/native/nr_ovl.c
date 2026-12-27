// Native renderer: the touch controls over the picture (nvn_ovl.h: front_overlay says what, in window pixels), drawn into the swapchain image after the game's picture,
// the way the older engine draws them (nvn_vk.c ovl_*): the same shaders (overlay/ovl_spv.h), label atlas (overlay/ovl_font.h) and push constants, one quad per control
#include "nr.h"
#include "nvn_ovl.h"
#include "overlay/ovl_spv.h"
#include "overlay/ovl_font.h"
#include "overlay/ovl_text_spv.h"
#include <pthread.h>
#include <time.h>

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
static VkPipeline pipe_new(VkFormat fmt, const uint32_t *fs, size_t fsz, VkPipelineLayout pl, VkRenderPass rp) {   // ovl.vert + fs, blended premultiplied over the picture
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof ovl_vert_spv, .pCode = ovl_vert_spv }, mf = mv; mf.codeSize = fsz; mf.pCode = fs;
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
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = pl, .renderPass = rp };
    VkPipeline p = VK_NULL_HANDLE; VkResult r = !N.dynren && !rp ? VK_ERROR_INITIALIZATION_FAILED : nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    nrv.vkDestroyShaderModule(N.dev, vm, NULL); nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    return r ? VK_NULL_HANDLE : p;
}
static VkPipeline ovl_pipe(VkFormat fmt) {   // one per swapchain format (two at most: the sRGB and the plain one)
    for (int i = 0; i < O.npipe; i++) if (O.fmt[i] == fmt) return O.pipe[i];
    if (O.npipe == 2) return VK_NULL_HANDLE;
    VkRenderPass rp = N.dynren ? VK_NULL_HANDLE : ovl_rp(fmt);
    VkPipeline p = !N.dynren && !rp ? VK_NULL_HANDLE : pipe_new(fmt, ovl_frag_spv, sizeof ovl_frag_spv, O.pl, rp);
    if (!p) { NRED_ONCE(130, "touch overlay: pipeline not made"); return VK_NULL_HANDLE; }
    O.fmt[O.npipe] = fmt; O.rp[O.npipe] = rp; O.pipe[O.npipe++] = p; NLOG("touch overlay ready (format %d%s)", fmt, rp ? ", a render pass" : "");
    return p;
}
static VkImageView ovl_view(VkImage img, VkFormat fmt) {   // a view of a swapchain image (kept: the swapchain's images are few)
    for (int i = 0; i < O.nv; i++) if (O.views[i].img == img) return O.views[i].v;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v; if (nrv.vkCreateImageView(N.dev, &vci, NULL, &v)) return VK_NULL_HANDLE;
    int i = O.nv < 16 ? O.nv++ : 0;   // (a new swapchain's images: the oldest slot reused, its framebuffer dropped)
    if (O.views[i].fb) { nrv.vkDestroyFramebuffer(N.dev, O.views[i].fb, NULL); O.views[i].fb = VK_NULL_HANDLE; }
    if (O.views[i].v) nrv.vkDestroyImageView(N.dev, O.views[i].v, NULL);   // (its swapchain is gone: nr_ovl_sc_drop empties the list with it)
    O.views[i].img = img; O.views[i].v = v;
    return v;
}
void nr_ovl_sc_drop(void) {   // the kept swapchain views go with their swapchain (nr_scale.c nr_scale_sc_drop says why)
    for (int i = 0; i < O.nv; i++) { if (O.views[i].fb) nrv.vkDestroyFramebuffer(N.dev, O.views[i].fb, NULL); if (O.views[i].v) nrv.vkDestroyImageView(N.dev, O.views[i].v, NULL); }
    memset(O.views, 0, sizeof O.views); O.nv = 0;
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
// ---------- The performance overlay's line (GameActivity.java perfOverlay -> android_main.c nativePerfText -> nr_ovl_text_set): drawn into the frame here instead of an
//   Android popup window. The popup was a second layer the compositor drew with the GPU (HWC: CLIENT) every refresh; on the S25+ under the game renderer (Shield Route 4,
//   12-05) that composition queued behind the game's 20 ms GPU frame and half the frames reached the panel a refresh late (SurfaceFlinger timestats present2present
//   16 / 33 / 50 ms = 524 / 1147 / 524; overlay off: 0 uneven). A premultiplied RGBA picture of the line, up to TX_W x TX_H, at x, y in window pixels
// The same texture's lower part (from row TX_BY) holds the BUG CAPTURE button (BugRecorder.java -> nativeBugButton -> nr_ovl_bug_set), drawn at the top right where
//   touch_ui.c puts it (touch_ui_bug_place: it also takes the taps)
enum { TX_W = 2048, TX_H = 256, TX_BY = 160 };
int touch_ui_bug_place(float w, float h, float aspect, float rect[4]) __attribute__((weak));
static struct {
    pthread_mutex_t mu; uint8_t *px; int w, h, x, y; uint32_t gen; uint8_t *bpx; int bw, bh, bup_w, bup_h, bsi, show; uint32_t bgen, bup_gen;   // (b*: the button; show: bit 0 the line, bit 1 the button, this frame) (the front end's latest; gen 0: none)
    uint64_t drawn_ns;                                              // (the last frame it went into: nr_ovl_text_live)
    VkImage img; VkImageView v; VkBuffer stage[2]; void *map[2]; int si; uint32_t up_gen; int up_w, up_h, ready, failed;
    VkDescriptorSetLayout dsl; VkDescriptorPool dp; VkDescriptorSet ds; VkPipelineLayout pl; VkFormat fmt[2]; VkPipeline pipe[2]; int npipe;
} TX = { .mu = PTHREAD_MUTEX_INITIALIZER };
static uint64_t tx_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void nr_ovl_text_set(const uint8_t *rgba, int w, int h, int x, int y);
void nr_ovl_text_set(const uint8_t *rgba, int w, int h, int x, int y) {   // (w <= 0: no line)
    pthread_mutex_lock(&TX.mu);
    if (w > TX_W || h > TX_BY - 2) { pthread_mutex_unlock(&TX.mu); return; }   // (GameActivity.java perfBitmap keeps to it)
    if (rgba && w > 0 && h > 0) { if (!TX.px) TX.px = malloc((size_t)TX_W * TX_H * 4);
        if (TX.px) { for (int r = 0; r < h; r++) memcpy(TX.px + (size_t)r * w * 4, rgba + (size_t)r * w * 4, (size_t)w * 4); TX.w = w; TX.h = h; TX.x = x; TX.y = y; TX.gen++; if (!TX.gen) TX.gen = 1; } }
    else { TX.w = 0; TX.gen++; }
    pthread_mutex_unlock(&TX.mu);
}
void nr_ovl_bug_set(const uint8_t *rgba, int w, int h);
void nr_ovl_bug_set(const uint8_t *rgba, int w, int h) {   // (NULL: no button)
    pthread_mutex_lock(&TX.mu);
    if (rgba && w > 0 && h > 0 && w <= TX_W && h <= TX_H - TX_BY) { if (!TX.bpx) TX.bpx = malloc((size_t)TX_W * (TX_H - TX_BY) * 4);
        if (TX.bpx) { memcpy(TX.bpx, rgba, (size_t)w * h * 4); TX.bw = w; TX.bh = h; TX.bgen++; if (!TX.bgen) TX.bgen = 1; } }
    else TX.bw = 0;
    pthread_mutex_unlock(&TX.mu);
}
int nr_ovl_text_live(void);
int nr_ovl_text_live(void) { uint64_t d = __atomic_load_n(&TX.drawn_ns, __ATOMIC_RELAXED); return d && tx_now() - d < 2000000000ull; }   // (drawn in the last 2 s: the front end leaves its popup out)
static int tx_base(void) {
    if (TX.pl) return 1; if (TX.failed) return 0; TX.failed = 1;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { TX_W, TX_H, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (nrv.vkCreateImage(N.dev, &ci, NULL, &TX.img)) return 0;
    VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, TX.img, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory m; if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &m) || nrv.vkBindImageMemory(N.dev, TX.img, m, 0)) return 0;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = TX.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (nrv.vkCreateImageView(N.dev, &vci, NULL, &TX.v)) return 0;
    for (int i = 0; i < 2; i++) { TX.stage[i] = nr_buf_make((size_t)TX_W * TX_H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &TX.map[i], NULL); if (!TX.stage[i]) return 0; }
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b }; if (nrv.vkCreateDescriptorSetLayout(N.dev, &dli, NULL, &TX.dsl)) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps }; if (nrv.vkCreateDescriptorPool(N.dev, &dpi, NULL, &TX.dp)) return 0;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = TX.dp, .descriptorSetCount = 1, .pSetLayouts = &TX.dsl };
    if (nrv.vkAllocateDescriptorSets(N.dev, &dai, &TX.ds)) return 0;
    VkDescriptorImageInfo ii = { O.samp, TX.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };   // (the atlas's linear sampler: the line is drawn 1:1, so it samples texel centres)
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = TX.ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
    nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ovl_pc) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &TX.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &TX.pl)) { TX.pl = VK_NULL_HANDLE; return 0; }
    TX.failed = 0; NLOG("performance overlay: drawn into the frame (no popup window over the game)"); return 1;
}
static VkPipeline tx_pipe(VkFormat fmt, VkRenderPass rp) {
    for (int i = 0; i < TX.npipe; i++) if (TX.fmt[i] == fmt) return TX.pipe[i];
    if (TX.npipe == 2) return VK_NULL_HANDLE;
    VkPipeline p = pipe_new(fmt, ovl_text_frag_spv, sizeof ovl_text_frag_spv, TX.pl, rp); if (!p) { NRED_ONCE(132, "performance overlay: pipeline not made"); return VK_NULL_HANDLE; }
    TX.fmt[TX.npipe] = fmt; TX.pipe[TX.npipe++] = p; return p;
}
// before the overlay's pass: a new line copied in (once a second at most). 1: there is a line to draw
static int tx_upload(VkCommandBuffer cb) {
    pthread_mutex_lock(&TX.mu); TX.show = 0;
    int line = TX.gen && TX.w, bug = TX.bgen && TX.bw;
    if ((!line && !bug) || !tx_base()) { pthread_mutex_unlock(&TX.mu); return 0; }
    VkBufferImageCopy bc[2]; VkBuffer src[2]; int n = 0;   // (two staging buffers in turn for each of the two pictures, each with its own part of them: changes are about a second apart, the GPU is long done with the one before)
    if (line && TX.up_gen != TX.gen) { TX.si ^= 1; memcpy(TX.map[TX.si], TX.px, (size_t)TX.w * TX.h * 4); TX.up_gen = TX.gen; TX.up_w = TX.w; TX.up_h = TX.h;
        src[n] = TX.stage[TX.si]; bc[n++] = (VkBufferImageCopy){ 0, (uint32_t)TX.w, (uint32_t)TX.h, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { (uint32_t)TX.w, (uint32_t)TX.h, 1 } }; }
    if (bug && TX.bup_gen != TX.bgen) { TX.bsi ^= 1; size_t at = (size_t)TX_W * TX_BY * 4; memcpy((uint8_t *)TX.map[TX.bsi] + at, TX.bpx, (size_t)TX.bw * TX.bh * 4); TX.bup_gen = TX.bgen; TX.bup_w = TX.bw; TX.bup_h = TX.bh;
        src[n] = TX.stage[TX.bsi]; bc[n++] = (VkBufferImageCopy){ at, (uint32_t)TX.bw, (uint32_t)TX.bh, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, TX_BY, 0 }, { (uint32_t)TX.bw, (uint32_t)TX.bh, 1 } }; }
    TX.show = line | bug << 1; int show = TX.show;
    pthread_mutex_unlock(&TX.mu);
    if (!n) return show;
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = TX.ready ? VK_ACCESS_SHADER_READ_BIT : 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = TX.ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = TX.img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, TX.ready ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    for (int i = 0; i < n; i++) nrv.vkCmdCopyBufferToImage(cb, src[i], TX.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc[i]);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    TX.ready = 1; return show;
}
// The controls drawn over img (ext, fmt), which is in TRANSFER_DST layout and stays so. 0: nothing to draw
// The controls in two halves (12-22): nr_ovl_prep outside any pass (the label atlas and the performance line uploaded, what to draw taken), then their draws either
//   in a pass of their own (nr_ovl_draw) or in the present's upscaler pass (nr_ovl_draw_in, from nr_scale.c: the swapchain image then loaded and stored once a frame,
//   not twice; dynamic rendering only, the pipelines are made for it there)
static struct { dm_ovl_item it[128]; int n, rot, ok; VkPipeline p, tp; VkRenderPass rp; float tw, th; } OV;
int nr_ovl_prep(VkCommandBuffer cb, VkFormat fmt, VkExtent2D ext) {
    OV.ok = 0;
    if (!front_overlay || O.failed) return 0;
    int rot = nr_sc_rot(); float tw = (float)(rot & 1 ? ext.height : ext.width), th = (float)(rot & 1 ? ext.width : ext.height);   // (the controls laid out in the window's unturned size; the shader turns them)
    int n = front_overlay(OV.it, 128, (int)tw, (int)th); if (n < 0) n = 0;
    if (!n && !(TX.gen && TX.w) && !(TX.bgen && TX.bw)) return 0;
    if (!ovl_base()) { O.failed = 1; NRED_ONCE(131, "touch overlay: its atlas or layout not made"); return 0; }
    VkPipeline p = ovl_pipe(fmt); if (!p) return 0;
    VkRenderPass rp = VK_NULL_HANDLE; for (int i = 0; i < O.npipe; i++) if (O.fmt[i] == fmt) rp = O.rp[i];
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
    int text = tx_upload(cb); VkPipeline tp = text ? tx_pipe(fmt, rp) : VK_NULL_HANDLE;
    if (!n && !tp) return 0;
    OV.n = n; OV.rot = rot; OV.p = p; OV.tp = tp; OV.rp = rp; OV.tw = tw; OV.th = th; OV.ok = 1;
    return 1;
}
static void ovl_rec(VkCommandBuffer cb, VkExtent2D ext) {
    VkViewport v = { 0, 0, (float)ext.width, (float)ext.height, 0, 1 }; VkRect2D sc = { { 0, 0 }, ext };
    nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, OV.p);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, O.pl, 0, 1, &O.ds, 0, NULL);
    for (int i = 0; i < OV.n; i++) {
        const dm_ovl_item *q = &OV.it[i];
        ovl_pc pc = { { q->x, q->y, q->w, q->h }, { q->r, q->g, q->b, q->a }, { (float)q->shape, q->ring, q->radius, q->h > 0 ? q->w / q->h : 1 },
                      { (float)q->glyph, q->gscale > 0 ? q->gscale : 0.5f, q->galpha, q->gdark }, { OV.tw, OV.th }, (float)OV.rot };
        nrv.vkCmdPushConstants(cb, O.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        nrv.vkCmdDraw(cb, 6, 1, 0, 0);
    }
    if (OV.tp) {   // the performance line, 1:1 at its place, and the BUG CAPTURE button
        nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, OV.tp);
        nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, TX.pl, 0, 1, &TX.ds, 0, NULL);
        for (int i = 0; i < 2; i++) {
            if (!(TX.show & (1 << i))) continue;
            float r[4] = { (float)TX.x, (float)TX.y, (float)TX.up_w, (float)TX.up_h }, uw = (float)TX.up_w / TX_W, uh = (float)TX.up_h / TX_H, v0 = 0;
            if (i) { if (!touch_ui_bug_place || !touch_ui_bug_place(OV.tw, OV.th, (float)TX.bup_w / (float)TX.bup_h, r)) continue; uw = (float)TX.bup_w / TX_W; uh = (float)TX.bup_h / TX_H; v0 = (float)TX_BY / TX_H; }
            ovl_pc pc = { { r[0], r[1], r[2], r[3] }, { 1, 1, 1, 1 }, { 0 }, { uw, uh, 0, v0 }, { OV.tw, OV.th }, (float)OV.rot };
            nrv.vkCmdPushConstants(cb, TX.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
            nrv.vkCmdDraw(cb, 6, 1, 0, 0);
            if (!i) __atomic_store_n(&TX.drawn_ns, tx_now(), __ATOMIC_RELAXED);
        }
    }
    OV.ok = 0;
}
int nr_ovl_draw_in(VkCommandBuffer cb, VkExtent2D ext) { if (!OV.ok || OV.rp || !N.dynren) return 0; ovl_rec(cb, ext); return 1; }   // (inside the caller's pass, after nr_ovl_prep)
int nr_ovl_draw(VkCommandBuffer cb, VkImage img, VkFormat fmt, VkExtent2D ext) {
    if (!nr_ovl_prep(cb, fmt, ext)) return 0;
    VkImageView view = ovl_view(img, fmt); if (!view) { OV.ok = 0; return 0; }
    VkRenderPass rp = OV.rp; VkFramebuffer fbuf = rp ? ovl_fb(view, rp, ext) : VK_NULL_HANDLE; if (rp && !fbuf) { OV.ok = 0; return 0; }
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
    ovl_rec(cb, ext);
    if (rp) nrv.vkCmdEndRenderPass(cb); else nrv.vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    return 1;
}
