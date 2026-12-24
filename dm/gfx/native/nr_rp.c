// Native renderer: render passes and framebuffers in place of dynamic rendering (nr_rp_on).
//
// Why: Adreno's vkCmdBeginRendering allocates a large block (calloc → mmap) on every pass: 11 % of the game renderer's thread on the S25+ (11-30 simpleperf), with
// 163 passes a field frame. The older engine's Q_NO_DYNREN made the same switch on Adreno ("a third of the replay's CPU"). Passes here keep everything that
// dynamic rendering did: every image stays in GENERAL (no layout transitions: initial, subpass and final layouts are all GENERAL), the barriers stay outside
// the pass (nr_barrier_all), vkCmdClearAttachments indexes the same colour slots, and the colour count is the pass's (P.ncolor: its last real target), with
// VK_ATTACHMENT_UNUSED for the empty slots before it.
//
// Three caches, all for the run:
// - compatible passes (nr_rp_compat): colour formats (0: unused slot), colour count, depth / stencil format, samples. Pipelines are made against these
//   (nr_shader.c) and secondaries inherit them (gr_vk.c); Vulkan's compatibility ignores load / store ops, so one pipeline serves every pass of that shape.
// - passes (nr_rp_begin): the shape plus each attachment's load and store ops (STORE_OP_DONT_CARE for stores left out, nr_exec.c st_skip; depth and
//   stencil ops apart).
// - framebuffers: imageless (Vulkan 1.2 imagelessFramebuffer), keyed by size, layers and each attachment's image description (flags, usage, size, layers,
//   view formats), so the image views (made and freed by nr_tex.c) can come and go without a framebuffer ever holding one.
// On: DM_NR_RENDERPASS=1 / 0; unset: Adreno. Never without imageless framebuffers (the device's Vulkan 1.2 feature): dynamic rendering as before then.
#include "nr.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
// (pipelines are made on other threads too, outside nr_shader.c's lock, while passes begin: both caches under one lock, the rare makes included)
static pthread_mutex_t g_rpmu = PTHREAD_MUTEX_INITIALIZER;

int nr_rp_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("DM_NR_RENDERPASS");
        int want = e && *e ? strcmp(e, "0") != 0 : strstr(N.props.deviceName, "Adreno") != NULL;
        v = want || !N.dynren;   // (framebuffers hold their views: no Vulkan 1.2 needed; a GPU without dynamic rendering has only these)
        NLOG("[nr] passes: %s (DM_NR_RENDERPASS %s%s)", v ? "render passes and framebuffers" : "dynamic rendering", e && *e ? e : "unset: Adreno only", N.dynren ? "" : "; no dynamic rendering on this GPU");
    }
    return v;
}

typedef struct { uint32_t cfmt[8], ncolor, dfmt, samples; uint8_t ld[8], st[8], dld, dst, sld, sst; } rp_key;   // (ops all 0 for a compatible pass; a load or store op NONE kept as 3: ld8 / ld_vk, op8 / st_vk)
static uint8_t ld8(uint32_t op) { return op == VK_ATTACHMENT_LOAD_OP_NONE_EXT ? 3 : (uint8_t)op; }
static VkAttachmentLoadOp ld_vk(uint8_t op) { return op == 3 ? VK_ATTACHMENT_LOAD_OP_NONE_EXT : (VkAttachmentLoadOp)op; }
static uint8_t op8(uint32_t op) { return op == VK_ATTACHMENT_STORE_OP_NONE ? 3 : (uint8_t)op; }
static VkAttachmentStoreOp st_vk(uint8_t op) { return op == 3 ? VK_ATTACHMENT_STORE_OP_NONE : (VkAttachmentStoreOp)op; }
typedef struct rp_ent { rp_key k; VkRenderPass rp; struct rp_ent *next; } rp_ent;
enum { RPH = 256 };
static rp_ent *g_rp[RPH];
static uint32_t hash_bytes(const void *p, size_t n) { const uint8_t *b = p; uint32_t h = 2166136261u; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; } return h; }
static int fmt_has_depth(uint32_t f) { return nr_fmt_depth((VkFormat)f); }
static int fmt_has_stencil(uint32_t f) { return nr_fmt_stencil((VkFormat)f); }

