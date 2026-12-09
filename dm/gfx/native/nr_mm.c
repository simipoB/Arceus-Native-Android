// nr_mm.c: DM_NR_MM=<folder> (a PC test, golden players): what Mali would pay for a frame, measured without a Mali phone.
// Every vkCmd* goes through nrv, so its functions are wrapped here (nr_mm_install, after nr_mt_install) and the frame's facts are written out as text; the costs
// are worked out by dm/gfx/tools/mali_model.py (Arm's offline compiler for each shader, a tile-memory model for each pass). Written per submission:
//   pass <id> <cb> rp|dyn area <x> <y> <w> <h>                                     a pass begins
//   att <id> c<i>|d|s <vkformat> <w> <h> <samples> <load> <store> <image> [resolve] each of its attachments (load / store: Vulkan's op values; store NONE = 1000301000)
//   samp <id> <image> <kind>                                                       an image a draw of the pass reads (kind: Vulkan's descriptor type), once per pass
//   draw <id> <vs> <fs> <vs_inv> <prims> <fs_inv>                                  each draw (shader hashes; counts from a pipeline-statistics query around it)
//   disp <x> <y> <z> <cs>                                                           each dispatch (outside passes)
//   xfer <kind> <bytes>                                                             copies, blits, clears outside passes (bytes moved, roughly)
//   sub                                                                             a submission ended (the counts above belong to it)
//   frame                                                                           golden_play DM_GOLDEN_REPEAT: a repeated frame begins
// Shaders: <folder>/<hash>.spv once each. Needs inline recording (no DM_GR_CACHE), DM_NR_MT off, and host query reset (Vulkan 1.2): else it says so and stays off.
// Not for phones: every submission waits for the GPU.
#include "nr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_f; static char g_dir[512]; static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static nr_vkfn R;   // the functions this file wraps
static VkQueryPool g_qp; static PFN_vkCmdBeginQuery p_bq; static PFN_vkCmdEndQuery p_eq; static PFN_vkResetQueryPool p_hreset;
enum { QN = 65536 };
static uint32_t g_nq; static struct { uint64_t vs, fs; uint32_t pass; } g_qm[QN];
static uint32_t g_pass_id;

// ---------- handle tables (open addressing, never shrink: a golden run makes a few thousand of each) ----------
typedef struct { uint64_t k; uint64_t a, b; uint32_t fmt, w, h, s, mip, lay; void *x; } ent;
typedef struct { ent *e; size_t cap, n; } tab;
static ent *tab_get(tab *t, uint64_t k, int add) {
    if (!k) return NULL;
    if (add && (t->n + 1) * 2 > t->cap) { size_t oc = t->cap; ent *oe = t->e; t->cap = oc ? oc * 2 : 4096; t->e = calloc(t->cap, sizeof *t->e); t->n = 0;
        for (size_t i = 0; i < oc; i++) if (oe[i].k) { ent *d = tab_get(t, oe[i].k, 1); uint64_t kk = d->k; *d = oe[i]; d->k = kk; } free(oe); }
    if (!t->cap) return NULL;
    size_t i = (size_t)(k * 0x9e3779b97f4a7c15ull >> 20) & (t->cap - 1);
    for (;; i = (i + 1) & (t->cap - 1)) { if (t->e[i].k == k) return &t->e[i]; if (!t->e[i].k) { if (!add) return NULL; t->e[i].k = k; t->n++; return &t->e[i]; } }
}
static tab T_mod, T_pipe, T_img, T_view, T_rp, T_fb, T_cb;   // module: a = hash; pipe: a = vs, b = fs (compute: a = cs); img / view: format, size; cb: a = bound graphics pipe, b = pass id

static uint64_t fnv(const void *p, size_t n) { const uint8_t *b = p; uint64_t h = 0xcbf29ce484222325ull; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; } return h; }
static uint64_t spv_hash(const uint32_t *code, size_t bytes) {
    uint64_t h = fnv(code, bytes);
    char p[640]; snprintf(p, sizeof p, "%s/%016llx.spv", g_dir, (unsigned long long)h);
    FILE *f = fopen(p, "rb"); if (f) fclose(f); else if ((f = fopen(p, "wb"))) { fwrite(code, 1, bytes, f); fclose(f); }
    return h;
}

