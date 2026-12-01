// Native renderer: images, their views, samplers, and the game's texture / sampler registrations (see nr.h)
#include "nr.h"
#include "../tex/nvn_fmt_vk.h"
#include "../tex/nvn_deswizzle.h"
#include "../tex/bc_decode.h"
#include "../tex/etc_encode.h"
#include "../tex/tex_cache.h"
#include "../tex/bc_gpu.h"
#include <stdio.h>
#include "nvn_tex.h"
#include <time.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;

// ---------- Formats ----------
VkFormat nr_vkfmt(int nvn_format, uint8_t swz[4]) {
    uint32_t vk = 0; uint8_t s[4] = { NVN_SWZ_R, NVN_SWZ_G, NVN_SWZ_B, NVN_SWZ_A };
    nvn_fmt_to_vk(nvn_format, &vk, s);
    if (swz) memcpy(swz, s, 4);
    return (VkFormat)vk;
}
int nr_fmt_depth(VkFormat f) { return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
int nr_fmt_stencil(VkFormat f) { return f == VK_FORMAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
int nr_fmt_is_int(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_S8_UINT: return 1;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_A2B10G10R10_SINT_PACK32:
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT: return 2;
    default: return 0;
    }
}
static VkImageAspectFlags fmt_aspect(VkFormat f) {
    if (f == VK_FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (nr_fmt_depth(f)) return VK_IMAGE_ASPECT_DEPTH_BIT | (nr_fmt_stencil(f) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    return VK_IMAGE_ASPECT_COLOR_BIT;
}
static VkFormatFeatureFlags fmt_feat(VkFormat f) { VkFormatProperties p; nrv.vkGetPhysicalDeviceFormatProperties(N.pd, f, &p); return p.optimalTilingFeatures; }

// ---------- Images ----------
// Keyed by storage address and shape: a texture object is a view of its storage, and the game makes several over one (render target and sampled texture)
enum { IMG_HASH = 4096 };
static nr_img *g_imgs[IMG_HASH];
static uint32_t img_hash(const uint8_t *mem) { uint64_t a = (uint64_t)(uintptr_t)mem >> 9; a ^= a >> 17; a *= 0x9E3779B97F4A7C15ull; return (uint32_t)(a >> 40) % IMG_HASH; }
static int same_shape(const nvn_texdesc *a, const nvn_texdesc *b) {
    int bwa, bha, bwb, bhb; int pa = nvn_fmt_bpb(a->format, &bwa, &bha), pb = nvn_fmt_bpb(b->format, &bwb, &bhb);
    int cube_a = a->target == NVN_TEXTURE_TARGET_CUBEMAP || a->target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY, cube_b = b->target == NVN_TEXTURE_TARGET_CUBEMAP || b->target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY;
    int is3a = a->target == NVN_TEXTURE_TARGET_3D, is3b = b->target == NVN_TEXTURE_TARGET_3D;
    (void)cube_a; (void)cube_b;
    return a->width == b->width && a->height == b->height && a->depth == b->depth && a->levels == b->levels && pa == pb && bwa == bwb && bha == bhb &&
           (a->samples > 1) == (b->samples > 1) && is3a == is3b && (a->target == NVN_TEXTURE_TARGET_BUFFER) == (b->target == NVN_TEXTURE_TARGET_BUFFER);
}
static int fmt_class_same(VkFormat a, VkFormat b) {   // depth / stencil formats only alias themselves
    if (a == b) return 1;
    if (nr_fmt_depth(a) || nr_fmt_depth(b) || nr_fmt_stencil(a) || nr_fmt_stencil(b)) return 0;
    return 1;   // (same bytes per block: same_shape checked it; MUTABLE_FORMAT views reinterpret)
}
static nr_img *img_make(const tex_t *t) {
    const nvn_texdesc *d = &t->d; nr_img *x = calloc(1, sizeof *x);
    x->mem = t->mem; x->d = *d; x->fmt = nr_vkfmt(d->format, NULL); x->aspect = fmt_aspect(x->fmt);
    x->samples = d->samples > 1 ? (uint32_t)d->samples : 1; x->levels = d->levels ? d->levels : 1; x->is3d = d->target == NVN_TEXTURE_TARGET_3D;
    x->w = d->width ? d->width : 1; x->h = d->height ? d->height : 1; x->depth = 1; x->layers = 1;
    switch (d->target) {
    case NVN_TEXTURE_TARGET_1D: x->h = 1; break;
    case NVN_TEXTURE_TARGET_1D_ARRAY: x->layers = x->h; x->h = 1; break;
    case NVN_TEXTURE_TARGET_3D: x->depth = d->depth ? d->depth : 1; break;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: x->layers = d->depth ? d->depth : 1; break;
    case NVN_TEXTURE_TARGET_CUBEMAP: x->layers = 6; break;
    default: break;
    }
    if (!x->fmt) { NLOG("[RED] texture format %#x has no Vulkan format: not drawn", d->format); free(x); return NULL; }
    if (d->target == NVN_TEXTURE_TARGET_BUFFER) {   // a texel buffer over the game's memory
        VkBuffer b; VkDeviceSize o, left; int bw, bh; int bpb = nvn_fmt_bpb(d->format, &bw, &bh);
        if (!nr_pool_buf((uint64_t)(uintptr_t)t->mem, &b, &o, &left)) { NRED_ONCE(20, "buffer texture outside every memory pool"); free(x); return NULL; }
        VkDeviceSize n = (VkDeviceSize)x->w * (bpb ? bpb : 4); if (n > left) n = left;
        if (n > (VkDeviceSize)N.props.limits.maxTexelBufferElements * (bpb ? bpb : 4)) n = (VkDeviceSize)N.props.limits.maxTexelBufferElements * (bpb ? bpb : 4);
        VkBufferViewCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = b, .format = x->fmt, .offset = o, .range = n };
        if (o % N.props.limits.minTexelBufferOffsetAlignment) NRED_ONCE(21, "buffer texture at a misaligned offset: drawn from the aligned start");
        ci.offset = o - o % N.props.limits.minTexelBufferOffsetAlignment;
        nrv.vkCreateBufferView(N.dev, &ci, NULL, &x->bview); x->gpu = 1; x->uploaded = 1;
        return x;
    }
    VkFormatFeatureFlags ff = fmt_feat(x->fmt);
    VkImageUsageFlags use = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) use |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) { if (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) use |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                                                if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && x->samples == 1 && (t->d.flags & NVN_TEXTURE_FLAGS_IMAGE)) use |= VK_IMAGE_USAGE_STORAGE_BIT; }   // (storage only where the game asked for an image texture: storage usage turns framebuffer compression off)
    else if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) use |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    x->cube_ok = !x->is3d && x->layers >= 6 && x->w == x->h && x->samples == 1;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = x->is3d ? VK_IMAGE_TYPE_3D : x->h == 1 && (d->target == NVN_TEXTURE_TARGET_1D || d->target == NVN_TEXTURE_TARGET_1D_ARRAY) ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
        .format = x->fmt, .extent = { x->w, x->h, x->depth }, .mipLevels = x->levels, .arrayLayers = x->layers, .samples = (VkSampleCountFlagBits)x->samples,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    // Mutable formats with no list turn Adreno's framebuffer compression (UBWC) and Mali's AFBC off: a colour image that can be a render target is mutable within its
    // format and its sRGB / linear twin only (the reinterpretations NVN makes of render targets), or not at all when it has no twin, as the older engine does (DM_NR_NO_FMT_LIST=1: mutable, unlisted)
    VkFormat twin = x->fmt == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : x->fmt == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM :
                    x->fmt == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB : x->fmt == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : x->fmt;
    VkFormat fl[2] = { x->fmt, twin }; VkImageFormatListCreateInfo fli = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2, .pViewFormats = fl };
    static int nolist = -1; if (nolist < 0) nolist = getenv("DM_NR_NO_FMT_LIST") != NULL;
    x->twin = twin; x->fixed = 0;
    if (x->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        if (!nolist && !x->is3d && (use & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) { if (twin != x->fmt) { ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; ci.pNext = &fli; x->fixed = 2; } else x->fixed = 1; }
        else ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    } else x->fixed = 1;   // (depth / stencil: views keep the format)
    x->usage = use;
    if (x->cube_ok) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (x->is3d) ci.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    x->cflags = ci.flags;
    VkResult r = nrv.vkCreateImage(N.dev, &ci, NULL, &x->img);
    if (r) { NLOG("[RED] image %ux%ux%u (%u layers, %u levels, format %d) not made (%d)", x->w, x->h, x->depth, x->layers, x->levels, x->fmt, r); free(x); return NULL; }
    VkMemoryRequirements mr; nrv.vkGetImageMemoryRequirements(N.dev, x->img, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &x->dmem)) { NLOG("[RED] image memory (%llu bytes) not allocated", (unsigned long long)mr.size); nrv.vkDestroyImage(N.dev, x->img, NULL); free(x); return NULL; }
    nrv.vkBindImageMemory(N.dev, x->img, x->dmem, 0);
    // into GENERAL (its layout for good), cleared to 0: storage never written reads 0 here, not garbage
    VkCommandBuffer cb = g_nr_sub ? nr_pre_cb() : nr_once_begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img, .subresourceRange = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkImageSubresourceRange all = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    int bw = 1, bh = 1; nvn_fmt_bpb(d->format, &bw, &bh);
    if (bw > 1 || bh > 1) ;   // (block-compressed: Vulkan clears no such image; its content comes from memory)
    else if (x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue c = {{0}}; nrv.vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    else { VkClearDepthStencilValue c = { 0, 0 }; nrv.vkCmdClearDepthStencilImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    if (!g_nr_sub) nr_once_end(cb); else nr_barrier_all(cb);
    return x;
}
nr_img *nr_img_for(const tex_t *t) {
    if (!t || !t->mem || !N.dev) return NULL;
    pthread_mutex_lock(&g_tmu);
    uint32_t h = img_hash(t->mem); nr_img *x;
    VkFormat f = nr_vkfmt(t->d.format, NULL);
    for (x = g_imgs[h]; x; x = x->next) if (x->mem == t->mem && same_shape(&x->d, &t->d) && fmt_class_same(x->fmt, f)) break;
    if (!x && (x = img_make(t))) { x->next = g_imgs[h]; g_imgs[h] = x; }
    pthread_mutex_unlock(&g_tmu);
    return x;
}
void nr_img_each(void (*fn)(nr_img *x, void *u), void *u) { for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) fn(x, u); }
void nr_img_gpu_write(nr_img *x) { if (x) { x->gpu = 1; x->uploaded = 1; } }

