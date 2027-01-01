// Native renderer: images, their views, samplers, and the game's texture / sampler registrations (see nr.h)
#include "../nvn/nvn_dirty.h"
#include "../../host/cpu_roles.h"   // (thread roles by the phone's cores)
#include "vk_quirks.h"   // (Q_*: the older engine's driver rules, decided in nr_quirk.c)
#include "nr.h"
#include <errno.h>
#include "../tex/nvn_fmt_vk.h"
#include "../tex/nvn_deswizzle.h"
#include "../tex/bc_decode.h"
#include "../tex/etc_encode.h"
#include "../tex/tex_cache.h"
#include "../tex/bc_gpu.h"
#include "nvn_tex.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <unistd.h>
#include <sys/mman.h>
#include <math.h>   // (log2f: the mip bias under the resolution scale)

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
static int fmt_linear(VkFormat f) {   // (the format can be sampled with linear filtering: else nearest, VUID-vkCmdDrawIndexed-magFilter-04553; depth / stencil formats on Xclipse and PowerVR. Cached: asked per binding)
    static uint8_t c[256]; if ((unsigned)f >= 256) return !!(fmt_feat(f) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    if (!c[f]) c[f] = (fmt_feat(f) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? 2 : 1; return c[f] == 2; }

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
// ---------- Resolution scale (DM_NR_RES_SCALE=0.25 .. 0.99; 1 or unset: off) ----------
// The game's 3D render targets are made smaller by this factor in each direction; the passes drawing into them get their viewports and scissors scaled, and the
// shaders (translated with Ryujinx's render-scale support: gl_FragCoord divided by RenderScale[0], texelFetch / imageLoad coordinates multiplied by the bound
// texture's scale, textureSize divided by it) read them as if they had the game's size (nr_exec.c fills the scales per draw). Which images: 2D (or 2D
// multisampled) colour or depth targets, of the screen's shape (width / height 1.25 .. 2.6, at least DM_NR_RES_MIN_W pixels wide, default 256), never the
// window's own (display) textures, linear, packaged or CPU-written ones, or block-compressed formats: the 3D passes get cheaper, the HUD keeps the game's size.
// Copies to and from the game's memory go through a twin at the game's size (nr_img_twin); copies between images are scaled by each side's factor.
// DM_NR_RES_SCALE=auto: the scale follows the GPU's time per frame (nr_res_frame): lowered a step while the GPU takes more than the frame's budget, raised again
// once it has room, between DM_NR_RES_MIN (default 0.5) and 1; each change remakes the scaled images at the frame's end (their content blitted over)
static float g_res_cur = -1, g_res_min = 0.5f; static int g_res_auto;
static void res_init(void) {
    if (g_res_cur >= 0) return;
    const char *e = getenv("DM_NR_RES_SCALE"), *m = getenv("DM_NR_RES_MIN");
    if (m) { g_res_min = (float)atof(m); if (g_res_min < 0.25f) g_res_min = 0.25f; if (g_res_min > 1) g_res_min = 1; }
    if (e && !strcmp(e, "auto")) { g_res_auto = 1; const char *st = getenv("DM_NR_RES_START"); float v = st ? (float)atof(st) : 1.0f; if (!(v > 0) || v > 0.99f) v = 1; if (v < g_res_min) v = g_res_min; g_res_cur = v;
        NLOG("resolution scale: automatic, %d %% .. 100 %% by the GPU's time (DM_NR_RES_SCALE=auto), starting at %d %%", (int)(g_res_min * 100 + 0.5f), (int)(g_res_cur * 100 + 0.5f)); return; }
    float v = e ? (float)atof(e) : 1.0f; if (!(v > 0)) v = 1; if (v < 0.25f) v = 0.25f; if (v > 0.99f) v = 1; g_res_cur = v;
    if (v < 1) NLOG("resolution scale: the game's 3D targets drawn at %d %% (DM_NR_RES_SCALE)", (int)(v * 100 + 0.5f));
}
float nr_res_scale(void) { if (g_res_cur < 0) res_init(); return g_res_cur; }
// The menu's 3D render scale (and the Graphics level, the heat / frame-rate guard's steps) under the native renderer: the host hands its scale here
// (hle_resscale.c for Sword / Shield, android_main.c / loader.c for Legends: Arceus) instead of lowering the game's own viewport factor, which only some
// scenes follow (Sword / Shield: modes 1 and 2; the rest, menus and many scenes, stayed at full size: "the 3D render scale does nothing", #315).
// Applied at a frame's end in steps of 5 %; with DM_NR_RES_SCALE=auto it is the highest the automatic scale goes
static uint32_t g_res_host_bits;   // (float bits, through __atomic_*; 0: never set)
void nr_res_host(float s) {
    if (!(s > 0) || s > 1) s = 1; if (s < 0.25f) s = 0.25f;
    uint32_t b; memcpy(&b, &s, 4); uint32_t old = __atomic_exchange_n(&g_res_host_bits, b, __ATOMIC_RELAXED);
    if (old != b) NLOG("resolution scale: %d %% asked by the game's settings", (int)(s * 100 + 0.5f));
}
static float res_host(void) { uint32_t b = __atomic_load_n(&g_res_host_bits, __ATOMIC_RELAXED); float f; memcpy(&f, &b, 4); return b ? f : -1; }
static int g_shadow_half;
// The 3D render scale slider moved while playing (android_main.c, DM_RES_CAP): a percentage is held exactly, so the automatic scale stops (the settings' scale is
//   then applied as it is, at the next frame's end); Auto starts it again from the current scale, under the settings' ceiling. Players found a percentage did
//   nothing while it was only auto's ceiling (12-12: "the graphics slider doesn't work"). Read by nr_res_frame on the render thread
void nr_res_auto(int on) {
    if (g_res_cur < 0) res_init();
    int was = __atomic_exchange_n(&g_res_auto, on ? 1 : 0, __ATOMIC_RELAXED);
    if (!on) g_shadow_half = 0;   // (the automatic scale's first step: a held scale draws the shadows every frame)
    if (was != !!on) NLOG("resolution scale: %s (the 3D render scale slider)", on ? "automatic again" : "held at the slider's percentage, automatic off");
}
// ---------- One target at half the 3D targets' scale (nr_img_half; gr_vk.c DM_GR_HALF: a costly full-screen pass's own target, Legends: Arceus's R8 shadow mask):
//   marked by the draw, made again at the frame's end (res_remake: its content blitted over) and kept so through every later change of scale (res_apply_with).
//   The passes reading it get its scale through the render-scale support, as any scaled target ----------
static _Atomic int g_half_want; static uint64_t g_nhalf;
void nr_img_half(nr_img *x) { if (!x || x->half) return; x->half = 1; g_nhalf++; atomic_store(&g_half_want, 1); }
static float img_f(const nr_img *x, float f) { if (!x->elig) f = 1; if (x->half) { f *= 0.5f; if (f < 0.25f) f = 0.25f; } return f; }
static uint64_t g_ndrop;   // (textures made a level smaller, DM_NR_TEX_LOD: the shaders' per-draw scales are needed for them too)
int nr_res_on(void) { if (g_res_cur < 0) res_init(); return g_res_auto || g_res_cur < 1 || res_host() > 0 || g_ndrop || g_nhalf; }   // (the scale can be other than 1 at some point: the per-draw work is needed)
static int cpu_written(uint64_t serial);
static uint64_t g_nscaled;
static int res_eligible(const tex_t *t, const nr_img *x, VkImageUsageFlags use) {   // (asked of every image, scale or not: a scale set later remakes the eligible ones)
    const nvn_texdesc *d = &t->d;
    if (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_MULTISAMPLE) return 0;
    if (!(use & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) return 0;
    if (d->flags & (NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_VIDEO_DECODE)) return 0;
    if (t->has_layout || cpu_written(t->serial)) return 0;
    int bw = 1, bh = 1; nvn_fmt_bpb(d->format, &bw, &bh); if (bw > 1 || bh > 1) return 0;
    static long minw = -1; if (minw < 0) { const char *e = getenv("DM_NR_RES_MIN_W"); minw = e ? atol(e) : 256; }
    if ((long)x->w < minw || x->h < 64) return 0;
    { const char *sk = getenv("DM_NR_RES_SKIP"); if (sk) { char k[16]; snprintf(k, sizeof k, ",%d,", (int)x->fmt); char b[256]; snprintf(b, sizeof b, ",%s,", sk); if (strstr(b, k)) return 0; } }   // (diagnosis: Vulkan formats left full size, comma-separated)
    float a = (float)x->w / (float)x->h; return a >= 1.25f && a <= 2.6f;
}
#define NR_NOREC ((VkCommandBuffer)(uintptr_t)1)   // (img_make_ex: made only, nothing recorded)
static nr_img *img_make_ex(const tex_t *t, float force, VkCommandBuffer wcb);
// ---------- Lighter textures (DM_NR_TEX_LOD=1; the quality tier sets it on mid / low phones): the game's packaged block-compressed textures of at least DM_NR_TEX_LOD_MIN
// (default 1024) on the long side, with mip levels, are loaded from their second level: a quarter of the memory and of the texture reads; drawn as a scaled image
// (w / lw = 0.5), so the shaders' texture sizes and texel fetches are those of the game's level 0 (the render-scale support). Never render targets, storage or
// CPU-written textures. A copy or clear that touches one makes it whole again first (nr_img_undrop) ----------
int nr_tex_nodrop_mem(const uint8_t *mem);
// The texture budget (DM_NR_TEX_BUDGET=<MB>; android_main.c sets it on phones with little memory): the live images' memory counted (g_img_bytes, nr_img bytes);
//   over the budget, every new packaged texture of 256 or more is loaded from its second level as above (a quarter of its memory), until it is under again
static _Atomic uint64_t g_img_bytes; static uint64_t g_tex_budget = (uint64_t)-1;
static int tex_over_budget(void) {
    if (g_tex_budget == (uint64_t)-1) { const char *e = getenv("DM_NR_TEX_BUDGET"); g_tex_budget = e && atol(e) > 0 ? (uint64_t)atol(e) << 20 : 0;
        if (g_tex_budget) NLOG("textures: budget %llu MB (DM_NR_TEX_BUDGET): over it, new textures from 256 up load from their second level", (unsigned long long)(g_tex_budget >> 20)); }
    if (!g_tex_budget || atomic_load(&g_img_bytes) <= g_tex_budget) return 0;
    static uint64_t said; uint64_t n = ++said; if (n == 1 || n % 500 == 0) NLOG("textures: %llu MB of images, over the %llu MB budget: new textures from their second level (%llu so far)",
        (unsigned long long)(atomic_load(&g_img_bytes) >> 20), (unsigned long long)(g_tex_budget >> 20), (unsigned long long)n);
    return 1;
}
static int tex_lod_drop(const tex_t *t, const nr_img *x, VkImageUsageFlags use) {
    // Arm's own driver before r49 (vk_quirks.h Q_TEX_HALF_UNSAFE) closed the game three frames in with half textures (Mali-G615 MC2 on r44p1: #63 #65 #71 #82), the
    //   same phones ran with full ones (#77, #21) and r49p1 runs half (#53): there the lighter textures are used only when the player chose them, not when the
    //   phone's tiers did (android_main.c marks those: DM_NR_TEX_LOD_AUTO from the quality tier, DM_NR_TEX_BUDGET_AUTO from the memory tier), as the older engine
    //   keeps full textures there unless DM_VK_TEX_QUALITY=half is the player's own.
    // The menu's Textures setting (DM_VK_TEX_QUALITY, the older engine's tex_quality_half) is honoured here too: half = these lighter textures from 512 on the long side
    //   (the older engine's 512x512; DM_NR_TEX_LOD_MIN still wins), the player's own unless DM_VK_TEX_QUALITY_AUTO marks it as the phone profile's or the memory tier's;
    //   full, set by the player or by safe_start.h (level 1, after starts that crashed in the driver), keeps every texture whole: the quality tier's DM_NR_TEX_LOD and
    //   the memory tier's budget (both marked _AUTO) are not used then. A DM_NR_TEX_LOD=1 / DM_NR_TEX_BUDGET of the player's own (env.txt) still is
    static int keep_full = -1, budget_ok = 1;
    static long on = -1, minw; if (on < 0) { const char *e = getenv("DM_NR_TEX_LOD"), *m = getenv("DM_NR_TEX_LOD_MIN"), *tq = getenv("DM_VK_TEX_QUALITY"); on = e && atoi(e) > 0;
        int tq_auto = getenv("DM_VK_TEX_QUALITY_AUTO") != NULL, half = tq && !strcmp(tq, "half"), full = tq && !strcmp(tq, "full") && !tq_auto;
        int mine = on && !getenv("DM_NR_TEX_LOD_AUTO");
        if (full && on && !mine) { on = 0; NLOG("textures: whole (DM_VK_TEX_QUALITY=full%s): the quality tier's lighter ones (DM_NR_TEX_LOD) not used", getenv("DM_SAFE_START_LEVEL") ? ", a safe start" : ""); }
        if (full && getenv("DM_NR_TEX_BUDGET_AUTO")) { budget_ok = 0; NLOG("textures: whole (DM_VK_TEX_QUALITY=full): the memory tier's budget does not load textures from their second level (DM_NR_TEX_BUDGET in env.txt does)"); }
        if (half) { if (!on) NLOG("textures: half (DM_VK_TEX_QUALITY=half, %s)", tq_auto ? "the phone's profile or memory" : "the player's"); on = 1; mine |= !tq_auto; }
        minw = m ? atol(m) : half ? 512 : 1024;
        int unsafe = nr_q(Q_TEX_HALF_UNSAFE);
        nr_qnote(Q_TEX_HALF_UNSAFE, unsafe && !mine, unsafe && mine); keep_full = unsafe && !mine;
        if (keep_full && on) { on = 0; NLOG("textures: whole, not the phone profile's lighter ones (DM_NR_TEX_LOD): Arm's driver r%dp%d closed the game with half textures (Mali-G615 MC2, #82); DM_NR_TEX_LOD=1 in env.txt uses them anyway", nr_arm_rel(), nr_arm_p()); }
        if (keep_full && getenv("DM_NR_TEX_BUDGET_AUTO")) { budget_ok = 0; NLOG("textures: the memory tier's budget does not load textures from their second level here (Arm's driver r%dp%d, #82); DM_NR_TEX_BUDGET in env.txt does", nr_arm_rel(), nr_arm_p()); }
        if (on) NLOG("textures: the game's large textures loaded from their second level (DM_NR_TEX_LOD, at least %ld on the long side)", minw); }
    long mw = on ? minw : 0;
    if (budget_ok && (x->w >= 256 || x->h >= 256) && tex_over_budget()) mw = mw && mw < 256 ? mw : 256;   // (over the budget: from 256 up, on or off)
    if (!mw) return 0;
    { static int dbg = -1; if (dbg < 0) dbg = getenv("DM_NR_TEX_LOD_WHY") != NULL; int bw_ = 1, bh_ = 1; nvn_fmt_bpb(t->d.format, &bw_, &bh_);
      if (dbg && (x->w >= 512 || x->h >= 512)) NLOG("textures: lod? %ux%u fmt %#x levels %u layout %d target %d use %#x flags %#x block %dx%d cpu %d", x->w, x->h, t->d.format, x->levels, t->has_layout, t->d.target, use, t->d.flags, bw_, bh_, cpu_written(t->serial)); }
    if (!t->has_layout || x->levels < 2 || x->samples > 1 || x->is3d) return 0;
    if (t->d.target != NVN_TEXTURE_TARGET_2D && t->d.target != NVN_TEXTURE_TARGET_2D_ARRAY) return 0;
    if (use & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) return 0;
    if (t->d.flags & (NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_LINEAR)) return 0;   // (the image flag: set on every packaged texture; storage use is left out by the usage above)
    int bw = 1, bh = 1; nvn_fmt_bpb(t->d.format, &bw, &bh); if (bw < 4 || bh < 4) return 0;   // (block-compressed: the game's material textures)
    if ((long)(x->w > x->h ? x->w : x->h) < mw) return 0;
    if (cpu_written(t->serial)) return 0;
    if (nr_tex_nodrop_mem(t->mem)) return 0;   // (made whole once already: a copy touches it)
    return 1;
}
static nr_img *img_make(const tex_t *t, VkCommandBuffer wcb) { return img_make_ex(t, -1, wcb); }
static nr_img *img_make_ex(const tex_t *t, float force, VkCommandBuffer wcb) {   // force: -1 as the rules say; else that scale (an eligible image remade, or a twin at 1). wcb: the upload-ahead worker's command buffer for its first layout and clear; NULL: the current submission's
    const nvn_texdesc *d = &t->d; nr_img *x = calloc(1, sizeof *x); nr_img_touch(x);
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
    x->lw = x->w; x->lh = x->h;
    if (force < 0) x->elig = (uint8_t)res_eligible(t, x, use);
    if (force < 0 ? x->elig && nr_res_scale() < 1 : force < 1) { float f = force < 0 ? nr_res_scale() : force;
        x->w = (uint32_t)(x->lw * f + 0.5f); x->h = (uint32_t)(x->lh * f + 0.5f); if (!x->w) x->w = 1; if (!x->h) x->h = 1; x->scaled = 1;
        uint32_t m = x->w > x->h ? x->w : x->h, ml = 1; while (m >>= 1) ml++; if (x->levels > ml) x->levels = ml;
        if (g_nscaled++ < 24) NLOG("resolution scale: %ux%u target (format %d, %u levels) made %ux%u", x->lw, x->lh, x->fmt, x->levels, x->w, x->h); }
    if (force < 0 && !x->scaled && tex_lod_drop(t, x, use)) { x->w = x->lw >> 1; x->h = x->lh >> 1; if (!x->w) x->w = 1; if (!x->h) x->h = 1; x->levels--; x->drop = 1; x->scaled = 1;
        if (__atomic_add_fetch(&g_ndrop, 1, __ATOMIC_RELAXED) <= 4) NLOG("textures: %ux%u (format %d, %u levels) loaded from its second level, %ux%u (DM_NR_TEX_LOD)", x->lw, x->lh, x->fmt, x->levels + 1, x->w, x->h); }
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
    // Mali (vk_quirks.h Q_ARM_FORMATS: Arm's vendor ID; DM_VK_ARM_FORMATS set: any GPU) keeps AFBC only on images that are not mutable (Bifrost) or list their view
    //   formats (Valhall): there every colour image that is not block-compressed gets what render targets get, as the older engine does (nvn_vk.c tex_new), not only
    //   the formats that can be render targets
    static int arm = -1; if (arm < 0) arm = nr_qnote(Q_ARM_FORMATS, nr_q(Q_ARM_FORMATS) || getenv("DM_VK_ARM_FORMATS") != NULL, getenv("DM_VK_ARM_FORMATS") != NULL);
    int plain = !((int)x->fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && (int)x->fmt <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) && (int)x->fmt < 1000000000;
    if (x->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        if (!nolist && !x->is3d && ((use & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || (arm && plain))) { if (twin != x->fmt) { ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; ci.pNext = &fli; x->fixed = 2; } else x->fixed = 1; }
        else ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        // DM_VK_B10_NOCOMPRESS (route B of the Mali white-screen tests, nr_mali.c): an R11G11B10F render target made without framebuffer compression, for the case that
        //   Arm's driver mishandles the packed float format in AFBC: by the driver's own rule, mutable with no list of view formats (the older engine uses
        //   VK_EXT_image_compression_control where the driver has it; this renderer does not enable that extension)
        if (x->fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (use & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && nr_mw_route_b()) {
            ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; ci.pNext = NULL; x->fixed = 0; x->twin = x->fmt;
            static int said; if (said++ < 8) NLOG("b10 nocompress: an R11G11B10F target %ux%u made mutable with no list of view formats (framebuffer compression off: DM_VK_B10_NOCOMPRESS)", x->w, x->h); }
    } else x->fixed = 1;   // (depth / stencil: views keep the format)
    x->usage = use;
    if (x->cube_ok) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (x->is3d) ci.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    // The image as it is about to be made, asked of the driver first: a format's features can list a use its images can not have in this combination (an sRGB format
    // with storage on Mali, Turnip and the Adreno 740: VUID-VkImageCreateInfo-imageCreateMaxMipLevels-02251). Then storage is dropped (a storage view of it is
    // left out, nr_tex_view, logged), then the format change (no sRGB / linear twin views), until the driver takes it
    for (int tries = 0; tries < 3; tries++) { VkImageFormatProperties ip;
        if (nrv.vkGetPhysicalDeviceImageFormatProperties(N.pd, ci.format, ci.imageType, ci.tiling, ci.usage, ci.flags, &ip) != VK_ERROR_FORMAT_NOT_SUPPORTED) break;
        if (ci.usage & VK_IMAGE_USAGE_STORAGE_BIT) { ci.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT; use = ci.usage; NRED_ONCE(149, "format %d: no storage images in this combination on this GPU: made without (its storage uses left out)", ci.format); continue; }
        if (ci.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) { ci.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; ci.pNext = NULL; x->fixed = 1; NRED_ONCE(150, "format %d: not made mutable on this GPU (views keep its format)", ci.format); continue; }
        break; }
    x->usage = use;
    x->cflags = ci.flags;
    VkResult r = nrv.vkCreateImage(N.dev, &ci, NULL, &x->img);
    if (r) { NLOG("[RED] image %ux%ux%u (%u layers, %u levels, format %d) not made (%d)", x->w, x->h, x->depth, x->layers, x->levels, x->fmt, r); free(x); return NULL; }
    VkMemoryRequirements mr; nrv.vkGetImageMemoryRequirements(N.dev, x->img, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &x->dmem)) { NLOG("[RED] image memory (%llu bytes) not allocated", (unsigned long long)mr.size); nrv.vkDestroyImage(N.dev, x->img, NULL); free(x); return NULL; }
    nrv.vkBindImageMemory(N.dev, x->img, x->dmem, 0);
    x->bytes = mr.size; atomic_fetch_add(&g_img_bytes, mr.size);
    if (wcb == NR_NOREC) return x;   // (made on the resolution helper thread: its first layout and clear recorded at the swap, img_first_rec)
    // into GENERAL (its layout for good), cleared to 0: storage never written reads 0 here, not garbage
    VkCommandBuffer cb = wcb ? wcb : g_nr_sub ? nr_pre_cb() : nr_once_begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img, .subresourceRange = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkImageSubresourceRange all = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    int bw = 1, bh = 1; nvn_fmt_bpb(d->format, &bw, &bh);
    if (bw > 1 || bh > 1) ;   // (block-compressed: Vulkan clears no such image; its content comes from memory)
    else if (x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue c = {{0}}; nrv.vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    else { VkClearDepthStencilValue c = { 0, 0 }; nrv.vkCmdClearDepthStencilImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    if (wcb || g_nr_sub) nr_barrier_all(cb); else nr_once_end(cb);
    return x;
}
// x: the registration's image once nr_img_for found it (it holds until the ID is registered again, or its image goes with its pool: nr_tex_pool_gone; gen tells a store that raced a new registration)
typedef struct { int ok, has_v; tex_t t; view_t v; nr_img *x; uint32_t gen; } treg_t;
static treg_t *g_treg; static int g_ntreg;
// What a draw asks for each texture it binds (nr_tex_view, nr_tex_img), kept per thread and found again without a lock: the registration's texture and view copied
//   out, the view worked out and searched, the sampler, 2-3 locks a texture, came out the same draw after draw (S25+ profile 12-17: 7-10 % of the replay thread).
//   An entry holds while its texture ID and sampler ID have not been registered again (their counters) and no image was made again, dropped or freed (g_img_gen);
//   the counters move inside g_tmu after the change and are read before it is taken, so an entry made meanwhile is only made once more. DM_NR_VIEW_CACHE=0: off; =check: each hit worked out again
//   the long way and compared (a RED line for the first that differ)
enum { TGEN = 1 << 20, SGEN = 1 << 12, VC = 1024, IC = 1024 };
static _Atomic uint32_t g_tgen[TGEN + 1], g_sgen[SGEN + 1], g_img_gen = 1;
static void gen_up(_Atomic uint32_t *g) { atomic_fetch_add_explicit(g, 1, memory_order_release); }
typedef struct { int tid, sid, kind; uint32_t tg, sg, ig; float scale; nr_img *x; VkImageView v; VkSampler s; const uint8_t *mem; uint64_t size; } vc_t;
typedef struct { int tid; uint32_t tg, ig; nr_img *x; } ic_t;
typedef struct { vc_t v[VC]; ic_t i[IC]; } bind_cache;
static int g_vc_check; static _Atomic uint64_t g_vc_hits, g_vc_bad;
static bind_cache *bind_cache_get(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_VIEW_CACHE"); g_vc_check = e && !strcmp(e, "check"); on = !(e && !strcmp(e, "0")); }
    static __thread bind_cache *t; if (!t && on) t = calloc(1, sizeof *t);   // (one per drawing thread, kept as long as the game)
    return t;
}
static pthread_cond_t g_pre_cv = PTHREAD_COND_INITIALIZER;   // (with g_tmu: an image the upload-ahead worker had in hand is done)
static void pre_wait_locked(nr_img *x) { while (x && x->pre) pthread_cond_wait(&g_pre_cv, &g_tmu); }
nr_img *nr_img_for(const tex_t *t) {
    if (!t || !t->mem || !N.dev) return NULL;
    pthread_mutex_lock(&g_tmu);
    uint32_t h = img_hash(t->mem); nr_img *x;
    VkFormat f = nr_vkfmt(t->d.format, NULL);
    for (x = g_imgs[h]; x; x = x->next) if (x->mem == t->mem && same_shape(&x->d, &t->d) && fmt_class_same(x->fmt, f)) break;
    if (!x && (x = img_make(t, VK_NULL_HANDLE))) { x->next = g_imgs[h]; g_imgs[h] = x; }
    pre_wait_locked(x);   // (the upload-ahead worker has it in hand: its batch is on the queue before anything recorded from here)
    pthread_mutex_unlock(&g_tmu);
    return x;
}
// A game pool gone (nr_core.c nr_pool_del, after nr_finish: the GPU is done with it; gr's kept secondaries go at the next submission): the images of the textures in
//   it are freed. Before this they stayed for the whole session, every area's textures added to the last (a load makes its textures at new addresses), the
//   memory only growing (#422: a 4 GB phone closed by Android after a while). Only plain textures: never a render target, an image the GPU wrote, a
//   resolution-scaled one or its twin (other parts keep pointers to those); their memory goes to the grave (freed some frames later)
void nr_grave_add(int kind, uint64_t h, uint64_t h2);   // (below: freed some frames later)
static uint64_t g_pre_unused;   // (below)
static void pre_used(nr_img *x);   // (below: an image uploaded ahead and never drawn gives its bytes back to the worker's budget)
static int imgs_gone(const void *base, uint64_t size, int ahead, uint64_t *bytes);
void nr_tex_pool_gone(const void *base, uint64_t size) { imgs_gone(base, size, 0, NULL); }
// The phone is short of memory (nr_memory.c, at a frame's end on the drawing thread): the images uploaded ahead and not drawn yet; the first draw of one makes and uploads it as if it had never been ahead
int nr_img_drop_ahead(uint64_t *bytes) { return imgs_gone(NULL, 0, 1, bytes); }
void nr_img_stats(uint64_t *all, uint64_t *targets, uint64_t *ahead) { uint64_t g = 0; pthread_mutex_lock(&g_tmu);
    for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->gpu) g += x->bytes;
    pthread_mutex_unlock(&g_tmu); *all = atomic_load(&g_img_bytes); *targets = g; *ahead = __atomic_load_n(&g_pre_unused, __ATOMIC_RELAXED); }
static int imgs_gone(const void *base, uint64_t size, int ahead, uint64_t *bytes) {   // ahead: every image uploaded ahead and not drawn; else those of the pool at base
    if (!N.dev || (!size && !ahead)) return 0;
    uint64_t freed = 0, kept = 0; int n = 0; nr_img *gone = NULL;
    const uint8_t *lo = (const uint8_t *)base, *hi = lo + size;
    pthread_mutex_lock(&g_tmu);
    for (int h = 0; h < IMG_HASH; h++) for (nr_img **pp = &g_imgs[h]; *pp; ) { nr_img *x = *pp;
        if (ahead ? !x->pre_bytes || x->pre : !(x->mem >= lo && x->mem < hi)) { pp = &x->next; continue; }
        if (x->gpu || x->elig || x->twin_img || (x->scaled && !x->drop) || (x->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) && x->wr_p) { kept++; pp = &x->next; continue; }
        pre_wait_locked(x);
        pre_used(x);   // (uploaded ahead, never drawn, now gone: before 12-08 its bytes stayed on the budget for good and later areas' textures went to their first draw)
        *pp = x->next;
        if (x->img) nr_grave_add(0, (uint64_t)(uintptr_t)x->img, (uint64_t)(uintptr_t)x->dmem);
        for (int i = 0; i < x->nviews; i++) if (x->views[i].v) nr_grave_add(1, (uint64_t)(uintptr_t)x->views[i].v, 0);
        atomic_fetch_sub(&g_img_bytes, x->bytes); freed += x->bytes; n++;
        free(x->views); x->mem = NULL; x->next = gone; gone = x; }
    if (gone) {   // (a registration kept its image's address after the image was freed here: a bind of that ID afterwards read freed memory. Every such one forgets it first)
        for (int i = 0; i < g_ntreg; i++) if (g_treg[i].x && !g_treg[i].x->mem) g_treg[i].x = NULL;
        gen_up(&g_img_gen);
        while (gone) { nr_img *x = gone; gone = x->next; free(x); } }
    pthread_mutex_unlock(&g_tmu);
    if (bytes) *bytes = freed;
    if (ahead) return n;
    static uint64_t tot; tot += freed;
    static unsigned nlog; if ((n || kept) && (nlog++ < 8 || !(nlog & 255))) NLOG("textures: a pool of %.1f MB went: %d images freed (%.1f MB), %llu kept (targets); %.1f MB of images live, %.1f MB freed so far",
                        size / 1048576.0, n, freed / 1048576.0, (unsigned long long)kept, atomic_load(&g_img_bytes) / 1048576.0, tot / 1048576.0);
    return n;
}
void nr_img_each(void (*fn)(nr_img *x, void *u), void *u) { for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) fn(x, u); }
void nr_img_touch(nr_img *x) { static _Atomic uint64_t g; if (x) x->wgen = atomic_fetch_add_explicit(&g, 1, memory_order_relaxed) + 1; }   // (one count for all images: a freed image's number never comes back)
void nr_img_gpu_write(nr_img *x) { if (x) { x->gpu = 1; x->uploaded = 1; nr_img_touch(x); } }
nr_img *nr_img_twin(nr_img *x) {
    if (!x || !x->scaled) return x;
    if (x->twin_img) return x->twin_img;
    tex_t tt; memset(&tt, 0, sizeof tt); tt.d = x->d; tt.mem = (uint8_t *)x->mem;
    x->twin_img = img_make_ex(&tt, 1.0f, NULL);
    if (x->twin_img) { x->twin_img->gpu = x->twin_img->uploaded = 1; NLOG("resolution scale: a %ux%u target is copied to or from memory: through a twin at that size", x->lw, x->lh); }
    return x->twin_img;
}
void nr_img_twin_sync(VkCommandBuffer cb, nr_img *x, uint32_t lvl, int to_twin) {
    nr_img *t = nr_img_twin(x); if (!t || t == x) return;
    if (x->samples > 1) { NRED_ONCE(160, "resolution scale: a multisampled target copied to or from memory: not carried over"); return; }
    if (lvl >= x->levels || lvl >= t->levels) return;
    uint32_t sw = x->w >> lvl ? x->w >> lvl : 1, sh = x->h >> lvl ? x->h >> lvl : 1, tw = t->w >> lvl ? t->w >> lvl : 1, th = t->h >> lvl ? t->h >> lvl : 1;
    VkImageAspectFlags a = x->aspect;
    VkImageBlit b = { { a, lvl, 0, x->layers }, { { 0, 0, 0 }, { (int32_t)sw, (int32_t)sh, 1 } }, { a, lvl, 0, x->layers }, { { 0, 0, 0 }, { (int32_t)tw, (int32_t)th, 1 } } };
    VkFilter f = a == VK_IMAGE_ASPECT_COLOR_BIT && !nr_fmt_is_int(x->fmt) && fmt_linear(x->fmt) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    nr_barrier_all(cb);
    if (to_twin) nrv.vkCmdBlitImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, t->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, f);
    else { VkOffset3D o0 = b.srcOffsets[0], o1 = b.srcOffsets[1]; b.srcOffsets[0] = b.dstOffsets[0]; b.srcOffsets[1] = b.dstOffsets[1]; b.dstOffsets[0] = o0; b.dstOffsets[1] = o1;
           nrv.vkCmdBlitImage(cb, t->img, VK_IMAGE_LAYOUT_GENERAL, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, f); }
    nr_barrier_all(cb);
}

static nr_img *img_find(const tex_t *t);
// CPU textures: textures whose content the CPU wrote (packaged textures, WriteTexels) are uploaded from the game's memory
enum { CPUW_HASH = 4096 };
static uint64_t *g_cpuw; static int g_ncpuw, g_ccpuw;
void nr_tex_cpu_written(const tex_t *t) {
    if (!t) return; uint64_t serial = t->serial;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_ncpuw; i++) if (g_cpuw[i] == serial) { pthread_mutex_unlock(&g_tmu); nr_img *x = img_find(t); if (x && !x->bview) { x->uploaded = 0; x->gpu = 0; nr_img_touch(x); } return; }
    if (g_ncpuw == g_ccpuw) { g_ccpuw = g_ccpuw ? 2 * g_ccpuw : 256; g_cpuw = realloc(g_cpuw, g_ccpuw * sizeof *g_cpuw); }
    g_cpuw[g_ncpuw++] = serial; pthread_mutex_unlock(&g_tmu);
    nr_img *x = img_find(t); if (x && !x->bview) { x->uploaded = 0; x->gpu = 0; nr_img_touch(x); }   // (written again by the CPU: uploaded again at its next use)
    if (x && x->scaled) NRED_ONCE(161, "resolution scale: the CPU wrote a scaled target's texels (format %d, %ux%u): not uploaded", x->fmt, x->lw, x->lh);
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
    if (t->has_layout || linear) { x->uploaded = 0; x->gpu = 0; nr_img_touch(x); }
}
void nr_tex_release(tex_t *t) { (void)t; }   // (images stay with their storage: freed with the pool, not yet)

// The uploads' record for the game layer's long-frame log (hle_nvn.c, through rsel_select.c): first uploads, uploads again (the CPU rewrote it), bytes, time
// on the render thread (deswizzling included)
static uint64_t g_up_n, g_up_re, g_up_bytes, g_up_ns, g_bcgpu_levels;   // (__atomic_* builtins)
void nr_pkg_stats(uint64_t *u, uint64_t *r) { if (u) *u = __atomic_load_n(&g_up_n, __ATOMIC_RELAXED); if (r) *r = __atomic_load_n(&g_up_re, __ATOMIC_RELAXED); }
uint64_t nr_upload_bytes(void) { return __atomic_load_n(&g_up_bytes, __ATOMIC_RELAXED); }
uint64_t nr_upload_ns_take(void) { return __atomic_exchange_n(&g_up_ns, 0, __ATOMIC_RELAXED); }
uint64_t nr_upload_gpu_ns_take(void) { return 0; }
typedef void *(*stage_fn)(VkDeviceSize n, VkDeviceSize align, VkBuffer *b, VkDeviceSize *o, void *u);
static void img_upload(nr_img *x, const tex_t *t, int linear, VkCommandBuffer cb, stage_fn stage, void *su);
static void pre_used(nr_img *x);
// A CPU-filled texture (packaged layout, linear, or written by the CPU) is uploaded from guest memory, its pages write-protected first; at each later use, pages the
// game wrote since (a fault gave them a newer generation) make it uploaded again, as the older engine does (nvn_vk.c tex_res). Before, nr uploaded once: Scarlet's
// font atlas, filled glyph by glyph as text appears, showed only the letters it held at its first use ("e you ea y" for "Are you ready", S25+ 12-02).
// DM_NR_REUPLOAD=0: once, as before
static int reup_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_REUPLOAD"); v = !(e && !strcmp(e, "0")) && !nvn_dirty_off(); } return v; }
void nr_img_ready(nr_img *x, const tex_t *t) {
    if (x && x->uploaded && x->span && !x->gpu && t && t->mem && reup_on()) {
        uint64_t now = nvn_dirty_now();
        if (now != x->seen) { x->seen = now; if (nvn_dirty_since_span(x->span, t->mem, t->L.size, x->stamp)) { x->uploaded = 0; nr_img_touch(x); } }
    }
    if (x && x->pre_bytes) pre_used(x);   // (uploaded ahead: drawn now, off the worker's budget)
    if (!x || x->uploaded || x->gpu || !x->img || !t || !t->mem || (x->scaled && !x->drop)) return;   // (a scaled target: never from memory; a texture loaded from its second level is)
    int linear = (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
    if (!(t->has_layout || linear || cpu_written(t->serial))) return;   // (render targets and the like: their content is the GPU's)
    if (!g_nr_sub) return;
    pthread_mutex_lock(&g_tmu); pre_wait_locked(x); int mine = !x->uploaded; x->uploaded = 1; pthread_mutex_unlock(&g_tmu);   // (claimed against the upload-ahead worker)
    if (!mine) return;
    if (reup_on() && t->L.size) { nvn_dirty_protect(t->mem, t->L.size); x->stamp = x->seen = nvn_dirty_now(); x->span = nvn_dirty_span(t->mem, t->L.size); }   // (before the read: a write during it is caught next time)
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    uint64_t up0 = __atomic_load_n(&g_up_bytes, __ATOMIC_RELAXED);
    img_upload(x, t, linear, nr_pre_cb(), NULL, NULL);
    { uint64_t up1 = __atomic_load_n(&g_up_bytes, __ATOMIC_RELAXED); nr_pre_uploaded(up1 > up0 && up1 - up0 < (uint64_t)t->L.size * 8 ? up1 - up0 : t->L.size); }   // (the worker counts into g_up_bytes too: a difference out of proportion is taken as the texture's own size)
    clock_gettime(CLOCK_MONOTONIC, &b);
    __atomic_add_fetch(&g_up_ns, (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)), __ATOMIC_RELAXED);
    __atomic_add_fetch(x->nup++ ? &g_up_re : &g_up_n, 1, __ATOMIC_RELAXED);
}
// staging for an upload: the current submission's arena (stage NULL), or the upload-ahead worker's own buffers
static uint64_t g_tc_hits, g_tc_miss;   // (transcoded levels read back from the disk cache / converted and kept)
uint64_t nr_tex_cache_stats(uint64_t *miss) { if (miss) *miss = g_tc_miss; return g_tc_hits; }
static void img_upload(nr_img *x, const tex_t *t, int linear, VkCommandBuffer cb, stage_fn stage, void *su) {
    if (x->samples > 1 || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return;
    int bw, bh; int bpb = nvn_fmt_bpb(t->d.format, &bw, &bh); if (!bpb) return;
    // A GPU without BC textures (Mali, Xclipse, PowerVR: about 6 in 10 Android GPUs) has the image in another format (nvn_fmt_vk.c, set up by nr_core.c): the
    // blocks are laid out linearly first, then transcoded (ETC2 / EAC / ASTC: etc_encode.h) or decoded (RGBA / RG / R: bc_decode.h) into staging, as the older
    // engine does (nvn_vk.c bc_convert). Before this the BC blocks went into such an image as they were: wrong pictures and copies past the staging's end.
    int bck = nvn_fmt_vk_decode(t->d.format), etk = bck ? nvn_fmt_vk_transcode(t->d.format) : 0;
    for (uint32_t l = 0; l < x->levels; l++) {
        uint32_t w = x->w >> l, h = x->h >> l, z = x->depth >> l; if (!w) w = 1; if (!h) h = 1; if (!z) z = 1;
        uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh; size_t pitch = (size_t)bx * bpb, lsize = pitch * by * z;
        uint32_t nlay = x->is3d ? 1 : x->layers;
        // the staging's layout: as the texture's (rows of blocks), or what the conversion makes (rows of output blocks, or of texels)
        int oblk = bck && etk && bc_transcode_blocks(bck); size_t ob = !bck ? (size_t)bpb : etk ? (size_t)bc_transcode_bytes(bck) : (size_t)bc_texel_bytes(bck);
        uint32_t ocols = !bck || oblk ? bx : w, orows = !bck || oblk ? by : h; size_t opitch = (size_t)ocols * ob, osize = opitch * orows * z;
        // BC blocks on a GPU without BC: converted on the GPU by the BC layer (nr_bc_gpu_on, gfx/tex/bc_gpu.c) from the raw blocks in staging, as the older engine does;
        //   a level it does not take (too big, its kind failed the start-up check) on the CPU below
        //   Transcodes stay on the CPU with the fast encoders (bc_transcode_fast, nr_core.c: faster than the GPU converter on Mali, and they leave the queue to the game)
        if (bck && nr_bc_gpu_on() && bc_gpu_can(bck, etk ? 1 : 0) && !(etk && bc_transcode_fast_on()) && lsize <= (16u << 20) && osize <= (32u << 20) && pitch % 4 == 0) {
            VkBuffer rb; VkDeviceSize ro; size_t lpad = (lsize + 15) & ~(size_t)15;
            uint8_t *raw = stage ? stage(lpad * nlay, 16, &rb, &ro, su) : nr_arena(lpad * nlay, 16, &rb, &ro);
            int ok = raw != NULL;
            for (uint32_t ly = 0; ok && ly < nlay; ly++) {
                uint8_t *lin = raw + ly * lpad;
                if (linear) { uint64_t lo = nvn_tex_level_offset(&t->d, l + x->drop) + (uint64_t)ly * t->L.layer_size; uint32_t st = t->d.stride ? t->d.stride : (uint32_t)pitch;
                              for (uint32_t r = 0; r < by * z; r++) memcpy(lin + r * pitch, t->mem + lo + (uint64_t)r * st, pitch); }
                else if (nvn_deswizzle(&t->d, l + x->drop, ly, t->mem, lin, pitch)) { NRED_ONCE(22, "texture format %#x not laid out linearly (deswizzle)", t->d.format); return; }
            }
            for (uint32_t ly = 0; ok && ly < nlay; ly++) {
                VkImageSubresourceLayers sub = { VK_IMAGE_ASPECT_COLOR_BIT, l, x->is3d ? 0 : ly, 1 };
                ok = bc_gpu_buffer_to_image(cb, bck, etk ? 1 : 0, rb, ro + ly * lpad, (uint32_t)pitch, (uint32_t)(pitch * by), w, h, z, x->img, sub, (VkOffset3D){ 0, 0, 0 }, x->is3d);
            }
            if (ok) { __atomic_add_fetch(&g_up_bytes, (uint64_t)(lsize * nlay), __ATOMIC_RELAXED); if (__atomic_add_fetch(&g_bcgpu_levels, 1, __ATOMIC_RELAXED) == 1) NLOG("BC layer: first texture level converted on the GPU (format %#x, %ux%u, kind %d, %s)", t->d.format, w, h, bck, etk ? "transcoded" : "decoded"); continue; }
            // (a layer not taken: the whole level again on the CPU below; layers the GPU converted are written over with the same content)
        }
        VkBuffer b; VkDeviceSize o, al = (VkDeviceSize)(ob < 4 ? 4 : ob) * 4;
        uint8_t *dst = stage ? stage(osize * nlay, al, &b, &o, su) : nr_arena(osize * nlay, al, &b, &o); if (!dst) return;
        uint8_t *blk = bck ? malloc(lsize) : NULL; if (bck && !blk) return;
        __atomic_add_fetch(&g_up_bytes, (uint64_t)(osize * nlay), __ATOMIC_RELAXED);
        for (uint32_t ly = 0; ly < nlay; ly++) {
            uint8_t *lin = bck ? blk : dst + ly * osize;   // (where the texture's own blocks go: straight into staging, or first into memory for the conversion)
            if (linear) {   // rows at the texture's own stride
                uint64_t lo = nvn_tex_level_offset(&t->d, l + x->drop) + (uint64_t)ly * t->L.layer_size; uint32_t st = t->d.stride ? t->d.stride : (uint32_t)pitch;
                for (uint32_t r = 0; r < by * z; r++) memcpy(lin + r * pitch, t->mem + lo + (uint64_t)r * st, pitch);
            } else if (nvn_deswizzle(&t->d, l + x->drop, ly, t->mem, lin, pitch)) { NRED_ONCE(22, "texture format %#x not laid out linearly (deswizzle)", t->d.format); free(blk); return; }
            if (bck) {   // (a transcode, the costly kind, is kept on disk: tex_cache.h, DM_TEX_CACHE; the next start, or the next load of it, reads it back)
                uint64_t key = etk ? tex_cache_key(blk, lsize, (bck & 31) | 32 | nvn_fmt_vk_astc() << 6 | bc_transcode_fast_on() << 7, (int)w, (int)h, (int)z) : 0;   // (as tex_prefill.c keys it)
                if (etk && tex_cache_get(key, dst + ly * osize, osize)) __atomic_add_fetch(&g_tc_hits, 1, __ATOMIC_RELAXED);
                else { for (uint32_t s = 0; s < z; s++)
                        (etk ? bc_transcode_image : bc_decode_image_mt)(bck, blk + s * pitch * by, pitch, (int)w, (int)h, dst + ly * osize + s * opitch * orows, opitch);
                    if (etk) { tex_cache_put(key, dst + ly * osize, osize); __atomic_add_fetch(&g_tc_miss, 1, __ATOMIC_RELAXED); } } }
        }
        free(blk);
        VkBufferImageCopy rg = { .bufferOffset = o, .bufferRowLength = oblk || !bck ? ocols * (uint32_t)(bck ? 4 : bw) : ocols, .bufferImageHeight = oblk || !bck ? orows * (uint32_t)(bck ? 4 : bh) : orows,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, nlay }, .imageExtent = { w, h, z } };
        nrv.vkCmdCopyBufferToImage(cb, b, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    }
}

// ---------- Packaged textures uploaded ahead (DM_NR_PREUPLOAD=0: off), as the older engine does (nvn_vk.c mtl_tex_preupload) ----------
// nr uploaded a packaged texture at its first draw, on the replay thread: deswizzled, and on GPUs without BC transcoded to ETC2 / ASTC or decoded, on the CPU, inside
// that frame. The first frame of play after a load drew a whole area's at once (S25+ 12-03 nr37: Scarlet 426 textures 67 MB, Shield 508 / 55 MB, Arceus 171 / 49 MB:
// frames of 100-170 ms with GPU sync waits up to 135 ms; on Mali and PowerVR the transcode makes it far longer). Now each one is handed, as the game initializes it
// (hle_nvn.c nvnTextureInitialize, its data in place), to a worker below the game's priority that makes its image and uploads it through command buffers of its own,
// a batch at a time (up to 64 textures or 24 MB), submitted and waited for; the image is "in flight" (x->pre) until then and a draw reaching it waits for the batch.
// One already made or drawn is left alone; one the game changes later is caught by the dirty pages as before. Budget of uploaded-ahead-and-not-drawn bytes as the
// older engine's: 512 MB on phones of 11 GB and up, 256 MB from 7 GB, 96 MB below (DM_NR_PREUPLOAD_MB)
enum { PRE_N = 8192, PRE_BATCH = 64 };   // (8192: a load initializes thousands at once; the older engine's 2048 overflowed in golden3 route4)
static tex_t g_preq[PRE_N]; static unsigned g_pre_head, g_pre_tail; static pthread_mutex_t g_pre_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_pre_qcv = PTHREAD_COND_INITIALIZER;
static uint64_t g_pre_unused, g_pre_done, g_pre_skip, g_pre_gone, g_pre_full, g_pre_qfull, g_pre_bytes_all, g_pre_ns;   // (__atomic_* builtins)
static tex_t g_test[4096]; static int g_ntest;
static int g_pre_test;   // (DM_NR_PREUPLOAD_TEST=1, golden_play: texture memory there is the recording's, outside every pool)
// A PowerVR whose pools come from the dma-buf heap (nr_pool_fd.c: MediaTek's BXM-8-256, 12-31): off unless DM_NR_PREUPLOAD=1, as the older engine leaves its worker off on that maker's
//   GPUs (nvn_vk.c pre_on: Galar #462 / #472, that driver crashed within 30 s of each start with it). The PowerVRs on the export route (Tensor G5 / G6) keep it, as they played.
//   (Asked at the first texture: each of the games makes its first pool before that, and the route is settled by then)
static int pre_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PREUPLOAD"); int pvr = N.props.vendorID == 0x1010 && nr_pool_fd_route() == 2; v = e && *e ? strcmp(e, "0") != 0 : !pvr;
    NLOG("packaged textures: %s", v ? "uploaded ahead by a worker as the game makes them" : e && *e ? "uploaded at their first draw (DM_NR_PREUPLOAD=0)" : "uploaded at their first draw (a PowerVR with its pools from the dma-buf heap; DM_NR_PREUPLOAD=1: ahead by a worker)"); } return v; }
static uint64_t pre_budget(void) {
    static uint64_t b; if (b) return b;
    const char *e = getenv("DM_NR_PREUPLOAD_MB"); long mb = e ? atol(e) : 0;
    if (!e || mb <= 0) { long kb = 0; FILE *f = fopen("/proc/meminfo", "r"); char ln[128]; while (f && fgets(ln, sizeof ln, f)) if (sscanf(ln, "MemTotal: %ld kB", &kb) == 1) break; if (f) fclose(f);
        double gb = kb / 1048576.0; mb = gb >= 9.5 ? 512 : gb >= 6.8 ? 256 : 96; }   // (MemTotal is under the sold size: a 12 GB S25+ reports 10.7 GiB, 8 GB phones 7.2-7.5)
    b = (uint64_t)mb << 20; NLOG("packaged textures: up to %ld MB uploaded ahead and not drawn yet", mb); return b;
}
static void pre_used(nr_img *x) { uint64_t n = __atomic_exchange_n(&x->pre_bytes, 0, __ATOMIC_RELAXED); if (n) __atomic_sub_fetch(&g_pre_unused, n, __ATOMIC_RELAXED); }
// the worker's staging: host-visible buffers of its own, kept for the next batch (a batch is waited for before the next begins)
typedef struct { struct { VkBuffer b; VkDeviceMemory m; uint8_t *map; VkDeviceSize size, used; } c[16]; int n; } pre_stage;
static void *pre_stage_get(VkDeviceSize n, VkDeviceSize align, VkBuffer *b, VkDeviceSize *o, void *u) {
    pre_stage *s = u; if (align < 16) align = 16;
    for (int i = 0; i < s->n; i++) { VkDeviceSize at = (s->c[i].used + align - 1) & ~(align - 1); if (at + n <= s->c[i].size) { s->c[i].used = at + n; *b = s->c[i].b; *o = at; return s->c[i].map + at; } }
    if (s->n == 16) return NULL;
    VkDeviceSize sz = n > (32u << 20) ? n : (32u << 20); void *m = NULL;
    VkBuffer nb = nr_buf_make(sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, &s->c[s->n].m);
    if (!nb || !m) return NULL;
    s->c[s->n].b = nb; s->c[s->n].map = m; s->c[s->n].size = sz; g_nr_stage += sz; s->c[s->n].used = n; *b = nb; *o = 0; return s->c[s->n++].map;
}
static void pre_stage_drop(pre_stage *s, int from) { for (int i = from; i < s->n; i++) { g_nr_stage -= s->c[i].size; nrv.vkDestroyBuffer(N.dev, s->c[i].b, NULL); nrv.vkFreeMemory(N.dev, s->c[i].m, NULL); } if (s->n > from) s->n = from; }
static void pre_stage_trim(pre_stage *s) {   // (after a batch: the first buffer kept, the rest given back; a load's burst does not hold hundreds of MB of staging)
    pre_stage_drop(s, 1); if (s->n) s->c[0].used = 0;
}
// every page of [p, p + n) mapped (mincore fails with ENOMEM on a hole): the worker reads a texture some time after the game handed it over
static int range_mapped(const void *p, size_t n) {
    if (!n) return 1;
    long pg = sysconf(_SC_PAGESIZE); if (pg <= 0) pg = 4096;
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(pg - 1), e = ((uintptr_t)p + n + (uintptr_t)pg - 1) & ~(uintptr_t)(pg - 1);
    unsigned char v[256];
    for (uintptr_t c = a; c < e; ) { size_t len = (size_t)(e - c); if (len > sizeof v * (size_t)pg) len = sizeof v * (size_t)pg;
        if (mincore((void *)c, len, v)) return 0; c += len; }
    return 1;
}
// A GPU without BC (Mali, Xclipse, PowerVR) converts the worker's BC textures in a compute shader (img_upload, the BC layer), in the worker's command buffer, on the one
// queue the frames use. Batches of up to 16 MB (DM_NR_UPLOAD_SPLIT_MB) held that queue for 1.0-1.6 s at a time on a Mali-G720 (Arm r49p1: 79-159 ms of the worker a MB,
// Arceus #204 / #197 / #203), and the frame submitted behind such a batch waited for it in GPU sync: loading screens and play stuttered. The BC textures of a batch are
// now limited to about DM_NR_PREUPLOAD_GPU_MS (8) of the GPU, by the rate measured on the worker's own batches (the least time a byte over the last 64 batches: a
// batch also waits for the frame queued ahead of it), so a frame queued behind one waits for a few ms. A texture larger than that still goes in a batch of its own.
// =0: batches of BC textures as large as the others, as before.
// That rate was the fastest batch's, and on the G720 the real ones ran about ten times slower (Arceus #206, 1.1.10: "30-170 MB/s" measured, 383 MB in 58 s of the
//   worker; frames waited 350-700 ms in GPU sync behind batches meant to be 8 ms), and the worker sent the next batch as soon as one ended, converting textures not
//   drawn yet (186 MB of them) with most of the GPU while the game played. Now: the batch's own GPU time, by timestamps around it (the first written when the work
//   queued before it is done, the second when the batch is; wall time where the GPU has none), followed up at once and down slowly; and while the game plays
//   (not a loading screen, nvn_frame.c dm_loading) one batch of GPU-converted textures a presented frame, of about DM_NR_PREUPLOAD_PLAY_MS (3) of the GPU, and a
//   texture that alone would take more than DM_NR_PREUPLOAD_BIG_MS (30) is left to its first draw, which converts it only if the game draws it
static double g_pre_bc_est;   // (ns a GPU-converted byte)
static uint64_t g_pre_big;    // (left to their first draw as too long to convert ahead while the game plays)
int dm_loading(void) __attribute__((weak));   // nvn_frame.c: the game shows a loading screen
uint64_t nr_present_count(void);              // nr_api.c
static int pre_playing(void) { return !(dm_loading && dm_loading()); }
static int pre_gpu_conv(const tex_t *t) { return nr_bc_gpu_on() && nvn_fmt_vk_decode(t->d.format) != 0; }
static long pre_env_ms(const char *name, long def) { const char *e = getenv(name); long v = e ? atol(e) : def; return v < 0 ? 0 : v; }
static long g_pre_ms = -1, g_pre_play_ms, g_pre_big_ms;
static void pre_gpu_cfg(void) {
    if (g_pre_ms >= 0) return;
    g_pre_ms = pre_env_ms("DM_NR_PREUPLOAD_GPU_MS", 8); g_pre_play_ms = pre_env_ms("DM_NR_PREUPLOAD_PLAY_MS", 3); g_pre_big_ms = pre_env_ms("DM_NR_PREUPLOAD_BIG_MS", 30);
    if (nr_bc_gpu_on()) NLOG("packaged textures: BC textures the GPU converts sent in batches of %s%ld ms of the GPU; while the game plays one a frame of %ld ms, and one over %ld ms left to its first draw (DM_NR_PREUPLOAD_GPU_MS / _PLAY_MS / _BIG_MS)",
                             g_pre_ms ? "about " : "any length, ", g_pre_ms, g_pre_play_ms, g_pre_big_ms);
}
static uint64_t pre_gpu_lim(uint64_t pre_lim, int play) {
    pre_gpu_cfg();
    if (!g_pre_ms) return pre_lim;
    long m = play && g_pre_play_ms ? g_pre_play_ms : g_pre_ms;
    uint64_t lim = g_pre_bc_est > 0 ? (uint64_t)((double)m * 1e6 / g_pre_bc_est) : (128u << 10);   // (before the first measure: 128 KB)
    if (lim < (32u << 10)) lim = 32u << 10;
    return lim < pre_lim ? lim : pre_lim;
}
static int pre_gpu_too_big(const tex_t *t, int play) {   // (while the game plays: one texture longer than DM_NR_PREUPLOAD_BIG_MS to convert)
    return play && g_pre_ms && g_pre_big_ms && g_pre_bc_est > 0 && pre_gpu_conv(t) && (double)t->L.size * g_pre_bc_est > (double)g_pre_big_ms * 1e6;
}
static void pre_gpu_measure(uint64_t gbytes, uint64_t ns) {
    if (gbytes < (32u << 10) || !ns) return;   // (a few KB: the submission's own cost, not the conversion's)
    double r = (double)ns / (double)gbytes;
    g_pre_bc_est = g_pre_bc_est <= 0 || r > g_pre_bc_est ? (g_pre_bc_est <= 0 ? r : 0.5 * g_pre_bc_est + 0.5 * r) : 0.9 * g_pre_bc_est + 0.1 * r;
}
// A texture as the budget and the batches count it: the game's packed bytes, but where this GPU has no BC and it is decoded (PowerVR, Arm's driver before r49 on the G615, the player's
//   "off" for transcoding) what its image takes, 2 to 8 times that: the budget of 512 MB let 1 to 4 GB of images be made ahead, and a batch of 24 MB took up to 192 MB of staging
//   (12-31). x: its image once there (then to the byte). Transcoded ones as before. DM_NR_PRE_REAL=0: the packed bytes for all, as before
static uint64_t pre_size(const tex_t *t, const nr_img *x) {
    int k = nvn_fmt_vk_decode(t->d.format); if (!k || nvn_fmt_vk_transcode(t->d.format)) return t->L.size;
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_PRE_REAL"); on = !(e && !strcmp(e, "0"));   // (the worker's thread alone asks)
        NLOG("packaged textures: decoded on this GPU: counted ahead at %s (DM_NR_PRE_REAL)", on ? "what their images take, 2 to 8 times the game's bytes" : "the game's bytes"); }
    return !on ? t->L.size : x && x->bytes ? x->bytes : t->L.size / (uint64_t)bc_block_bytes(k) * 16 * (uint64_t)bc_texel_bytes(k);
}
static void *pre_main(void *a) {
    (void)a;
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, (id_t)gettid(), 4);   // (below the game's threads: it only saves them work)
#endif
    DM_CPU_ROLE(DM_ROLE_ASSIST, 1);
    VkCommandPool pool; VkFence fence; static pre_stage st;
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = N.qf };
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (nrv.vkCreateCommandPool(N.dev, &pci, NULL, &pool) || nrv.vkCreateFence(N.dev, &fci, NULL, &fence)) { NRED_ONCE(160, "upload-ahead worker: no command pool"); return NULL; }
    VkCommandBuffer cb; VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    nrv.vkAllocateCommandBuffers(N.dev, &cai, &cb);
    VkQueryPool qp = VK_NULL_HANDLE;   // (a batch's own GPU time: pre_gpu_measure)
    if (N.props.limits.timestampPeriod > 0) { VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 }; if (nrv.vkCreateQueryPool(N.dev, &qi, NULL, &qp)) qp = VK_NULL_HANDLE; }
    uint64_t gpu_present = 0; int gpu_last = 0;   // (the present count when the last batch of GPU-converted textures went: one a frame while the game plays)
    static tex_t got[PRE_BATCH]; nr_img *xs[PRE_BATCH]; uint64_t xs_n[PRE_BATCH];
    for (;;) {
        if (gpu_last && g_pre_ms && g_pre_play_ms && pre_playing())   // (while the game plays: the next frame first, up to 250 ms)
            for (int w = 0; w < 125 && nr_present_count() == gpu_present && pre_playing(); w++) usleep(2000);
        int ng = 0; size_t bytes = 0; uint64_t pre_lim = nr_upload_split_bytes(); if (!pre_lim || pre_lim > (24u << 20)) pre_lim = 24u << 20;   // (DM_NR_UPLOAD_SPLIT_MB, nr_core.c)
        int play = pre_playing(); uint64_t gbytes = 0, glim = pre_gpu_lim(pre_lim, play);   // (the BC textures the GPU converts: pre_gpu_lim above)
        pthread_mutex_lock(&g_pre_mu);
        while (g_pre_tail == g_pre_head) {   // (nothing to do for 2 s: its staging goes back, 32 MB of it stayed for good until 12-30. The batch before is done)
            struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 2; int r = st.n && !nr_scratch_keep() ? pthread_cond_timedwait(&g_pre_qcv, &g_pre_mu, &t) : pthread_cond_wait(&g_pre_qcv, &g_pre_mu);
            if (r == ETIMEDOUT && g_pre_tail == g_pre_head) { pthread_mutex_unlock(&g_pre_mu); pre_stage_drop(&st, 0); pthread_mutex_lock(&g_pre_mu); } }
        while (g_pre_tail != g_pre_head && ng < PRE_BATCH) {
            const tex_t *n = &g_preq[g_pre_tail % PRE_N]; int gc = pre_gpu_conv(n);
            if (pre_gpu_too_big(n, play)) { g_pre_tail++; __atomic_add_fetch(&g_pre_big, 1, __ATOMIC_RELAXED); continue; }   // (its first draw converts it, if it comes)
            uint64_t sz = pre_size(n, NULL); if (ng && (bytes + sz > pre_lim || (gc && gbytes + n->L.size > glim))) break;
            got[ng] = *n; g_pre_tail++; bytes += sz; if (gc) gbytes += n->L.size; ng++;
        }
        pthread_mutex_unlock(&g_pre_mu);
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        nrv.vkResetCommandPool(N.dev, pool, 0); nrv.vkBeginCommandBuffer(cb, &bi); nr_barrier_all(cb);   // (after everything submitted before it: an image drawn earlier and re-initialized is not written under a draw)
        if (qp) { nrv.vkCmdResetQueryPool(cb, qp, 0, 2); nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0); }   // (written when the work queued before the batch is done)
        int nx = 0; uint64_t gdone = 0;   // (gdone: the BC textures of the batch the GPU converts, as recorded)
        for (int i = 0; i < ng; i++) {
            tex_t *t = &got[i];
            if (__atomic_load_n(&g_pre_unused, __ATOMIC_RELAXED) + pre_size(t, NULL) > (nr_memory_short() ? pre_budget() / 4 : pre_budget())) { __atomic_add_fetch(&g_pre_full, 1, __ATOMIC_RELAXED); continue; }   // (over the budget: its first draw uploads it)
            if (!range_mapped(t->mem, t->L.size)) { __atomic_add_fetch(&g_pre_gone, 1, __ATOMIC_RELAXED); continue; }   // (its memory unmapped since: a virtual pool released)
            if (!g_pre_test) { VkDeviceSize pl; if (!nr_pool_has((uint64_t)(uintptr_t)t->mem, &pl) || pl < t->L.size) { __atomic_add_fetch(&g_pre_gone, 1, __ATOMIC_RELAXED); continue; } }   // (its pool gone since: nothing to read)
            VkFormat f = nr_vkfmt(t->d.format, NULL); uint32_t h = img_hash(t->mem); nr_img *x;
            pthread_mutex_lock(&g_tmu);
            if (!g_pre_test && !nr_pool_in((uint64_t)(uintptr_t)t->mem)) { pthread_mutex_unlock(&g_tmu); __atomic_add_fetch(&g_pre_gone, 1, __ATOMIC_RELAXED); continue; }   // (asked again under this lock: a pool given back since then has left the table, and its images were cleared; one made now would show at the next pool's address)
            for (x = g_imgs[h]; x; x = x->next) if (x->mem == t->mem && same_shape(&x->d, &t->d) && fmt_class_same(x->fmt, f)) break;
            int made = 0;
            if (!x) { if ((x = img_make(t, cb))) { x->next = g_imgs[h]; g_imgs[h] = x; made = 1; } }   // (made here: its first layout and clear go in this batch)
            int take = x && x->img && !x->bview && !x->gpu && !x->pre && (made || !x->uploaded);
            if (take) { pre_used(x); x->pre = 1; }   // (made again before its first draw: its bytes are on the budget from the time before. Until 12-31 they stayed there for good, and with the budget full every texture waited for its first draw)
            pthread_mutex_unlock(&g_tmu);
            if (!take) { __atomic_add_fetch(&g_pre_skip, 1, __ATOMIC_RELAXED); continue; }   // (drawn already, or the GPU's: its first use took it)
            if (reup_on() && t->L.size) { nvn_dirty_protect(t->mem, t->L.size); x->stamp = x->seen = nvn_dirty_now(); x->span = nvn_dirty_span(t->mem, t->L.size); }   // (before the read, as nr_img_ready)
            img_upload(x, t, 0, cb, pre_stage_get, &st);
            if (pre_gpu_conv(t)) gdone += t->L.size;
            xs_n[nx] = pre_size(t, x); xs[nx++] = x;
        }
        if (qp) nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
        nr_barrier_all(cb); nrv.vkEndCommandBuffer(cb);
        gpu_last = gdone > 0; if (gdone) gpu_present = nr_present_count();
        if (nx) {
            VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
            nrv.vkResetFences(N.dev, 1, &fence);
            struct timespec s0, s1; clock_gettime(CLOCK_MONOTONIC, &s0);
            pthread_mutex_lock(&g_nr_qmu); VkResult r = nrv.vkQueueSubmit(N.q, 1, &si, fence); pthread_mutex_unlock(&g_nr_qmu);
            if (r) NRED_ONCE(161, "upload-ahead batch not submitted (%d)", r);
            else { nrv.vkWaitForFences(N.dev, 1, &fence, VK_TRUE, UINT64_MAX); clock_gettime(CLOCK_MONOTONIC, &s1);
                   uint64_t ns = (uint64_t)((s1.tv_sec - s0.tv_sec) * 1000000000ll + (s1.tv_nsec - s0.tv_nsec)), ts[2] = { 0, 0 };   // (wall time: also the frame queued ahead)
                   uint64_t wall = ns; int qr = qp ? (int)nrv.vkGetQueryPoolResults(N.dev, qp, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) : -99;
                   if (qp && !qr && ts[1] > ts[0]) ns = (uint64_t)((double)(ts[1] - ts[0]) * N.props.limits.timestampPeriod);
                   static long trace = -1; if (trace < 0) trace = pre_env_ms("DM_NR_PREUPLOAD_TRACE", 0);
                   if (trace > 0) { trace--; NLOG("upload-ahead batch: %d textures, %llu KB GPU-converted of %llu KB, timestamps %d %llu..%llu = %.2f ms, wall %.2f ms, %s",
                       nx, (unsigned long long)(gdone >> 10), (unsigned long long)(bytes >> 10), qr, (unsigned long long)ts[0], (unsigned long long)ts[1], ns / 1e6, wall / 1e6, pre_playing() ? "playing" : "loading"); }
                   if (gdone) pre_gpu_measure(gdone, ns); }
        }
        uint64_t up = 0; for (int i = 0; i < nx; i++) up += xs_n[i];
        __atomic_add_fetch(&g_pre_unused, up, __ATOMIC_RELAXED);   // (counted before a draw can see pre_bytes and take it off: never below 0)
        pthread_mutex_lock(&g_tmu);
        for (int i = 0; i < nx; i++) { nr_img *x = xs[i]; x->uploaded = 1; x->nup++; x->pre = 0; x->pre_bytes = xs_n[i]; }
        pthread_cond_broadcast(&g_pre_cv); pthread_mutex_unlock(&g_tmu);
        __atomic_add_fetch(&g_pre_done, (uint64_t)nx, __ATOMIC_RELAXED); __atomic_add_fetch(&g_pre_bytes_all, up, __ATOMIC_RELAXED);
        pre_stage_trim(&st);
        clock_gettime(CLOCK_MONOTONIC, &t1); __atomic_add_fetch(&g_pre_ns, (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)), __ATOMIC_RELAXED);
        static uint64_t last; uint64_t now = (uint64_t)t1.tv_sec * 1000000000ull + (uint64_t)t1.tv_nsec;
        if (now - last >= 10000000000ull) { last = now;
            char gpu_note[192] = ""; { double gr = g_pre_bc_est;   // (pre_gpu_lim)
                if (gr > 0) snprintf(gpu_note, sizeof gpu_note, "; BC textures converted by the GPU at %.1f MB/s, up to %.2f MB a batch (%.2f MB while the game plays), %llu left to their first draw as too long to convert while the game plays", 1e9 / gr / 1048576.0,
                                     pre_gpu_lim(24u << 20, 0) / 1048576.0, pre_gpu_lim(24u << 20, 1) / 1048576.0, (unsigned long long)__atomic_load_n(&g_pre_big, __ATOMIC_RELAXED)); }
            NLOG("packaged textures uploaded ahead: %llu (%.1f MB, %.0f ms of the worker), %llu left to their first draw (drawn first or the GPU's), %llu outside every pool, %llu over the budget, %llu with the queue full; %.1f MB not drawn yet%s",
                 (unsigned long long)__atomic_load_n(&g_pre_done, __ATOMIC_RELAXED), __atomic_load_n(&g_pre_bytes_all, __ATOMIC_RELAXED) / 1048576.0, __atomic_load_n(&g_pre_ns, __ATOMIC_RELAXED) / 1e6,
                 (unsigned long long)__atomic_load_n(&g_pre_skip, __ATOMIC_RELAXED), (unsigned long long)__atomic_load_n(&g_pre_gone, __ATOMIC_RELAXED), (unsigned long long)__atomic_load_n(&g_pre_full, __ATOMIC_RELAXED), (unsigned long long)__atomic_load_n(&g_pre_qfull, __ATOMIC_RELAXED), __atomic_load_n(&g_pre_unused, __ATOMIC_RELAXED) / 1048576.0, gpu_note); }
    }
    return NULL;
}
void nr_tex_preupload(const tex_t *t) {   // hle_nvn.c nvnTextureInitialize (through rsel_select.c): a texture whose content is in place
    if (!t || !t->mem || !t->has_layout || t->d.target == NVN_TEXTURE_TARGET_BUFFER || !N.dev || !pre_on()) return;
    if (t->d.samples > 1) return;
    static int started;
    pthread_mutex_lock(&g_pre_mu);
    if (!started) { started = 1; pre_budget(); pthread_t th; if (pthread_create(&th, NULL, pre_main, NULL)) started = -1; else pthread_detach(th); }
    if (started < 0 || g_pre_head - g_pre_tail >= PRE_N) { __atomic_add_fetch(&g_pre_qfull, 1, __ATOMIC_RELAXED); pthread_mutex_unlock(&g_pre_mu); return; }   // (full: its first draw uploads it)
    g_preq[g_pre_head++ % PRE_N] = *t; pthread_cond_signal(&g_pre_qcv);
    pthread_mutex_unlock(&g_pre_mu);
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
    // NR_VT_SLICES: a 3D image's depth slices of one level as a 2D / 2D array view (attachments: a 3D view cannot be one, VUID-VkRenderingAttachmentInfo-imageView-12470 /
    // VkFramebufferCreateInfo-flags-04113; the image is made 2D_ARRAY_COMPATIBLE). Scarlet draws into a 3D texture (its colour grading table) that way
    int slices = (vt & NR_VT_SLICES) && x->is3d; vt = (VkImageViewType)(vt & ~NR_VT_SLICES);
    if (lvl >= x->levels) lvl = x->levels - 1; if (!nlvl || lvl + nlvl > x->levels) nlvl = x->levels - lvl;
    if (slices) nlvl = 1;
    uint32_t L = slices ? ((x->depth >> lvl) ? x->depth >> lvl : 1) : x->is3d ? 1 : x->layers; if (lay >= L) lay = 0; if (!nlay || lay + nlay > L) nlay = L - lay;
    if ((vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && (!x->cube_ok || nlay < 6)) vt = nlay > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE) nlay = 6; if (vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) nlay -= nlay % 6;
    if (vt == VK_IMAGE_VIEW_TYPE_2D && nlay > 1) nlay = 1;
    if (slices) vt = nlay > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    else if (x->is3d && vt != VK_IMAGE_VIEW_TYPE_3D) vt = VK_IMAGE_VIEW_TYPE_3D;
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
    VkImageViewASTCDecodeModeEXT ad = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_ASTC_DECODE_MODE_EXT, .pNext = ci.pNext, .decodeMode = VK_FORMAT_R8G8B8A8_UNORM };
    if (N.astc8 && fmt >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && fmt <= VK_FORMAT_ASTC_12x12_UNORM_BLOCK && (fmt & 1)) ci.pNext = &ad;   // (nr_core.c: linear LDR ones, the odd numbers; sRGB ones are 8 bits anyway)
    VkImageView v = VK_NULL_HANDLE; VkResult r = nrv.vkCreateImageView(N.dev, &ci, NULL, &v);
    if (r) { NRED_ONCE(23, "image view (type %d, format %d on an image of format %d) not made (%d)", vt, fmt, x->fmt, r); v = VK_NULL_HANDLE; }
    x->views = realloc(x->views, (x->nviews + 1) * sizeof *x->views); memcpy(x->views[x->nviews].key, key, sizeof key); x->views[x->nviews].v = v; x->nviews++;
    pthread_mutex_unlock(&g_tmu);
    return v;
}

