// SPDX-License-Identifier: GPL-3.0-or-later
// Native renderer: frame generation with the player's own Lossless Scaling shaders (DM_FRAMEGEN=lsfg), the older engine's chain (nvn/nvn_lsfg.h) driven from here,
// or with ZeroFG (DM_FRAMEGEN=zerofg: dm/third_party/zerofg, no Lossless.dll; the same chain's frames and pictures, nvn_lsfg.h ls_zero_*; DM_ZEROFG_ECONOMY=1 its lighter engine).
// Each game frame is copied (c[p]), taken into the chain's history (ls_ingest), and with two frames before it, 1..3 pictures are made between the frame before and
// this one (ls_generate); nr_api.c's present shows those pictures and then the frame, each at its own time (VK_GOOGLE_display_timing).
// Each picture is copied into an image of the frame's own format (s[k]) so the present blits it exactly as it blits the frame (an sRGB frame stays sRGB).
// (ZeroFG's are shown from where it makes them when they can be: fg_copy.)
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
#define DM_ZEROFG   // (ZeroFG in nvn_lsfg.h: Makefile.host builds it in)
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

__attribute__((weak)) volatile int dm_framegen_mode = -1;   // (the older engine's, shared: 3 is Lossless Scaling's, 4 ZeroFG; the in-game menu sets it)
__attribute__((weak)) volatile int dm_lsfg_mult = -1;
static int fg_mode(void) {
    int m = dm_framegen_mode;
    if (m < 0) { const char *e = getenv("DM_FRAMEGEN"); m = e && (!strcmp(e, "on") || !strcmp(e, "1")) ? 1 : e && !strcmp(e, "debug") ? 2 : e && !strcmp(e, "lsfg") ? 3 : e && !strcmp(e, "zerofg") ? 4 : 0; dm_framegen_mode = m; }
    return m;
}
int nr_fg_on(void) {
    int m = fg_mode();
    { static int said; if ((m == 1 || m == 2) && !said++) NLOG("[RED] frame generation: only Lossless Scaling's (DM_FRAMEGEN=lsfg) and ZeroFG (DM_FRAMEGEN=zerofg) are in the native renderer: normal presentation"); }
    return m == 3 || m == 4;
}
// how many pictures go between two frames: the menu / DM_LSFG_MULT (2x..4x), or as many as the display's refreshes a game frame (whole), 4x at most
int nr_fg_pictures(uint64_t refresh_ns, uint64_t frame_ns) {
    int m = dm_lsfg_mult;
    if (m < 0) { const char *e = getenv("DM_LSFG_MULT"); m = e ? atoi(e) : 0; if (m < 2 || m > 4) m = 0; dm_lsfg_mult = m; }
    if (!m) { int n = refresh_ns && frame_ns ? (int)((frame_ns + refresh_ns / 2) / refresh_ns) : 2; m = n >= 8 ? 4 : n == 6 ? 3 : n > 4 ? 4 : n < 2 ? 2 : n; }
    return m - 1;
}