static nr_img *img_find(const tex_t *t);
// CPU textures: textures whose content the CPU wrote (packaged textures, WriteTexels) are uploaded from the game's memory
enum { CPUW_HASH = 4096 };
static uint64_t *g_cpuw; static int g_ncpuw, g_ccpuw;
void nr_tex_cpu_written(const tex_t *t) {
    if (!t) return; uint64_t serial = t->serial;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_ncpuw; i++) if (g_cpuw[i] == serial) { pthread_mutex_unlock(&g_tmu); nr_img *x = img_find(t); if (x && !x->bview) { x->uploaded = 0; x->gpu = 0; } return; }
    if (g_ncpuw == g_ccpuw) { g_ccpuw = g_ccpuw ? 2 * g_ccpuw : 256; g_cpuw = realloc(g_cpuw, g_ccpuw * sizeof *g_cpuw); }
    g_cpuw[g_ncpuw++] = serial; pthread_mutex_unlock(&g_tmu);
    nr_img *x = img_find(t); if (x && !x->bview) { x->uploaded = 0; x->gpu = 0; }   // (written again by the CPU: uploaded again at its next use)
}
static int cpu_written(uint64_t serial) { for (int i = 0; i < g_ncpuw; i++) if (g_cpuw[i] == serial) return 1; return 0; }
// a texture object initialized over storage that may already have an image (the game streams textures into memory it used before): the image's content is
// taken again from memory at its next use where it comes from there (packaged / linear textures), and is no longer counted as the GPU's
static nr_img *img_find(const tex_t *t) {
    if (!t || !t->mem) return NULL;
    VkFormat f = nr_vkfmt(t->d.format, NULL); nr_img *x;
    pthread_mutex_lock(&g_tmu);
    for (x = g_imgs[img_hash(t->mem)]; x; x = x->next) if (x->mem == t->mem && same_shape(&x->d, &t->d) && fmt_class_same(x->fmt, f)) break;
    pthread_mutex_unlock(&g_tmu);
    return x;
}
void nr_tex_init(const tex_t *t) {
    nr_img *x = img_find(t); if (!x || x->bview) return;
    int linear = (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
    if (t->has_layout || linear) { x->uploaded = 0; x->gpu = 0; }
}
void nr_tex_release(tex_t *t) { (void)t; }   // (images stay with their storage: freed with the pool, not yet)

// ---------- BC textures on a GPU without them (Mali, PowerVR, some Xclipse / older Adreno drivers) ----------
// nvn_fmt_vk_bc(0) made such formats plain (RGBA8 / R8 / RG8 / RGBA16F), or ETC2 / EAC / ASTC where nvn_fmt_vk_etc is on: the blocks are converted on the CPU into
// the staging the copy reads (bc_decode.c / etc_encode.c, split over threads; transcodes kept in the texture cache, tex_cache.h, so a texture converts once).
// nr_bc_kind: the bc_decode.h kind an NVN format is converted as here (0: sampled as it is). nr_bc_stage: z slices of w x h texels whose blocks are at src (rows of
// pitch bytes, slices slice bytes apart) -> staging; *rowlen / *imgh are the copy's bufferRowLength / bufferImageHeight. NULL when not done
static uint64_t g_bc_levels, g_bc_ns;
int nr_bc_kind(int nvn_format) { return N.has_bc ? 0 : nvn_fmt_vk_decode(nvn_format); }
void *nr_bc_stage(int nvn_format, const uint8_t *src, size_t pitch, size_t slice, uint32_t w, uint32_t h, uint32_t z,
                  VkBuffer *b, VkDeviceSize *o, uint32_t *rowlen, uint32_t *imgh) {
    int kind = nr_bc_kind(nvn_format); if (!kind) return NULL;
    int etk = nvn_fmt_vk_transcode(nvn_format), blocks = etk && bc_transcode_blocks(kind), obpb = etk ? bc_transcode_bytes(kind) : bc_texel_bytes(kind);
    uint32_t bx = (w + 3) / 4, by = (h + 3) / 4;
    size_t opitch = (size_t)(blocks ? bx : w) * obpb, orows = blocks ? by : h, oslice = opitch * orows;
    uint8_t *dst = nr_arena(oslice * z, (VkDeviceSize)(obpb < 4 ? 4 : obpb) * 4, b, o); if (!dst) return NULL;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (uint32_t s = 0; s < z; s++) {
        const uint8_t *in = src + s * slice; uint8_t *out = dst + s * oslice;
        if (etk) {   // (converted into memory first, then copied: staging may be slow to read back for the cache)
            uint64_t key = tex_cache_key(in, pitch * by, kind, (int)w, (int)h, 1);
            if (tex_cache_get(key, out, oslice)) continue;
            uint8_t *tmp = malloc(oslice); if (!tmp) { bc_transcode_image(kind, in, pitch, (int)w, (int)h, out, opitch); continue; }
            bc_transcode_image(kind, in, pitch, (int)w, (int)h, tmp, opitch); memcpy(out, tmp, oslice); tex_cache_put(key, tmp, oslice); free(tmp);
        } else bc_decode_image_mt(kind, in, pitch, (int)w, (int)h, out, opitch);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1); g_bc_ns += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec)); g_bc_levels++;
    *rowlen = blocks ? bx * 4 : w; *imgh = blocks ? by * 4 : h;
    return dst;
}
void nr_bc_stats(uint64_t *levels, uint64_t *ns) { *levels = g_bc_levels; *ns = g_bc_ns; }
// The BC layer (dm/gfx/tex/bc_gpu.c, the older engine's): the same conversions in a compute shader, so the replay thread neither decodes nor transcodes. Set up once
// the device exists (one submission on the queue): its shader is checked against the CPU on this GPU, kind by kind; a kind and mode that does not match stays on the
// CPU. Paths (bits): 1 uploads, 2 buffer-to-texture copies (from the GPU's own copy of the blocks, so blocks the GPU wrote come out right too), 4 raw blocks copied
// from a texture of 8- / 16-byte texels. Off: below Vulkan 1.1 (SPIR-V 1.3 shader), on PowerVR (its results differ: Arceus #32), and after a start that died setting it
// up (the marker beside the pipeline cache). DM_VK_BC_GPU=0 off, =1 on anyway; DM_VK_BC_GPU_PATHS=<bits> limits the paths
static int g_bcg; static uint64_t g_bc_gpu_n;
void nr_bc_gpu_setup(void) {
    if (N.has_bc) return;
    const char *e = getenv("DM_VK_BC_GPU"); int force = e && atoi(e) > 0;
    if (e && !atoi(e)) { NLOG("BC layer: off (DM_VK_BC_GPU=0): BC textures converted on the CPU"); return; }
    if (N.props.apiVersion < VK_API_VERSION_1_1) { NLOG("BC layer: off on Vulkan 1.0: BC textures converted on the CPU"); return; }
    if (N.props.vendorID == 0x1010 && !force) { NLOG("BC layer: off on PowerVR (BC textures converted on the CPU; DM_VK_BC_GPU=1 turns it on)"); return; }
    char mk[1024] = ""; const char *pc = getenv("DM_VK_PCACHE"); if (pc && *pc) snprintf(mk, sizeof mk, "%s.nr.bcgpu", pc);
    if (mk[0] && !force) { FILE *f = fopen(mk, "rb"); if (f) { fclose(f); NLOG("[RED] BC layer: the driver crashed setting it up at an earlier start: BC textures converted on the CPU (DM_VK_BC_GPU=1 tries again)"); return; } }
    if (mk[0]) { FILE *f = fopen(mk, "wb"); if (f) { fputs("setting up the BC layer; if this file is still here the driver crashed doing so, and later starts convert on the CPU\n", f); fclose(f); } }
    bc_gpu_info bi = { N.dev, N.q, N.qf, nrv.vkGetDeviceProcAddr, &N.memp, nr_log };
    g_bcg = bc_gpu_init(&bi) ? 7 : 0;
    if (mk[0]) remove(mk);
    const char *pp = getenv("DM_VK_BC_GPU_PATHS"); if (g_bcg && pp) { g_bcg = atoi(pp) & 7; NLOG("BC layer: only on paths %d (DM_VK_BC_GPU_PATHS: 1 uploads, 2 buffer copies, 4 raw-block copies)", g_bcg); }
}
static int bc_gpu_mode(int nvn_format, int path) {
    int k = nr_bc_kind(nvn_format); if (!k || !(g_bcg & path)) return -1;
    int m = nvn_fmt_vk_transcode(nvn_format) ? 1 : 0; return bc_gpu_can(k, m) ? m : -1;
}
int nr_bc_gpu_b2i(VkCommandBuffer cb, int path, int nvn_format, VkBuffer src, VkDeviceSize off, uint32_t pitch, uint32_t slice, uint32_t w, uint32_t h, uint32_t nz,
                  VkImage img, VkImageSubresourceLayers sub, VkOffset3D ioff, int is3d) {
    int m = bc_gpu_mode(nvn_format, path); if (m < 0) return 0;
    if (!bc_gpu_buffer_to_image(cb, nr_bc_kind(nvn_format), m, src, off, pitch, slice, w, h, nz, img, sub, ioff, is3d)) return 0;
    if (!g_bc_gpu_n++) NLOG("BC layer: first conversion on the GPU (%s, kind %d, %s, %ux%u)", path == 1 ? "upload" : "buffer copy", nr_bc_kind(nvn_format), m ? "transcoded" : "decoded", w, h);
    return 1;
}
int nr_bc_gpu_i2i(VkCommandBuffer cb, int nvn_format, VkImage srci, VkImageSubresourceLayers ssub, VkOffset3D soff, uint32_t bw, uint32_t bh, uint32_t nz,
                  uint32_t w, uint32_t h, VkImage img, VkImageSubresourceLayers sub, VkOffset3D ioff, int is3d) {
    int m = bc_gpu_mode(nvn_format, 4); if (m < 0) return 0;
    if (!bc_gpu_image_to_image(cb, nr_bc_kind(nvn_format), m, srci, ssub, soff, bw, bh, nz, w, h, img, sub, ioff, is3d)) return 0;
    if (!g_bc_gpu_n++) NLOG("BC layer: first conversion on the GPU (raw blocks, kind %d, %s, %ux%u)", nr_bc_kind(nvn_format), m ? "transcoded" : "decoded", w, h);
    return 1;
}
uint64_t nr_bc_gpu_count(void) { return g_bc_gpu_n; }