// ---------- creation ----------
static VKAPI_ATTR VkResult VKAPI_CALL w_csm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    VkResult r = R.vkCreateShaderModule(d, ci, a, m);
    if (r == VK_SUCCESS) { pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_mod, (uint64_t)*m, 1); e->a = spv_hash(ci->pCode, ci->codeSize); pthread_mutex_unlock(&g_mu); }
    return r;
}
static uint64_t stage_hash(const VkPipelineShaderStageCreateInfo *s) {   // (a module, or its code chained in the stage itself)
    if (s->module) { ent *e = tab_get(&T_mod, (uint64_t)s->module, 0); return e ? e->a : 0; }
    for (const VkBaseInStructure *p = s->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) { const VkShaderModuleCreateInfo *m = (const void *)p; return spv_hash(m->pCode, m->codeSize); }
    return 0;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_cgp(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = R.vkCreateGraphicsPipelines(d, c, n, ci, a, p);
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < n; i++) { if (!p[i]) continue; ent *e = tab_get(&T_pipe, (uint64_t)p[i], 1); e->a = e->b = 0;
        for (uint32_t j = 0; j < ci[i].stageCount; j++) { const VkPipelineShaderStageCreateInfo *s = &ci[i].pStages[j];
            if (s->stage == VK_SHADER_STAGE_VERTEX_BIT) e->a = stage_hash(s); else if (s->stage == VK_SHADER_STAGE_FRAGMENT_BIT) e->b = stage_hash(s); } }
    pthread_mutex_unlock(&g_mu);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_ccp(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = R.vkCreateComputePipelines(d, c, n, ci, a, p);
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < n; i++) if (p[i]) { ent *e = tab_get(&T_pipe, (uint64_t)p[i], 1); e->a = stage_hash(&ci[i].stage); e->b = 0; }
    pthread_mutex_unlock(&g_mu);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_ci(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *im) {
    VkResult r = R.vkCreateImage(d, ci, a, im);
    if (r == VK_SUCCESS) { pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_img, (uint64_t)*im, 1); e->fmt = ci->format; e->w = ci->extent.width; e->h = ci->extent.height; e->s = ci->samples; pthread_mutex_unlock(&g_mu); }
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_civ(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v) {
    VkResult r = R.vkCreateImageView(d, ci, a, v);
    if (r == VK_SUCCESS) { pthread_mutex_lock(&g_mu); ent *im = tab_get(&T_img, (uint64_t)ci->image, 0); ent *e = tab_get(&T_view, (uint64_t)*v, 1);
        uint32_t m = ci->subresourceRange.baseMipLevel; e->fmt = ci->format; e->mip = m; e->lay = ci->subresourceRange.layerCount; e->a = (uint64_t)ci->image;
        e->w = im ? (im->w >> m ? im->w >> m : 1) : 0; e->h = im ? (im->h >> m ? im->h >> m : 1) : 0; e->s = im ? im->s : 1; pthread_mutex_unlock(&g_mu); }
    return r;
}
// render passes: each attachment's format and ops kept (up to 9), in an allocation the entry points to
typedef struct { uint32_t n; VkAttachmentDescription d[9]; int32_t role[9]; } rp_info;   // role: colour slot, or -1 depth / stencil, -2 resolve / unused
static VKAPI_ATTR VkResult VKAPI_CALL w_crp(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *rp) {
    VkResult r = R.vkCreateRenderPass(d, ci, a, rp);
    if (r == VK_SUCCESS) { rp_info *x = calloc(1, sizeof *x); x->n = ci->attachmentCount < 9 ? ci->attachmentCount : 9;
        for (uint32_t i = 0; i < x->n; i++) { x->d[i] = ci->pAttachments[i]; x->role[i] = -2; }
        if (ci->subpassCount) { const VkSubpassDescription *s = &ci->pSubpasses[0];
            for (uint32_t i = 0; i < s->colorAttachmentCount; i++) { uint32_t k = s->pColorAttachments[i].attachment; if (k < x->n) x->role[k] = (int32_t)i; }
            if (s->pDepthStencilAttachment && s->pDepthStencilAttachment->attachment < x->n) x->role[s->pDepthStencilAttachment->attachment] = -1; }
        pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_rp, (uint64_t)*rp, 1); e->a = (uint64_t)(uintptr_t)x; pthread_mutex_unlock(&g_mu); }
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_cfb(VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *fb) {
    VkResult r = R.vkCreateFramebuffer(d, ci, a, fb);
    if (r == VK_SUCCESS) { uint64_t *v = calloc(10, sizeof *v); v[0] = (ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) ? 0 : ci->attachmentCount;
        for (uint32_t i = 0; i < v[0] && i < 9; i++) v[1 + i] = (uint64_t)ci->pAttachments[i];
        pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_fb, (uint64_t)*fb, 1); e->a = (uint64_t)(uintptr_t)v; pthread_mutex_unlock(&g_mu); }
    return r;
}