// ls[0] Lossless Scaling's chain, ls[1] ZeroFG's (k: the one in use, as the menu says); tried / dead each its own
static struct { lsfg ls[2]; int tried[2], dead[2], k, p; uint32_t cw, ch; VkFormat fmt; nr_img s[LS_MAXGEN], d[LS_MAXGEN]; const nr_img *pic; uint64_t n_gen, n_plain; } F;   // (d[k]: ZeroFG's own images m[k], as the present reads one; pic: s or d, the last pictures')
static const char *const KN[2] = { "Lossless Scaling", "ZeroFG" };
#define FL (&F.ls[F.k])
static void d_free(void) {
    for (int k = 0; k < LS_MAXGEN; k++) { for (int i = 0; i < F.d[k].nviews; i++) if (F.d[k].views[i].v) nrv.vkDestroyImageView(N.dev, F.d[k].views[i].v, NULL);   // (the views only: the images are the chain's, freed after)
        free(F.d[k].views); memset(&F.d[k], 0, sizeof F.d[k]); }
    F.pic = NULL;
}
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
// s[k] made at the first picture that needs them, in the frame's format, UNDEFINED -> GENERAL (cb)
static int s_need(VkCommandBuffer cb, VkFormat fmt, uint32_t w, uint32_t h) {
    if (!F.s[0].img) for (int k = 0; k < LS_MAXGEN; k++) if (!s_make(&F.s[k], fmt, w, h)) { s_free(); return 0; }
    for (int k = 0; k < LS_MAXGEN; k++) if (!F.s[k].uploaded) { VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = F.s[k].img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b); F.s[k].uploaded = 1; }
    return 1;
}
static int fg_srgb(VkFormat f) { return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32; }
// ZeroFG's pictures shown from the images it makes them in, without the copy into s[k] (DM_FG_COPY=1: copied, as before). They are UNORM images (its blit into an sRGB one
//   would encode twice) read through a view in the frame's format; the plain stretch blits the image itself, which for an sRGB frame would leave the decoding out, so an
//   sRGB frame's are shown so only on a turned swapchain, where the upscaler always draws. Drawn into the swapchain's images in the command buffer that makes them, so
//   the next frame's pictures (behind a full barrier) overwrite nothing still shown
static int fg_copy(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_FG_COPY"); v = e && *e && strcmp(e, "0"); } return v; }
static void d_make(const lsfg *g, VkFormat fmt) {   // d[k] on m[k]; a view that cannot be made: none, the pictures are copied
    for (int k = 0; k < LS_MAXGEN; k++) { nr_img *d = &F.d[k];
        d->img = g->m[k].img; d->fmt = g->ufmt; d->w = d->lw = g->w; d->h = d->lh = g->h; d->levels = d->layers = d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        d->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;   // (nvn_lsfg.h ls_zero_pic's)
        // the upscaler's view made here, while d->fmt is the image's: one in another format gets only the usages that has (sRGB: no storage); then found again by its key
        if (!nr_view_get(d, VK_IMAGE_VIEW_TYPE_2D, fmt, 0, 1, 0, 1, NULL, VK_IMAGE_ASPECT_COLOR_BIT)) { for (int i = 0; i <= k; i++) F.d[i].img = VK_NULL_HANDLE; return; }
        d->fmt = fmt; }
}
static void fg_dead(const char *why) { F.dead[F.k] = 1; NLOG("[RED] %s frame generation: %s: normal presentation", KN[F.k], why); }
// ready for frames of this size and format (images made again when they change: the device waits idle first); 0: no pictures this frame
int nr_fg_ready(VkFormat fmt, uint32_t cw, uint32_t ch) {
    if (!nr_fg_on()) return 0;
    int k = fg_mode() == 4;
    if (k != F.k && (F.ls[F.k].w || F.cw)) {   // switched in the menu from one to the other: the other's images go (nothing in flight may use them), its history with them
        pthread_mutex_lock(&g_nr_qmu); nrv.vkDeviceWaitIdle(N.dev); pthread_mutex_unlock(&g_nr_qmu);
        d_free(); s_free(); ls_images_free(&F.ls[F.k]); F.cw = F.ch = 0; }
    F.k = k;
    if (F.dead[k]) return 0;
    if (!F.tried[k]) { F.tried[k] = 1;
        if (N.props.apiVersion < VK_API_VERSION_1_3 || !nrv.vkGetPhysicalDeviceFormatProperties2) { fg_dead("it needs a Vulkan 1.3 driver"); return 0; }
        if (!N.dtiming) { fg_dead("the driver cannot time presents (VK_GOOGLE_display_timing)"); return 0; }
        if (k) {   // ZeroFG: the device check, then its engine on this renderer's instance and driver (made with the images, ls_zero_setup)
            const char *lack = ls_zero_lacks(N.pd, N.props.apiVersion); if (lack) { char w[96]; snprintf(w, sizeof w, "the GPU lacks %s", lack); fg_dead(w); return 0; }
            const char *e = getenv("DM_ZEROFG_ECONOMY");
            ls_zero_use(&F.ls[1], N.inst, nrv.vkGetInstanceProcAddr, N.props.apiVersion < VK_API_VERSION_1_3 ? N.props.apiVersion : VK_API_VERSION_1_3, e && !strcmp(e, "1")); }
        else { const char *d = getenv("DM_LSFG_DIR");
            if (!d || !*d || !ls_load(&F.ls[0], d)) { fg_dead(d && *d ? (F.ls[0].why ? F.ls[0].why : "its shaders did not load") : "the Lossless Scaling shaders are not imported"); return 0; } } }
    lsfg *g = FL;
    if (F.cw == cw && F.ch == ch && F.fmt == fmt && g->w) return 1;
    const char *e = getenv("DM_LSFG_FLOW"); int pc = e && atoi(e) > 0 ? atoi(e) : 50; float flow = (pc < 25 ? 25 : pc > 100 ? 100 : pc) / 100.0f;
    if (g->w) { pthread_mutex_lock(&g_nr_qmu); nrv.vkDeviceWaitIdle(N.dev); pthread_mutex_unlock(&g_nr_qmu); }   // (its images go: nothing in flight may use them)
    d_free(); s_free(); F.cw = F.ch = 0;
    if (!ls_setup(g, N.dev, N.pd, fmt, cw, ch, flow)) { if (g->failed) fg_dead(g->why ? g->why : "setup failed"); else NRED_ONCE(150, "%s frame generation: %s (%ux%u)", KN[k], g->why ? g->why : "not for this frame", cw, ch); return 0; }
    if (k && !fg_copy()) d_make(g, fmt);   // (s[k] then only if a picture must be copied, nr_fg_record)
    else for (int i = 0; i < LS_MAXGEN; i++) if (!s_make(&F.s[i], fmt, cw, ch)) { s_free(); fg_dead("no memory for its pictures"); return 0; }
    F.cw = cw; F.ch = ch; F.fmt = fmt; F.p = 0;
    if (k) NLOG("ZeroFG frame generation ready: %ux%u frames (format %d), its %s engine, %d images here besides its own (no Lossless.dll), pictures %s", cw, ch, (int)fmt, g->zeco ? "economy" : "quality", g->nall,
                !F.d[0].img ? "copied" : fg_srgb(fmt) ? "shown without a copy on a turned swapchain" : "shown without a copy");
    else NLOG("Lossless Scaling frame generation ready: %ux%u frames (format %d), motion on %ux%u (%.0f%%), %d images%s", cw, ch, (int)fmt, g->fw, g->fh, flow * 100, g->nall,
              g->stripped ? "; without the shaders' float controls (the driver has none)" : "");
    return 1;
}
// The frame (its region cx, cy, cw x ch of x, GENERAL) into the history; with enough history, npic pictures between the frame before and it: s[0..npic-1], made
// readable by a copy or blit. Returns the pictures made (0: none this time). The caller made nr_fg_ready true for this size and format.
int nr_fg_record(VkCommandBuffer cb, const nr_img *x, int32_t cx, int32_t cy, int npic) {
    lsfg *g = FL; int p = F.p ^= 1, gen = npic > 0 && g->n >= (g->zon ? 1u : 2u);   // (Lossless Scaling: two frames before this one; ZeroFG: one)
    if (npic > LS_MAXGEN) npic = LS_MAXGEN;
    { int fresh = g->fresh; ls_begin(g, cb); if (fresh) nr_barrier_all(cb); }   // (new images cleared: done before the frame is copied into one)
    int direct = g->zon && F.d[0].img && (!fg_srgb(F.fmt) || nr_sc_rot());
    if (!direct && gen && !s_need(cb, F.fmt, F.cw, F.ch)) { fg_dead("no memory for its pictures"); return 0; }
    VkImageCopy ic = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { cx, cy, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { F.cw, F.ch, 1 } };
    nrv.vkCmdCopyImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, g->c[p].img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    ls_ingest(g, cb, p);   // (its own barriers: the copy is visible to its passes)
    if (!gen) { F.n_plain++; return 0; }
    for (int k = 0; k < npic; k++) ls_generate(g, cb, npic, k);
    if (g->zon && g->zbad) { char w[64]; snprintf(w, sizeof w, "ZeroFG could not record its pictures (status %d)", g->zbad); fg_dead(w); return 0; }   // (none shown: made 0)
    if (direct) { nr_barrier_all(cb); F.pic = F.d; F.n_gen += (uint64_t)npic; return npic; }
    VkImageCopy oc = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { F.cw, F.ch, 1 } };
    for (int k = 0; k < npic; k++) nrv.vkCmdCopyImage(cb, g->m[k].img, VK_IMAGE_LAYOUT_GENERAL, F.s[k].img, VK_IMAGE_LAYOUT_GENERAL, 1, &oc);   // (same size and texel size: the bytes as they are)
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);   // (the upscaler samples them, the plain stretch blits)
    F.pic = F.s; F.n_gen += (uint64_t)npic; return npic;
}
const nr_img *nr_fg_picture(int k) { return k >= 0 && k < LS_MAXGEN && F.pic ? &F.pic[k] : NULL; }   // (of the last nr_fg_record)
void nr_fg_counts(uint64_t *gen, uint64_t *plain) { *gen = F.n_gen; *plain = F.n_plain; F.n_gen = F.n_plain = 0; }
// frames taken in since its images were new, as Lossless Scaling counts them (pictures from the third frame on); ZeroFG makes them from the second, so one more
int nr_fg_history(void) { return (int)FL->n + FL->zon; }
int nr_fg_zero(void) { return F.k == 1 && !F.dead[1]; }   // (nr_api.c: ZeroFG's frame contexts limit the pictures in flight)