static VkRenderPass rp_make(const rp_key *k) {
    VkAttachmentDescription ad[9]; VkAttachmentReference cr[8], dr; uint32_t na = 0;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        if (!k->cfmt[i]) { cr[i] = (VkAttachmentReference){ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL }; continue; }
        ad[na] = (VkAttachmentDescription){ .format = (VkFormat)k->cfmt[i], .samples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1),
            .loadOp = ld_vk(k->ld[i]), .storeOp = st_vk(k->st[i]), .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
        cr[i] = (VkAttachmentReference){ na++, VK_IMAGE_LAYOUT_GENERAL };
    }
    int hasds = k->dfmt && (fmt_has_depth(k->dfmt) || fmt_has_stencil(k->dfmt));
    if (hasds) {
        ad[na] = (VkAttachmentDescription){ .format = (VkFormat)k->dfmt, .samples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1),
            .loadOp = fmt_has_depth(k->dfmt) ? ld_vk(k->dld) : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = fmt_has_depth(k->dfmt) ? st_vk(k->dst) : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .stencilLoadOp = fmt_has_stencil(k->dfmt) ? ld_vk(k->sld) : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = fmt_has_stencil(k->dfmt) ? st_vk(k->sst) : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
        dr = (VkAttachmentReference){ na++, VK_IMAGE_LAYOUT_GENERAL };
    }
    VkSubpassDescription sp = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = k->ncolor, .pColorAttachments = k->ncolor ? cr : NULL, .pDepthStencilAttachment = hasds ? &dr : NULL };
    VkRenderPassCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = na ? ad : NULL, .subpassCount = 1, .pSubpasses = &sp };
    VkRenderPass rp = VK_NULL_HANDLE;
    VkResult r = nrv.vkCreateRenderPass(N.dev, &ci, NULL, &rp);
    if (r) { NRED_ONCE(143, "render pass (colour %u %u %u %u x%u, depth %u, %u samples) not made (%d)", k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3], k->ncolor, k->dfmt, k->samples, r); return VK_NULL_HANDLE; }
    return rp;
}
static VkRenderPass rp_get(const rp_key *k) {
    uint32_t h = hash_bytes(k, sizeof *k) % RPH;
    pthread_mutex_lock(&g_rpmu);
    for (rp_ent *e = g_rp[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) { VkRenderPass rp = e->rp; pthread_mutex_unlock(&g_rpmu); return rp; }
    VkRenderPass rp = rp_make(k);
    rp_ent *e = rp ? calloc(1, sizeof *e) : NULL;
    if (e) { e->k = *k; e->rp = rp; e->next = g_rp[h]; g_rp[h] = e; }
    pthread_mutex_unlock(&g_rpmu);
    return rp;
}
static void key_shape(rp_key *k, const uint32_t *cfmt, uint32_t ncolor, uint32_t dfmt, uint32_t samples) {
    memset(k, 0, sizeof *k); if (ncolor > 8) ncolor = 8;
    for (uint32_t i = 0; i < ncolor; i++) k->cfmt[i] = cfmt[i];
    k->ncolor = ncolor; k->dfmt = dfmt && (fmt_has_depth(dfmt) || fmt_has_stencil(dfmt)) ? dfmt : 0; k->samples = samples ? samples : 1;
}
VkRenderPass nr_rp_compat(const uint32_t *cfmt, uint32_t ncolor, uint32_t dfmt, uint32_t samples) {
    rp_key k; key_shape(&k, cfmt, ncolor, dfmt, samples);
    for (int i = 0; i < 8; i++) { k.ld[i] = VK_ATTACHMENT_LOAD_OP_LOAD; k.st[i] = VK_ATTACHMENT_STORE_OP_STORE; }
    k.dld = k.sld = VK_ATTACHMENT_LOAD_OP_LOAD; k.dst = k.sst = VK_ATTACHMENT_STORE_OP_STORE;
    return rp_get(&k);
}

// ---------- Imageless framebuffers ----------
typedef struct { uint32_t flags, usage, w, h, layers, fmt, nvf, vf1; } fb_att;
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; fb_att a[9]; } fb_key;
typedef struct fb_ent { fb_key k; VkFramebuffer fb; struct fb_ent *next; } fb_ent;
enum { FBH = 512 };
static fb_ent *g_fb[FBH];
static uint64_t g_nfb;
static VkFramebuffer fb_get(const fb_key *k) {
    uint32_t h = hash_bytes(k, sizeof *k) % FBH;
    pthread_mutex_lock(&g_rpmu);
    for (fb_ent *e = g_fb[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) { VkFramebuffer fb = e->fb; pthread_mutex_unlock(&g_rpmu); return fb; }
    VkFramebufferAttachmentImageInfo ai[9]; VkFormat vf[9][2];
    for (uint32_t i = 0; i < k->na; i++) {
        const fb_att *a = &k->a[i]; vf[i][0] = (VkFormat)a->fmt; vf[i][1] = (VkFormat)a->vf1;
        ai[i] = (VkFramebufferAttachmentImageInfo){ .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, .flags = a->flags, .usage = a->usage, .width = a->w, .height = a->h,
            .layerCount = a->layers, .viewFormatCount = a->nvf, .pViewFormats = a->nvf ? vf[i] : NULL };
    }
    VkFramebufferAttachmentsCreateInfo fa = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, .attachmentImageInfoCount = k->na, .pAttachmentImageInfos = k->na ? ai : NULL };
    VkFramebufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .pNext = &fa, .flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, .renderPass = k->rp, .attachmentCount = k->na,
        .width = k->w, .height = k->h, .layers = k->layers };
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkResult r = nrv.vkCreateFramebuffer(N.dev, &ci, NULL, &fb);
    if (r) { pthread_mutex_unlock(&g_rpmu); NRED_ONCE(142, "framebuffer %ux%u x%u (%u attachments) not made (%d)", k->w, k->h, k->layers, k->na, r); return VK_NULL_HANDLE; }
    fb_ent *e = calloc(1, sizeof *e);
    if (e) { e->k = *k; e->fb = fb; e->next = g_fb[h]; g_fb[h] = e; }
    uint64_t n = ++g_nfb;
    pthread_mutex_unlock(&g_rpmu);
    if (n % 500 == 0) NLOG("[nr] %llu framebuffers made", (unsigned long long)n);
    return fb;
}
// ---------- Framebuffers holding their views (the default) ----------
// Adreno's vkCmdBeginRenderPass with an imageless framebuffer allocates and clears a block on every pass (the attachments it is handed each time):
// nr_rp_begin was 378 of the replay thread's samples in a 10 s field profile (12-01 simpleperf, S25+) against 81 for the older engine's passes, whose
// framebuffers hold their views. Views here are never destroyed (nr_tex.c keeps every image and view for the run), so a framebuffer keyed by its views'
// handles cannot go stale. DM_NR_FB_IMAGELESS=1: imageless as before.
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; VkImageView v[9]; } fbv_key;
typedef struct fbv_ent { fbv_key k; VkFramebuffer fb; struct fbv_ent *next; } fbv_ent;
enum { FBVH = 2048 };
static fbv_ent *g_fbv[FBVH];
static int imageless_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_FB_IMAGELESS"); on = e && atoi(e) > 0 && N.imageless; if (on) NLOG("[nr] imageless framebuffers (DM_NR_FB_IMAGELESS)"); } return on; }
static VkFramebuffer fbv_get(const fbv_key *k) {
    uint32_t h = hash_bytes(k, sizeof *k) % FBVH;
    pthread_mutex_lock(&g_rpmu);
    for (fbv_ent *e = g_fbv[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) { VkFramebuffer fb = e->fb; pthread_mutex_unlock(&g_rpmu); return fb; }
    VkFramebufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = k->rp, .attachmentCount = k->na, .pAttachments = k->na ? k->v : NULL,
        .width = k->w, .height = k->h, .layers = k->layers };
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkResult r = nrv.vkCreateFramebuffer(N.dev, &ci, NULL, &fb);
    if (r) { pthread_mutex_unlock(&g_rpmu); NRED_ONCE(143, "framebuffer %ux%u x%u (%u views) not made (%d)", k->w, k->h, k->layers, k->na, r); return VK_NULL_HANDLE; }
    fbv_ent *e = calloc(1, sizeof *e);
    if (e) { e->k = *k; e->fb = fb; e->next = g_fbv[h]; g_fbv[h] = e; }
    uint64_t n = ++g_nfb;
    pthread_mutex_unlock(&g_rpmu);
    if (n % 500 == 0) NLOG("[nr] %llu framebuffers made", (unsigned long long)n);
    return fb;
}
void nr_grave_add(int kind, uint64_t h, uint64_t h2);
void nr_rp_drop_view_fbs(void) {   // (resolution scale remade images: their views are going, and with them every framebuffer that held one)
    pthread_mutex_lock(&g_rpmu);
    for (int h = 0; h < FBVH; h++) { fbv_ent *e = g_fbv[h]; g_fbv[h] = NULL; while (e) { fbv_ent *nx = e->next; if (e->fb) nr_grave_add(2, (uint64_t)(uintptr_t)e->fb, 0); free(e); e = nx; } }
    pthread_mutex_unlock(&g_rpmu);
}
static void att_desc(fb_att *a, const nr_img *x, uint32_t fmt, uint32_t w, uint32_t h, uint32_t layers) {
    memset(a, 0, sizeof *a);
    a->flags = x->cflags; a->w = w; a->h = h; a->layers = layers; a->fmt = fmt;
    a->usage = nr_view_usage(x, (VkFormat)fmt);   // (a reinterpreting view has fewer usages: they must match, nr_tex.c)
    // the image's view formats as it was made (nr_tex.c): its format and twin when listed (fixed 2), else the view's format alone
    if (x->fixed == 2) { a->fmt = x->fmt; a->vf1 = x->twin; a->nvf = 2; }
    else a->nvf = 1;   // (no list: the view's own format, which must be among the framebuffer's, VUID-VkFramebufferCreateInfo-flags-03205)
}