// ---------- descriptors: which images each set holds (binding * 16 + element, 256 slots), so a draw's reads can be named ----------
typedef struct { uint64_t img[256]; uint8_t kind[256]; } set_imgs;
typedef struct { VkDescriptorSet set[8]; uint64_t push[64]; uint8_t pkind[64]; uint32_t npush, pass; uint64_t seen[512]; } cb_st;   // seen: this pass's images already written
static tab T_set;
static int img_kind(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; }
static uint64_t view_img(VkImageView v) { ent *e = tab_get(&T_view, (uint64_t)v, 0); return e ? e->a : 0; }
static VKAPI_ATTR void VKAPI_CALL w_uds(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < nw; i++) { if (!img_kind(w[i].descriptorType) || !w[i].pImageInfo || w[i].dstBinding >= 16) continue;
        ent *e = tab_get(&T_set, (uint64_t)w[i].dstSet, 1); if (!e->x) e->x = calloc(1, sizeof(set_imgs)); set_imgs *si = e->x;
        for (uint32_t j = 0; j < w[i].descriptorCount; j++) { uint32_t k = w[i].dstBinding * 16 + w[i].dstArrayElement + j; if (k >= 256) break;
            si->img[k] = view_img(w[i].pImageInfo[j].imageView); si->kind[k] = (uint8_t)w[i].descriptorType; } }
    pthread_mutex_unlock(&g_mu);
    R.vkUpdateDescriptorSets(d, nw, w, nc, c);
}
static cb_st *cbst(VkCommandBuffer cb) { ent *e = tab_get(&T_cb, (uint64_t)cb, 1); if (!e->x) e->x = calloc(1, sizeof(cb_st)); return e->x; }   // (under g_mu)
static VKAPI_ATTR void VKAPI_CALL w_bds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *sets, uint32_t nd, const uint32_t *dyn) {
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) { pthread_mutex_lock(&g_mu); cb_st *x = cbst(cb); for (uint32_t i = 0; i < n && first + i < 8; i++) x->set[first + i] = sets[i]; pthread_mutex_unlock(&g_mu); }
    R.vkCmdBindDescriptorSets(cb, bp, l, first, n, sets, nd, dyn);
}
static VKAPI_ATTR void VKAPI_CALL w_pds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t set, uint32_t nw, const VkWriteDescriptorSet *w) {
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) { pthread_mutex_lock(&g_mu); cb_st *x = cbst(cb); x->npush = 0;
        for (uint32_t i = 0; i < nw; i++) if (img_kind(w[i].descriptorType) && w[i].pImageInfo) for (uint32_t j = 0; j < w[i].descriptorCount && x->npush < 64; j++) {
            x->pkind[x->npush] = (uint8_t)w[i].descriptorType; x->push[x->npush++] = view_img(w[i].pImageInfo[j].imageView); }
        pthread_mutex_unlock(&g_mu); }
    R.vkCmdPushDescriptorSetKHR(cb, bp, l, set, nw, w);
}
static void samp_one(cb_st *x, uint32_t pass, uint64_t img, int kind) {   // (under g_mu)
    if (!img) return;
    size_t h = (size_t)(img * 0x9e3779b97f4a7c15ull >> 40) & 511;
    for (int n = 0; n < 512; n++, h = (h + 1) & 511) { if (x->seen[h] == img) return; if (!x->seen[h]) { x->seen[h] = img; break; } }
    fprintf(g_f, "samp %u %llx %d\n", pass, (unsigned long long)img, kind);
}
static void samp_draw(VkCommandBuffer cb, uint32_t pass) {   // (under g_mu) the images of the bound sets and pushes, once per pass
    cb_st *x = cbst(cb); if (x->pass != pass) { memset(x->seen, 0, sizeof x->seen); x->pass = pass; }
    for (int s = 0; s < 8; s++) { ent *e = x->set[s] ? tab_get(&T_set, (uint64_t)x->set[s], 0) : NULL; if (!e || !e->x) continue; set_imgs *si = e->x;
        for (int k = 0; k < 256; k++) if (si->img[k]) samp_one(x, pass, si->img[k], si->kind[k]); }
    for (uint32_t k = 0; k < x->npush; k++) samp_one(x, pass, x->push[k], x->pkind[k]);
}

