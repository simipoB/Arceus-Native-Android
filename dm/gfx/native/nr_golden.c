// Native renderer, for the PC golden player (dm/gfx/golden/golden_play.c): the presented picture as a PNG, and images filled with their recorded content
#include "nr.h"
#include "golden_fmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void png_chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n) {
    uint8_t h[8]; be32(h, n); memcpy(h + 4, type, 4); fwrite(h, 1, 8, f); if (n) fwrite(d, 1, n, f);
    uLong c = crc32(0, (const Bytef *)type, 4); if (n) c = crc32(c, d, n); uint8_t cb[4]; be32(cb, (uint32_t)c); fwrite(cb, 1, 4, f);
}
static int png_write(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    size_t raw = (size_t)h * (1 + 4 * (size_t)w); uint8_t *r = malloc(raw); if (!r) return 0;
    for (uint32_t y = 0; y < h; y++) { r[y * (1 + 4 * (size_t)w)] = 0; memcpy(r + y * (1 + 4 * (size_t)w) + 1, rgba + (size_t)y * w * 4, 4 * (size_t)w); }
    uLongf zn = compressBound((uLong)raw); uint8_t *z = malloc(zn); if (!z || compress2(z, &zn, r, (uLong)raw, 6) != Z_OK) { free(r); free(z); return 0; }
    FILE *f = fopen(path, "wb"); if (!f) { free(r); free(z); return 0; }
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 }; fwrite(sig, 1, 8, f);
    uint8_t ih[13]; be32(ih, w); be32(ih + 4, h); ih[8] = 8; ih[9] = 6; ih[10] = ih[11] = ih[12] = 0; png_chunk(f, "IHDR", ih, 13);
    png_chunk(f, "IDAT", z, (uint32_t)zn); png_chunk(f, "IEND", NULL, 0);
    free(r); free(z); return fclose(f) == 0;
}
// the texture as the window would show it: blitted into RGBA8 (sRGB kept as stored), cropped, read back
void nr_debug_img_stats(void);
int nr_golden_shot(const tex_t *t, const int crop[4], const char *path) {
    nr_finish(); nr_debug_img_stats();
    nr_img *x = nr_img_for(t); if (!x || !x->img || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return 0;
    nr_img_read(x);
    NLOG("golden: shot of %p (%ux%u, format %d, gpu %d)", (const void *)x->mem, x->w, x->h, x->fmt, x->gpu);
    int32_t cx = 0, cy = 0; uint32_t w = x->w, h = x->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; w = (uint32_t)crop[2]; h = (uint32_t)crop[3]; }
    if (x->scaled && !(crop && crop[2] > 0 && crop[3] > 0)) { w = x->lw; h = x->lh; }   // (resolution scale: the picture at the game's size, the image stretched over it)
    int32_t sx0 = cx, sy0 = cy, sx1 = cx + (int32_t)w, sy1 = cy + (int32_t)h; if (x->scaled) { float fx = nr_img_sx(x), fy = nr_img_sy(x); sx0 = (int32_t)(sx0 * fx + 0.5f); sy0 = (int32_t)(sy0 * fy + 0.5f); sx1 = (int32_t)(sx1 * fx + 0.5f); sy1 = (int32_t)(sy1 * fy + 0.5f); }
    int srgb = x->fmt == VK_FORMAT_R8G8B8A8_SRGB || x->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    VkFormat of = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = of, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImage oi; if (nrv.vkCreateImage(N.dev, &ci, NULL, &oi)) return 0;
    VkMemoryRequirements mr; nrv.vkGetImageMemoryRequirements(N.dev, oi, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory om; nrv.vkAllocateMemory(N.dev, &ai, NULL, &om); nrv.vkBindImageMemory(N.dev, oi, om, 0);
    void *map; VkBuffer rb = nr_buf_make((VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &map, NULL);
    VkCommandBuffer cb = nr_once_begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = oi, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { sx0, sy0, 0 }, { sx1, sy1, 1 } }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } } };
    nrv.vkCmdBlitImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, oi, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, x->scaled ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    nr_barrier_all(cb);
    VkBufferImageCopy rg = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    nrv.vkCmdCopyImageToBuffer(cb, oi, VK_IMAGE_LAYOUT_GENERAL, rb, 1, &rg);
    nr_once_end(cb);
    uint8_t *px = malloc((size_t)w * h * 4); memcpy(px, map, (size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) px[4 * i + 3] = 255;   // (the window shows it opaque)
    if (N.origin_ll) for (uint32_t y = 0; y < h / 2; y++) { uint8_t *a = px + (size_t)y * w * 4, *b = px + (size_t)(h - 1 - y) * w * 4;   // (GL's lower-left origin: row 0 is the bottom)
        for (size_t i = 0; i < (size_t)w * 4; i++) { uint8_t t = a[i]; a[i] = b[i]; b[i] = t; } }
    int ok = png_write(path, px, w, h); free(px);
    nrv.vkDestroyBuffer(N.dev, rb, NULL); nrv.vkDestroyImage(N.dev, oi, NULL); nrv.vkFreeMemory(N.dev, om, NULL);
    return ok;
}
// an image's content from the frames before the recorded one (render targets, copies), level by level (golden_fmt.h golden_texi)
int nr_golden_tex_fill(const golden_texi *h, const uint8_t *data, size_t n) {
    nr_img *x = nr_img_for(&h->t);
    { const char *nf = getenv("DM_NR_NOFILL"); if (nf && x && (!strcmp(nf, "all") || strtoull(nf, NULL, 16) == (uint64_t)(uintptr_t)x->mem)) { NLOG("golden: %p not filled (DM_NR_NOFILL)", (const void *)x->mem); return 1; } }   // (debug: what the replay itself draws there)
    if (!x || !x->img) { NLOG("[RED] golden: no image for texture ser=%llu (format %#x)", (unsigned long long)h->t.serial, h->nvnfmt); return 0; }
    if (x->drop) nr_img_undrop(x);   // (DM_NR_TEX_LOD: filled whole)
    nr_img *xs = NULL; if (x->scaled) { xs = x; x = nr_img_twin(x); if (!x) return 0; }   // (resolution scale: filled at the recorded size, then blitted into the scaled image)
    int depth = (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0, stencil = (x->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    uint32_t nlay = x->is3d ? 1 : x->layers;
    if (x->w != h->w || x->h != h->h || x->levels != h->levels || (x->is3d ? x->depth != h->d : nlay != h->layers) || (h->kind == 0) != (!depth && !stencil)) {
        NLOG("[RED] golden: texture ser=%llu is %ux%ux%u, %u levels here, %ux%ux%u, %u levels recorded: not filled", (unsigned long long)h->t.serial, x->w, x->h, x->is3d ? x->depth : nlay, x->levels, h->w, h->h, h->is3d ? h->d : h->layers, h->levels);
        return 0; }
    if (h->kind == 0 && (int)x->fmt != h->vkfmt) NLOG("golden: texture ser=%llu recorded as format %d, here %d: filled as recorded", (unsigned long long)h->t.serial, h->vkfmt, x->fmt);
    uint32_t db = x->fmt == VK_FORMAT_D16_UNORM || x->fmt == VK_FORMAT_D16_UNORM_S8_UINT ? 2 : 4;
    VkBufferImageCopy rg[48]; uint32_t nr = 0; VkDeviceSize off = 0; size_t in = 0;
    for (uint32_t l = 0; l < x->levels && l < 16; l++) {
        uint32_t w = x->w >> l, hh = x->h >> l, z = x->is3d ? x->depth >> l : nlay; if (!w) w = 1; if (!hh) hh = 1; if (!z) z = 1;
        VkDeviceSize px = (VkDeviceSize)w * hh * z;
        VkImageSubresourceLayers sub = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, x->is3d ? 1 : z }; VkExtent3D ext = { w, hh, x->is3d ? z : 1 };
        if (h->kind == 0) { rg[nr++] = (VkBufferImageCopy){ off, 0, 0, sub, { 0, 0, 0 }, ext }; off += px * h->bpe; in += px * h->bpe; continue; }
        if (h->kind == 1) { if (depth) { sub.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; rg[nr++] = (VkBufferImageCopy){ off, 0, 0, sub, { 0, 0, 0 }, ext }; off = (off + px * db + 3) & ~(VkDeviceSize)3; } in += px * 4; }
        if (h->has_stencil) { if (stencil) { sub.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; rg[nr++] = (VkBufferImageCopy){ off, 0, 0, sub, { 0, 0, 0 }, ext }; off = (off + px + 3) & ~(VkDeviceSize)3; } in += px; }
    }
    if (in > n) { NLOG("[RED] golden: texture ser=%llu: %zu bytes recorded, %zu needed", (unsigned long long)h->t.serial, n, in); return 0; }
    void *m; VkDeviceMemory mem; VkBuffer b = nr_buf_make(off ? off : 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, &mem);
    if (h->kind == 0) memcpy(m, data, in);
    else { const uint8_t *s = data; uint32_t r = 0;
        for (uint32_t l = 0; l < x->levels && l < 16; l++) {
            uint32_t w = x->w >> l, hh = x->h >> l, z = x->is3d ? x->depth >> l : nlay; if (!w) w = 1; if (!hh) hh = 1; if (!z) z = 1; size_t px = (size_t)w * hh * z;
            if (h->kind == 1) { if (depth) { uint8_t *d = (uint8_t *)m + rg[r++].bufferOffset;
                    for (size_t i = 0; i < px; i++) { float f; memcpy(&f, s + 4 * i, 4); if (f < 0) f = 0; if (f > 1 && x->fmt != VK_FORMAT_D32_SFLOAT && x->fmt != VK_FORMAT_D32_SFLOAT_S8_UINT) f = 1;
                        if (db == 2) { uint16_t u = (uint16_t)(f * 65535.0f + 0.5f); memcpy(d + 2 * i, &u, 2); }
                        else if (x->fmt == VK_FORMAT_D32_SFLOAT || x->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) memcpy(d + 4 * i, &f, 4);
                        else { uint32_t u = (uint32_t)(f * 16777215.0f + 0.5f); memcpy(d + 4 * i, &u, 4); } } }
                s += px * 4; }
            if (h->has_stencil) { if (stencil) memcpy((uint8_t *)m + rg[r++].bufferOffset, s, px); s += px; } } }
    VkCommandBuffer cb = nr_once_begin(); nrv.vkCmdCopyBufferToImage(cb, b, x->img, VK_IMAGE_LAYOUT_GENERAL, nr, rg);
    if (xs) for (uint32_t l = 0; l < xs->levels; l++) nr_img_twin_sync(cb, xs, l, 0);
    nr_once_end(cb); if (xs) nr_img_gpu_write(xs);
    nrv.vkDestroyBuffer(N.dev, b, NULL); nrv.vkFreeMemory(N.dev, mem, NULL);
    nr_img_gpu_write(x);
    return 1;
}

// DM_NR_IMGSTATS=1 (diagnosis): at the picture, each image the GPU wrote that holds 8 / 16-bit channels: its size, format and per-channel nonzero counts and maxima
void nr_img_each(void (*fn)(nr_img *x, void *u), void *u);
#include "nvn_tex.h"
// raw bytes of level 0 / layer 0, any colour format (block-compressed included): a byte sum and a hash, for comparing uploads
static void img_raw(nr_img *x) {
    if (!x->img || x->samples > 1 || x->is3d) return;
    int dep = !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) && (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);   // (depth: its depth aspect, 4 bytes a texel but D16's 2)
    if (!(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) && !dep) return;
    int bw = 1, bh = 1, bpb = dep ? (x->fmt == VK_FORMAT_D16_UNORM ? 2 : 4) : nvn_fmt_bpb(x->d.format, &bw, &bh); if (!bpb) return;
    VkDeviceSize n = (VkDeviceSize)((x->w + bw - 1) / bw) * ((x->h + bh - 1) / bh) * bpb; void *map; VkDeviceMemory mem; VkBuffer rb = nr_buf_make(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &map, &mem);
    VkCommandBuffer cb = nr_once_begin();
    uint32_t lay = 0; { const char *e = getenv("DM_NR_RAWLAYER"); if (e && (uint32_t)atoi(e) < x->layers) lay = (uint32_t)atoi(e); }   // (diagnosis: that layer of layered images)
    VkBufferImageCopy rg = { .imageSubresource = { dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, lay, 1 }, .imageExtent = { x->w, x->h, 1 } };
    nrv.vkCmdCopyImageToBuffer(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, rb, 1, &rg); nr_once_end(cb);
    uint64_t sum = 0, h = 1469598103934665603ull; const uint8_t *p = map; for (VkDeviceSize i = 0; i < n; i++) { sum += p[i]; h = (h ^ p[i]) * 1099511628211ull; }
    NLOG("raw %p %ux%u nvn %#x layers %u levels %u: sum %llu hash %016llx", (const void *)x->mem, x->w, x->h, x->d.format, x->layers, x->levels, (unsigned long long)sum, (unsigned long long)h);
    { const char *dd = getenv("DM_NR_RAWDUMP"); if (dd) { char fn[1024]; snprintf(fn, sizeof fn, "%s/%p-%ux%u-%x.raw", dd, (const void *)x->mem, x->w, x->h, x->d.format); FILE *f = fopen(fn, "wb"); if (f) { fwrite(map, 1, (size_t)n, f); fclose(f); } } }   // (diagnosis: the bytes themselves)
    nrv.vkDestroyBuffer(N.dev, rb, NULL); nrv.vkFreeMemory(N.dev, mem, NULL);
}