void nr_img_ready(nr_img *x, const tex_t *t) {
    if (!x || x->uploaded || x->gpu || !x->img || !t || !t->mem) return;
    int linear = (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
    if (!(t->has_layout || linear || cpu_written(t->serial))) return;   // (render targets and the like: their content is the GPU's)
    if (!g_nr_sub) return;
    x->uploaded = 1;
    if (x->samples > 1 || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return;
    int bw, bh; int bpb = nvn_fmt_bpb(t->d.format, &bw, &bh); if (!bpb) return;
    VkCommandBuffer cb = nr_pre_cb();
    int bck = nr_bc_kind(t->d.format);
    for (uint32_t l = 0; l < x->levels; l++) {
        uint32_t w = x->w >> l, h = x->h >> l, z = x->depth >> l; if (!w) w = 1; if (!h) h = 1; if (!z) z = 1;
        uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh; size_t pitch = (size_t)bx * bpb, lsize = pitch * by * z;
        uint32_t nlay = x->is3d ? 1 : x->layers;
        if (bck) {   // BC on a GPU without it: the blocks laid out linearly first, then converted by the BC layer, else into staging on the CPU (nr_bc_stage), layer by layer
            uint8_t *blk = malloc(lsize); if (!blk) return;
            for (uint32_t ly = 0; ly < nlay; ly++) {
                if (bc_gpu_mode(t->d.format, 1) >= 0) {   // (the blocks straight into staging, the GPU converts them)
                    VkBuffer gb; VkDeviceSize go; uint8_t *g = nr_arena(lsize, 16, &gb, &go); int ok = 0;
                    if (g) {
                        if (linear) { uint64_t lo = nvn_tex_level_offset(&t->d, l) + (uint64_t)ly * t->L.layer_size; uint32_t st = t->d.stride ? t->d.stride : (uint32_t)pitch;
                            for (uint32_t r = 0; r < by * z; r++) memcpy(g + r * pitch, t->mem + lo + (uint64_t)r * st, pitch); ok = 1; }
                        else ok = !nvn_deswizzle(&t->d, l, ly, t->mem, g, pitch);
                        ok = ok && nr_bc_gpu_b2i(cb, 1, t->d.format, gb, go, (uint32_t)pitch, (uint32_t)(pitch * by), w, h, z, x->img,
                                                 (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, l, x->is3d ? 0 : ly, 1 }, (VkOffset3D){ 0, 0, 0 }, x->is3d);
                    }
                    if (ok) continue;
                }
                if (linear) { uint64_t lo = nvn_tex_level_offset(&t->d, l) + (uint64_t)ly * t->L.layer_size; uint32_t st = t->d.stride ? t->d.stride : (uint32_t)pitch;
                    for (uint32_t r = 0; r < by * z; r++) memcpy(blk + r * pitch, t->mem + lo + (uint64_t)r * st, pitch); }
                else if (nvn_deswizzle(&t->d, l, ly, t->mem, blk, pitch)) { NRED_ONCE(22, "texture format %#x not laid out linearly (deswizzle)", t->d.format); free(blk); return; }
                VkBuffer b; VkDeviceSize o; uint32_t rl, ih;
                if (!nr_bc_stage(t->d.format, blk, pitch, pitch * by, w, h, z, &b, &o, &rl, &ih)) { free(blk); return; }
                VkBufferImageCopy rg = { .bufferOffset = o, .bufferRowLength = rl, .bufferImageHeight = ih, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, ly, 1 }, .imageExtent = { w, h, z } };
                nrv.vkCmdCopyBufferToImage(cb, b, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
            }
            free(blk); continue;
        }
        VkBuffer b; VkDeviceSize o; uint8_t *dst = nr_arena(lsize * nlay, (VkDeviceSize)bpb * 4, &b, &o); if (!dst) return;
        for (uint32_t ly = 0; ly < nlay; ly++) {
            if (linear) {   // rows at the texture's own stride
                uint64_t lo = nvn_tex_level_offset(&t->d, l) + (uint64_t)ly * t->L.layer_size; uint32_t st = t->d.stride ? t->d.stride : (uint32_t)pitch;
                for (uint32_t r = 0; r < by * z; r++) memcpy(dst + ly * lsize + r * pitch, t->mem + lo + (uint64_t)r * st, pitch);
            } else if (nvn_deswizzle(&t->d, l, ly, t->mem, dst + ly * lsize, pitch)) { NRED_ONCE(22, "texture format %#x not laid out linearly (deswizzle)", t->d.format); return; }
        }
        VkBufferImageCopy rg = { .bufferOffset = o, .bufferRowLength = bx * bw, .bufferImageHeight = by * bh, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, nlay }, .imageExtent = { w, h, z } };
        nrv.vkCmdCopyBufferToImage(cb, b, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    }
}

// ---------- Views ----------
// the usages a view in format fmt has (nr_view_get makes it so; nr_rp.c's imageless framebuffers must state the same): the image's, or for a reinterpreting
// view only what its own format supports (0 there: the image's)
static VkImageUsageFlags view_usage_own(const nr_img *x, VkFormat fmt) {
    VkFormatFeatureFlags ff = fmt_feat(fmt); VkImageUsageFlags u = 0;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && x->samples == 1) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    return u & x->usage;   // (never more than the image has: VUID-VkImageViewCreateInfo-pNext-02662)
}
VkImageUsageFlags nr_view_usage(const nr_img *x, VkFormat fmt) {
    if (x->fixed && fmt != x->fmt && fmt != x->twin) fmt = x->fmt;   // (as nr_view_get: such a view is made in the image's own format)
    VkImageUsageFlags u = fmt != x->fmt ? view_usage_own(x, fmt) : 0;
    return u ? u : x->usage;
}
VkImageView nr_view_get(nr_img *x, VkImageViewType vt, VkFormat fmt, uint32_t lvl, uint32_t nlvl, uint32_t lay, uint32_t nlay, const uint8_t swz[4], VkImageAspectFlags aspect) {
    if (!x || !x->img) return VK_NULL_HANDLE;
    if (lvl >= x->levels) lvl = x->levels - 1; if (!nlvl || lvl + nlvl > x->levels) nlvl = x->levels - lvl;
    uint32_t L = x->is3d ? 1 : x->layers; if (lay >= L) lay = 0; if (!nlay || lay + nlay > L) nlay = L - lay;
    if ((vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && (!x->cube_ok || nlay < 6)) vt = nlay > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE) nlay = 6; if (vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) nlay -= nlay % 6;
    if (vt == VK_IMAGE_VIEW_TYPE_2D && nlay > 1) nlay = 1;
    if (x->is3d && vt != VK_IMAGE_VIEW_TYPE_3D) vt = VK_IMAGE_VIEW_TYPE_3D;
    if (!x->is3d && vt == VK_IMAGE_VIEW_TYPE_3D) vt = nlay > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (x->samples > 1 && vt != VK_IMAGE_VIEW_TYPE_2D && vt != VK_IMAGE_VIEW_TYPE_2D_ARRAY) vt = VK_IMAGE_VIEW_TYPE_2D;
    if (!fmt || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) fmt = x->fmt;
    if (x->fixed && fmt != x->fmt && fmt != x->twin) { NRED_ONCE(133, "a view in format %d of an image whose formats are fixed to %d / %d: its own format used (DM_NR_NO_FMT_LIST=1 to compare)", fmt, x->fmt, x->twin); fmt = x->fmt; }
    if (!aspect) aspect = x->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    aspect &= x->aspect;
    uint32_t key[6] = { (uint32_t)vt | lvl << 8 | nlvl << 16, lay | nlay << 16, (uint32_t)fmt, swz ? (uint32_t)swz[0] | swz[1] << 8 | swz[2] << 16 | (uint32_t)swz[3] << 24 : 0x05040302u, aspect, 0 };
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < x->nviews; i++) if (!memcmp(x->views[i].key, key, sizeof key)) { VkImageView v = x->views[i].v; pthread_mutex_unlock(&g_tmu); return v; }
    static const VkComponentSwizzle SW[6] = { VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A };
    VkImageViewCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = x->img, .viewType = vt, .format = fmt,
        .subresourceRange = { aspect, lvl, nlvl, lay, nlay } };
    if (swz) { ci.components.r = SW[swz[0] < 6 ? swz[0] : 2]; ci.components.g = SW[swz[1] < 6 ? swz[1] : 3]; ci.components.b = SW[swz[2] < 6 ? swz[2] : 4]; ci.components.a = SW[swz[3] < 6 ? swz[3] : 5]; }
    VkImageViewUsageCreateInfo vu = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    if (fmt != x->fmt && (vu.usage = view_usage_own(x, fmt))) ci.pNext = &vu;   // a reinterpreting view gets only the usages its own format supports
    VkImageView v = VK_NULL_HANDLE; VkResult r = nrv.vkCreateImageView(N.dev, &ci, NULL, &v);
    if (r) { NRED_ONCE(23, "image view (type %d, format %d on an image of format %d) not made (%d)", vt, fmt, x->fmt, r); v = VK_NULL_HANDLE; }
    x->views = realloc(x->views, (x->nviews + 1) * sizeof *x->views); memcpy(x->views[x->nviews].key, key, sizeof key); x->views[x->nviews].v = v; x->nviews++;
    pthread_mutex_unlock(&g_tmu);
    return v;
}

