// SPDX-License-Identifier: GPL-3.0-or-later
// Native renderer: frame generation with the player's own Lossless Scaling shaders (DM_FRAMEGEN=lsfg), the older engine's chain (nvn/nvn_lsfg.h) driven from here.
// Each game frame is copied (c[p]), taken into the chain's history (ls_ingest), and with two frames before it, 1..3 pictures are made between the frame before and
// this one (ls_generate); nr_api.c's present shows those pictures and then the frame, each at its own time (VK_GOOGLE_display_timing).
// Each picture is copied into an image of the frame's own format (s[k]) so the present blits it exactly as it blits the frame (an sRGB frame stays sRGB).
// Not here yet (the older engine has them): the HUD kept out of the pictures, camera cuts and still frames left out, the governor that turns it down when the GPU is late.
// DM_LSFG_DIR: the shaders' folder (the app's import puts them there); DM_LSFG_MULT 2..4 (0 / unset: as many pictures as the display's refreshes a game frame, 4x at most);
// DM_LSFG_FLOW: the motion search's size in percent of the frame (25..100, default 50); the in-game menu's dm_framegen_mode / dm_lsfg_mult are followed
#include "nr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// nvn_lsfg.h calls Vulkan by its plain names: here they are this renderer's (nrv: the driver it loaded, which may be a custom one)
#define vkAllocateDescriptorSets nrv.vkAllocateDescriptorSets
#define vkAllocateMemory nrv.vkAllocateMemory
#define vkBindBufferMemory nrv.vkBindBufferMemory
#define vkBindImageMemory nrv.vkBindImageMemory
#define vkCmdBindDescriptorSets nrv.vkCmdBindDescriptorSets
#define vkCmdBindPipeline nrv.vkCmdBindPipeline
#define vkCmdClearColorImage nrv.vkCmdClearColorImage
#define vkCmdDispatch nrv.vkCmdDispatch
#define vkCmdPipelineBarrier nrv.vkCmdPipelineBarrier
#define vkCreateBuffer nrv.vkCreateBuffer
#define vkCreateComputePipelines nrv.vkCreateComputePipelines
#define vkCreateDescriptorPool nrv.vkCreateDescriptorPool
#define vkCreateDescriptorSetLayout nrv.vkCreateDescriptorSetLayout
#define vkCreateImage nrv.vkCreateImage
#define vkCreateImageView nrv.vkCreateImageView
#define vkCreatePipelineLayout nrv.vkCreatePipelineLayout
#define vkCreateSampler nrv.vkCreateSampler
#define vkCreateShaderModule nrv.vkCreateShaderModule
#define vkDestroyImage nrv.vkDestroyImage
#define vkDestroyImageView nrv.vkDestroyImageView
#define vkDestroyShaderModule nrv.vkDestroyShaderModule
#define vkFreeMemory nrv.vkFreeMemory
#define vkGetBufferMemoryRequirements nrv.vkGetBufferMemoryRequirements
#define vkGetImageMemoryRequirements nrv.vkGetImageMemoryRequirements
#define vkGetPhysicalDeviceFeatures nrv.vkGetPhysicalDeviceFeatures
#define vkGetPhysicalDeviceFeatures2 nrv.vkGetPhysicalDeviceFeatures2
#define vkGetPhysicalDeviceFormatProperties2 nrv.vkGetPhysicalDeviceFormatProperties2
#define vkGetPhysicalDeviceMemoryProperties nrv.vkGetPhysicalDeviceMemoryProperties
#define vkGetPhysicalDeviceProperties nrv.vkGetPhysicalDeviceProperties
#define vkGetPhysicalDeviceProperties2 nrv.vkGetPhysicalDeviceProperties2
#define vkMapMemory nrv.vkMapMemory
#define vkUpdateDescriptorSets nrv.vkUpdateDescriptorSets
#include "../nvn/nvn_lsfg.h"
// (the plain names back to nothing: below, this renderer calls nrv by name)
#undef vkAllocateDescriptorSets
#undef vkAllocateMemory
#undef vkBindBufferMemory
#undef vkBindImageMemory
#undef vkCmdBindDescriptorSets
#undef vkCmdBindPipeline
#undef vkCmdClearColorImage
#undef vkCmdDispatch
#undef vkCmdPipelineBarrier
#undef vkCreateBuffer
#undef vkCreateComputePipelines
#undef vkCreateDescriptorPool
#undef vkCreateDescriptorSetLayout
#undef vkCreateImage
#undef vkCreateImageView
#undef vkCreatePipelineLayout
#undef vkCreateSampler
#undef vkCreateShaderModule
#undef vkDestroyImage
#undef vkDestroyImageView
#undef vkDestroyShaderModule
#undef vkFreeMemory
#undef vkGetBufferMemoryRequirements
#undef vkGetImageMemoryRequirements
#undef vkGetPhysicalDeviceFeatures
#undef vkGetPhysicalDeviceFeatures2
#undef vkGetPhysicalDeviceFormatProperties2
#undef vkGetPhysicalDeviceMemoryProperties
#undef vkGetPhysicalDeviceProperties
#undef vkGetPhysicalDeviceProperties2
#undef vkMapMemory
#undef vkUpdateDescriptorSets