// Begins the pass that ri describes (as for vkCmdBeginRendering: colour slots up to ri->colorAttachmentCount, an empty slot's view VK_NULL_HANDLE) as a render pass.
// cfmt / dfmt / samples: the pass's shape as the pipelines see it; ax / aw / ah / al: slot 0-7 colour, 8 depth / stencil: the image and the view's size and layers.
// 0: not begun (the caller begins dynamic rendering instead).
int nr_rp_begin(VkCommandBuffer cb, const VkRenderingInfo *ri, const uint32_t *cfmt, uint32_t dfmt, uint32_t samples, nr_img *const ax[9],
                const uint32_t aw[9], const uint32_t ah[9], const uint32_t al[9], VkSubpassContents contents) {
    return nr_rp_begin_fb(cb, ri, cfmt, dfmt, samples, ax, aw, ah, al, contents, 0, 0);
}
// fbw / fbh: the framebuffer's size when the render area is smaller than the pass (gr_vk.c DM_GR_AREA); 0: the render area's (offset 0)
int nr_rp_begin_fb(VkCommandBuffer cb, const VkRenderingInfo *ri, const uint32_t *cfmt, uint32_t dfmt, uint32_t samples, nr_img *const ax[9],
                   const uint32_t aw[9], const uint32_t ah[9], const uint32_t al[9], VkSubpassContents contents, uint32_t fbw, uint32_t fbh) {
    rp_key k; uint32_t ncolor = ri->colorAttachmentCount;
    uint32_t cf[8] = { 0 }; for (uint32_t i = 0; i < ncolor && i < 8; i++) cf[i] = ri->pColorAttachments[i].imageView && ax[i] ? cfmt[i] : 0;
    const VkRenderingAttachmentInfo *dsa = ri->pDepthAttachment ? ri->pDepthAttachment : ri->pStencilAttachment;
    uint32_t df = dsa && dsa->imageView && ax[8] ? dfmt : 0;
    key_shape(&k, cf, ncolor, df, samples);
    for (uint32_t i = 0; i < k.ncolor; i++) if (k.cfmt[i]) { k.ld[i] = ld8(ri->pColorAttachments[i].loadOp); k.st[i] = op8(ri->pColorAttachments[i].storeOp); }
    if (k.dfmt) {
        const VkRenderingAttachmentInfo *d = ri->pDepthAttachment ? ri->pDepthAttachment : dsa, *s = ri->pStencilAttachment ? ri->pStencilAttachment : dsa;
        k.dld = ld8(d->loadOp); k.dst = op8(d->storeOp); k.sld = ld8(s->loadOp); k.sst = op8(s->storeOp);
    }
    VkRenderPass rp = rp_get(&k), crp = nr_rp_compat(cf, k.ncolor, k.dfmt, k.samples); if (!rp || !crp) return 0;
    fb_key fk; memset(&fk, 0, sizeof fk);
    fk.rp = crp; fk.w = fbw ? fbw : ri->renderArea.extent.width; fk.h = fbh ? fbh : ri->renderArea.extent.height; fk.layers = ri->layerCount ? ri->layerCount : 1;
    VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
    for (uint32_t i = 0; i < k.ncolor; i++) if (k.cfmt[i]) {
        att_desc(&fk.a[na], ax[i], k.cfmt[i], aw[i], ah[i], al[i]); views[na] = ri->pColorAttachments[i].imageView; cv[na] = ri->pColorAttachments[i].clearValue; na++; }
    if (k.dfmt) {
        att_desc(&fk.a[na], ax[8], k.dfmt, aw[8], ah[8], al[8]); views[na] = dsa->imageView;
        cv[na].depthStencil = dsa->clearValue.depthStencil;
        if (ri->pDepthAttachment) cv[na].depthStencil.depth = ri->pDepthAttachment->clearValue.depthStencil.depth;
        if (ri->pStencilAttachment) cv[na].depthStencil.stencil = ri->pStencilAttachment->clearValue.depthStencil.stencil;
        na++; }
    fk.na = na;
    int il = imageless_on(); VkFramebuffer fb;
    if (il) fb = fb_get(&fk);
    else { fbv_key vk; memset(&vk, 0, sizeof vk); vk.rp = crp; vk.w = fk.w; vk.h = fk.h; vk.layers = fk.layers; vk.na = na; memcpy(vk.v, views, na * sizeof *views); fb = fbv_get(&vk); }
    if (!fb) return 0;
    VkRenderPassAttachmentBeginInfo ab = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, .attachmentCount = na, .pAttachments = na ? views : NULL };
    VkRenderPassBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .pNext = il ? &ab : NULL, .renderPass = rp, .framebuffer = fb, .renderArea = ri->renderArea,
        .clearValueCount = na, .pClearValues = na ? cv : NULL };
    nrv.vkCmdBeginRenderPass(cb, &bi, contents);
    return 1;
}
void nr_rp_end(VkCommandBuffer cb) { nrv.vkCmdEndRenderPass(cb); }