// ---------- Registrations ----------
typedef struct { int ok, has_v; tex_t t; view_t v; } treg_t;
static treg_t *g_treg; static int g_ntreg;
typedef struct { int ok; samp_par p; VkSampler s, sn; } sreg_t;
static sreg_t *g_sreg; static int g_nsreg;
void nr_reg_tex(int id, const tex_t *t, const view_t *v) {
    nr_init();
    if (id < 0 || id > (1 << 20)) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_ntreg) { int n = id + 1024; g_treg = realloc(g_treg, n * sizeof *g_treg); memset(g_treg + g_ntreg, 0, (n - g_ntreg) * sizeof *g_treg); g_ntreg = n; }
    treg_t *e = &g_treg[id]; e->ok = t != NULL; if (t) e->t = *t; e->has_v = v != NULL; if (v) e->v = *v;
    pthread_mutex_unlock(&g_tmu);
}
int nr_treg(int id, tex_t *t, view_t *v, int *has_v) {
    int ok = 0; pthread_mutex_lock(&g_tmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok && (!N.tex_pool_n || id < N.tex_pool_n)) { *t = g_treg[id].t; *v = g_treg[id].v; *has_v = g_treg[id].has_v; ok = 1; }
    pthread_mutex_unlock(&g_tmu); return ok;
}
void nr_reg_samp(int id, const samp_par *p) {
    nr_init();
    if (id < 0 || id > (1 << 12)) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_nsreg) { int n = id + 256; g_sreg = realloc(g_sreg, n * sizeof *g_sreg); memset(g_sreg + g_nsreg, 0, (n - g_nsreg) * sizeof *g_sreg); g_nsreg = n; }
    sreg_t *e = &g_sreg[id];
    if (!e->ok || memcmp(&e->p, p, sizeof *p)) { e->p = *p; e->ok = 1; e->s = e->sn = VK_NULL_HANDLE; }   // (the old Vulkan samplers are kept: a pending draw may hold them)
    pthread_mutex_unlock(&g_tmu);
}
static VkSamplerAddressMode wrapm(int w) {
    switch (w) { case 0: case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 2: case 3: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                 case 4: case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}
static VkSampler samp_make(const samp_par *p, int nearest) {
    VkSamplerCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.magFilter = p->magf && !nearest ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.minFilter = (p->minf == 1 || p->minf == 3 || p->minf == 5) && !nearest ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = p->minf >= 4 && !nearest ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrapm(p->ws); ci.addressModeV = wrapm(p->wt); ci.addressModeW = wrapm(p->wr);
    ci.minLod = p->lod_min < 0 ? 0 : p->lod_min; ci.maxLod = p->minf <= 1 ? 0.25f : p->lod_max; ci.mipLodBias = p->lod_bias;   // (no mip filter: the base level only)
    // anisotropic filtering capped at 8x (DM_VK_MAX_ANISO, as the older engine): past 8x the texture units fetch far more at glancing angles for little to see
    { static float cap = -1; if (cap < 0) { const char *e = getenv("DM_VK_MAX_ANISO"); cap = e ? (float)atof(e) : 8.0f; if (cap < 1) cap = 1; }
      float want = p->aniso > cap ? cap : p->aniso;
      if (want > 1 && N.aniso && !nearest) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = want > N.props.limits.maxSamplerAnisotropy ? N.props.limits.maxSamplerAnisotropy : want; } }
    if (p->cmp_mode) { ci.compareEnable = VK_TRUE; ci.compareOp = (VkCompareOp)(p->cmp_func - 1); }
    VkSamplerReductionModeCreateInfo rd = { .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .reductionMode = p->reduction == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX };
    VkSamplerCustomBorderColorCreateInfoEXT bc = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT, .format = VK_FORMAT_UNDEFINED };
    const void **tail = &ci.pNext;
    if (p->reduction == 1 || p->reduction == 2) { *tail = &rd; tail = &rd.pNext; }
    int std = (p->border[0] == 0 && p->border[1] == 0 && p->border[2] == 0 && (p->border[3] == 0 || p->border[3] == 1)) || (p->border[0] == 1 && p->border[1] == 1 && p->border[2] == 1 && p->border[3] == 1);
    if (N.custom_border && !std) { memcpy(bc.customBorderColor.float32, p->border, 16); ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; *tail = &bc; }
    else ci.borderColor = p->border[3] > 0.5f ? (p->border[0] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK) : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VkSampler s = VK_NULL_HANDLE; if (nrv.vkCreateSampler(N.dev, &ci, NULL, &s)) NRED_ONCE(24, "vkCreateSampler failed");
    return s;
}
VkSampler nr_samp(int id, int nearest) {
    VkSampler s = VK_NULL_HANDLE; pthread_mutex_lock(&g_tmu);
    if (id >= 0 && id < g_nsreg && g_sreg[id].ok) { sreg_t *e = &g_sreg[id]; VkSampler *p = nearest ? &e->sn : &e->s; if (!*p) *p = samp_make(&e->p, nearest); s = *p; }
    pthread_mutex_unlock(&g_tmu); return s;
}