__attribute__((weak)) volatile int dm_framegen_mode = -1;   // (the older engine's, shared: 3 is Lossless Scaling's; the in-game menu sets it)
__attribute__((weak)) volatile int dm_lsfg_mult = -1;
int nr_fg_on(void) {
    int m = dm_framegen_mode;
    if (m < 0) { const char *e = getenv("DM_FRAMEGEN"); m = e && (!strcmp(e, "on") || !strcmp(e, "1")) ? 1 : e && !strcmp(e, "debug") ? 2 : e && !strcmp(e, "lsfg") ? 3 : 0; dm_framegen_mode = m; }
    { static int said; if ((m == 1 || m == 2) && !said++) NLOG("[RED] frame generation: only Lossless Scaling's (DM_FRAMEGEN=lsfg) is in the native renderer yet: normal presentation"); }
    return m == 3;
}
// how many pictures go between two frames: the menu / DM_LSFG_MULT (2x..4x), or as many as the display's refreshes a game frame (whole), 4x at most
int nr_fg_pictures(uint64_t refresh_ns, uint64_t frame_ns) {
    int m = dm_lsfg_mult;
    if (m < 0) { const char *e = getenv("DM_LSFG_MULT"); m = e ? atoi(e) : 0; if (m < 2 || m > 4) m = 0; dm_lsfg_mult = m; }
    if (!m) { int n = refresh_ns && frame_ns ? (int)((frame_ns + refresh_ns / 2) / refresh_ns) : 2; m = n >= 8 ? 4 : n == 6 ? 3 : n > 4 ? 4 : n < 2 ? 2 : n; }
    return m - 1;
}