static void img_stats(nr_img *x, void *u) {
    (void)u; if (getenv("DM_NR_RAW")) { img_raw(x); return; }
    if (getenv("DM_NR_IMGLIST")) NLOG("img %p %ux%ux%u L%u lv%u fmt %d gpu %d up %d", (const void *)x->mem, x->w, x->h, x->depth, x->layers, x->levels, x->fmt, x->gpu, x->uploaded);
    if (!x->img || x->samples > 1 || x->is3d) return;
    int dep = (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    int bpe = x->fmt == VK_FORMAT_R16G16B16A16_UINT || x->fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : x->fmt == VK_FORMAT_R8G8B8A8_UNORM || x->fmt == VK_FORMAT_R8G8B8A8_SRGB || x->fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || dep ? 4 : 0;
    if (!bpe) return;
    VkDeviceSize n = (VkDeviceSize)x->w * x->h * bpe; void *map; VkDeviceMemory mem;
    VkBuffer rb = nr_buf_make(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &map, &mem);
    VkCommandBuffer cb = nr_once_begin();
    VkBufferImageCopy rg = { .imageSubresource = { dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { x->w, x->h, 1 } };
    nrv.vkCmdCopyImageToBuffer(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, rb, 1, &rg); nr_once_end(cb);
    uint64_t nz[4] = {0}, sum[4] = {0}; uint32_t mx[4] = {0}; const uint8_t *p = map;
    for (VkDeviceSize i = 0; i < (VkDeviceSize)x->w * x->h; i++) for (int c = 0; c < 4; c++) {
        uint32_t v = dep ? (c ? 0 : (((const uint32_t *)p)[i] >> 8)) : bpe == 8 ? ((const uint16_t *)p)[i * 4 + c] : x->fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ? (c < 3 ? (((const uint32_t *)p)[i] >> (c == 0 ? 0 : c == 1 ? 11 : 22)) & (c == 2 ? 0x3ff : 0x7ff) : 0) : p[i * 4 + c];
        if (v) { nz[c]++; sum[c] += v; if (v > mx[c]) mx[c] = v; } }
    NLOG("image %p %ux%u fmt %d: nonzero %llu %llu %llu %llu, max %u %u %u %u, sum %llu %llu %llu %llu", (const void *)x->mem, x->w, x->h, x->fmt, (unsigned long long)nz[0], (unsigned long long)nz[1], (unsigned long long)nz[2], (unsigned long long)nz[3], mx[0], mx[1], mx[2], mx[3], (unsigned long long)sum[0], (unsigned long long)sum[1], (unsigned long long)sum[2], (unsigned long long)sum[3]);
    nrv.vkDestroyBuffer(N.dev, rb, NULL); nrv.vkFreeMemory(N.dev, mem, NULL);
}
void nr_debug_img_stats(void) { if (getenv("DM_NR_IMGSTATS")) nr_img_each(img_stats, NULL); }

// golden_play DM_GOLDEN_REPEAT: a present between repeated frames, as nr_present marks it (the shown texture read; the next frame's passes numbered from 0)
void nr_present_count_add(void);
void nr_mm_frame(void) __attribute__((weak));   // (nr_mm.c, DM_NR_MM: the frame boundary in its file)
void nr_golden_frame_mark(const tex_t *t) { if (nr_mm_frame) nr_mm_frame(); nr_img *x = nr_img_for(t); if (x) nr_img_read(x); nr_exec_frame_end(); nr_mw_frame(x, NULL); nr_present_count_add(); }   // (a frame presented: gr's shadow_skip counts by it)