// ---------- Dummies: an unbound slot reads 0, as on the Switch ----------
static nr_img *g_dummy[6][3], *g_dummy_d[4];   // [view kind][class]: 2D, 2D array, cube, cube array, 3D, 2D multisample; float / uint / sint; depth: 2D .. cube array
static VkSampler g_dsamp; static VkBufferView g_dtbuf[3];
static int vkind(const spv_res *r) { if (r->ms) return 5; switch (r->dim) { case SPV_DIM_3D: return 4; case SPV_DIM_CUBE: return r->arrayed ? 3 : 2; default: return r->arrayed ? 1 : 0; } }
static const VkImageViewType VT[6] = { VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_2D };
static nr_img *dummy_make(int kind, VkFormat f) {
    nr_img *x = calloc(1, sizeof *x); x->fmt = f; x->aspect = fmt_aspect(f); x->w = x->h = 1; x->depth = kind == 4 ? 1 : 1; x->levels = 1;
    x->layers = kind == 2 || kind == 3 ? 6 : 1; x->is3d = kind == 4; x->samples = kind == 5 ? 4 : 1; x->cube_ok = kind == 2 || kind == 3; x->gpu = x->uploaded = 1;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = x->cube_ok ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, .imageType = x->is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = f, .extent = { 1, 1, 1 }, .mipLevels = 1, .arrayLayers = x->layers, .samples = (VkSampleCountFlagBits)x->samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (x->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? (x->samples > 1 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_STORAGE_BIT) : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) };
    x->cflags = ci.flags;
    if (nrv.vkCreateImage(N.dev, &ci, NULL, &x->img)) { free(x); return NULL; }
    VkMemoryRequirements mr; nrv.vkGetImageMemoryRequirements(N.dev, x->img, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    nrv.vkAllocateMemory(N.dev, &ai, NULL, &x->dmem); nrv.vkBindImageMemory(N.dev, x->img, x->dmem, 0);
    VkCommandBuffer cb = nr_once_begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img, .subresourceRange = { x->aspect, 0, 1, 0, x->layers } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkImageSubresourceRange all = { x->aspect, 0, 1, 0, x->layers };
    if (x->aspect == VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue c = {{0}}; nrv.vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    else { VkClearDepthStencilValue c = { 0, 0 }; nrv.vkCmdClearDepthStencilImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    nr_once_end(cb);
    return x;
}
void nr_tex_setup(void) {
    static const VkFormat C[3] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT };
    for (int k = 0; k < 6; k++) for (int c = 0; c < 3; c++) g_dummy[k][c] = dummy_make(k, k == 5 && c ? VK_FORMAT_R32_UINT + (c == 2) : C[c]);
    for (int k = 0; k < 4; k++) g_dummy_d[k] = dummy_make(k, VK_FORMAT_D32_SFLOAT);
    samp_par p; memset(&p, 0, sizeof p); p.lod_max = 1000; g_dsamp = samp_make(&p, 1);
    static const VkFormat T[3] = { VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT };
    for (int c = 0; c < 3; c++) { VkBufferViewCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = N.zero_buf, .format = T[c], .offset = 0, .range = 4096 }; nrv.vkCreateBufferView(N.dev, &ci, NULL, &g_dtbuf[c]); }
}
VkSampler nr_dummy_samp(void) { return g_dsamp; }
VkImageView nr_dummy_view(const spv_res *r, int storage) {
    int k = vkind(r); nr_img *x = r->depth && !storage && k <= 3 ? g_dummy_d[k] : g_dummy[k][r->sclass < 3 ? r->sclass : 0];
    if (!x) return VK_NULL_HANDLE;
    return nr_view_get(x, VT[k], x->fmt, 0, 1, 0, x->layers, NULL, 0);
}