// ---------- Registrations ----------
typedef struct { int ok; samp_par p; VkSampler s, sn; float sb; } sreg_t;   // (sb: the scale bias s / sn were made with)
static sreg_t *g_sreg; static int g_nsreg;
void nr_reg_tex(int id, const tex_t *t, const view_t *v) {
    nr_init();
    if (id < 0 || id > (1 << 20)) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_ntreg) { int n = id + 1024; g_treg = realloc(g_treg, n * sizeof *g_treg); memset(g_treg + g_ntreg, 0, (n - g_ntreg) * sizeof *g_treg); g_ntreg = n; }
    treg_t *e = &g_treg[id]; e->ok = t != NULL; if (t) e->t = *t; e->has_v = v != NULL; if (v) e->v = *v; e->x = NULL; e->gen++; gen_up(&g_tgen[id]);
    pthread_mutex_unlock(&g_tmu);
    // test (DM_NR_PREUPLOAD_TEST=1, golden_play: its recordings never initialize textures): each registered packaged texture handed to the upload-ahead worker when
    //   the next submission begins (nr_tex_pre_test_flush: the recording's memory and fills before it are in place by then, as a game's data is at its texture's
    //   initialize), which then races the drawing thread for it; the pictures must not change
    static int test = -1; if (test < 0) { const char *s = getenv("DM_NR_PREUPLOAD_TEST"); test = s && !strcmp(s, "1"); }
    if (test && t && t->has_layout) { g_pre_test = 1; pthread_mutex_lock(&g_pre_mu); if (g_ntest < 4096) g_test[g_ntest++] = *t; pthread_mutex_unlock(&g_pre_mu); }
}
void nr_tex_pre_test_flush(void) {
    if (!g_pre_test) return;
    pthread_mutex_lock(&g_pre_mu); int n = g_ntest; tex_t *c = n ? malloc((size_t)n * sizeof *c) : NULL; if (c) memcpy(c, g_test, (size_t)n * sizeof *c); g_ntest = 0; pthread_mutex_unlock(&g_pre_mu);
    for (int i = 0; i < n && c; i++) nr_tex_preupload(&c[i]);
    free(c);
}
// nr_treg and the registration's image together: one lock in the usual case instead of two and nr_img_for's search
static int treg_img(int id, tex_t *t, view_t *v, int *has_v, nr_img **xo) {
    int ok = 0; nr_img *x = NULL; uint32_t gen = 0; pthread_mutex_lock(&g_tmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok && (!N.tex_pool_n || id < N.tex_pool_n)) { treg_t *e = &g_treg[id]; *t = e->t; *v = e->v; *has_v = e->has_v; x = e->x; gen = e->gen; ok = 1; }
    pthread_mutex_unlock(&g_tmu);
    if (ok && !x && (x = nr_img_for(t))) { pthread_mutex_lock(&g_tmu); if (id < g_ntreg && g_treg[id].gen == gen) g_treg[id].x = x; pthread_mutex_unlock(&g_tmu); }
    *xo = x; return ok;
}
nr_img *nr_tex_img(int tid) {   // (the image alone, without copying the texture and view out: once made, it is all a draw's hazard / scale checks ask for)
    if (tid <= 0 || tid > TGEN || (N.tex_pool_n && tid >= N.tex_pool_n)) return NULL;
    bind_cache *bc = bind_cache_get(); ic_t *c = bc ? &bc->i[tid & (IC - 1)] : NULL;
    uint32_t tg = atomic_load_explicit(&g_tgen[tid], memory_order_acquire), ig = atomic_load_explicit(&g_img_gen, memory_order_acquire);
    if (c && c->tid == tid && c->tg == tg && c->ig == ig) {
        if (g_vc_check) { tex_t t; view_t v; int hv; nr_img *y; atomic_fetch_add(&g_vc_hits, 1); if (!treg_img(tid, &t, &v, &hv, &y) || y != c->x) { if (atomic_fetch_add(&g_vc_bad, 1) < 8) NLOG("[RED] bind cache: texture ID %d has another image now", tid); } }
        return c->x; }
    nr_img *x = NULL; pthread_mutex_lock(&g_tmu);
    if (tid < g_ntreg && g_treg[tid].ok) x = g_treg[tid].x;
    pthread_mutex_unlock(&g_tmu);
    if (!x) { tex_t t; view_t v; int hv = 0; if (!treg_img(tid, &t, &v, &hv, &x)) x = NULL; }
    if (c && x) *c = (ic_t){ tid, tg, ig, x };
    return x; }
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
    if (!e->ok || memcmp(&e->p, p, sizeof *p)) { e->p = *p; e->ok = 1; e->s = e->sn = VK_NULL_HANDLE; gen_up(&g_sgen[id]); }   // (the old Vulkan samplers are kept: a pending draw may hold them)
    pthread_mutex_unlock(&g_tmu);
}
static VkSamplerAddressMode wrapm(int w) {
    switch (w) { case 0: case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 2: case 3: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                 case 4: case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}
// Mip bias while the 3D is drawn under 100 % (DM_NR_RES_SCALE, auto included): log2(scale) on mip-mapped linear samplers, so textures keep the sharpness of the
//   full resolution instead of a level picked for the smaller target (75 %: -0.42). Quantized to 1/8 so a scale step remakes samplers once. Not for shadow
//   compares or min/max reductions. DM_NR_RES_MIPBIAS=0: the game's bias alone
static float samp_scale_bias(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_RES_MIPBIAS"); on = !(e && !strcmp(e, "0")); }
    if (!on) return 0; float f = nr_res_scale(); if (!(f > 0) || f >= 0.999f) return 0;
    float b = log2f(f); if (b < -1) b = -1; return roundf(b * 8) / 8;
}
// The least anisotropic filtering (DM_NR_ANISO_MIN). What the quality tier chose is halved on a Mali (12-31; DM_NR_ANISO_MIN_AUTO says that the value is the tier's, not the
//   player's): 4x at the top, 2x under it. Each level may cost Arm's texture unit one more sample, 8x with mip filtering up to 16 times a plain one, and Arm's Best Practices
//   guide starts at 2x. DM_NR_ANISO_MIN=8 or 4 in env.txt: as before
static float aniso_min(void) {
    const char *e = getenv("DM_NR_ANISO_MIN"), *a = getenv("DM_NR_ANISO_MIN_AUTO"); float v = e ? (float)atof(e) : 0;
    if (N.props.vendorID != 0x13B5 || !(v > 2) || !a || strcmp(a, e)) return v;
    NLOG("anisotropic filtering: at least %gx on this Mali, not the quality tier's %gx (DM_NR_ANISO_MIN=%g in env.txt: that)", v / 2, v, v); return v / 2;
}
static VkSampler samp_make(const samp_par *p, int nearest) {
    VkSamplerCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.magFilter = p->magf && !nearest ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.minFilter = (p->minf == 1 || p->minf == 3 || p->minf == 5) && !nearest ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = p->minf >= 4 && !nearest ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrapm(p->ws); ci.addressModeV = wrapm(p->wt); ci.addressModeW = wrapm(p->wr);
    // LOD range as Maxwell clamps it: max(lod_min, min(lod_max, lod)), so lod_min wins when it is above lod_max. Vulkan requires maxLod >= minLod
    //   (VUID-VkSamplerCreateInfo-maxLod-01973); passing the game's values unchanged left the result to the driver. NaN reads as 0
    { float lo = p->lod_min > 0 ? p->lod_min : 0, hi = p->lod_max > lo ? p->lod_max : lo;
      if (p->minf <= 1) { hi = 0.25f; if (lo > hi) lo = hi; }
      ci.minLod = lo; ci.maxLod = hi; } ci.mipLodBias = p->lod_bias;
    if (p->minf >= 4 && !nearest && !p->cmp_mode && !p->reduction) ci.mipLodBias += samp_scale_bias();   // (no mip filter: the base level only)
    // anisotropic filtering capped at 8x (DM_VK_MAX_ANISO, as the older engine): past 8x the texture units fetch far more at glancing angles for little to see
    { static float cap = -1; if (cap < 0) { const char *e = getenv("DM_VK_MAX_ANISO"); cap = e ? (float)atof(e) : 8.0f; if (cap < 1) cap = 1; }
      float want = p->aniso > cap ? cap : p->aniso;
      // DM_NR_ANISO_MIN=<n> (quality tier: high 8, mid 4): mip-mapped linear textures get at least n x anisotropic filtering. The Switch games ask for little or none,
      //   so ground, paths and walls blur a few metres out at the phone's higher resolution; an Adreno's texture units do this for little cost. Not for shadow
      //   (compare) samplers, min/max reductions or textures without mip levels
      { static float mn = -1; if (mn < 0) mn = aniso_min();
        if (mn > want && p->minf >= 4 && ci.minFilter == VK_FILTER_LINEAR && !p->cmp_mode && !p->reduction && ci.maxLod > 0.5f) want = mn > cap ? cap : mn; }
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
int nr_samp_params(int id, samp_par *out) {
    int ok = 0; pthread_mutex_lock(&g_tmu);
    if (id >= 0 && id < g_nsreg && g_sreg[id].ok) { *out = g_sreg[id].p; ok = 1; }
    pthread_mutex_unlock(&g_tmu); return ok;
}
VkSampler nr_samp(int id, int nearest) {
    VkSampler s = VK_NULL_HANDLE; pthread_mutex_lock(&g_tmu);
    if (id >= 0 && id < g_nsreg && g_sreg[id].ok) { sreg_t *e = &g_sreg[id]; float sb = samp_scale_bias();
        if (sb != e->sb) { e->s = e->sn = VK_NULL_HANDLE; e->sb = sb; }   // (the scale moved: made again; the old ones are kept, a pending draw may hold them)
        VkSampler *p = nearest ? &e->sn : &e->s; if (!*p) *p = samp_make(&e->p, nearest); s = *p; }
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
    nr_img *x;
    // (kept from an earlier draw: only what is asked of the image itself at each use, its content's freshness and the store bookkeeping, is left. Not for storage
    //   images, a twin's reads, or an image whose content is not in place)
    bind_cache *bc = !storage && smp && tid > 0 && tid <= TGEN && sid >= 0 && sid <= SGEN ? bind_cache_get() : NULL; vc_t *c = NULL;
    uint32_t tg = 0, sg = 0, ig = 0; float rs = 0; const int vk_ = vkind(r); VkImageView cv = VK_NULL_HANDLE; VkSampler cs = VK_NULL_HANDLE;
    if (bc) {
        c = &bc->v[((uint32_t)tid * 0x9e3779b1u ^ (uint32_t)sid * 0x85ebca6bu ^ (uint32_t)vk_ << 7) >> 7 & (VC - 1)];
        tg = atomic_load_explicit(&g_tgen[tid], memory_order_acquire); sg = atomic_load_explicit(&g_sgen[sid], memory_order_acquire); ig = atomic_load_explicit(&g_img_gen, memory_order_acquire); rs = nr_res_scale();
        if (c->v && c->tid == tid && c->sid == sid && c->kind == vk_ && c->tg == tg && c->sg == sg && c->ig == ig && c->scale == rs && (!N.tex_pool_n || tid < N.tex_pool_n)) {
            x = c->x; int ok = x->uploaded && !x->pre_bytes && !(g_nr_sgsr_bind && x->scaled && x->sgsr_ok && x->twin_img);
            if (ok && x->span && !x->gpu && reup_on()) { uint64_t now = nvn_dirty_now(); if (now != x->seen) { if (nvn_dirty_since_span(x->span, c->mem, c->size, x->stamp)) ok = 0; else x->seen = now; } }
            if (ok && g_vc_check) { cv = c->v; cs = c->s; }
            else if (ok) { nr_img_read(x); *smp = c->s; return c->v; } } }
    if (!tid || !treg_img(tid, &t, &v, &hv, &x)) return VK_NULL_HANDLE;
    if (!x || !x->img) return VK_NULL_HANDLE;
    nr_img_ready(x, &t);
    if (g_nr_sgsr_bind && !storage && x->scaled && x->sgsr_ok && x->twin_img) { x = x->twin_img; c = NULL; }   // (DM_NR_SGSR: read through its upscaled twin)
    if (storage && !(x->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { NRED_ONCE(134, "a storage image over a texture made without the image flag (format %d): not bound", x->fmt); return VK_NULL_HANDLE; }
    if (storage) { nr_img_gpu_write(x); nr_img_overwritten(x); } else nr_img_read(x);   // (store bookkeeping, nr_exec.c)
    int fmt_n = hv && v.set_format ? v.format : t.d.format;
    uint8_t fsw[4]; VkFormat f = nr_vkfmt(fmt_n, fsw);
    if (!fmt_class_same(x->fmt, f)) f = x->fmt;
    uint32_t lvl = hv && v.set_levels ? v.base_level : 0, nl = hv && v.set_levels ? v.nlevels : 0;
    if (x->drop) { uint32_t d = x->drop; if (lvl >= d) lvl -= d; else { if (nl) nl = nl > d - lvl ? nl - (d - lvl) : 1; lvl = 0; } }   // (DM_NR_TEX_LOD: its level 0 is the game's level 1)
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
    // a stencil view: Vulkan has the stencil value in R only (G = B = 0, A = 1), the Switch gives it in whichever channel the game's swizzle picks (JUMP FORCE reads G,
    //   seedds/nxnative 514388849): every colour selector reads R, explicit zero / one stay
    if (asp == VK_IMAGE_ASPECT_STENCIL_BIT && !storage) for (int i = 0; i < 4; i++) if (sw[i] >= 2 && sw[i] <= 5) sw[i] = 2;
    if (storage) for (int i = 0; i < 4; i++) sw[i] = (uint8_t)(2 + i);   // (storage views take no swizzle)
    VkImageView view = nr_view_get(x, VT[vkind(r)], f, lvl, nl, lay, nlay, sw, asp);
    if (smp && !storage) *smp = nr_samp(sid, nr_fmt_is_int(f) || (asp & VK_IMAGE_ASPECT_STENCIL_BIT) || !fmt_linear(f));
    if (cv) { uint64_t n = atomic_fetch_add(&g_vc_hits, 1) + 1; if ((view != cv || *smp != cs) && atomic_fetch_add(&g_vc_bad, 1) < 8) NLOG("[RED] bind cache: texture ID %d, sampler %d, kind %d differ from the long way", tid, sid, vk_);
        if (n == 1000 || !(n % 1000000)) NLOG("bind cache: %llu hits checked, %llu differ", (unsigned long long)n, (unsigned long long)atomic_load(&g_vc_bad)); }
    if (c && view && *smp && t.mem) *c = (vc_t){ tid, sid, vk_, tg, sg, ig, rs, x, view, *smp, t.mem, t.L.size };
    return view;
}
VkBufferView nr_tex_bview(int tid, int sclass) {
    tex_t t; view_t v; int hv = 0;
    if (tid && nr_treg(tid, &t, &v, &hv)) { nr_img *x = nr_img_for(&t); if (x && x->bview) return x->bview; }
    return g_dtbuf[sclass < 3 ? sclass : 0];
}

// ---------- Resolution scale changed while running (DM_NR_RES_SCALE=auto) ----------
// Objects the GPU may still use (images, views, framebuffers of frames in flight, and the present's blit) are destroyed 8 frames later
typedef struct { int kind; uint64_t h, h2; uint64_t at; } grave_t;   // kind 0 image + memory, 1 view, 2 framebuffer
static grave_t *g_grave; static int g_ngrave, g_cgrave; static uint64_t g_res_frames;
static pthread_mutex_t g_gvmu = PTHREAD_MUTEX_INITIALIZER;   // (a pool freed on a loading thread adds here while the drawing thread's frame end empties it: no lock before 12-27)
void nr_grave_add(int kind, uint64_t h, uint64_t h2) {
    pthread_mutex_lock(&g_gvmu);
    if (g_ngrave == g_cgrave) { g_cgrave = g_cgrave ? 2 * g_cgrave : 256; g_grave = realloc(g_grave, g_cgrave * sizeof *g_grave); }
    g_grave[g_ngrave++] = (grave_t){ kind, h, h2, g_res_frames };
    pthread_mutex_unlock(&g_gvmu);
}
// View quarantine (vk_quirks.h Q_VIEW_QUARANTINE: Arm's own driver with dynamic rendering, 2048), as the older engine (nvn_vk.c q_put): vkCmdBeginRendering keeps
//   state per image-view handle value, and a value the driver hands out again after vkDestroyImageView hits that stale entry - the pass can leave its attachment
//   unwritten (Arm erratum 3786926, r49p1-r51; seen on a G720 r44p1 too: a stale picture once images were being made and destroyed). Destroyed views and images wait
//   in a FIFO, views ahead of their images, so a handle value does not come back soon; the memory under them is freed at once (only handles are held).
//   DM_VK_VIEW_QUARANTINE=n sets its size, 0 turns it off
typedef struct { uint64_t h; uint8_t img; } qent;
static qent *g_vq; static int g_vqcap = -1; static size_t g_vqhead, g_vqcount;
static int quarantine_on(void) {
    if (g_vqcap < 0) { const char *e = getenv("DM_VK_VIEW_QUARANTINE"); g_vqcap = nr_qnote(Q_VIEW_QUARANTINE, e ? atoi(e) : nr_q(Q_VIEW_QUARANTINE), e != NULL);
        if (g_vqcap > 0 && !(g_vq = calloc((size_t)g_vqcap, sizeof *g_vq))) g_vqcap = 0;
        if (g_vqcap > 0) NLOG("image views: the last %d destroyed views and images kept back (Arm's driver: a reused view handle hits stale rendering state)", g_vqcap); }
    return g_vqcap > 0;
}
static uint64_t g_vq_total;
static void q_put(int img, uint64_t h) {
    if (g_vqcount == (size_t)g_vqcap) { qent e = g_vq[g_vqhead]; g_vqhead = (g_vqhead + 1) % (size_t)g_vqcap; g_vqcount--;
        if (e.img) nrv.vkDestroyImage(N.dev, (VkImage)(uintptr_t)e.h, NULL); else nrv.vkDestroyImageView(N.dev, (VkImageView)(uintptr_t)e.h, NULL); }
    g_vq[(g_vqhead + g_vqcount) % (size_t)g_vqcap] = (qent){ h, (uint8_t)img }; g_vqcount++;
    if (!(++g_vq_total & 1023)) NLOG("image views: %llu destroyed views and images through the quarantine, %zu held", (unsigned long long)g_vq_total, g_vqcount);
}
static void grave_tick(void) {
    pthread_mutex_lock(&g_gvmu); g_res_frames++;
    int k = 0, qon = g_ngrave ? quarantine_on() : 0; VkImage imgs[256]; int nimg = 0;
    for (int i = 0; i < g_ngrave; i++) { grave_t *e = &g_grave[i];
        if (g_res_frames - e->at < 8 || (qon && e->kind == 0 && nimg == 256)) { g_grave[k++] = *e; continue; }   // (an image past 256 this tick: the next takes it, after its views)
        if (e->kind == 0 && qon) { nrv.vkFreeMemory(N.dev, (VkDeviceMemory)(uintptr_t)e->h2, NULL); imgs[nimg++] = (VkImage)(uintptr_t)e->h; }   // (its memory now, the handle kept back)
        else if (e->kind == 0) { nrv.vkDestroyImage(N.dev, (VkImage)(uintptr_t)e->h, NULL); nrv.vkFreeMemory(N.dev, (VkDeviceMemory)(uintptr_t)e->h2, NULL); }
        else if (e->kind == 1 && qon) q_put(0, e->h);
        else if (e->kind == 1) nrv.vkDestroyImageView(N.dev, (VkImageView)(uintptr_t)e->h, NULL);
        else nrv.vkDestroyFramebuffer(N.dev, (VkFramebuffer)(uintptr_t)e->h, NULL); }
    for (int i = 0; i < nimg; i++) q_put(1, (uint64_t)(uintptr_t)imgs[i]);   // (after every view of this tick: a view never outlives its image's handle)
    g_ngrave = k;
    pthread_mutex_unlock(&g_gvmu);
}
void nr_rp_drop_view_fbs(void);   // nr_rp.c: framebuffers holding views, to the graveyard (views are about to change)
static void img_first_rec(nr_img *x, VkCommandBuffer cb) {   // a helper-made image's first layout (GENERAL) and clear, as img_make_ex records them
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img, .subresourceRange = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkImageSubresourceRange all = { x->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    int bw = 1, bh = 1; nvn_fmt_bpb(x->d.format, &bw, &bh);
    if (bw > 1 || bh > 1) ;
    else if (x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue c = {{0}}; nrv.vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
    else { VkClearDepthStencilValue c = { 0, 0 }; nrv.vkCmdClearDepthStencilImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all); }
}
static void img_unmade(nr_img *n) { if (!n) return; atomic_fetch_sub(&g_img_bytes, n->bytes); if (n->img) nrv.vkDestroyImage(N.dev, n->img, NULL); if (n->dmem) nrv.vkFreeMemory(N.dev, n->dmem, NULL); free(n->views); free(n); }   // (a helper-made image never used)
static int res_remake(nr_img *x, float f, VkCommandBuffer cb, nr_img *pre) {   // x made again at scale f (or pre, made so on the helper thread), its content blitted over (level by level), recorded into cb (res_apply: one submission for all); 1 changed
    uint32_t nw = f < 1 ? (uint32_t)(x->lw * f + 0.5f) : x->lw, nh = f < 1 ? (uint32_t)(x->lh * f + 0.5f) : x->lh; if (!nw) nw = 1; if (!nh) nh = 1;
    if (nw == x->w && nh == x->h) { img_unmade(pre); return 0; }
    nr_img *n = pre;
    if (n && (n->w != nw || n->h != nh || n->fmt != x->fmt || n->layers != x->layers)) { img_unmade(n); n = NULL; }   // (not what x needs now: made here)
    if (n) img_first_rec(n, cb);
    else { tex_t tt; memset(&tt, 0, sizeof tt); tt.d = x->d; tt.mem = (uint8_t *)x->mem; n = img_make_ex(&tt, f, cb); if (!n) return 0; }   // (its first layout and clear into cb)
    nr_barrier_all(cb);
    if (x->samples == 1) for (uint32_t l = 0; l < x->levels && l < n->levels; l++) {
        uint32_t sw = x->w >> l ? x->w >> l : 1, sh = x->h >> l ? x->h >> l : 1, dw = n->w >> l ? n->w >> l : 1, dh = n->h >> l ? n->h >> l : 1;
        VkImageBlit b = { { x->aspect, l, 0, x->layers }, { { 0, 0, 0 }, { (int32_t)sw, (int32_t)sh, 1 } }, { x->aspect, l, 0, x->layers }, { { 0, 0, 0 }, { (int32_t)dw, (int32_t)dh, 1 } } };
        VkFilter fl = x->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !nr_fmt_is_int(x->fmt) && fmt_linear(x->fmt) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        nrv.vkCmdBlitImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, fl); }
    nr_barrier_all(cb);
    pthread_mutex_lock(&g_tmu);
    nr_grave_add(0, (uint64_t)(uintptr_t)x->img, (uint64_t)(uintptr_t)x->dmem); atomic_fetch_sub(&g_img_bytes, x->bytes); x->bytes = n->bytes;
    for (int i = 0; i < x->nviews; i++) if (x->views[i].v) nr_grave_add(1, (uint64_t)(uintptr_t)x->views[i].v, 0);
    free(x->views); x->views = NULL; x->nviews = 0; gen_up(&g_img_gen);
    x->img = n->img; x->dmem = n->dmem; x->w = n->w; x->h = n->h; x->levels = n->levels; x->scaled = n->scaled; x->usage = n->usage; x->cflags = n->cflags; x->fixed = n->fixed; x->twin = n->twin; nr_img_touch(x);
    pthread_mutex_unlock(&g_tmu);
    free(n->views); free(n);
    return 1;
}
// DM_NR_TEX_LOD: a dropped texture made whole (a copy or clear touches it, or its texels are read): made again at the game's size and uploaded from memory at its next
// use; its memory remembered, so a texture made there again is not dropped
static const uint8_t *g_nodrop[4096]; static int g_nnodrop; static pthread_mutex_t g_ndmu = PTHREAD_MUTEX_INITIALIZER;   // (its own lock: asked while g_tmu is held, img_make)
int nr_tex_nodrop_mem(const uint8_t *mem);
int nr_tex_nodrop_mem(const uint8_t *mem) { int r = 0; pthread_mutex_lock(&g_ndmu); for (int i = 0; i < g_nnodrop && !r; i++) r = g_nodrop[i] == mem; pthread_mutex_unlock(&g_ndmu); return r; }
void nr_img_undrop(nr_img *x) {
    if (!x || !x->drop || !x->img) return;
    pthread_mutex_lock(&g_tmu); pre_wait_locked(x); pthread_mutex_unlock(&g_tmu);   // (not while the upload-ahead worker fills it)
    tex_t tt; memset(&tt, 0, sizeof tt); tt.d = x->d; tt.mem = (uint8_t *)x->mem;
    nr_img *n = img_make_ex(&tt, 1, NULL); if (!n) return;
    pthread_mutex_lock(&g_tmu);
    nr_grave_add(0, (uint64_t)(uintptr_t)x->img, (uint64_t)(uintptr_t)x->dmem); atomic_fetch_sub(&g_img_bytes, x->bytes); x->bytes = n->bytes;
    for (int i = 0; i < x->nviews; i++) if (x->views[i].v) nr_grave_add(1, (uint64_t)(uintptr_t)x->views[i].v, 0);
    free(x->views); x->views = NULL; x->nviews = 0; gen_up(&g_img_gen);
    x->img = n->img; x->dmem = n->dmem; x->w = n->w; x->h = n->h; x->levels = n->levels; x->scaled = 0; x->drop = 0; x->nodrop = 1;
    x->usage = n->usage; x->cflags = n->cflags; x->fixed = n->fixed; x->twin = n->twin; x->uploaded = 0; x->gpu = 0; nr_img_touch(x);
    pthread_mutex_unlock(&g_tmu);
    pthread_mutex_lock(&g_ndmu); if (g_nnodrop < 4096) g_nodrop[g_nnodrop++] = x->mem; pthread_mutex_unlock(&g_ndmu);
    free(n->views); free(n);
    static uint64_t k; if (k++ < 8) NLOG("textures: %ux%u (format %d) made whole again: a copy, clear or read touches it (DM_NR_TEX_LOD)", x->lw, x->lh, x->fmt);
}
// A change of scale: the new images made on a helper thread first (DM_NR_RES_ASYNC=0: all on the render thread, as before), then at a frame's end one command buffer
//   records their first layouts, the blits and the swaps, with one wait. S25+ 12-06, Sword / Shield's 78 targets: 94-142 ms of making them (vkCreateImage,
//   vkAllocateMemory each) and 13-18 ms of the GPU's, all on the render thread: a pause at every step
static struct { float f; int n; nr_img **x, **nn; _Atomic int state; } g_rp;   // state 0 none, 1 the helper making them, 2 ready
static void res_apply_with(float f, int use_pre) {
    struct timespec a, b, m; clock_gettime(CLOCK_MONOTONIC, &a);
    VkCommandBuffer cb = nr_once_begin();
    int n = 0, pre_used = 0;
    for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) {
        if (!(x->elig || x->half) || !x->img) continue;
        nr_img *pre = NULL; if (use_pre) for (int i = 0; i < g_rp.n; i++) if (g_rp.x[i] == x) { pre = g_rp.nn[i]; g_rp.nn[i] = NULL; break; }
        if (pre) pre_used++;
        n += res_remake(x, img_f(x, f), cb, pre); }
    if (use_pre) { for (int i = 0; i < g_rp.n; i++) img_unmade(g_rp.nn[i]); free(g_rp.x); free(g_rp.nn); g_rp.x = g_rp.nn = NULL; g_rp.n = 0; atomic_store(&g_rp.state, 0); }
    clock_gettime(CLOCK_MONOTONIC, &m);
    nr_once_end_nowait(cb);
    if (n) nr_rp_drop_view_fbs();
    clock_gettime(CLOCK_MONOTONIC, &b);
    NLOG("resolution scale: now %d %% (%d targets made again in %.1f ms on the render thread: %.1f recording%s, %.1f the GPU's; %d made ahead)", (int)(f * 100 + 0.5f), n, (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6,
         (m.tv_sec - a.tv_sec) * 1e3 + (m.tv_nsec - a.tv_nsec) / 1e6, pre_used < n ? " and making" : "", (b.tv_sec - m.tv_sec) * 1e3 + (b.tv_nsec - m.tv_nsec) / 1e6, pre_used);
    g_res_cur = f;
}
static void res_apply(float f) { res_apply_with(f, 0); }
static void *res_prep_main(void *u) {
    (void)u; struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < g_rp.n; i++) { nr_img *x = g_rp.x[i]; tex_t tt; memset(&tt, 0, sizeof tt); tt.d = x->d; tt.mem = (uint8_t *)x->mem; g_rp.nn[i] = img_make_ex(&tt, g_rp.f, NR_NOREC); }
    clock_gettime(CLOCK_MONOTONIC, &b);
    NLOG("resolution scale: %d images for %d %% made on the helper thread in %.1f ms", g_rp.n, (int)(g_rp.f * 100 + 0.5f), (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6);
    atomic_store(&g_rp.state, 2);
    return NULL;
}
static int res_async_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_RES_ASYNC"); v = !(e && !strcmp(e, "0")); } return v; }
static void res_request(float f) {   // (a new scale wanted: made ahead, swapped in by nr_res_frame once ready)
    if (!res_async_on()) { res_apply(f); return; }
    int st = atomic_load(&g_rp.state);
    if (st == 1) return;   // (the helper is still on it; a different scale waits for the next judgement)
    if (st == 2) { if (g_rp.f == f) return; for (int i = 0; i < g_rp.n; i++) img_unmade(g_rp.nn[i]); free(g_rp.x); free(g_rp.nn); g_rp.x = g_rp.nn = NULL; g_rp.n = 0; atomic_store(&g_rp.state, 0); }
    int cap = 0; pthread_mutex_lock(&g_tmu);
    for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->elig && x->img) cap++;
    g_rp.x = calloc(cap ? cap : 1, sizeof *g_rp.x); g_rp.nn = calloc(cap ? cap : 1, sizeof *g_rp.nn); g_rp.n = 0;
    for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->elig && x->img && g_rp.n < cap) g_rp.x[g_rp.n++] = x;
    pthread_mutex_unlock(&g_tmu);
    g_rp.f = f; atomic_store(&g_rp.state, 1);
    pthread_t t; if (pthread_create(&t, NULL, res_prep_main, NULL)) { atomic_store(&g_rp.state, 0); free(g_rp.x); free(g_rp.nn); g_rp.x = g_rp.nn = NULL; g_rp.n = 0; res_apply(f); return; }
    pthread_detach(t);
}
// The automatic scale: the GPU's time per frame (nr_core.c) against the frame's budget (DM_FPS_TARGET: 30 or 60, DM_NR_RES_BUDGET=<ms> overrides), judged every
// 2 s of frames: above 90 % of the budget a step down; below 60 % (and below 80 % once the step up's extra pixels are counted) for 6 s a step up. Steps of 10 %
// The first step down is the shadow maps drawn every other frame (gr_exec.c shadow_skip: Sword / Shield's 1024 x 1024 map was 4.2 ms of a 25 ms frame on a hot
// S25+, 12-06), before any pixels go; on the way up, the last step is the shadows every frame again. Only with DM_NR_SHADOW_HALF=auto (=1: always, a test):
//   off by default since 12-13. Sword / Shield fit their shadow cascades to the camera, so a skipped frame lit the scene with the frame before's map under this
//   frame's matrices: shadow edges and self-shadowing jumped every other frame while moving (Galar #456 #461 Mali-G715, #465 Mali-G57 at 11 fps, #466
//   Adreno 619: 'flickers, sometimes stronger, sometimes none', as the step came and went with the GPU's load). The scale steps the resolution instead
static const float RES_STEPS[] = { 1.0f, 0.9f, 0.8f, 0.7f, 0.6f, 0.5f, 0.4f, 0.33f, 0.25f };
static int shadow_half_mode(void) { static int m = -2; if (m == -2) { const char *e = getenv("DM_NR_SHADOW_HALF"); m = e && !strcmp(e, "auto") ? -1 : e && *e && atoi(e) ? 1 : 0; } return m; }
int nr_shadow_half(void) { int m = shadow_half_mode(); return m >= 0 ? m : g_shadow_half; }   // (gr_exec.c: the shadow maps every other frame now)
double nr_gpu_last_ms(void);
int nr_res_limited(void) { return __atomic_load_n(&g_res_auto, __ATOMIC_RELAXED) && (g_shadow_half || (g_res_cur > 0 && g_res_cur < (res_host() > 0 ? res_host() : 1.0f) - 0.04f)); }   // (the automatic scale gave picture away for speed: android_main.c pace_frame keeps the clocks up)
// The phone's heat narrows the budget (android_main.c heat_now, every 5 s: Android's headroom, 1.0 = throttling): a phone at 60-90 % of the budget never stepped
//   down, and warmed into its clock caps over a long session. 1.0 = the whole budget
static _Atomic float g_res_heat = 1.0f;
void nr_res_heat(float f) { if (f > 0.5f && f <= 1.0f) atomic_store(&g_res_heat, f); }
// The automatic scale's floor: DM_NR_RES_MIN, raised to 70 % on PanVK: Lumiose Native on a Mali-G610 MC6 (Infinix GT 20 Pro, panvk v1.1.9, 12-17) lost the GPU in
//   battle twice, 20 and 110 frames after auto stepped from 70 to 60 %, after a whole battle at 70 %. Arm's own driver was never seen to do that, and a slow Mali
//   needs the lower steps, so it has them until it loses the GPU under 70 % itself: the start after that sets DM_NR_RES_MALI_MIN=0.7 (android_main.c, nr_fallback.h
//   nr_fallback_scale). Set, by that or in env.txt (0.25 .. 1), it holds for a fixed scale too (nr_res_frame). Before the device: DM_NR_RES_MIN
static float mali_floor(void) {   // 0: none
    static float v = -1; if (v >= 0) return v; if (!N.dev) return 0;
    const char *e = getenv("DM_NR_RES_MALI_MIN"); float f = e && *e ? (float)atof(e) : nr_arm_own_driver() ? 0 : 0.7f; if (!(f >= 0)) f = 0; if (f > 1) f = 1;
    v = N.props.vendorID == 0x13B5 ? f : 0;
    if (v > g_res_min + 0.001f) NLOG("resolution scale: not under %d %% on this Mali (%s)", (int)(v * 100 + 0.5f), e && *e ? "DM_NR_RES_MALI_MIN" : "PanVK lost the GPU under 70 % on a G610; DM_NR_RES_MALI_MIN");
    return v;
}
float nr_res_floor(void) { if (g_res_cur < 0) res_init(); float m = mali_floor(); return g_res_min > m ? g_res_min : m; }
void nr_res_frame(void) {
    grave_tick(); nr_pool_late_frame();
    if (g_nr_sub || !N.dev) return;
    if (atomic_exchange(&g_half_want, 0)) {   // (targets newly marked half: made so now, at half of the current scale)
        float f = g_res_cur < 0 ? 1 : g_res_cur; VkCommandBuffer cb = nr_once_begin(); int n = 0;
        for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->half && x->img) n += res_remake(x, img_f(x, f), cb, NULL);
        nr_once_end(cb); if (n) nr_rp_drop_view_fbs();
        NLOG("resolution scale: %d target%s kept at half the 3D targets' scale (DM_GR_HALF)", n, n == 1 ? "" : "s"); }
    if (atomic_load(&g_rp.state) == 2) { res_apply_with(g_rp.f, 1); return; }   // (the helper's images ready: swapped in now)
    float hs = res_host();
    if (hs > 0) { float want = (float)(int)(hs * 20 + 0.5f) / 20; if (want > 0.99f) want = 1; if (want < 0.25f) want = 0.25f; if (want < mali_floor()) want = mali_floor();   // (the settings' scale: the ceiling under auto)
        if (!__atomic_load_n(&g_res_auto, __ATOMIC_RELAXED) ? want != g_res_cur : g_res_cur > want + 0.001f) { res_request(want); return; } }
    if (g_res_cur < mali_floor() - 0.001f) { res_request(mali_floor()); return; }   // (started under it: a learned or fixed scale)
    if (!__atomic_load_n(&g_res_auto, __ATOMIC_RELAXED)) return;
    static double sum; static int n, up_ok, cool; static double budget0 = -1;
    if (budget0 < 0) { double budget; const char *b = getenv("DM_NR_RES_BUDGET"), *t = getenv("DM_FPS_TARGET"); const char *cp = getenv("DM_FPS_CAP"); budget = b ? atof(b) : 1000.0 / (cp && atoi(cp) == 40 ? 40 : t && atoi(t) == 60 ? 60 : 30); if (budget < 4) budget = 33.3; budget0 = budget; }
    double g = nr_gpu_last_ms(); if (g > 0 && g < 1000) { sum += g; n++; }
    if (n < 60) return;
    double avg = sum / n; sum = 0; n = 0;
    if (cool > 0) { cool--; return; }
    double budget = budget0 * atomic_load(&g_res_heat);
    int k = 0; while (k + 1 < (int)(sizeof RES_STEPS / sizeof *RES_STEPS) && RES_STEPS[k] > g_res_cur + 0.001f) k++;
    float down = k + 1 < (int)(sizeof RES_STEPS / sizeof *RES_STEPS) ? RES_STEPS[k + 1] : g_res_cur, up = k > 0 ? RES_STEPS[k - 1] : 1.0f;
    if (avg > 0.9 * budget && shadow_half_mode() < 0 && !g_shadow_half) { NLOG("resolution scale: GPU %.1f ms of %.1f: shadow maps every other frame first", avg, budget); g_shadow_half = 1; up_ok = 0; cool = 1; return; }
    float lo = nr_res_floor();
    if (avg > 0.9 * budget && down >= lo - 0.001f && down < g_res_cur) { NLOG("resolution scale: GPU %.1f ms of %.1f: lower", avg, budget); res_request(down); up_ok = 0; cool = 1; return; }
    double r = (double)up * up / ((double)g_res_cur * g_res_cur);   // (the pixels a step up adds; the GPU's time grows less than that, so this errs on staying)
    if (hs > 0 && up > hs + 0.001f) up = g_res_cur;   // (not above the settings' scale)
    if (avg < 0.6 * budget && avg * r < 0.8 * budget && up > g_res_cur) { if (++up_ok >= 3) { NLOG("resolution scale: GPU %.1f ms of %.1f: higher", avg, budget); res_request(up); up_ok = 0; cool = 2; } }
    else if (up <= g_res_cur && g_shadow_half && avg < 0.6 * budget && avg * 1.2 < 0.8 * budget) { if (++up_ok >= 3) { NLOG("resolution scale: GPU %.1f ms of %.1f: shadow maps every frame again", avg, budget); g_shadow_half = 0; up_ok = 0; cool = 2; } }   // (the map's share counted as 20 %)
    else up_ok = 0;
}