// ---------- recording ----------
static void att_line(uint32_t pass, const char *role, VkImageView v, uint32_t ld, uint32_t st, int resolve) {
    ent *e = tab_get(&T_view, (uint64_t)v, 0);
    char ls[16] = ""; if (e && e->lay > 1 && e->lay != VK_REMAINING_ARRAY_LAYERS) snprintf(ls, sizeof ls, " L%u", e->lay);   // (a layered view: its layers all loaded / stored)
    fprintf(g_f, "att %u %s %u %u %u %u %u %u %llx%s%s\n", pass, role, e ? e->fmt : 0, e ? e->w : 0, e ? e->h : 0, e ? e->s : 1, ld, st, (unsigned long long)(e ? e->a : 0), resolve ? " resolve" : "", ls);
}
static void pass_cb(VkCommandBuffer cb, uint32_t id) { ent *e = tab_get(&T_cb, (uint64_t)cb, 1); e->b = id; }
static VKAPI_ATTR void VKAPI_CALL w_br(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    pthread_mutex_lock(&g_mu); uint32_t id = ++g_pass_id; pass_cb(cb, id);
    fprintf(g_f, "pass %u %llx dyn area %d %d %u %u\n", id, (unsigned long long)(uintptr_t)cb, ri->renderArea.offset.x, ri->renderArea.offset.y, ri->renderArea.extent.width, ri->renderArea.extent.height);
    for (uint32_t i = 0; i < ri->colorAttachmentCount; i++) { const VkRenderingAttachmentInfo *c = &ri->pColorAttachments[i]; if (!c->imageView) continue;
        char r[8]; snprintf(r, sizeof r, "c%u", i); att_line(id, r, c->imageView, c->loadOp, c->storeOp, 0);
        if (c->resolveImageView) att_line(id, r, c->resolveImageView, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE, 1); }
    if (ri->pDepthAttachment && ri->pDepthAttachment->imageView) att_line(id, "d", ri->pDepthAttachment->imageView, ri->pDepthAttachment->loadOp, ri->pDepthAttachment->storeOp, 0);
    if (ri->pStencilAttachment && ri->pStencilAttachment->imageView) att_line(id, "s", ri->pStencilAttachment->imageView, ri->pStencilAttachment->loadOp, ri->pStencilAttachment->storeOp, 0);
    pthread_mutex_unlock(&g_mu);
    R.vkCmdBeginRendering(cb, ri);
}
static VKAPI_ATTR void VKAPI_CALL w_brp(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    pthread_mutex_lock(&g_mu); uint32_t id = ++g_pass_id; pass_cb(cb, id);
    fprintf(g_f, "pass %u %llx rp area %d %d %u %u\n", id, (unsigned long long)(uintptr_t)cb, bi->renderArea.offset.x, bi->renderArea.offset.y, bi->renderArea.extent.width, bi->renderArea.extent.height);
    ent *re = tab_get(&T_rp, (uint64_t)bi->renderPass, 0), *fe = tab_get(&T_fb, (uint64_t)bi->framebuffer, 0);
    const rp_info *x = re ? (const rp_info *)(uintptr_t)re->a : NULL; const uint64_t *fv = fe ? (const uint64_t *)(uintptr_t)fe->a : NULL;
    const VkRenderPassAttachmentBeginInfo *ab = NULL;
    for (const VkBaseInStructure *p = bi->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) ab = (const void *)p;
    if (x) for (uint32_t i = 0; i < x->n; i++) {
        VkImageView v = ab && i < ab->attachmentCount ? ab->pAttachments[i] : fv && i < fv[0] ? (VkImageView)fv[1 + i] : VK_NULL_HANDLE;
        if (!v || x->role[i] == -2) continue;
        char r[8]; if (x->role[i] >= 0) snprintf(r, sizeof r, "c%d", x->role[i]); else strcpy(r, "d");
        att_line(id, r, v, x->d[i].loadOp, x->d[i].storeOp, 0);
        if (x->role[i] == -1 && x->d[i].stencilLoadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE) att_line(id, "s", v, x->d[i].stencilLoadOp, x->d[i].stencilStoreOp, 0); }
    pthread_mutex_unlock(&g_mu);
    R.vkCmdBeginRenderPass(cb, bi, c);
}
static VKAPI_ATTR void VKAPI_CALL w_bp(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS || bp == VK_PIPELINE_BIND_POINT_COMPUTE) { pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_cb, (uint64_t)cb, 1);
        if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) e->a = (uint64_t)p; else { e->w = (uint32_t)((uint64_t)p); e->h = (uint32_t)((uint64_t)p >> 32); } pthread_mutex_unlock(&g_mu); }
    R.vkCmdBindPipeline(cb, bp, p);
}
static int q_begin(VkCommandBuffer cb) {   // -1: no query (pool full)
    pthread_mutex_lock(&g_mu); int q = -1; ent *c = tab_get(&T_cb, (uint64_t)cb, 0);
    if (g_nq < QN) { q = (int)g_nq++; ent *p = c ? tab_get(&T_pipe, c->a, 0) : NULL; g_qm[q].vs = p ? p->a : 0; g_qm[q].fs = p ? p->b : 0; g_qm[q].pass = c ? (uint32_t)c->b : 0; if (c) samp_draw(cb, (uint32_t)c->b); }
    pthread_mutex_unlock(&g_mu);
    if (q >= 0) p_bq(cb, g_qp, (uint32_t)q, 0);
    return q;
}
static void q_end(VkCommandBuffer cb, int q) { if (q >= 0) p_eq(cb, g_qp, (uint32_t)q); }
static VKAPI_ATTR void VKAPI_CALL w_d(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { int q = q_begin(cb); R.vkCmdDraw(cb, a, b, c, d); q_end(cb, q); }
static VKAPI_ATTR void VKAPI_CALL w_di(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) { int q = q_begin(cb); R.vkCmdDrawIndexed(cb, a, b, c, d, e); q_end(cb, q); }
static VKAPI_ATTR void VKAPI_CALL w_din(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { int q = q_begin(cb); R.vkCmdDrawIndirect(cb, b, o, n, s); q_end(cb, q); }
static VKAPI_ATTR void VKAPI_CALL w_diin(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { int q = q_begin(cb); R.vkCmdDrawIndexedIndirect(cb, b, o, n, s); q_end(cb, q); }
static VKAPI_ATTR void VKAPI_CALL w_dinc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t n, uint32_t s) { int q = q_begin(cb); R.vkCmdDrawIndirectCount(cb, b, o, cbuf, co, n, s); q_end(cb, q); }
static VKAPI_ATTR void VKAPI_CALL w_diinc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t n, uint32_t s) { int q = q_begin(cb); R.vkCmdDrawIndexedIndirectCount(cb, b, o, cbuf, co, n, s); q_end(cb, q); }
static void disp_line(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    pthread_mutex_lock(&g_mu); ent *c = tab_get(&T_cb, (uint64_t)cb, 0); ent *p = c ? tab_get(&T_pipe, (uint64_t)c->w | (uint64_t)c->h << 32, 0) : NULL;
    fprintf(g_f, "disp %u %u %u %016llx\n", x, y, z, (unsigned long long)(p ? p->a : 0)); pthread_mutex_unlock(&g_mu);
}
static VKAPI_ATTR void VKAPI_CALL w_ds(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) { disp_line(cb, x, y, z); R.vkCmdDispatch(cb, x, y, z); }
static VKAPI_ATTR void VKAPI_CALL w_dsin(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o) { disp_line(cb, 0, 0, 0); R.vkCmdDispatchIndirect(cb, b, o); }
static void xfer(const char *k, uint64_t n) { pthread_mutex_lock(&g_mu); fprintf(g_f, "xfer %s %llu\n", k, (unsigned long long)n); pthread_mutex_unlock(&g_mu); }
static uint32_t fmt_bytes(uint32_t f);
static uint64_t img_bytes(VkImage im, uint32_t w, uint32_t h, uint32_t d) { ent *e = tab_get(&T_img, (uint64_t)im, 0); return (uint64_t)w * h * (d ? d : 1) * (e ? fmt_bytes(e->fmt) : 4); }
static VKAPI_ATTR void VKAPI_CALL w_cbuf(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { uint64_t t = 0; for (uint32_t i = 0; i < n; i++) t += r[i].size; xfer("copy_b2b", t); R.vkCmdCopyBuffer(cb, s, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_cbi(VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    uint64_t t = 0; pthread_mutex_lock(&g_mu); for (uint32_t i = 0; i < n; i++) t += img_bytes(d, r[i].imageExtent.width, r[i].imageExtent.height, r[i].imageExtent.depth * r[i].imageSubresource.layerCount); pthread_mutex_unlock(&g_mu);
    xfer("copy_b2i", t); R.vkCmdCopyBufferToImage(cb, s, d, l, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_cim(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    uint64_t t = 0; pthread_mutex_lock(&g_mu); for (uint32_t i = 0; i < n; i++) t += 2 * img_bytes(d, r[i].extent.width, r[i].extent.height, r[i].extent.depth * r[i].dstSubresource.layerCount); pthread_mutex_unlock(&g_mu);
    xfer("copy_i2i", t); R.vkCmdCopyImage(cb, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) {
    uint64_t t = 0; pthread_mutex_lock(&g_mu); for (uint32_t i = 0; i < n; i++) { int w = abs(r[i].dstOffsets[1].x - r[i].dstOffsets[0].x), h = abs(r[i].dstOffsets[1].y - r[i].dstOffsets[0].y);
        int sw = abs(r[i].srcOffsets[1].x - r[i].srcOffsets[0].x), sh = abs(r[i].srcOffsets[1].y - r[i].srcOffsets[0].y); t += img_bytes(d, (uint32_t)w, (uint32_t)h, 1) + img_bytes(s, (uint32_t)sw, (uint32_t)sh, 1); } pthread_mutex_unlock(&g_mu);
    xfer("blit", t); R.vkCmdBlitImage(cb, s, sl, d, dl, n, r, f); }
static VKAPI_ATTR void VKAPI_CALL w_cci(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *c, uint32_t n, const VkImageSubresourceRange *r) {
    pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_img, (uint64_t)im, 0); uint64_t t = e ? img_bytes(im, e->w, e->h, 1) : 0; pthread_mutex_unlock(&g_mu); xfer("clear_img", t); R.vkCmdClearColorImage(cb, im, l, c, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_cds(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *c, uint32_t n, const VkImageSubresourceRange *r) {
    pthread_mutex_lock(&g_mu); ent *e = tab_get(&T_img, (uint64_t)im, 0); uint64_t t = e ? img_bytes(im, e->w, e->h, 1) : 0; pthread_mutex_unlock(&g_mu); xfer("clear_ds", t); R.vkCmdClearDepthStencilImage(cb, im, l, c, n, r); }

// ---------- submission: wait, read the counts, write the draws ----------
static VKAPI_ATTR VkResult VKAPI_CALL w_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    VkResult r = R.vkQueueSubmit(q, n, si, f);
    if (r != VK_SUCCESS) return r;
    R.vkQueueWaitIdle(q);
    pthread_mutex_lock(&g_mu);
    uint32_t nq = g_nq; g_nq = 0;
    if (nq) { uint64_t *v = calloc((size_t)nq * 3, sizeof *v);
        VkResult gr = R.vkGetQueryPoolResults(N.dev, g_qp, 0, nq, (size_t)nq * 24, v, 24, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        for (uint32_t i = 0; i < nq; i++) fprintf(g_f, "draw %u %016llx %016llx %llu %llu %llu\n", g_qm[i].pass, (unsigned long long)g_qm[i].vs, (unsigned long long)g_qm[i].fs,
            (unsigned long long)(gr == VK_SUCCESS ? v[i * 3] : 0), (unsigned long long)(gr == VK_SUCCESS ? v[i * 3 + 1] : 0), (unsigned long long)(gr == VK_SUCCESS ? v[i * 3 + 2] : 0));
        free(v); p_hreset(N.dev, g_qp, 0, nq); }
    fprintf(g_f, "sub\n"); fflush(g_f);
    pthread_mutex_unlock(&g_mu);
    return r;
}

void nr_mm_frame(void);
void nr_mm_frame(void) { if (!g_f) return; pthread_mutex_lock(&g_mu); fprintf(g_f, "frame\n"); fflush(g_f); pthread_mutex_unlock(&g_mu); }   // (golden_play DM_GOLDEN_REPEAT: a new frame begins; mali_model.py --frame)

static uint32_t fmt_bytes(uint32_t f) {   // (bytes per texel of the formats the games draw into; others 4)
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_S8_UINT: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_D16_UNORM: case VK_FORMAT_R5G6B5_UNORM_PACK16: return 2;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: return 16;
    default: return 4;
    }
}

void nr_mm_install(void);
void nr_mm_install(void) {
    const char *d = getenv("DM_NR_MM"); if (!d || !*d) return;
    if (g_nr_mt) { NLOG("[mm] DM_NR_MM needs DM_NR_MT=0: off"); return; }
    if (getenv("DM_GR_CACHE") || getenv("DM_GR_NVN_CACHE")) { NLOG("[mm] DM_NR_MM needs draws recorded inline (no DM_GR_CACHE / DM_GR_NVN_CACHE): off"); return; }
    p_bq = (PFN_vkCmdBeginQuery)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdBeginQuery"); p_eq = (PFN_vkCmdEndQuery)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdEndQuery");
    p_hreset = (PFN_vkResetQueryPool)nrv.vkGetDeviceProcAddr(N.dev, "vkResetQueryPool");
    if (!p_hreset) p_hreset = (PFN_vkResetQueryPool)nrv.vkGetDeviceProcAddr(N.dev, "vkResetQueryPoolEXT");
    VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = QN,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT };
    if (!p_bq || !p_eq || !p_hreset || nrv.vkCreateQueryPool(N.dev, &qi, NULL, &g_qp) != VK_SUCCESS) { NLOG("[mm] DM_NR_MM: no pipeline-statistics queries or host query reset on this device: off"); return; }
    p_hreset(N.dev, g_qp, 0, QN);
    snprintf(g_dir, sizeof g_dir, "%s", d);
    char p[640]; snprintf(p, sizeof p, "%s/frame.txt", g_dir);
    if (!(g_f = fopen(p, "w"))) { NLOG("[mm] DM_NR_MM: can not write %s: off", p); return; }
    fprintf(g_f, "device %s\n", N.props.deviceName);
    R = nrv;
    nrv.vkCreateShaderModule = w_csm; nrv.vkCreateGraphicsPipelines = w_cgp; nrv.vkCreateComputePipelines = w_ccp; nrv.vkCreateImage = w_ci; nrv.vkCreateImageView = w_civ;
    nrv.vkCreateRenderPass = w_crp; nrv.vkCreateFramebuffer = w_cfb;
    if (R.vkCmdBeginRendering) nrv.vkCmdBeginRendering = w_br;
    if (R.vkCmdBeginRenderPass) nrv.vkCmdBeginRenderPass = w_brp;
    nrv.vkUpdateDescriptorSets = w_uds; nrv.vkCmdBindDescriptorSets = w_bds; if (R.vkCmdPushDescriptorSetKHR) nrv.vkCmdPushDescriptorSetKHR = w_pds;
    nrv.vkCmdBindPipeline = w_bp; nrv.vkCmdDraw = w_d; nrv.vkCmdDrawIndexed = w_di; nrv.vkCmdDrawIndirect = w_din; nrv.vkCmdDrawIndexedIndirect = w_diin;
    if (R.vkCmdDrawIndirectCount) nrv.vkCmdDrawIndirectCount = w_dinc; if (R.vkCmdDrawIndexedIndirectCount) nrv.vkCmdDrawIndexedIndirectCount = w_diinc;
    nrv.vkCmdDispatch = w_ds; nrv.vkCmdDispatchIndirect = w_dsin; nrv.vkCmdCopyBuffer = w_cbuf; nrv.vkCmdCopyBufferToImage = w_cbi; nrv.vkCmdCopyImage = w_cim;
    nrv.vkCmdBlitImage = w_blit; nrv.vkCmdClearColorImage = w_cci; nrv.vkCmdClearDepthStencilImage = w_cds; nrv.vkQueueSubmit = w_submit;
    NLOG("[mm] DM_NR_MM: the frame's passes, draws and shaders written to %s (every submission waits for the GPU)", g_dir);
}