static struct { lsfg ls; int tried, dead, p; uint32_t cw, ch; VkFormat fmt; nr_img s[LS_MAXGEN]; uint64_t n_gen, n_plain; } F;
static void s_free(void) {
    for (int k = 0; k < LS_MAXGEN; k++) { for (int i = 0; i < F.s[k].nviews; i++) if (F.s[k].views[i].v) nrv.vkDestroyImageView(N.dev, F.s[k].views[i].v, NULL);   // (the upscaler's views of it)
        free(F.s[k].views); F.s[k].views = NULL; F.s[k].nviews = 0; }
    for (int k = 0; k < LS_MAXGEN; k++) { if (F.s[k].img) nrv.vkDestroyImage(N.dev, F.s[k].img, NULL); if (F.s[k].dmem) nrv.vkFreeMemory(N.dev, F.s[k].dmem, NULL); memset(&F.s[k], 0, sizeof F.s[k]); }
}
static int s_make(nr_img *s, VkFormat fmt, uint32_t w, uint32_t h) {   // a picture in the frame's own format: copied into, blitted from (GENERAL)
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    if (nrv.vkCreateImage(N.dev, &ci, NULL, &s->img)) return 0;
    VkMemoryRequirements rq; nrv.vkGetImageMemoryRequirements(N.dev, s->img, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &s->dmem) || nrv.vkBindImageMemory(N.dev, s->img, s->dmem, 0)) return 0;
    // sampled too, and described as the present's upscaler reads an image (nr_scale.c nr_scale_draw): the pictures go the frame's way (turned for a pre-rotated
    //   swapchain, the menu's colour and sharpening). Before 12-09 they were blit-only, so on a turned swapchain (S25+, DM_NR_PRETRANSFORM) every generated
    //   picture was blitted unturned: half the frames black with the picture squeezed into strips
    s->fmt = fmt; s->w = s->lw = w; s->h = s->lh = h; s->levels = 1; s->layers = 1; s->samples = 1; s->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    s->usage = ci.usage; return 1;
}
static void fg_dead(const char *why) { F.dead = 1; NLOG("[RED] Lossless Scaling frame generation: %s: normal presentation", why); }
// ready for frames of this size and format (images made again when they change: the device waits idle first); 0: no pictures this frame
int nr_fg_ready(VkFormat fmt, uint32_t cw, uint32_t ch) {
    if (F.dead || !nr_fg_on()) return 0;
    if (!F.tried) { F.tried = 1; const char *d = getenv("DM_LSFG_DIR");
        if (N.props.apiVersion < VK_API_VERSION_1_3 || !nrv.vkGetPhysicalDeviceFormatProperties2) { fg_dead("it needs a Vulkan 1.3 driver"); return 0; }
        if (!N.dtiming) { fg_dead("the driver cannot time presents (VK_GOOGLE_display_timing)"); return 0; }
        if (!d || !*d || !ls_load(&F.ls, d)) { fg_dead(d && *d ? (F.ls.why ? F.ls.why : "its shaders did not load") : "the Lossless Scaling shaders are not imported"); return 0; } }
    if (F.cw == cw && F.ch == ch && F.fmt == fmt && F.ls.w) return 1;
    const char *e = getenv("DM_LSFG_FLOW"); int pc = e && atoi(e) > 0 ? atoi(e) : 50; float flow = (pc < 25 ? 25 : pc > 100 ? 100 : pc) / 100.0f;
    if (F.ls.w) { pthread_mutex_lock(&g_nr_qmu); nrv.vkDeviceWaitIdle(N.dev); pthread_mutex_unlock(&g_nr_qmu); }   // (its images go: nothing in flight may use them)
    s_free(); F.cw = F.ch = 0;
    if (!ls_setup(&F.ls, N.dev, N.pd, fmt, cw, ch, flow)) { if (F.ls.failed) fg_dead(F.ls.why ? F.ls.why : "setup failed"); else NRED_ONCE(150, "Lossless Scaling frame generation: %s (%ux%u)", F.ls.why ? F.ls.why : "not for this frame", cw, ch); return 0; }
    for (int k = 0; k < LS_MAXGEN; k++) if (!s_make(&F.s[k], fmt, cw, ch)) { s_free(); fg_dead("no memory for its pictures"); return 0; }
    F.cw = cw; F.ch = ch; F.fmt = fmt; F.p = 0;
    NLOG("Lossless Scaling frame generation ready: %ux%u frames (format %d), motion on %ux%u (%.0f%%), %d images%s", cw, ch, (int)fmt, F.ls.fw, F.ls.fh, flow * 100, F.ls.nall,
         F.ls.stripped ? "; without the shaders' float controls (the driver has none)" : "");
    return 1;
}
// The frame (its region cx, cy, cw x ch of x, GENERAL) into the history; with enough history, npic pictures between the frame before and it: s[0..npic-1], made
// readable by a copy or blit. Returns the pictures made (0: none this time). The caller made nr_fg_ready true for this size and format.
int nr_fg_record(VkCommandBuffer cb, const nr_img *x, int32_t cx, int32_t cy, int npic) {
    lsfg *g = &F.ls; int p = F.p ^= 1, gen = npic > 0 && g->n >= 2;
    if (npic > LS_MAXGEN) npic = LS_MAXGEN;
    ls_begin(g, cb);
    if (!F.s[0].uploaded) {   // (its pictures' images: UNDEFINED → GENERAL once)
        for (int k = 0; k < LS_MAXGEN; k++) { VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = F.s[k].img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
            nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b); F.s[k].uploaded = 1; } }
    VkImageCopy ic = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { cx, cy, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { F.cw, F.ch, 1 } };
    nrv.vkCmdCopyImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, g->c[p].img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    ls_ingest(g, cb, p);   // (its own barriers: the copy is visible to its passes)
    if (!gen) { F.n_plain++; return 0; }
    for (int k = 0; k < npic; k++) ls_generate(g, cb, npic, k);
    VkImageCopy oc = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { F.cw, F.ch, 1 } };
    for (int k = 0; k < npic; k++) nrv.vkCmdCopyImage(cb, g->m[k].img, VK_IMAGE_LAYOUT_GENERAL, F.s[k].img, VK_IMAGE_LAYOUT_GENERAL, 1, &oc);   // (same size and texel size: the bytes as they are)
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    F.n_gen += (uint64_t)npic; return npic;
}
const nr_img *nr_fg_picture(int k) { return k >= 0 && k < LS_MAXGEN ? &F.s[k] : NULL; }
void nr_fg_counts(uint64_t *gen, uint64_t *plain) { *gen = F.n_gen; *plain = F.n_plain; F.n_gen = F.n_plain = 0; }
int nr_fg_history(void) { return (int)F.ls.n; }   // (frames taken in since its images were new: pictures from the third on)