// a shader binding's view of registered texture tid: the shader's view kind, the registration's format / levels / layers / swizzle, the format's own swizzle
VkImageView nr_tex_view(int tid, const spv_res *r, int storage, VkSampler *smp, int sid) {
    tex_t t; view_t v; int hv = 0;
    if (smp) *smp = VK_NULL_HANDLE;
    if (!tid || !nr_treg(tid, &t, &v, &hv)) return VK_NULL_HANDLE;
    nr_img *x = nr_img_for(&t); if (!x || !x->img) return VK_NULL_HANDLE;
    nr_img_ready(x, &t);
    if (storage && !(x->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { NRED_ONCE(134, "a storage image over a texture made without the image flag (format %d): not bound", x->fmt); return VK_NULL_HANDLE; }
    if (storage) { nr_img_gpu_write(x); nr_img_overwritten(x); } else nr_img_read(x);   // (store bookkeeping, nr_exec.c)
    int fmt_n = hv && v.set_format ? v.format : t.d.format;
    uint8_t fsw[4]; VkFormat f = nr_vkfmt(fmt_n, fsw);
    if (!fmt_class_same(x->fmt, f)) f = x->fmt;
    uint32_t lvl = hv && v.set_levels ? v.base_level : 0, nl = hv && v.set_levels ? v.nlevels : 0;
    uint32_t L = x->is3d ? 1 : x->layers, lay = hv && v.set_layers ? v.min_layer : 0, nlay = hv && v.set_layers && v.nlayers ? v.nlayers : L - (lay < L ? lay : 0);
    if (lvl >= x->levels || lay >= L) return VK_NULL_HANDLE;
    int k = vkind(r);
    if ((k == 4) != (x->is3d != 0)) { NRED_ONCE(26, "a shader's texture dimension (3D or not) differs from texture ID %d's: reads 0", tid); return VK_NULL_HANDLE; }
    if ((k == 5) != (x->samples > 1)) { NRED_ONCE(27, "a shader's multisampling differs from texture ID %d's: reads 0", tid); return VK_NULL_HANDLE; }
    if (k == 0 || k == 5) nlay = 1;
    if (k == 2 || k == 3) {   // a cube view's layer count may be in cubes (Shield registers its environment cubes as 1 layer of a 6-face texture)
        if (nlay < 6 && L - lay >= 6) { uint32_t nc = nlay ? nlay : 1; nlay = nc * 6 <= L - lay ? nc * 6 : (L - lay) / 6 * 6; }
        if (!x->cube_ok || nlay < 6) { NRED_ONCE(28, "a shader reads a cube, texture ID %d has %u layers: reads 0", tid, nlay); return VK_NULL_HANDLE; }
        nlay = k == 2 ? 6 : nlay / 6 * 6;
    }
    // swizzle: the view's (or the texture's) on top of the format's own
    uint8_t user[4] = { 2, 3, 4, 5 };
    if (hv && v.set_swizzle) memcpy(user, v.swz, 4);
    else if (t.set_swz) for (int i = 0; i < 4; i++) user[i] = (uint8_t)(t.swz >> (3 * i) & 7);
    uint8_t sw[4]; for (int i = 0; i < 4; i++) { uint8_t u = user[i] > 5 ? (uint8_t)(2 + i) : user[i]; sw[i] = u >= 2 && u <= 5 ? fsw[u - 2] : u; }
    VkImageAspectFlags asp = 0;
    if (x->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
        asp = hv && v.set_dsmode && v.dsmode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL && (x->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_STENCIL_BIT
            : (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    if (storage) for (int i = 0; i < 4; i++) sw[i] = (uint8_t)(2 + i);   // (storage views take no swizzle)
    VkImageView view = nr_view_get(x, VT[vkind(r)], f, lvl, nl, lay, nlay, sw, asp);
    if (smp && !storage) *smp = nr_samp(sid, nr_fmt_is_int(f) || (asp & VK_IMAGE_ASPECT_STENCIL_BIT));
    return view;
}
VkBufferView nr_tex_bview(int tid, int sclass) {
    tex_t t; view_t v; int hv = 0;
    if (tid && nr_treg(tid, &t, &v, &hv)) { nr_img *x = nr_img_for(&t); if (x && x->bview) return x->bview; }
    return g_dtbuf[sclass < 3 ? sclass : 0];
}
