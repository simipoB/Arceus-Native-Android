// Native renderer: the game's command records (nvn_obj.h, written by hle_nvn.c), drawn one by one from the state the game set (see nr.h)
#include "nr.h"
#include "../tex/nvn_fmt_vk.h"
#include "game_profile.h"
#include <stdlib.h>
#include <string.h>

enum { NTEX = 256 };
// ---------- The game's state, as its commands set it ----------
static struct {
    const prog_t *bst[6]; nr_prog *prog; int prog_dirty;   // programs bound per stage (6 = compute), and the combination drawn with
    p_bind_buf ubo[6][16], ssbo[6][16];
    uint64_t tex[6][NTEX], img[6][32], samp[6][128];
    uint32_t attr[16]; int nattr; vs_st stream[16]; NVNbufferRange vbuf[16];
    blend_st blend[8]; color_st color; chmask_st chmask; ms_st ms; poly_st poly; ds_st ds;
    uint32_t st_vmask[2], st_wmask[2], st_ref[2];
    p_poly_offset po; float vp[16][4]; int has_vp; float dr[2]; int has_sc; p_scissor sc;
    int depth_clamp, rast_discard; float blend_color[4]; int64_t copy_stride, copy_img_stride;
    p_tf_bind tf[4]; uint64_t tf_off[4]; int tf_on;   // transform feedback: the capture buffers, how far each is written, capturing
} S;
static void state_reset(void) {
    memset(&S, 0, sizeof S);
    for (int i = 0; i < 8; i++) S.blend[i] = (blend_st){ (uint64_t)i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD };
    S.color = (color_st){ 0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS }; S.chmask.mask = 0xffffffffu;
    S.poly = (poly_st){ NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0 };
    S.ds = (ds_st){ 0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1 };
    S.st_vmask[0] = S.st_vmask[1] = S.st_wmask[0] = S.st_wmask[1] = 0xff; S.dr[1] = 1;
}

// compute's misaligned storage buffers (stage_writes, st 5): copied to an aligned arena slot before the dispatch, the written ones copied back after it. DM_NR_BOUNCE=0: off
typedef struct { VkBuffer pb; VkDeviceSize po; VkBuffer ab; VkDeviceSize ao, n; int back; } bounce_t;
static bounce_t g_bounce[16]; static int g_nbounce; static uint64_t g_nbounced;
typedef struct { int st, i; VkBuffer pb; VkDeviceSize po; VkBuffer ab; VkDeviceSize ao, n; } gbounce_t;
static gbounce_t g_gb[8]; static int g_ngb; static uint64_t g_ngbounced;
static int gb_find(int st, int i, VkBuffer *b, VkDeviceSize *o, VkDeviceSize *n);
static int bounce_on(void) { static int v = -1; if (v < 0) { const char *x = getenv("DM_NR_BOUNCE"); v = !(x && !strcmp(x, "0")); } return v; }
static uint64_t g_draws, g_skips, g_nsnap, g_nmdi, g_hazards, g_bd_drawn;
static VkFormatFeatureFlags fmt_feat_t(VkFormat f);
// ---------- Barriers between passes (DM_NR_NARROW_BARRIER=1, off by default until measured on phones) ----------
// Before, every pass ended with a full barrier (all commands, all memory): on a tiler the next pass's vertex / binning work could never overlap the one before.
// Now a pass that wrote only its attachments leaves a pending barrier; the next pass begins with one that waits for attachment writes in the fragment stages
// only (vertex work of the new pass may start early). A full barrier still comes: after a pass whose shaders wrote storage (buffers or images), before a pass
// whose vertex-side shaders read an image drawn since the last full barrier (found at its first draw; at a later draw the pass is ended and begun again,
// counted), before anything outside a pass (copies, compute, clears of textures), and at a submission's end
static int g_bar_pend;            // 0 none, 1 a full barrier is due, 2 a narrow one will do
static uint32_t g_full_gen = 1;   // full barriers so far (nr_img.att_gen)
static uint64_t g_nnarrow, g_nbreak;
static int narrow_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_NARROW_BARRIER"); v = e && atoi(e) > 0; if (v) NLOG("barriers: narrow between passes that only draw (DM_NR_NARROW_BARRIER)"); } return v; }
static void bar_full(VkCommandBuffer cb) { g_bar_pend = 0; g_full_gen++; nr_barrier_all(cb); }
static void bar_narrow(VkCommandBuffer cb) {
    g_bar_pend = 0; g_nnarrow++;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                         VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT };
    // (source: the drawing stages, the shader ones for their reads before the new pass overwrites what they read; destination: the new pass's fragment side)
    VkPipelineStageFlags src = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (N.geom) src |= VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT; if (N.tess) src |= VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
    VkPipelineStageFlags dst = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    nrv.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
static VkFormatFeatureFlags fmt_feat_t(VkFormat f) { VkFormatProperties p; nrv.vkGetPhysicalDeviceFormatProperties(N.pd, f, &p); return p.optimalTilingFeatures; }   // (cached by the driver)
static uint64_t g_dreuse, g_dnew, g_drvreuse, g_drvnew, g_dynskip, g_dpush;   // (DM_NR_STATS: descriptor sets and driver blocks used again or made, state left as it was)
// ---------- Render pass: the render targets the game set, begun at the first draw or clear ----------
static struct {
    const p_set_rt *rt; p_set_rt rtc; tex_t ct[8], dt; int open;   // rtc / ct / dt: copies (the record's memory may be reused once its submission is in)
    uint32_t cfmt[8], dfmt; int ncolor, hd, hs; uint32_t w, h, layers, samples;
    VkImageView cv[8], dv;
    // clears of whole targets before the pass begins: done by the pass's load (LOAD_OP_CLEAR), so a tiler neither reads the old content nor clears over it
    int pidx; nr_img *sx[9], *dx; uint8_t skip[9];   // the pass's place in the frame, the image in each slot, whose stores are left out
    uint64_t draws0;   // (g_draws when the pass began: DM_NR_PASSGPU's draw count)
    uint8_t pc_on[8]; float pc_rgba[8][4]; VkImageAspectFlags pds_asp; float pd; uint32_t ps;
    int rp;   // (begun as a render pass, nr_rp.c)
    int stw, narrow;   // (narrow barriers: a draw of this pass wrote storage; the pass began after a narrow barrier)
    int ddrop;   // resolution scale: the scaled depth / stencil target left out of this pass (its colour targets are full size: the HUD over the picture)
    uint32_t aw[9], ah[9], al[9];   // (each slot's view size and layers: nr_rp.c's framebuffers)
    float scx, scy; int scaled;     // resolution scale (nr_res_scale): the attachments' own size over the game's; viewports and scissors are multiplied by it
} P;
static VkCommandBuffer CB(void) { return g_nr_sub->cb; }
static int pass_begin(void);
static VkClearColorValue clear_color(uint32_t fmt, const float rgba[4]);
static int pend_any(void) { if (P.pds_asp) return 1; for (int i = 0; i < 8; i++) if (P.pc_on[i]) return 1; return 0; }
static void pend_drop(void) { memset(P.pc_on, 0, sizeof P.pc_on); P.pds_asp = 0; }
enum { ST_P = 1024, ST_S = 9 };   // (slots 0-7 colour, 8 depth / stencil)
// A place is (the image's memory, the slot, k): the k-th pass this frame drawing into that image. Before 12-09 it was the pass's number in the frame, and passes
//   that come and go (shadow maps every other frame, empty passes, merges) moved every later pass onto another's place: a store needed by one pass was left out
//   for another drawing the same image (S25+ Arceus pint2: black frames with garbage strips now and then). k counts only that image's own writers
// Each place also keeps which image it learnt (id: a number each image takes at its first pass, DM_NR_ST_BYIMG=0 off): an image made new at an old one's memory
//   (the game's pools freed and made again at the same address, a scene or battle change) starts learning from nothing. Before 12-11 it took over the old image's
//   "3 frames, never read" at once, so its first pass was not stored: an image drawn once (a reflection or capture made as an area loads) kept whatever the
//   driver's memory held for good: on Scarlet's lake, a tile mosaic of old frames (the battle menu and the touch controls in the water, S25+ pint22)
typedef struct { const uint8_t *mem; uint32_t fmt, id; uint16_t seen; uint8_t need, slot, k, used; } st_ent;
#define STH 16384
static st_ent g_sth[STH]; static uint64_t g_st_fr = 1, g_st_full, g_st_newimg; static uint32_t g_st_ids;
static int st_byimg(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_ST_BYIMG"); v = !(e && !strcmp(e, "0")); } return v; }
static uint32_t st_id(nr_img *x) { if (!st_byimg()) return 0; if (!x->st_id) x->st_id = __atomic_add_fetch(&g_st_ids, 1, __ATOMIC_RELAXED); return x->st_id; }
static st_ent *st_find(nr_img *x, int slot, int k, int make) {
    const uint8_t *mem = x->mem; uint32_t id = st_id(x);
    uint32_t h = (uint32_t)(((uintptr_t)mem >> 6) * 0x9e3779b1u) ^ (uint32_t)(slot * 0x85ebca6bu) ^ (uint32_t)(k * 0xc2b2ae35u);
    for (int i = 0; i < 64; i++) { st_ent *e = &g_sth[(h + i) & (STH - 1)];
        if (e->used && e->mem == mem && e->slot == slot && e->k == k) {
            if (e->id == id) return e; if (!make) return NULL;   // (another image at this memory: unknown until it is learnt again)
            *e = (st_ent){ .mem = mem, .id = id, .slot = (uint8_t)slot, .k = (uint8_t)k, .used = 1 }; g_st_newimg++; return e; }
        if (!e->used) { if (!make) return NULL; *e = (st_ent){ .mem = mem, .id = id, .slot = (uint8_t)slot, .k = (uint8_t)k, .used = 1 }; return e; } }
    g_st_full++; return NULL;   // (crowded: not learnt, never left out)
}
static int st_k(nr_img *x, int pidx) {   // this pass's k for x (asked again in the same pass, or for a restart at its place: the same k)
    if (x->st_fr != g_st_fr) { x->st_fr = g_st_fr; x->st_n = 0; x->st_lastp = -2; }
    if (pidx == x->st_lastp) return x->st_kcur;
    x->st_lastp = pidx; x->st_kcur = x->st_n; if (x->st_n < 255) x->st_n++; return x->st_kcur;
}
static int st_warm(void);
// What the older rule (by the place alone) would still leave out, only counted: which images, how often, and how often one was read after all (DM_NR_ST_PLACE=1 leaves them out)
static struct { uint32_t w, h, layers, fmt; int slot; uint64_t n, bad; } g_stw[24]; static int g_nstw; static uint64_t g_stw_n, g_stw_bad;
static int stw_at(const nr_img *x, int slot) {
    for (int i = 0; i < g_nstw; i++) if (g_stw[i].w == x->w && g_stw[i].h == x->h && g_stw[i].layers == x->layers && g_stw[i].fmt == (uint32_t)x->fmt && g_stw[i].slot == slot) return i;
    if (g_nstw == 24) return -1; g_stw[g_nstw].w = x->w; g_stw[g_nstw].h = x->h; g_stw[g_nstw].layers = x->layers; g_stw[g_nstw].fmt = (uint32_t)x->fmt; g_stw[g_nstw].slot = slot; return g_nstw++;
}
static void stw_would(nr_img *x, int slot) { x->st_w1 = 1; g_stw_n++; int i = stw_at(x, slot); if (i >= 0) g_stw[i].n++; }
static void stw_read(nr_img *x) { if (!x->st_w) return; x->st_w = 0; g_stw_bad++; int i = stw_at(x, x->wr_s); if (i >= 0) g_stw[i].bad++; }
static void stw_log(void) {
    if (!g_stw_n) return; NLOG("stores that could be left out by the place alone (not done, only counted): %llu, of them read after all: %llu", (unsigned long long)g_stw_n, (unsigned long long)g_stw_bad);
    for (int i = 0; i < g_nstw; i++) NLOG("  could be left out: %ux%u x%u fmt %u slot %d: %llu times, read after all %llu", g_stw[i].w, g_stw[i].h, g_stw[i].layers, g_stw[i].fmt, g_stw[i].slot, (unsigned long long)g_stw[i].n, (unsigned long long)g_stw[i].bad);
}
static void st_count(nr_img *x, int slot, int k, uint32_t fmt) {   // (at a pass's end: it drew x in slot)
    x->st_w = x->st_w1; x->st_w1 = 0; st_ent *t = st_find(x, slot, k, 1); if (!t) return;
    if (t->fmt != fmt || !t->seen) { t->fmt = fmt; t->seen = 1; t->need = 0; } else if (st_warm()) t->seen = 1; else if (t->seen < 60000) t->seen++;
}
static int st_left_out(nr_img *x, int slot, int pidx, uint32_t fmt);
static int g_pidx; static uint64_t g_st_skipped, g_st_late;
// Stores left out learn nothing and leave nothing out in a frame where draws were left out for a pipeline still being made, nor in the frame after: those draws'
//   reads are missing, so a store they need looked unneeded (Arceus 12-08: slow first shader loads -> a target read by a frame-to-frame effect left out -> black field
//   for good, as the effect kept the garbage). seen then starts again, so a place is left out only after 3 frames with every draw made
uint64_t nr_pso_absent(void);
static uint64_t g_st_abs0, g_st_held; static int g_st_calm;
static int st_warm(void) { return g_st_calm < 1 || nr_pso_absent() != g_st_abs0; }
static int g_end_line;   // (DM_NR_LOGPASS: the line that ended the pass)
static void pass_end_(void);
void nr_cap_pass_nr(void);   // (frame capture, at the end of this file)
#define pass_end() (g_end_line = __LINE__, pass_end_())
// ---------- Clears carried to the next pass (DM_NR_CARRY_CLEAR=0: off): clears of whole targets that no draw follows (the game sets a depth target, clears it,
// then sets the targets it draws with) were a pass of their own, which on a tiler writes the whole target to memory for the next pass to load it again (Scarlet:
// two 1080p depth passes with no draws, 0.3 ms each on the S25+). Now they wait: the next pass that has the same image view as an attachment clears it as it
// begins (LOAD_OP_CLEAR); anything else first (another pass, a copy, compute, the submission's end) gets them done as image clears outside any pass ----------
typedef struct { nr_img *x; VkImageView v; uint32_t lvl, lay, nl; VkImageAspectFlags asp; VkClearValue cv; } carry_t;
static carry_t g_carry[9]; static int g_ncarry; static uint64_t g_carried, g_carry_done;
static int carry_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_CARRY_CLEAR"); v = !(e && !strcmp(e, "0")); } return v; }
static int carry_take(nr_img *x, VkImageView v, VkImageAspectFlags asp, VkClearValue *cv) {   // a carried clear of this view and aspect, taken (1)
    for (int i = 0; i < g_ncarry; i++) if (g_carry[i].x == x && g_carry[i].v == v && (g_carry[i].asp & asp)) {
        *cv = g_carry[i].cv; g_carry[i].asp &= ~asp; if (!g_carry[i].asp) g_carry[i] = g_carry[--g_ncarry]; g_carried++; return 1; }
    return 0;
}
static void carry_flush(void) {   // the clears still waiting, done now (outside any pass)
    if (!g_ncarry || !g_nr_sub) { g_ncarry = 0; return; }
    VkCommandBuffer cb = CB(); bar_full(cb);
    for (int i = 0; i < g_ncarry; i++) { carry_t *c = &g_carry[i]; VkImageSubresourceRange r = { c->asp, c->lvl, 1, c->lay, c->nl };
        if (c->asp & VK_IMAGE_ASPECT_COLOR_BIT) nrv.vkCmdClearColorImage(cb, c->x->img, VK_IMAGE_LAYOUT_GENERAL, &c->cv.color, 1, &r);
        else nrv.vkCmdClearDepthStencilImage(cb, c->x->img, VK_IMAGE_LAYOUT_GENERAL, &c->cv.depthStencil, 1, &r);
        nr_img_overwritten(c->x); g_carry_done++; }
    g_ncarry = 0; bar_full(cb);
}
static void att_range(const tex_t *t, const view_t *v, int has_v, const nr_img *x, uint32_t *lvl, uint32_t *lay, uint32_t *nl) {   // (as att_view picks them)
    *lvl = has_v && v->set_levels ? v->base_level : 0; *lay = has_v && v->set_layers ? v->min_layer : 0; *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : 1;
    if (x->is3d) { *lay = 0; *nl = 1; }   // (3D: its slices are not cleared this way; att_view's layered case is left to a pass: see carry_add)
    (void)t;
}
static VkImageView att_view(const tex_t *t, const view_t *v, int has_v, nr_img **xo, uint32_t *w, uint32_t *h, uint32_t *layers, uint32_t *fmt);
static int carry_add(void) {   // the open pass's waiting clears carried (1), or not possible (0: they get a pass of their own, as before)
    const p_set_rt *rt = P.rt; if (!carry_on() || !rt || !g_nr_sub) return 0;
    carry_t add[9]; int n = 0;
    for (int i = 0; i < 8; i++) { if (!P.pc_on[i]) continue;
        if (i >= rt->n || !rt->color[i]) return 0;
        nr_img *x; uint32_t w, h, l, f; VkImageView vv = att_view(rt->color[i], &rt->cview[i], rt->has_cview[i], &x, &w, &h, &l, &f);
        if (!vv || !x || x->is3d || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || x->samples > 1) return 0;
        carry_t c = { x, vv, 0, 0, 1, VK_IMAGE_ASPECT_COLOR_BIT }; att_range(rt->color[i], &rt->cview[i], rt->has_cview[i], x, &c.lvl, &c.lay, &c.nl);
        if (f != (uint32_t)x->fmt) return 0;   // (a reinterpreting view: the clear value's bits would differ as an image clear)
        c.cv.color = clear_color(f, P.pc_rgba[i]); add[n++] = c; }
    if (P.pds_asp) { if (!rt->depth) return 0;
        nr_img *x; uint32_t w, h, l, f; VkImageView vv = att_view(rt->depth, &rt->dview, rt->has_dview, &x, &w, &h, &l, &f);
        if (!vv || !x || x->is3d || (x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || x->samples > 1) return 0;
        carry_t c = { x, vv, 0, 0, 1, P.pds_asp & x->aspect }; att_range(rt->depth, &rt->dview, rt->has_dview, x, &c.lvl, &c.lay, &c.nl);
        c.cv.depthStencil = (VkClearDepthStencilValue){ P.pd, P.ps }; if (c.asp) add[n++] = c; }
    if (g_ncarry + n > 9) carry_flush();
    for (int i = 0; i < n; i++) { int j; for (j = 0; j < g_ncarry; j++) if (g_carry[j].x == add[i].x && g_carry[j].v == add[i].v) break;   // (a newer clear of the same view replaces the older)
        if (j < g_ncarry) { g_carry[j].asp |= add[i].asp; g_carry[j].cv = add[i].cv; } else g_carry[g_ncarry++] = add[i]; }
    pend_drop(); return 1;
}
static void pass_end_(void) {
    { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGPASS") != NULL; if (P.open && lg) NLOG("pass ends (nr_exec.c:%d), %llu draws", g_end_line, (unsigned long long)(g_draws - P.draws0)); }
    if (!P.open) { if (!pend_any()) return; if (carry_add()) return; if (!pass_begin()) { pend_drop(); return; } }   // (clears still waiting: carried to the next pass, else a pass of their own)
    if (P.rp) nr_rp_end(CB()); else nrv.vkCmdEndRendering(CB()); nr_report_flush(CB()); nr_pass_ts_end(CB(), (uint32_t)(g_draws - P.draws0));
    if (narrow_on() && !P.stw) { g_bar_pend = 2; for (int s = 0; s < 9; s++) if (P.sx[s]) P.sx[s]->att_gen = g_full_gen; } else bar_full(CB());
    P.open = 0; nr_mw_pass_end(P.sx, P.cfmt, (uint32_t)(g_draws - P.draws0));   // (nr_mali.c: the white-screen check, Q_MALI_WHITE_CHECK)
    if (g_nr_cap == 2) nr_cap_pass_nr();   // (frame capture: this pass's pictures, at the end of this file)
    for (int s = 0; s < 9; s++) { nr_img *x = P.sx[s]; if (!x) continue;   // (this pass drew them: their writer now, and what is known about its place)
        x->wr_p = P.pidx + 1; x->wr_s = (uint8_t)s; x->wr_skipped = P.skip[s]; x->wr_k = (uint8_t)st_k(x, P.pidx);
        st_count(x, s, x->wr_k, s == 8 ? P.dfmt : P.cfmt[s]); }
    // every so many draws, at a pass's end, the work so far goes to the GPU (DM_NR_SPLIT=<draws>, 0 off): the GPU starts while the rest is translated
    { static long every = -1; static uint64_t at; extern uint64_t g_nr_draws_total; if (every < 0) { const char *x = getenv("DM_NR_SPLIT"); every = x ? atol(x) : 100; }
      if (every > 0 && g_nr_draws_total - at >= (uint64_t)every) { at = g_nr_draws_total; nr_sub_split(); } }
}
// the size the pass will have (pass_begin: the smallest attachment), from the targets' textures and views, without making anything
static void rt_size(uint32_t *w, uint32_t *h) {
    const p_set_rt *rt = P.rt; *w = *h = 0xffffffffu; if (!rt) return;
    int n = rt->n < 8 ? rt->n : 8;
    for (int i = 0; i <= n; i++) {   // (i == n: the depth target)
        const tex_t *t = i < n ? rt->color[i] : rt->depth; const view_t *v = i < n ? &rt->cview[i] : &rt->dview; int hv = i < n ? rt->has_cview[i] : rt->has_dview;
        if (!t) continue; unsigned lv = hv && v->set_levels ? (unsigned)v->base_level : 0;
        uint32_t tw = t->d.width >> lv ? t->d.width >> lv : 1, th = t->d.height >> lv ? t->d.height >> lv : 1;
        if (tw < *w) *w = tw; if (th < *h) *h = th; }
}
static int clear_whole(void) {   // the scissor (if any) covers the whole target
    if (!S.has_sc) return 1; uint32_t w, h; rt_size(&w, &h); if (w == 0xffffffffu) return 0;
    return S.sc.x <= 0 && S.sc.y <= 0 && (long)S.sc.x + S.sc.w >= (long)w && (long)S.sc.y + S.sc.h >= (long)h;
}
// ---------- Stores left out: a pass's attachment whose content nothing reads afterwards is not written back (STORE_OP_DONT_CARE: on a tiler, no write of the
// whole target to memory). Learnt from the frames before: each pass is known by its place in the frame and the image in each slot; any later use of what it drew
// (sampled, copied, loaded by a later pass, shown) marks it needed for good. A place seen 3 frames with the same image and never needed is left out. DM_NR_NOSTORESKIP=1: never
// 12-25: only for images nothing has ever read back. The place alone was a guess: when the camera or the weather changed a frame's passes, the scene's depth or the half-size fog
//   was read at a place where it never had been, and held what an older frame stored: dark copies of the player from frames before, trees fogged as if far away, 8x8 blocks
//   along cloud edges (Arceus #62; Scarlet's cloud edges, 63 times in one walk). An image read once is now stored after every pass that draws into it (a pass that draws
//   nothing into it still stores nothing: store NONE, gr_vk.c). DM_NR_ST_PLACE=1: by the place alone, as before
static int st_place(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_ST_PLACE"); v = e && !strcmp(e, "1"); } return v; }
static int storeskip_on(void) { static int v = -1; if (v < 0) { const char *x = getenv("DM_NR_NOSTORESKIP"); v = !(x && strcmp(x, "0")); } return v; }
void nr_img_read(nr_img *x) {
    if (!x || !x->wr_p) return; x->st_read = 1; stw_read(x); int p = x->wr_p - 1, s = x->wr_s; st_ent *t = s < ST_S ? st_find(x, s, x->wr_k, 0) : NULL;
    if (t && !t->need) { t->need = 1; if (x->wr_skipped) { g_st_late++; NRED_ONCE(132, "a store left out was needed after all (pass %d slot %d, the image's pass %d this frame): kept from now on", p, s, x->wr_k);
        if (g_st_late <= 32) NLOG("store needed after all #%llu: pass %d slot %d (image pass %d), %ux%u x%u fmt %d, mem %p, frame %llu", (unsigned long long)g_st_late, p, s, x->wr_k, x->w, x->h, x->layers, (int)x->fmt, (const void *)x->mem, (unsigned long long)g_st_fr); } }   // (the RED is said once: the first 32 say which images were read after a store was left out)
    x->wr_skipped = 0;
}
void nr_img_overwritten(nr_img *x) { if (!x) return; nr_img_read(x); x->wr_p = 0; x->sgsr_ok = 0; }
int g_nr_sgsr_bind;
void nr_exec_frame_end(void) {
    { void nr_gpu_floor_beat(void); nr_gpu_floor_beat(); }   // (DM_NR_GPU_FLOOR=1: nr_gpufloor.c, peanuts-native's clock floor)
    nr_memory_frame();   // (the phone short of memory: nr_memory.c)
    nr_res_frame();   // (resolution scale: DM_NR_RES_SCALE=auto)
    nr_pso_evict();   // (Q_PIPE_KEEP / DM_VK_PIPE_KEEP: pipelines capped, nr_shader.c)
    g_st_fr++;   // (stores left out: each image's passes counted from 0 again)
    { static uint64_t fr; if (narrow_on() && ++fr % 1800 == 0) NLOG("barriers: %llu narrow, %llu passes begun again for a vertex-side read", (unsigned long long)g_nnarrow, (unsigned long long)g_nbreak); }
    { uint64_t a = nr_pso_absent(); if (a != g_st_abs0) { g_st_calm = 0; g_st_held++; } else if (g_st_calm < 1000) g_st_calm++; g_st_abs0 = a; }
    static uint64_t frames; if ((frames + 1) % 1800 == 0 && storeskip_on()) stw_log();
    if (++frames % 1800 == 0 && storeskip_on()) NLOG("stores left out: %llu, needed after all: %llu (%d passes a frame; %llu frames held for pipelines being made; %llu places learnt again for a new image)", (unsigned long long)g_st_skipped, (unsigned long long)g_st_late, g_pidx, (unsigned long long)g_st_held, (unsigned long long)g_st_newimg);
    { static int every = -1; if (every < 0) { const char *x = getenv("DM_NR_STLOG"); every = x ? 1 : 0; }   // (DM_NR_STLOG=1: the counts every frame)
      if (every) NLOG("stores left out so far: %llu, needed after all: %llu (%d passes this frame)", (unsigned long long)g_st_skipped, (unsigned long long)g_st_late, g_pidx); }
    g_pidx = 0;
}
// The same bookkeeping for the game renderer's passes (gr_vk.c): numbered by this counter (reset with the frame, as these), the same table, so a copy,
// a sample or the present marks what a gr pass drew as needed exactly as for these
int nr_st_pass_next(void) { return g_pidx++; }
int nr_st_skip_at(int pidx, int slot, const nr_img *x, uint32_t fmt) {
    if (!storeskip_on() || pidx < 0 || pidx >= ST_P || slot < 0 || slot >= ST_S || !x) return 0;
    if (st_left_out((nr_img *)x, slot, pidx, fmt)) { g_st_skipped++; return 1; }
    return 0;
}
void nr_st_wrote(int pidx, int slot, nr_img *x, uint32_t fmt, int skipped) {   // (at the pass's end: it drew x in that slot)
    if (x && pidx < 0) { x->wr_p = 0; x->wr_skipped = 0; return; }   // (a pass with no place (gr: a shadow map): nothing of its drawing tracked)
    if (!x || pidx < 0 || slot < 0 || slot >= ST_S) return;
    x->wr_p = pidx + 1; x->wr_s = (uint8_t)slot; x->wr_skipped = (uint8_t)skipped; x->wr_k = (uint8_t)st_k(x, pidx);
    st_count(x, slot, x->wr_k, fmt);
}
static int st_left_out(nr_img *x, int slot, int pidx, uint32_t fmt) {
    int k = st_k(x, pidx); const st_ent *t = st_find(x, slot, k, 0); x->st_w1 = 0;
    if (!t || t->fmt != fmt || t->seen < 3 || t->need || st_warm()) return 0;
    if (x->st_read && !st_place()) { stw_would(x, slot); return 0; }
    return 1;
}
static int st_skip(int slot, const nr_img *x, uint32_t fmt) {
    if (!storeskip_on()) return 0;
    return st_left_out((nr_img *)x, slot, P.pidx, fmt);
}
static int g_pend_off = -1;
static uint64_t g_merged;
// a new render target setting equal to the open pass's: the same textures (storage, format, size) and views
static int tex_same(const tex_t *a, const tex_t *b) { if (!a || !b) return a == b; return a->mem == b->mem && a->d.format == b->d.format && a->d.width == b->d.width && a->d.height == b->d.height && a->d.target == b->d.target; }
static int rt_same(const p_set_rt *r) {
    static int off = -1; if (off < 0) off = getenv("DM_NR_NOMERGE") != NULL; if (off) return 0;
    const p_set_rt *o = &P.rtc; if (r->n != o->n || !tex_same(r->depth, o->depth) || r->has_dview != o->has_dview || (r->has_dview && memcmp(&r->dview, &o->dview, sizeof r->dview))) return 0;
    for (int i = 0; i < r->n && i < 8; i++) {
        if (!tex_same(r->color[i], o->color[i]) || r->has_cview[i] != o->has_cview[i]) return 0;
        if (r->has_cview[i] && memcmp(&r->cview[i], &o->cview[i], sizeof r->cview[i])) return 0; }
    return 1;
}   // DM_NR_NOPEND: clears never folded into the pass's load (diagnosis)
static void outside_(int line) { g_end_line = line; pass_end_(); if (g_ncarry) carry_flush(); }
#define outside() outside_(__LINE__)   // (work that may not run inside a pass: copies, updates, compute; the barriers around it are nr_barrier_all)

uint64_t g_nr_draws_total;   // (nr_sub_split's pacing)
// What a present's draws are counted by (nvn_frame.c, which adds the game renderer's): where the game's own NVN commands are played here, as in the Switch 2 Edition, every present had none
//   without it, and play that reads a lot from its files was taken for a loading screen until the reads stopped (load_detect.h)
void nr_stats(uint64_t *passes, uint64_t *draws); void nr_stats(uint64_t *passes, uint64_t *draws) { *passes = 0; *draws = __atomic_load_n(&g_nr_draws_total, __ATOMIC_RELAXED); }
uint64_t nr_sub_splits(void);
void nr_exec_flush(void) { pass_end(); if (g_ncarry) carry_flush(); if (g_bar_pend && g_nr_sub) bar_full(CB()); if (getenv("DM_NR_STATS")) NLOG("submission: %llu draws, %llu skipped, %llu passes kept open, %llu parts sent early, %llu stores left out, %llu misaligned snapshots, %llu multi-draw records; sets %llu reused %llu made %llu pushed, driver blocks %llu reused %llu made, %llu state calls left out, %llu passes ended for a read of their attachment, %llu copies drawn", (unsigned long long)g_draws, (unsigned long long)g_skips, (unsigned long long)g_merged, (unsigned long long)nr_sub_splits(), (unsigned long long)g_st_skipped, (unsigned long long)g_nsnap, (unsigned long long)g_nmdi, (unsigned long long)g_dreuse, (unsigned long long)g_dnew, (unsigned long long)g_dpush, (unsigned long long)g_drvreuse, (unsigned long long)g_drvnew, (unsigned long long)g_dynskip, (unsigned long long)g_hazards, (unsigned long long)g_bd_drawn); }
// a render target's attachment view: the texture's format (or the view's), the view's level and layers
static VkImageView att_view(const tex_t *t, const view_t *v, int has_v, nr_img **xo, uint32_t *w, uint32_t *h, uint32_t *layers, uint32_t *fmt) {
    nr_img *x = nr_img_for(t); *xo = x; if (!x || !x->img) return VK_NULL_HANDLE;
    nr_img_ready(x, t); nr_img_gpu_write(x);
    uint32_t lvl = has_v && v->set_levels ? v->base_level : 0, lay = has_v && v->set_layers ? v->min_layer : 0, nl = has_v && v->set_layers && v->nlayers ? v->nlayers : 1;
    if (x->is3d) { uint32_t dz = (x->depth >> lvl) ? x->depth >> lvl : 1; if (!(has_v && v->set_layers)) { lay = 0; nl = dz; } if (lay >= dz) lay = 0; if (lay + nl > dz) nl = dz - lay; }
    NR_LSPLIT_VIEW(lay, nl);   // (a layered pass drawn in groups: this group's layers, nr_layer_cap)   // (a 3D target: its slices as layers, all of them unless the view picks some: layered drawing reaches each)
    VkFormat f = nr_vkfmt(has_v && v->set_format ? v->format : t->d.format, NULL); if (!f || (x->aspect != VK_IMAGE_ASPECT_COLOR_BIT)) f = x->fmt;
    { static int ri = -1; if (ri < 0) ri = getenv("DM_NR_TEST_REINTERP") != NULL;   // (a test, off: colour targets drawn through their sRGB / linear twin view, so reinterpreting views reach the passes; the picture changes)
      if (ri && x->aspect == VK_IMAGE_ASPECT_COLOR_BIT && x->twin != x->fmt && f == x->fmt) f = x->twin; }
    *w = x->w >> lvl; *h = x->h >> lvl; if (!*w) *w = 1; if (!*h) *h = 1; *layers = nl; *fmt = (uint32_t)f;
    return nr_view_get(x, (VkImageViewType)((nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D) | (x->is3d ? NR_VT_SLICES : 0)), f, lvl, 1, lay, nl, NULL, x->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : x->aspect);
}
static int pass_begin(void) {
    if (P.open) return 1;
    const p_set_rt *rt = P.rt;
    memset(P.sx, 0, sizeof P.sx); memset(P.skip, 0, sizeof P.skip); P.dx = NULL; P.pidx = g_pidx++;
    memset(P.cfmt, 0, sizeof P.cfmt); P.dfmt = 0; P.ncolor = 0; P.hd = P.hs = 0; P.w = P.h = 0xffffffffu; P.layers = 0xffffffffu; P.samples = 1;
    VkRenderingAttachmentInfo ca[8], da, sa; memset(ca, 0, sizeof ca);
    for (int i = 0; rt && i < rt->n && i < 8; i++) {
        ca[i] = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        P.cv[i] = VK_NULL_HANDLE;
        if (!rt->color[i]) continue;
        nr_img *x; uint32_t w, h, l, f; VkImageView v = att_view(rt->color[i], &rt->cview[i], rt->has_cview[i], &x, &w, &h, &l, &f);
        if (!v || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        P.aw[i] = w; P.ah[i] = h; P.al[i] = l;
        // the pass's count ends at its last real target, as the pipelines' does (nr_shader.c pso_make: the last format set): the two must be equal without
        // dynamicRenderingUnusedAttachments, and Adreno draws nothing for a pipeline whose count differs (empty slots up to the game's 8 made it 8 against 5 or 6)
        P.ncolor = i + 1; ca[i].imageView = v; P.cv[i] = v; P.cfmt[i] = f; P.samples = x->samples;
        P.sx[i] = x; x->sgsr_ok = 0;
        if (P.pc_on[i]) { ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[i].clearValue.color = clear_color(f, P.pc_rgba[i]); if (g_ncarry) { VkClearValue old_; carry_take(x, v, VK_IMAGE_ASPECT_COLOR_BIT, &old_); } }   // (an older carried clear of it: superseded)
        else if (g_ncarry && carry_take(x, v, VK_IMAGE_ASPECT_COLOR_BIT, &ca[i].clearValue)) ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;   // (a clear carried from before)
        else nr_img_read(x);   // (loaded: what drew it before is needed)
        if (st_skip(i, x, f)) { ca[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; P.skip[i] = 1; g_st_skipped++; }
        if (w < P.w) P.w = w; if (h < P.h) P.h = h; if (l < P.layers) P.layers = l;
    }
    VkImageView dv = VK_NULL_HANDLE;
    P.ddrop = 0;
    if (rt && rt->depth && P.ncolor && nr_res_on()) {   // full-size colour over a scaled depth target (Sword / Shield's HUD pass keeps the scene's depth attached, unused): the depth is left out
        int cs = -1; for (int k = 0; k < 8; k++) if (P.sx[k]) { cs = P.sx[k]->scaled; break; }
        nr_img *dz = nr_img_for(rt->depth); if (cs == 0 && dz && dz->scaled) { P.ddrop = 1; static uint64_t n; if (!n++) NLOG("resolution scale: a pass with full-size colour targets over the scaled depth target: drawn without that depth (the HUD stays sharp)"); } }
    if (rt && rt->depth && !P.ddrop) { nr_img *x; uint32_t w, h, l, f; dv = att_view(rt->depth, &rt->dview, rt->has_dview, &x, &w, &h, &l, &f);
        if (dv && !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) { x->sgsr_ok = 0; P.aw[8] = w; P.ah[8] = h; P.al[8] = l; P.dx = x; P.dfmt = (uint32_t)x->fmt; P.hd = (x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0; P.hs = (x->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0; P.samples = x->samples;
            if (w < P.w) P.w = w; if (h < P.h) P.h = h; if (l < P.layers) P.layers = l; } else dv = VK_NULL_HANDLE; }
    P.dv = dv;
    P.scx = P.scy = 1; P.scaled = 0;
    { int seen = 0; for (int k = 0; k < 9; k++) { nr_img *x = k < 8 ? P.sx[k] : P.dx; if (!x) continue;
        float fx = nr_img_sx(x), fy = nr_img_sy(x);
        if (!seen) { P.scx = fx; P.scy = fy; P.scaled = x->scaled; seen = 1; }
        else if (x->scaled != P.scaled) { static int said; if (said++ < 6) NLOG("[RED] resolution scale: a pass draws into scaled and unscaled targets together: slot %d (format %d, %ux%u, %s), first %s (pass %d)", k, x->fmt, x->lw, x->lh, x->scaled ? "scaled" : "full size", P.scaled ? "scaled" : "full size", P.pidx); } } }
    if (P.w == 0xffffffffu) {   // nothing attached: the viewport's size (draws still write buffers and images)
        P.w = S.has_vp && S.vp[0][2] > 0 ? (uint32_t)(S.vp[0][0] + S.vp[0][2]) : 1; P.h = S.has_vp && S.vp[0][3] > 0 ? (uint32_t)(S.vp[0][1] + S.vp[0][3]) : 1; P.layers = 1; }
    if (P.layers == 0xffffffffu || !P.layers) P.layers = 1;
    da = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    sa = da;
    if (dv && P.dx) {   // the depth / stencil image: slot 8 (both aspects together)
        int ld = P.hd && !(P.pds_asp & VK_IMAGE_ASPECT_DEPTH_BIT), ls = P.hs && !(P.pds_asp & VK_IMAGE_ASPECT_STENCIL_BIT); if (ld || ls) nr_img_read(P.dx);
        P.sx[8] = P.dx; if (st_skip(8, P.dx, P.dfmt)) { da.storeOp = sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; P.skip[8] = 1; g_st_skipped++; } }
    if (g_ncarry && dv && P.dx) { VkClearValue cv;   // (clears carried from before: depth / stencil aspects this pass does not clear itself)
        if (P.hd && !(P.pds_asp & VK_IMAGE_ASPECT_DEPTH_BIT) && carry_take(P.dx, dv, VK_IMAGE_ASPECT_DEPTH_BIT, &cv)) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue = cv; }
        if (P.hs && !(P.pds_asp & VK_IMAGE_ASPECT_STENCIL_BIT) && carry_take(P.dx, dv, VK_IMAGE_ASPECT_STENCIL_BIT, &cv)) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue = cv; } }
    if (P.pds_asp & VK_IMAGE_ASPECT_DEPTH_BIT) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil = (VkClearDepthStencilValue){ P.pd, P.ps }; }
    if (P.pds_asp & VK_IMAGE_ASPECT_STENCIL_BIT) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil = (VkClearDepthStencilValue){ P.pd, P.ps }; }
    pend_drop();
    VkRenderingInfo ri ={ .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { P.w, P.h } }, .layerCount = P.layers, .colorAttachmentCount = (uint32_t)P.ncolor, .pColorAttachments = ca,
                           .pDepthAttachment = P.hd ? &da : NULL, .pStencilAttachment = P.hs ? &sa : NULL };
    if (g_ncarry) carry_flush();   // (carried clears this pass did not take: done before it begins)
    P.stw = 0; P.narrow = g_bar_pend == 2; if (g_bar_pend == 2) bar_narrow(CB()); else if (g_bar_pend == 1) bar_full(CB());
    nr_pass_ts_begin(CB(), P.w, P.h, P.cfmt[0], P.dfmt); P.draws0 = g_draws;
    P.rp = nr_rp_on();
    if (P.rp) { nr_img *ax[9]; memcpy(ax, P.sx, sizeof ax); ax[8] = P.dx;   // (render passes: the pipelines were made for them, so a pass that cannot begin draws nothing)
        if (!nr_rp_begin(CB(), &ri, P.cfmt, P.dfmt, P.samples, ax, P.aw, P.ah, P.al, VK_SUBPASS_CONTENTS_INLINE)) { NRED_ONCE(140, "a render pass could not begin: its draws left out"); nr_pass_ts_end(CB(), 0); return 0; } }
    else nrv.vkCmdBeginRendering(CB(), &ri);
    if (getenv("DM_NR_LOGPASS")) NLOG("pass %ux%u x%u: colour %u %u %u %u, depth %u; target0 %p; targets %p %p %p %p n %d", P.w, P.h, P.layers, P.cfmt[0], P.cfmt[1], P.cfmt[2], P.cfmt[3], P.dfmt, rt && rt->n && rt->color[0] ? (const void *)rt->color[0]->mem : NULL, rt && rt->n > 0 && rt->color[0] ? (const void *)rt->color[0]->mem : NULL, rt && rt->n > 1 && rt->color[1] ? (const void *)rt->color[1]->mem : NULL, rt && rt->n > 2 && rt->color[2] ? (const void *)rt->color[2]->mem : NULL, rt && rt->n > 3 && rt->color[3] ? (const void *)rt->color[3]->mem : NULL, rt ? rt->n : -1);
    P.open = 1;
    return 1;
}
static VkRect2D scissor_rect(void) {
    VkRect2D sc = { { 0, 0 }, { P.w, P.h } };
    if (S.has_sc) { long x0 = S.sc.x < 0 ? 0 : S.sc.x, y0 = S.sc.y < 0 ? 0 : S.sc.y, x1 = (long)S.sc.x + S.sc.w, y1 = (long)S.sc.y + S.sc.h;
        if (P.scaled) { x0 = (long)(x0 * P.scx); y0 = (long)(y0 * P.scy); x1 = (long)(x1 * P.scx + 0.999f); y1 = (long)(y1 * P.scy + 0.999f); }   // (whole pixels that cover the game's rectangle)
        if (x1 > (long)P.w) x1 = P.w; if (y1 > (long)P.h) y1 = P.h;
        if (x1 <= x0 || y1 <= y0) return (VkRect2D){ { 0, 0 }, { 0, 0 } };
        sc = (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }; }
    return sc;
}
static void clear_in_pass(int ci, const VkClearValue *v, VkImageAspectFlags asp) {
    if (!pass_begin()) return;
    if (asp & VK_IMAGE_ASPECT_COLOR_BIT) { if (ci < 0 || ci >= P.ncolor || !P.cfmt[ci]) return; }
    else { if (!P.hd) asp &= ~VK_IMAGE_ASPECT_DEPTH_BIT; if (!P.hs) asp &= ~VK_IMAGE_ASPECT_STENCIL_BIT; if (!asp) return; }
    VkRect2D rc = scissor_rect(); if (!rc.extent.width || !rc.extent.height) return;
    VkClearAttachment a = { asp, (uint32_t)(ci < 0 ? 0 : ci), *v };
    VkClearRect cr = { rc, 0, P.layers };
    nrv.vkCmdClearAttachments(CB(), 1, &a, 1, &cr);
}
static VkClearColorValue clear_color(uint32_t fmt, const float rgba[4]) {
    VkClearColorValue c; int k = nr_fmt_is_int((VkFormat)fmt);
    for (int i = 0; i < 4; i++) { if (k == 1) c.uint32[i] = (uint32_t)rgba[i]; else if (k == 2) c.int32[i] = (int32_t)rgba[i]; else c.float32[i] = rgba[i]; }
    return c;
}

// ---------- Buffers by address ----------
static uint32_t ubo_word(int st, int reg, int off) {   // a bindless handle the game keeps in a uniform buffer: read from memory now
    if (st < 0 || st >= 6 || reg < 0 || reg >= 16) return 0;
    const p_bind_buf *u = &S.ubo[st][reg]; uint32_t h = 0;
    if (u->addr && (uint64_t)off + 4 <= u->size) memcpy(&h, (const void *)(uintptr_t)(u->addr + off), 4);
    return h;
}

// ---------- Descriptors: each of a stage's bindings filled the way the Switch's GPU would read it ----------
static uint32_t g_draw_binst, g_dispatch_dim[3]; static int g_logdraw;
static VkBuffer g_sup_b; static VkDeviceSize g_sup_o;   // (resolution scale: this draw's support buffer, its render scales filled; 0: the shared one, all 1)
// Reuse within a submission (DM_NR_REUSE=0 turns it off): a descriptor set with the same layout and writes as one made earlier in the submission is used again, as is a
// driver constant block with the same bytes; within a command buffer, state already set to the same value (pipeline, set, viewport, scissor, ...) is not set again
static int reuse_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_REUSE"); v = !(e && !strcmp(e, "0")); } return v; }
static uint64_t mix64(uint64_t h, uint64_t x) { h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); h *= 0xff51afd7ed558ccdull; return h ^ (h >> 33); }
#define HV(x) ((uint64_t)(uintptr_t)(x))

static int drv_place(const uint64_t *d, VkBuffer *b, VkDeviceSize *o) {   // a driver constant block (0xA00 bytes) into scratch memory, or the same bytes placed earlier
    static struct { uint64_t h; uint32_t gen; VkBuffer b; VkDeviceSize o; } c[256];
    uint64_t h = 0; for (uint32_t i = 0; i < 0xA00 / 8; i++) if (d[i]) h = mix64(h, d[i] ^ (uint64_t)i << 52);
    unsigned k = (unsigned)(h ^ h >> 29) & 255;
    if (reuse_on() && c[k].gen == g_nr_subgen && c[k].h == h && c[k].b) { *b = c[k].b; *o = c[k].o; g_drvreuse++; return 1; }
    uint8_t *m = nr_arena(0xA00, 256, b, o); if (!m) return 0;
    memcpy(m, d, 0xA00); c[k].h = h; c[k].gen = g_nr_subgen; c[k].b = *b; c[k].o = *o; g_drvnew++; return 1;
}
// the writes for a set: gathered stage by stage (stage_writes), then made into a set (desc_commit)
enum { NWMAX = 320 };
static struct { VkWriteDescriptorSet w[NWMAX]; VkDescriptorBufferInfo bi[NWMAX]; VkDescriptorImageInfo ii[NWMAX]; VkBufferView bv[NWMAX]; uint32_t n; } WR;
static uint64_t wr_hash(VkDescriptorSetLayout dsl) {   // the layout and every write WR holds
    uint64_t h = mix64(0, HV(dsl));
    for (uint32_t i = 0; i < WR.n; i++) { const VkWriteDescriptorSet *w = &WR.w[i]; h = mix64(h, (uint64_t)w->dstBinding | (uint64_t)w->descriptorType << 32);
        if (w->pBufferInfo) { h = mix64(h, HV(w->pBufferInfo->buffer)); h = mix64(h, w->pBufferInfo->offset); h = mix64(h, w->pBufferInfo->range); }
        else if (w->pImageInfo) { h = mix64(h, HV(w->pImageInfo->sampler)); h = mix64(h, HV(w->pImageInfo->imageView)); }
        else if (w->pTexelBufferView) h = mix64(h, HV(*w->pTexelBufferView)); }
    return h;
}
static VkDescriptorSet desc_commit(VkDescriptorSetLayout dsl) {
    uint64_t h = wr_hash(dsl);
    static struct { uint64_t h; uint32_t gen, n; VkDescriptorSetLayout dsl; VkDescriptorSet set; } dc[2048];
    unsigned k = (unsigned)(h ^ h >> 32) & 2047;
    if (reuse_on() && dc[k].gen == g_nr_subgen && dc[k].h == h && dc[k].dsl == dsl && dc[k].n == WR.n && dc[k].set) { WR.n = 0; g_dreuse++; return dc[k].set; }
    VkDescriptorSet set = nr_desc_alloc(dsl);
    if (set) { for (uint32_t i = 0; i < WR.n; i++) WR.w[i].dstSet = set;
        if (WR.n) nrv.vkUpdateDescriptorSets(N.dev, WR.n, WR.w, 0, NULL);
        dc[k].h = h; dc[k].gen = g_nr_subgen; dc[k].n = WR.n; dc[k].dsl = dsl; dc[k].set = set; g_dnew++; }
    WR.n = 0; return set;
}
static void stage_writes(nr_shader *s, int st, VkDescriptorSet set) {
    if (!s || !s->nres) return;
    VkWriteDescriptorSet *w = WR.w; VkDescriptorBufferInfo *bi = WR.bi; VkDescriptorImageInfo *ii = WR.ii; VkBufferView *bv = WR.bv; uint32_t nw = WR.n, lim = nw + 64 < NWMAX ? nw + 64 : NWMAX;
    static const VkDescriptorType DT[9] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE };
    for (int i = 0; i < s->nres && nw < lim; i++) {
        const spv_res *r = &s->res[i]; const nr_how *h = &s->how[i];
        w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = r->binding + s->shift, .descriptorCount = 1, .descriptorType = DT[r->kind < 9 ? r->kind : 1] };
        if (r->count > 1) NRED_ONCE(60, "shader %s: array binding %s gets its first element only", s->hex, r->name);
        switch (r->kind) {
        case SPV_RES_UBO: case SPV_RES_SSBO: {
            VkBuffer b = N.zero_buf; VkDeviceSize o = 0, n = 65536;
            if (h->what == NW_SUPPORT) { b = N.support_buf; if (g_sup_b) { b = g_sup_b; o = g_sup_o; n = 192 + 73 * 16; } }
            else if (h->what == NW_C1) { b = s->c1buf; o = s->c1off; n = s->c1len; }
            else if (h->what == NW_DRV0 || h->what == NW_DRV2) {   // the driver's constant segments: what NVN's driver keeps there, from the current bindings
                static uint64_t d64[0xA00 / 8]; uint8_t *d = (uint8_t *)d64; n = 0xA00;   // (built here, then placed: drv_place)
                memset(d, 0, 0xA00);
                if (h->what == NW_DRV0) {
                    int base = DM_GAME_NVN_SSBO_BASE(st);
                    if (base >= 0) for (int q = 0; q < 16; q++) { uint64_t a = S.ssbo[st][q].addr; uint32_t sz = (uint32_t)S.ssbo[st][q].size; memcpy(d + base + 16 * q, &a, 8); memcpy(d + base + 16 * q + 8, &sz, 4); }
                    if (st != 5) { const float mp = 2047.0f; memcpy(d + 0x610, &mp, 4); memcpy(d + 0x644, &g_draw_binst, 4); }
                    else { memcpy(d + 0x200, g_dispatch_dim, 12);
                           for (int q = 0; q < 16; q++) { uint64_t a = S.ubo[5][q].addr; uint32_t sz = (uint32_t)S.ubo[5][q].size; memcpy(d + 0x210 + 16 * q, &a, 8); memcpy(d + 0x210 + 16 * q + 8, &sz, 4); } }
                } else {
                    for (int q = 0; q < DM_GAME_NVN_TEX_SLOTS && q < NTEX; q++) { uint32_t th = (uint32_t)S.tex[st][q]; memcpy(d + DM_GAME_NVN_TEX_BASE + 8 * q, &th, 4); }
                    for (int q = 0; q < DM_GAME_NVN_IMG_SLOTS && q < 32; q++) { uint32_t ih = (uint32_t)S.img[st][q]; memcpy(d + DM_GAME_NVN_IMG_BASE + 8 * q, &ih, 4); }
                    for (int q = 0; q < 128; q++) { uint32_t sh = (uint32_t)S.samp[st][q]; memcpy(d + DM_GAME_NVN_SAMP_BASE + 8 * q, &sh, 4); }
                }
                if (!drv_place(d64, &b, &o)) { b = N.zero_buf; o = 0; break; }
            } else {
                uint64_t addr = 0, size = 0;
                if ((h->what == NW_CBUF || h->what == NW_UBOP) && h->reg < 16) { addr = S.ubo[st][h->reg].addr; size = S.ubo[st][h->reg].size; }
                else if (h->what == NW_SSBO && h->reg < 16) { addr = S.ssbo[st][h->reg].addr; size = S.ssbo[st][h->reg].size; }
                else if (h->what == NW_SBUFU) { uint32_t lo = ubo_word(st, h->reg, h->off), hi = ubo_word(st, h->reg, h->off + 4); addr = (uint64_t)hi << 32 | lo; }
                VkBuffer pb; VkDeviceSize po, left;
                if (addr && nr_pool_buf(addr, &pb, &po, &left)) {
                    // the rest of the pool up to what the shader can reach (64 KB uniform blocks): the Switch reads past the bound size into what follows, and the games read there
                    VkDeviceSize cap = r->kind == SPV_RES_UBO ? N.props.limits.maxUniformBufferRange : N.props.limits.maxStorageBufferRange, want = left;
                    if (r->kind == SPV_RES_UBO && want > 65536) want = 65536; if (want > cap) want = cap;
                    VkDeviceSize al = r->kind == SPV_RES_UBO ? N.props.limits.minUniformBufferOffsetAlignment : N.props.limits.minStorageBufferOffsetAlignment;
                    { static long ta = -1; if (ta < 0) { const char *x = getenv("DM_NR_TEST_SSBO_ALIGN"); ta = x ? atol(x) : 0; } if (ta > 0 && r->kind == SPV_RES_SSBO && (VkDeviceSize)ta > al) al = (VkDeviceSize)ta; }   // (test: a phone's storage alignment on the PC, 64 Adreno / 256 Mali)
                    static int snap = -1; if (snap < 0) snap = getenv("DM_NR_UBO_SNAP") != NULL;   // (debug: uniform blocks always copied, never bound in the pool)
                    if (r->kind == SPV_RES_UBO && nr_ubo_snap_on()) {   // DM_VK_UBO_SNAPSHOT (Q_G615_SAFE): a copy taken now, the bound size + 4 KB, at most 64 KB (as the older engine)
                        VkDeviceSize m = size ? size + 4096 : 65536; if (m > want) m = want; if (m > 65536) m = 65536;
                        if (nr_ubo_snap(addr, m, al, &b, &o)) n = m; else { b = N.zero_buf; o = 0; n = 65536; } }
                    else if ((!al || po % al == 0) && !(snap && r->kind == SPV_RES_UBO)) { b = pb; o = po; n = want; }
                    else if (st < 5 && r->kind == SPV_RES_SSBO && h->rw && g_ngb && gb_find(st, i, &b, &o, &n)) {}   // (gfx_bounce_prepare copied it to an aligned slot before the pass)
                    else if (st == 5 && r->kind == SPV_RES_SSBO && g_nbounce < 16 && bounce_on()) {   // compute (outside any pass): an aligned slot, copied in on the GPU now, back after the dispatch if written
                        VkDeviceSize m = size && size < want ? size : (want < (1u << 20) ? want : 1u << 20); if (m > (64u << 20)) m = 64u << 20; m = (m + 3) & ~(VkDeviceSize)3;
                        if (nr_arena(m, al, &b, &o)) { n = m; VkBufferCopy c = { po, o, m }; nrv.vkCmdCopyBuffer(CB(), pb, b, 1, &c); g_bounce[g_nbounce++] = (bounce_t){ pb, po, b, o, m, h->rw };
                            NRED_ONCE(153, "a compute storage buffer at a misaligned offset (%llu, the device wants %llu): through an aligned copy%s", (unsigned long long)po, (unsigned long long)al, h->rw ? ", written back" : ""); }
                        else { b = N.zero_buf; o = 0; n = 65536; }
                    }
                    else if (r->kind == SPV_RES_UBO || !h->rw) {   // misaligned: a snapshot of the memory now (what the GPU wrote earlier in this submission is not in it)
                        VkDeviceSize m = r->kind == SPV_RES_UBO ? want : (size && size < want ? size : want); if (m > (1u << 20)) m = 1u << 20;
                        uint8_t *dd = nr_arena(m, al, &b, &o); if (dd) { memcpy(dd, (const void *)(uintptr_t)addr, m); n = m; } else { b = N.zero_buf; o = 0; n = 65536; }
                        NRED_ONCE(61, "a buffer at a misaligned offset (%llu, the device wants %llu): bound as a snapshot", (unsigned long long)po, (unsigned long long)al); g_nsnap++;
                    } else NRED_ONCE(62, "a writable storage buffer at a misaligned offset: bound to zeros");
                } else if (addr) NRED_ONCE(63, "stage %d %s slot %d at %#llx is in no memory pool", st, r->kind == SPV_RES_UBO ? "uniform" : "storage", h->reg, (unsigned long long)addr);
                (void)size;
            }
            if (r->kind == SPV_RES_UBO && n > N.props.limits.maxUniformBufferRange) n = N.props.limits.maxUniformBufferRange;
            { static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL; if (dl) NLOG("   buf st %d b %u kind %d what %d zero %d o %llu n %llu", st, r->binding, r->kind, h->what, b == N.zero_buf, (unsigned long long)o, (unsigned long long)n); }
            bi[nw] = (VkDescriptorBufferInfo){ b, o, n ? n : 16 }; w[nw].pBufferInfo = &bi[nw]; nw++; break;
        }
        case SPV_RES_TEX: case SPV_RES_SIMG: case SPV_RES_IMG: {
            int storage = r->kind == SPV_RES_IMG; int tid = 0, sid = 0;
            if (h->what == NW_TEX) { uint64_t th = h->reg < NTEX ? S.tex[st][h->reg] : 0; tid = (int)(th & 0xfffff); sid = (int)(th >> 20 & 0xfff); }
            else if (h->what == NW_TEXU) { uint32_t th = ubo_word(st, h->reg, h->off); tid = (int)(th & 0xfffff); sid = (int)(th >> 20); }
            else if (h->what == NW_IMG) tid = h->reg < 32 ? (int)(S.img[st][h->reg] & 0xfffff) : 0;
            if (h->skind == NS_SEP) sid = h->sreg < 128 ? (int)(S.samp[st][h->sreg] >> 20) : 0;
            else if (h->skind == NS_UBO) sid = (int)(ubo_word(st, h->sreg, h->soff) >> 20);
            else if (h->skind == NS_ID) sid = h->sreg;
            VkSampler smp = VK_NULL_HANDLE;
            VkImageView v = nr_tex_view(tid, r, storage, &smp, sid);
            if (g_logdraw) { tex_t tt; view_t vv; int hv = 0; int ok = tid && nr_treg(tid, &tt, &vv, &hv);
                NLOG("   st %d %s: tid %d (%p) sid %d %s fmt %#x %ux%u target %d%s view fmt %#x, shader dim %d arr %d depth %d class %d", st, r->name, tid, ok ? (const void *)tt.mem : NULL, sid, v ? "view" : "DUMMY", ok ? tt.d.format : 0, ok ? tt.d.width : 0, ok ? tt.d.height : 0, ok ? tt.d.target : -1,
                     ok && hv && vv.set_format ? "(view format set)" : "", ok && hv ? vv.format : 0, r->dim, r->arrayed, r->depth, r->sclass); }
            if (!v) v = nr_dummy_view(r, storage);
            if (!storage && !smp) { smp = nr_dummy_samp(); if (v && tid) NRED_ONCE(65, "a texture (ID %d) with sampler ID %d, which is not registered: the stand-in sampler", tid, sid); }
            { static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL; if (dl) NLOG("   tex st %d b %u tid %d sid %d v %d s %d", st, r->binding, tid, sid, v != VK_NULL_HANDLE, smp != VK_NULL_HANDLE); }
            ii[nw] = (VkDescriptorImageInfo){ storage ? VK_NULL_HANDLE : smp, v, VK_IMAGE_LAYOUT_GENERAL }; w[nw].pImageInfo = &ii[nw]; nw++; break;
        }
        case SPV_RES_SAMP: ii[nw] = (VkDescriptorImageInfo){ nr_dummy_samp(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL }; w[nw].pImageInfo = &ii[nw]; nw++; NRED_ONCE(64, "separate sampler binding %s not resolved", r->name); break;
        case SPV_RES_TBUF: case SPV_RES_IBUF: {
            int tid = r->kind == SPV_RES_IBUF ? (h->reg < 32 ? (int)(S.img[st][h->reg] & 0xfffff) : 0) : (h->reg < NTEX ? (int)(S.tex[st][h->reg] & 0xfffff) : 0);
            bv[nw] = nr_tex_bview(tid, r->sclass); w[nw].pTexelBufferView = &bv[nw]; nw++; break;
        }
        }
    }
    WR.n = nw; (void)set;
}
// what the current command buffer has bound and set for draws (each bit of ok: that value is known)
static struct { uint32_t gen, ok, vbok; VkPipeline pipe; VkPipelineLayout pl; VkDescriptorSet set; VkViewport vp; VkRect2D sc; float bias[3], bc[4]; uint32_t st[6];
                VkBuffer vb[17], ib; VkDeviceSize vo[17], io; VkIndexType it; uint64_t ph; } D;
enum { D_VP = 1, D_SC = 2, D_BIAS = 4, D_BC = 8, D_ST = 16, D_IB = 32, D_PH = 64 };   // (D_PH: ph is the hash of the writes last pushed, with layout pl)
static void dyn_forget(void) { memset(&D, 0, sizeof D); }
static void dyn_fresh(void) { if (D.gen != g_nr_cbgen || !reuse_on()) { dyn_forget(); D.gen = g_nr_cbgen; } }
#define DYN_SAME(bit, field, val) ((D.ok & (bit)) && !memcmp(&D.field, &(val), sizeof D.field) ? (g_dynskip++, 1) : (memcpy(&D.field, &(val), sizeof D.field), D.ok |= (bit), 0))
// WR's writes bound as set 0 of the program's layout: pushed into the command buffer (pr->push: no set made or written; the same writes as the last push of a graphics
// draw in this command buffer are not pushed again), or as a set (desc_commit)

static int desc_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, nr_prog *pr) {
    int gfx = bp == VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (pr->push) {
        uint64_t h = gfx ? wr_hash(pr->dsl) : 0;
        if (gfx && (D.ok & D_PH) && D.ph == h && D.pl == pr->pl) { g_dynskip++; WR.n = 0; return 1; }
        if (WR.n) nrv.vkCmdPushDescriptorSetKHR(cb, bp, pr->pl, 0, WR.n, WR.w);
        WR.n = 0; g_dpush++;
        if (gfx) { D.ph = h; D.pl = pr->pl; D.ok |= D_PH; D.set = VK_NULL_HANDLE; }
        return 1;
    }
    uint32_t offs[64]; int nd = 0;
    if (pr->dyn && (nd = nr_dyn_fix(pr, WR.w, WR.n, offs)) < 0) { NRED_ONCE(216, "a program's uniform buffers do not match its dynamic layout: left out"); WR.n = 0; return 0; }   // (DM_NR_DYNUBO)
    VkDescriptorSet set = desc_commit(pr->dsl); if (!set) return 0;
    if (!gfx || nd || set != D.set || pr->pl != D.pl) { nrv.vkCmdBindDescriptorSets(cb, bp, pr->pl, 0, 1, &set, (uint32_t)nd, offs); if (gfx) { D.set = set; D.pl = pr->pl; D.ok &= ~(uint32_t)D_PH; } }
    return 1;
}

// ---------- Draws ----------
static VkPrimitiveTopology topo_of(int prim) {
    switch (prim) { case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST; case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case NVN_DRAW_PRIMITIVE_LINE_LOOP: case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY; case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
        case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY; case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
        case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; }
}
// a vertex attribute's format as the shader input reads it (cls: 0 float, 1 uint, 2 sint): a 32-bit format of the other kind gives the same bits, as the Switch's GPU hands them over
static VkFormat vfmt_for(int nvn_fmt, int cls) {
    int fc; VkFormat f = (VkFormat)nvn_vfmt_to_vk(nvn_fmt, &fc);
    if (!f) return VK_FORMAT_UNDEFINED;
    int fi = f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT ? (int)(f - VK_FORMAT_R32_UINT) : -1;
    if (fi >= 0) { int base = fi / 3 * 3, kind = fi % 3, want = cls == 0 ? 2 : cls == 1 ? 0 : 1; if (kind != want) return (VkFormat)(VK_FORMAT_R32_UINT + base + want); return f; }
    if (cls == fc) return f;
    static const VkFormat U[] = { VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT };
    static const VkFormat I[] = { VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT };
    for (int i = 0; i < 8; i++) if (U[i] == f || I[i] == f) { if (cls == 1) return U[i]; if (cls == 2) return I[i]; NRED_ONCE(70, "an integer vertex format (%#x) under a float input: read as it is", nvn_fmt); return f; }
    if (cls) NRED_ONCE(71, "a float vertex format (%#x) under an integer input: read as it is", nvn_fmt);
    return f;
}
// The binding constant attributes read (one zero buffer, stride 0): 16, past the game's 16 streams, where the GPU has 17 or more vertex bindings; on GPUs with 16
// (PowerVR, some Adreno and Mali: maxVertexInputBindings) the first stream this draw does not use instead (VUID-VkVertexInputBindingDescription-binding-00618).
// Its bit moves in vbm too; the binding loops give it the zero buffer. 16 when every stream is in use (logged)
static int const_bind(nr_pkey *k, uint32_t *vbm) {
    if (!(*vbm >> 16 & 1) || N.props.limits.maxVertexInputBindings > 16) return 16;
    uint32_t lim = N.props.limits.maxVertexInputBindings, b = 0; while (b < lim && (*vbm >> b & 1)) b++;
    if (b >= lim) { NRED_ONCE(148, "a draw with all %u vertex bindings in use and constant attributes: past the GPU's limit", lim); return 16; }
    for (int l = 0; l < 32; l++) if (k->attr[l].used && k->attr[l].bind == 16) k->attr[l].bind = (uint8_t)b;
    *vbm = (*vbm & ~(1u << 16)) | 1u << b; return (int)b;
}
static VkCompareOp cmp_of(int nvn) { return nvn >= 1 && nvn <= 8 ? (VkCompareOp)(nvn - 1) : VK_COMPARE_OP_ALWAYS; }
static VkStencilOp sop_of(int nvn) { return nvn >= 1 && nvn <= 8 ? (VkStencilOp)(nvn - 1) : VK_STENCIL_OP_KEEP; }
// a draw's program: the graphics stages only. A compute program the game left bound must not join it: its bindings start at 0 like the vertex stage's, which made
// layouts with the same binding twice (and vertex resources marked compute-only), invalid Vulkan that lavapipe let through
static nr_prog *cur_prog(void) {
    if (S.prog_dirty) { const prog_t *g[6]; memcpy(g, S.bst, sizeof g); g[5] = NULL; S.prog = nr_prog_get(g); S.prog_dirty = 0; }
    return S.prog;
}

// The compute route (nr_tfc.c): the capture as one dispatch of the vertex shader's compute variant, outside any pass, between full barriers (the draws after it read the
// buffers as vertex input); the vertex streams it reads bound as storage buffers. 0: not taken (a stream too many, a format or variant it cannot do): the vertex route
static int tfc_capture(const p_draw *dw, nr_shader *vs, nr_prog *pr, const nr_pkey *k, const VkBuffer *tb, const VkDeviceSize *to, const VkDeviceSize *tr, const uint32_t *pc5) {
    nr_tfc_fetch f; if (!nr_tfc_prep(k, &f)) return 0;
    VkPipeline p = nr_tfc_pso(pr, &f); if (!p) return 0;
    pass_end(); VkCommandBuffer cb = CB(); bar_full(cb);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    uint32_t pc[16] = { 0 }; memcpy(pc, pc5, 5 * sizeof *pc); pc[5] = (uint32_t)dw->count; pc[6] = (uint32_t)dw->base_instance;
    WR.n = 0; stage_writes(vs, 0, VK_NULL_HANDLE);
    for (int b = 0; b < 4; b++) if (tb[b] && WR.n < NWMAX) { uint32_t nw = WR.n++; WR.bi[nw] = (VkDescriptorBufferInfo){ tb[b], to[b], tr[b] };
        WR.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = NR_TF_BIND + (uint32_t)b, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WR.bi[nw] }; }
    for (int s = 0; s < f.nslot && WR.n < NWMAX; s++) { uint32_t nw = WR.n++; nr_tfc_vb(S.vbuf[f.stream[s]].address, &WR.bi[nw], &pc[7 + s]);
        WR.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = NR_TFC_VB + (uint32_t)s, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WR.bi[nw] }; }
    desc_bind(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pr);
    nrv.vkCmdPushConstants(cb, pr->pl, pr->pcst, 0, sizeof pc, pc);
    nrv.vkCmdDispatch(cb, ((uint32_t)dw->count + NR_TFC_LOCAL - 1) / NR_TFC_LOCAL, 1, 1);
    bar_full(cb);
    { static _Atomic int once; if (!once++) NLOG("transform feedback: first capture as compute (vertex %s, %d vertices)", vs->hex, dw->count); }
    return 1;
}
// ---------- Transform feedback: a draw with rasterizer discard while capturing (Legends: Arceus / Z-A skin their characters so): as a dispatch of the vertex shader's
// compute variant (tfc_capture above, the default); else the vertex shader's capture variant stores its outputs into the bound buffers (spv_tf_variant), in an empty
// pass of its own (or as points, nr_tfp.c); each buffer's write position moves on by what was captured ----------
static void tf_draw(const p_draw *dw, const p_draw_idx *di) {
    if (!dw || dw->ind || dw->mdi_cnt || dw->instances > 1 || dw->prim == NVN_DRAW_PRIMITIVE_TRIANGLE_FAN || dw->prim == NVN_DRAW_PRIMITIVE_QUADS) {
        (void)di; NRED_ONCE(110, "a transform feedback draw that is indexed, indirect, instanced or a fan / quad list: not captured"); return; }
    if (dw->count <= 0) return;
    nr_prog *pr = cur_prog(); if (!pr || !pr->sh[0] || !pr->tf) { NRED_ONCE(111, "transform feedback with a vertex shader that has no capture variant: not captured"); return; }
    nr_shader *vs = pr->sh[0];
    pr = nr_prog_of_vs(vs); if (!pr || !pr->tf) return;   // (the vertex stage alone: the bound fragment shader takes no part in a capture)
    int tn = 0;
    VkBuffer tb[4] = {0}; VkDeviceSize to[4] = {0}, tr[4] = {0}; uint32_t pc[5] = { (uint32_t)dw->first, 0, 0, 0, 0 };
    VkDeviceSize al = N.props.limits.minStorageBufferOffsetAlignment ? N.props.limits.minStorageBufferOffsetAlignment : 256;
    for (int b = 0; b < 4; b++) { if (!vs->tf_stride[b]) continue;
        uint64_t n = (uint64_t)dw->count * vs->tf_stride[b], at = S.tf[b].addr + S.tf_off[b]; VkDeviceSize o;
        if (!S.tf[b].addr || S.tf_off[b] + n > S.tf[b].size || !nr_pool_buf(at, &tb[b], &o, NULL)) { NRED_ONCE(112, "a transform feedback buffer unbound, too small or in no memory pool: not captured"); return; }
        to[b] = o & ~(al - 1); tr[b] = o - to[b] + n; pc[1 + b] = (uint32_t)((o - to[b]) / 4); }   // (bound at an aligned offset; the shader starts that many words in)
    nr_pkey k; memset(&k, 0, sizeof k); k.prog = pr; k.tfcap = 1; k.discard = 1; k.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; k.samples = 1; k.depth_zero = (uint8_t)N.depth_zero;
    k.cull = VK_CULL_MODE_NONE; k.dcmp = VK_COMPARE_OP_ALWAYS; k.sop[0][3] = k.sop[1][3] = VK_COMPARE_OP_ALWAYS; uint32_t vbm = 0;
    for (int i = 0; i < vs->nin; i++) {
        uint32_t loc = vs->in[i].location; if (loc >= 32) continue;
        k.attr[loc].used = 1;
        if ((int)loc < S.nattr && loc < 16) { va_st a; memcpy(&a, &S.attr[loc], 4);
            VkFormat f = a.fmt ? vfmt_for((int)a.fmt, vs->in[i].sclass) : VK_FORMAT_UNDEFINED;
            if (f && a.stream < 16) { k.attr[loc].fmt = f; k.attr[loc].off = a.offset; k.attr[loc].bind = (uint8_t)a.stream; k.attr[loc].inst = S.stream[a.stream].divisor != 0; k.attr[loc].div = S.stream[a.stream].divisor;
                                      k.stride[a.stream] = S.stream[a.stream].stride; vbm |= 1u << a.stream; continue; } }
        k.attr[loc].fmt = vs->in[i].sclass == 1 ? VK_FORMAT_R32G32B32A32_UINT : vs->in[i].sclass == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT; k.attr[loc].bind = 16; vbm |= 1u << 16;
    }
    if (nr_tfc_on() && tfc_capture(dw, vs, pr, &k, tb, to, tr, pc)) { for (int b = 0; b < 4; b++) if (tb[b]) S.tf_off[b] += (uint64_t)dw->count * vs->tf_stride[b]; return; }
    if (nr_tfp_on() && !(tn = nr_tfp_fit(vs, dw->count))) return;   // (as points, nr_tfp.c: into tn targets)
    int cbnd = const_bind(&k, &vbm);
    if (tn) nr_tfp_key(&k, tn);
    VkPipeline pipe = nr_pso_get(&k); if (!pipe) return;
    pass_end(); VkCommandBuffer cb = CB(); bar_full(cb);
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 1, 1 } }, .layerCount = 1 };
    nr_img *nx[9] = { 0 }; uint32_t nz[9] = { 0 }; uint32_t ncf[8] = { 0 }, rows = 0, tbase[4] = { pc[1], pc[2], pc[3], pc[4] };
    int tfrp = !tn && nr_rp_on();   // (nr_rp.c: no attachments)
    if (tn) { if (!nr_tfp_begin(cb, tn, dw->count, &rows)) return; pc[1] = rows; pc[2] = pc[3] = pc[4] = 0; }   // (the point variant's push constants: { first, rows })
    else if (tfrp && !nr_rp_begin(cb, &ri, ncf, 0, k.samples ? k.samples : 1, nx, nz, nz, nz, VK_SUBPASS_CONTENTS_INLINE)) { NRED_ONCE(141, "a capture's render pass could not begin: left out"); return; }
    else if (!tfrp) nrv.vkCmdBeginRendering(cb, &ri);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    WR.n = 0; stage_writes(vs, 0, VK_NULL_HANDLE);
    for (int b = 0; b < 4; b++) if (tb[b] && WR.n < NWMAX) { uint32_t nw = WR.n++; WR.bi[nw] = (VkDescriptorBufferInfo){ tb[b], to[b], tr[b] };
        WR.w[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = NR_TF_BIND + (uint32_t)b, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &WR.bi[nw] }; }
    dyn_fresh(); desc_bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr);
    nrv.vkCmdPushConstants(cb, pr->pl, pr->pcst, 0, sizeof pc, pc);
    if (!tn) { VkViewport v = { 0, 0, 1, 1, 0, 1 }; VkRect2D sc = { { 0, 0 }, { 1, 1 } }; nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc); }   // (points: nr_tfp_begin set them)
    nrv.vkCmdSetDepthBias(cb, 0, 0, 0); float bc[4] = {0}; nrv.vkCmdSetBlendConstants(cb, bc);
    // (no stencil values: the capture pipeline has no stencil target, and setting them there is invalid, VUID 08608)
    for (uint32_t b = 0; b <= 16; b++) { if (!(vbm >> b & 1)) continue;
        VkBuffer vb = N.zero_buf; VkDeviceSize vo = 0;
        if (b < 16 && (int)b != cbnd && S.vbuf[b].address && !nr_pool_buf(S.vbuf[b].address, &vb, &vo, NULL)) { vb = N.zero_buf; vo = 0; }
        nrv.vkCmdBindVertexBuffers(cb, b, 1, &vb, &vo); }
    nrv.vkCmdDraw(cb, (uint32_t)dw->count, 1, (uint32_t)dw->first, (uint32_t)dw->base_instance);
    if (tn) nr_tfp_end(cb, tn, dw->count, vs, tb, to, tr, tbase); else if (tfrp) nr_rp_end(cb); else nrv.vkCmdEndRendering(cb);
    bar_full(cb);
    dyn_forget();   // (its pipeline, set and state replaced the draws')
    for (int b = 0; b < 4; b++) if (tb[b]) S.tf_off[b] += (uint64_t)dw->count * vs->tf_stride[b];
}
// ---------- Reading an attachment of the open pass: a draw sampling (or storing to) an image the open pass draws into. On a tiler the pass's content is still in
// tile memory, so the read sees stale memory; on any GPU the writes before it in the same pass are not made visible without a barrier. The pass ends first (its writes
// stored and a barrier), and the draw begins a new pass that loads them. Checked before anything of the draw is bound (pass_end may split the submission).
// DM_NR_HAZARD=0: not checked, log: counted only. DM_NR_STATS shows the count
static int hazard_mode(void) { static int m = -1; if (m < 0) { const char *x = getenv("DM_NR_HAZARD"); m = !x ? 2 : !strcmp(x, "0") ? 0 : !strcmp(x, "log") ? 1 : 2; } return m; }
static int res_tid(int st, const spv_res *r, const nr_how *h) {
    if (h->what == NW_TEX) return h->reg < NTEX ? (int)(S.tex[st][h->reg] & 0xfffff) : 0;
    if (h->what == NW_TEXU) return (int)(ubo_word(st, h->reg, h->off) & 0xfffff);
    if (h->what == NW_IMG) return h->reg < 32 ? (int)(S.img[st][h->reg] & 0xfffff) : 0;
    (void)r; return 0;
}
// ---------- Resolution scale: the support buffer's render scales for a draw or dispatch (Ryujinx SupportBuffer: RenderScale[0] the render target's, then
// fragment (or compute) textures and images at 1 + their descriptor index, vertex ones after the fragment stage's count, frag_scale_count at byte 176) ----------
int nr_pixel_exact(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PIXEL_EXACT"); v = !(e && !strcmp(e, "0")); NLOG("resolution scale: full-screen steps read %s", v ? "exactly the pixel they draw (DM_NR_PIXEL_EXACT=0: as before)" : "the pixel or its neighbour (DM_NR_PIXEL_EXACT=0)"); } return v; }
static void sup_prepare(nr_prog *pr, int compute) {
    g_sup_b = VK_NULL_HANDLE; if (!nr_res_on()) return;
    float rs[73]; for (int i = 0; i < 73; i++) rs[i] = 1.0f; int any = 0;
    if (!compute && P.scaled) { rs[0] = P.scx; any = 1; }
    int nfrag = !compute && pr->sh[1] ? pr->sh[1]->nsidx : 0;
    for (int st = compute ? 5 : 0; st < (compute ? 6 : 2); st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue; int base = st == 0 ? nfrag : 0;
        for (int i = 0; i < sh->nres; i++) { int k = sh->sidx[i]; if (k < 0 || 1 + base + k >= 73) continue;
            int tid = res_tid(st, &sh->res[i], &sh->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
            if (x && x->scaled && !(g_nr_sgsr_bind && x->sgsr_ok && x->twin_img && sh->res[i].kind != SPV_RES_IMG)) { rs[1 + base + k] = nr_img_sx(x); any = 1;
                if (st == 1 && P.scaled && x->w == P.w && x->h == P.h && sh->res[i].kind != SPV_RES_IMG && nr_pixel_exact()) { rs[0] = nr_px_scale(P.scx); rs[1 + base + k] = -rs[0]; } } } }
    if (!any) return;
    static struct { uint64_t h; uint32_t gen; VkBuffer b; VkDeviceSize o; } c[64];
    uint64_t h = mix64(0, (uint64_t)nfrag); for (int i = 0; i < 73; i++) { uint32_t u; memcpy(&u, &rs[i], 4); if (u != 0x3f800000u) h = mix64(h, (uint64_t)u << 8 | (uint64_t)i); }
    unsigned k = (unsigned)(h ^ h >> 31) & 63;
    if (c[k].gen == g_nr_subgen && c[k].h == h && c[k].b) { g_sup_b = c[k].b; g_sup_o = c[k].o; return; }
    uint8_t *m = nr_arena(192 + 73 * 16, 256, &g_sup_b, &g_sup_o); if (!m) { g_sup_b = VK_NULL_HANDLE; return; }
    memset(m, 0, 192 + 73 * 16); int32_t fc = nfrag; memcpy(m + 176, &fc, 4);
    for (int i = 0; i < 73; i++) memcpy(m + 192 + 16 * i, &rs[i], 4);
    c[k].h = h; c[k].gen = g_nr_subgen; c[k].b = g_sup_b; c[k].o = g_sup_o;
}
static int prog_stw(nr_prog *pr) {   // a graphics stage writes storage (buffers or images): cached in pr->stw (0 not yet known, 1 no, 2 yes)
    if (!pr->stw) { pr->stw = 1; for (int st = 0; st < 5; st++) { nr_shader *s = pr->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) if ((s->res[i].kind == SPV_RES_SSBO && s->how[i].rw) || s->res[i].kind == SPV_RES_IMG || s->res[i].kind == SPV_RES_IBUF) pr->stw = 2; } }
    return pr->stw == 2;
}
static int vs_reads_fresh(nr_prog *pr) {   // a vertex-side stage (vertex, tessellation, geometry) reads an image drawn into since the last full barrier
    static const int VST[4] = { 0, 2, 3, 4 };
    for (int q = 0; q < 4; q++) { nr_shader *s = pr->sh[VST[q]]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) { const spv_res *r = &s->res[i];
            if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
            int tid = res_tid(VST[q], r, &s->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
            if (x && x->att_gen == g_full_gen) return 1; } }
    return 0;
}
// DM_NR_SGSR (nr_sgsr.c): before a draw into full-size targets, each scaled image its fragment stage samples (one level) gets an upscale into its twin, once per
// content (sgsr_ok), outside any pass; the draw then binds the twin (nr_tex_view) at scale 1. 1: the draw binds through twins
static int sgsr_prepare(nr_prog *pr) {
    if (!nr_sgsr_on || !nr_sgsr_up || !nr_sgsr_on() || !nr_res_on() || !P.rt) return 0;
    const p_set_rt *rt = P.rt; nr_img *t0 = NULL;
    for (int i = 0; i < rt->n && i < 8 && !t0; i++) if (rt->color[i]) t0 = nr_img_for(rt->color[i]);
    if (!t0 || t0->scaled) return 0;   // (a scaled pass reads scaled images as they are)
    nr_shader *fs = pr->sh[1]; if (!fs) return 0; int any = 0;
    for (int i = 0; i < fs->nres; i++) { const spv_res *r = &fs->res[i]; if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG) continue;
        int tid = res_tid(1, r, &fs->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL;
        if (!x || !x->scaled || x->drop || x->levels != 1 || x->samples > 1 || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        if (!x->sgsr_ok && nr_sgsr_takes && !nr_sgsr_takes(x)) continue;
        if (!x->sgsr_ok) { if (P.open) pass_end(); outside(); nr_img *tw = nr_sgsr_up(CB(), x); dyn_forget(); if (!tw) continue; x->twin_img = tw; x->sgsr_ok = 1; }   // (dyn_forget: its pipeline, set and viewport replaced the game's, as copy_draw)
        any = 1; }
    return any;
}
// A draw whose vertex side (vertex / tessellation / geometry; not fragment) writes storage, after other draws in the open pass with no game barrier between: on the
//   Switch the earlier draws' vertex fetches finish before a later draw's vertex-stage writes; in a Vulkan pass the draws' vertex stages may overlap, so the writer can
//   change what an earlier draw still reads (Xenoblade X's foliage, seedds/nxnative e110976e7; Scarlet's vertex shader 1b845b5814a3a1bc writes storage). The pass ends
//   first; its end's barrier orders them. DM_NR_VWAR=0: left as before
static uint64_t g_vwar;
static int vwar_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_VWAR"); v = !(e && !strcmp(e, "0")); } return v; }
static int vside_writes(nr_prog *pr) {
    static const int VS[4] = { 0, 2, 3, 4 };
    for (int q = 0; q < 4; q++) { nr_shader *s = pr->sh[VS[q]]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) if ((s->res[i].kind == SPV_RES_SSBO && s->how[i].rw) || s->res[i].kind == SPV_RES_IMG || s->res[i].kind == SPV_RES_IBUF) return 1; }
    return 0;
}
static int pass_hazard(nr_prog *pr) {
    if (!P.open || !hazard_mode()) return 0;
    if (vwar_on() && g_draws > P.draws0 && vside_writes(pr)) { if (!g_vwar++) NLOG("a draw writes storage from its vertex side after other draws in the open pass: the pass ends first (DM_NR_VWAR=0 leaves it)"); P.stw = 1; return 1; }   // (stw: a full barrier at its end, narrow ones leave the vertex stages out)
    for (int st = 0; st < 5; st++) { nr_shader *s = pr->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres; i++) { const spv_res *r = &s->res[i];
            if (r->kind != SPV_RES_TEX && r->kind != SPV_RES_SIMG && r->kind != SPV_RES_IMG) continue;
            int tid = res_tid(st, r, &s->how[i]); nr_img *x = tid ? nr_tex_img(tid) : NULL; if (!x) continue;
            for (int k = 0; k < 9; k++) if (P.sx[k] && (P.sx[k] == x || P.sx[k]->mem == x->mem)) {
                g_hazards++; NRED_ONCE(151, "a draw reads an image the open pass draws into (slot %d, %s): %s", k, r->name, hazard_mode() == 2 ? "the pass ends first" : "left as it is (DM_NR_HAZARD=log)");
                return hazard_mode() == 2; } } }
    return 0;
}
// ---------- A draw whose shaders write a storage buffer at an offset the device cannot bind (64 / 256-byte alignment on stock Adreno / Mali): before, bound to zeros
// (its reads got 0, its writes were lost: Scarlet's vertex shader 1b845b5814a3a1bc writes vp_s0). Now, before the draw touches its pass, each one is copied (outside any
// pass, on the GPU, in order) to an aligned slot that stage_writes binds; after the draw the pass ends and the slots are copied back. Two pass breaks, for these draws only.
// DM_NR_BOUNCE=0: zeros, as before
static int gb_find(int st, int i, VkBuffer *b, VkDeviceSize *o, VkDeviceSize *n) {
    for (int k = 0; k < g_ngb; k++) if (g_gb[k].st == st && g_gb[k].i == i) { *b = g_gb[k].ab; *o = g_gb[k].ao; *n = g_gb[k].n; return 1; }
    return 0;
}
static int gfx_bounce_prepare(nr_prog *pr) {
    g_ngb = 0; if (!bounce_on()) return 0;
    VkDeviceSize al = N.props.limits.minStorageBufferOffsetAlignment;
    { static long ta = -1; if (ta < 0) { const char *x = getenv("DM_NR_TEST_SSBO_ALIGN"); ta = x ? atol(x) : 0; } if (ta > 0 && (VkDeviceSize)ta > al) al = (VkDeviceSize)ta; }
    if (al <= 1) return 0;
    for (int st = 0; st < 5; st++) { nr_shader *sh = pr->sh[st]; if (!sh) continue;
        for (int i = 0; i < sh->nres && g_ngb < 8; i++) { const spv_res *r = &sh->res[i]; const nr_how *h = &sh->how[i];
            if (r->kind != SPV_RES_SSBO || !h->rw) continue;
            uint64_t addr = 0, size = 0;
            if (h->what == NW_SSBO && h->reg < 16) { addr = S.ssbo[st][h->reg].addr; size = S.ssbo[st][h->reg].size; }
            else if (h->what == NW_SBUFU) { uint32_t lo = ubo_word(st, h->reg, h->off), hi = ubo_word(st, h->reg, h->off + 4); addr = (uint64_t)hi << 32 | lo; }
            VkBuffer pb; VkDeviceSize po, left; if (!addr || !nr_pool_buf(addr, &pb, &po, &left) || po % al == 0) continue;
            VkDeviceSize m = size && size < left ? size : (left < (1u << 20) ? left : 1u << 20); m = (m + 3) & ~(VkDeviceSize)3; if (!m) continue;
            if (!g_ngb) { outside(); bar_full(CB()); }
            VkBuffer ab; VkDeviceSize ao; if (!nr_arena(m, al, &ab, &ao)) continue;
            VkBufferCopy c = { po, ao, m }; nrv.vkCmdCopyBuffer(CB(), pb, ab, 1, &c);
            g_gb[g_ngb++] = (gbounce_t){ st, i, pb, po, ab, ao, m };
            NRED_ONCE(154, "a draw writes a storage buffer at a misaligned offset (%llu, the device wants %llu): through an aligned copy, written back after the draw", (unsigned long long)po, (unsigned long long)al); } }
    if (g_ngb) bar_full(CB());
    return g_ngb;
}
static void gfx_bounce_finish(void) {
    if (!g_ngb) return;
    pass_end(); VkCommandBuffer cb = CB(); bar_full(cb);
    for (int k = 0; k < g_ngb; k++) { VkBufferCopy c = { g_gb[k].ao, g_gb[k].po, g_gb[k].n }; nrv.vkCmdCopyBuffer(cb, g_gb[k].ab, g_gb[k].pb, 1, &c); g_ngbounced++; }
    bar_full(cb); g_ngb = 0;
}
static void draw(const p_draw *dw, const p_draw_idx *di) {
    { static long mx = -2; static long n; if (mx == -2) { const char *e = getenv("DM_NR_DRAWMAX"); mx = e ? atol(e) : -1; } if (mx >= 0 && n++ >= mx) return; }   // (diagnosis: draws after the first N left out)
    g_draw_binst = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i;
    // an indirect-count multi-draw (hle_nvn.c: one record a draw, pad = max | stride << 16): where the GPU can read the count (vkCmdDraw*IndirectCount) the group's first
    // record makes all its draws in order with the count the GPU wrote, and the others are left out; else the count is read now (as written so far: DM_NR_MDI_CPU=1 forces that)
    int mgroup = 0; uint32_t mmax = 0, mstride = 0;
    if (mdi) { g_nmdi++; uint32_t pd = dw ? (uint32_t)dw->pad : (uint32_t)di->pad; mmax = pd & 0xffffu; mstride = pd >> 16;
        static int cpu = -1; if (cpu < 0) cpu = getenv("DM_NR_MDI_CPU") != NULL;
        if (!cpu && N.mdic && nrv.vkCmdDrawIndirectCount && nrv.vkCmdDrawIndexedIndirectCount && mmax && mstride >= (dw ? 16u : 20u) && !(mstride & 3) && !(mdi & 3)) { if (mdi_i) return; mgroup = 1; }
        else { uint32_t n = 0; memcpy(&n, (const void *)(uintptr_t)mdi, 4); if ((uint32_t)mdi_i >= n) return; } }
    if (S.rast_discard) { if (S.tf_on) tf_draw(dw, di); return; }   // (rasterizer discard without capturing changes nothing)
    if (S.poly.cull == NVN_FACE_FRONT_AND_BACK) return;
    nr_prog *pr = cur_prog(); if (!pr || !pr->sh[0]) { g_skips++; NRED_ONCE(73, "a draw without a vertex shader"); return; }
    if (!g_nr_lsplit && nr_layer_cap() && pr->sh[0]->lbias && !pr->sh[2] && !pr->sh[3] && !pr->sh[4] && pass_begin() && P.layers > (uint32_t)nr_layer_cap()) {   // (nr_layer_cap: the draw once a group of layers, each in a pass of its own; the next draw begins the whole pass again)
        uint32_t n = P.layers; pass_end();
        for (uint32_t g = 0; g * (uint32_t)nr_layer_cap() < n; g++) { g_nr_lsplit = g + 1; draw(dw, di); pass_end(); bar_full(CB()); }   // (a barrier after each group: its slices stored before the next pass on the image loads; without, Arm's driver hung the GPU now and then, Lumiose 12-15)
        g_nr_lsplit = 0; { static int said; if (!said++) NLOG("layered passes: a draw into %u layers (vertex %s) drawn %d layers at a time", n, pr->sh[0]->hex, nr_layer_cap()); }
        return; }
    int prim = dw ? dw->prim : di->prim;
    if (pass_hazard(pr)) pass_end();   // (before pass_begin: the new pass loads what the old one stored)
    if (narrow_on() && (g_bar_pend == 2 || (P.open && P.narrow)) && vs_reads_fresh(pr)) {   // (narrow barriers: its vertex side must see what was drawn)
        if (P.open) { pass_end(); g_nbreak++; } if (g_bar_pend) g_bar_pend = 1; }
    gfx_bounce_prepare(pr);   // (misaligned writable storage: copied to aligned slots outside the pass first)
    int sgsr = sgsr_prepare(pr);
    if (!pass_begin()) return;
    if (narrow_on() && prog_stw(pr)) P.stw = 1;   // (after pass_begin, which starts the flag over)
    // the pipeline's state
    nr_pkey k; memset(&k, 0, sizeof k); k.prog = pr;
    memcpy(k.cfmt, P.cfmt, sizeof k.cfmt); k.dfmt = P.dfmt; k.samples = (uint8_t)P.samples;
    int quads = prim == NVN_DRAW_PRIMITIVE_QUADS || prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP;
    k.topo = (uint8_t)(quads ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : topo_of(prim));
    k.poly = S.poly.mode == NVN_POLYGON_MODE_LINE ? 1 : S.poly.mode == NVN_POLYGON_MODE_POINT ? 2 : 0;
    k.cull = (uint8_t)(S.poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : S.poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
    int ccw = S.poly.front == NVN_FRONT_FACE_CCW; if (N.origin_ll) ccw = !ccw;
    k.front = (uint8_t)(ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    k.clamp = (uint8_t)!!S.depth_clamp; k.depth_zero = (uint8_t)N.depth_zero; k.a2c = S.ms.a2c;
    k.logic_en = S.color.logic_op != NVN_LOGIC_OP_COPY; k.logic_op = k.logic_en ? (uint8_t)S.color.logic_op : 0; k.chmask = S.chmask.mask;
    // only what the pipeline uses goes into the key (pso_make reads a target's blend only when it blends): the game leaves old blend values in targets that do
    // not blend, which made one pipeline many keys (the cooked list, scratchpad cook/, found title and field differing only there)
    for (int i = 0; i < 8; i++) if (k.cfmt[i] && (S.color.blend_en >> i & 1)) { k.blend_en |= (uint8_t)(1u << i); memcpy(&k.blend[i], &S.blend[i], sizeof S.blend[i]); }
    k.dt = (uint8_t)(P.hd && S.ds.dt); k.dw = (uint8_t)(k.dt && S.ds.dw); k.dcmp = (uint8_t)(k.dt ? cmp_of(S.ds.df) : VK_COMPARE_OP_ALWAYS);
    k.st = (uint8_t)(P.hs && S.ds.st);
    if (P.ddrop && (S.ds.dt || S.ds.st)) NRED_ONCE(164, "resolution scale: a draw tests depth or stencil in a pass whose scaled depth target was left out: drawn without the test (DM_NR_RES_SCALE=1 to compare)");
    if (k.st) { int f[2][4] = { { S.ds.fail_f, S.ds.zpass_f, S.ds.zfail_f, S.ds.sf_f }, { S.ds.fail_b, S.ds.zpass_b, S.ds.zfail_b, S.ds.sf_b } };
        for (int fc = 0; fc < 2; fc++) { for (int j = 0; j < 3; j++) k.sop[fc][j] = (uint8_t)sop_of(f[fc][j]); k.sop[fc][3] = (uint8_t)cmp_of(f[fc][3]); } }
    else for (int fc = 0; fc < 2; fc++) k.sop[fc][3] = VK_COMPARE_OP_ALWAYS;
    nr_shader *vs = pr->sh[0]; uint32_t vbm = 0;
    for (int i = 0; i < vs->nin; i++) {
        uint32_t loc = vs->in[i].location; if (loc >= 32) continue;
        k.attr[loc].used = 1;
        if ((int)loc < S.nattr && loc < 16) { va_st a; memcpy(&a, &S.attr[loc], 4);
            VkFormat f = a.fmt ? vfmt_for((int)a.fmt, vs->in[i].sclass) : VK_FORMAT_UNDEFINED;
            if (f && a.stream < 16) { k.attr[loc].fmt = f; k.attr[loc].off = a.offset; k.attr[loc].bind = (uint8_t)a.stream; k.attr[loc].inst = S.stream[a.stream].divisor != 0; k.attr[loc].div = S.stream[a.stream].divisor;
                                      k.stride[a.stream] = S.stream[a.stream].stride; vbm |= 1u << a.stream; continue; } }
        k.attr[loc].fmt = vs->in[i].sclass == 1 ? VK_FORMAT_R32G32B32A32_UINT : vs->in[i].sclass == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT; k.attr[loc].bind = 16; vbm |= 1u << 16;
    }
    int cbnd = const_bind(&k, &vbm);
    VkPipeline pipe = nr_pso_get(&k); if (!pipe) { g_skips++; return; }
    { static const char *skip = (const char *)1; if (skip == (const char *)1) skip = getenv("DM_NR_SKIPFS");
      if (skip && pr->sh[1] && strstr(skip, pr->sh[1]->hex)) return; }
    { static int on = -1; if (on < 0) on = getenv("DM_NR_LOGDRAW") != NULL; g_logdraw = on; }
    if (g_logdraw) for (int l = 0; l < 32; l++) if (k.attr[l].used) NLOG("   attr %d: vk fmt %u bind %u off %u inst %u div %u stride %u", l, k.attr[l].fmt, k.attr[l].bind, k.attr[l].off, k.attr[l].inst, k.attr[l].div, k.attr[l].bind < 16 ? k.stride[k.attr[l].bind] : 0);
    if (g_logdraw) NLOG("draw %llu: vs %s fs %s prim %d count %d, blend %#x mask %#x, depth %d/%d/%d", (unsigned long long)g_draws, pr->sh[0]->hex, pr->sh[1] ? pr->sh[1]->hex : "-", prim,
        dw ? dw->count : di->count, k.blend_en, k.chmask & 0xfff, k.dt, k.dw, k.dcmp);
    VkCommandBuffer cb = CB(); dyn_fresh();
    if (D.pipe != pipe) { nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); D.pipe = pipe; } else g_dynskip++;
    g_nr_sgsr_bind = sgsr; sup_prepare(pr, 0);
    WR.n = 0; for (int st = 0; st < 5; st++) stage_writes(pr->sh[st], st, VK_NULL_HANDLE);
    g_sup_b = VK_NULL_HANDLE; g_nr_sgsr_bind = 0;
    desc_bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr);
    // dynamic state
    float vx = 0, vy = 0, vw = (float)P.w, vh = (float)P.h; if (S.has_vp) { vx = S.vp[0][0]; vy = S.vp[0][1]; vw = S.vp[0][2]; vh = S.vp[0][3];
        if (P.scaled) { vx *= P.scx; vw *= P.scx; vy *= P.scy; vh *= P.scy; } }
    VkViewport v = { vx, vy, vw, vh, S.dr[0] < 0 ? 0 : S.dr[0] > 1 ? 1 : S.dr[0], S.dr[1] < 0 ? 0 : S.dr[1] > 1 ? 1 : S.dr[1] };
    { static int nf = -1; if (nf < 0) nf = getenv("DM_NR_NOFLIP") != NULL;   // (debug: the viewport unflipped, to see whether a driver drops flipped draws)
      if (!N.origin_ll && !nf) { v.y = vy + vh; v.height = -vh; } }   // NVN's upper-left origin: NDC +1 on the first row
    if (!DYN_SAME(D_VP, vp, v)) nrv.vkCmdSetViewport(cb, 0, 1, &v);
    VkRect2D sc = scissor_rect(); if (!sc.extent.width || !sc.extent.height) return;
    if (!DYN_SAME(D_SC, sc, sc)) nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    int bias_on = S.poly.offset_en & (k.poly == 1 ? 2 : k.poly == 2 ? 1 : 4);
    float bias[3] = { bias_on ? S.po.units : 0, bias_on ? S.po.clamp : 0, bias_on ? S.po.factor : 0 };
    if (!DYN_SAME(D_BIAS, bias, bias)) nrv.vkCmdSetDepthBias(cb, bias[0], bias[1], bias[2]);
    if (!DYN_SAME(D_BC, bc, S.blend_color)) nrv.vkCmdSetBlendConstants(cb, S.blend_color);
    uint32_t stv[6] = { S.st_vmask[0], S.st_vmask[1], S.st_wmask[0], S.st_wmask[1], S.st_ref[0], S.st_ref[1] };
    if (nr_fmt_stencil((VkFormat)k.dfmt) && !DYN_SAME(D_ST, st, stv)) {   // (only with a stencil target: without one the pipeline's stencil state is ignored, and setting it is invalid, VUID 08608)
        nrv.vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_BIT, S.st_vmask[0]); nrv.vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_BACK_BIT, S.st_vmask[1]);
        nrv.vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_BIT, S.st_wmask[0]); nrv.vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_BACK_BIT, S.st_wmask[1]);
        nrv.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_BIT, S.st_ref[0]); nrv.vkCmdSetStencilReference(cb, VK_STENCIL_FACE_BACK_BIT, S.st_ref[1]); }
    { static int dl = -1; if (dl < 0) dl = getenv("DM_DYNLOG") != NULL;   // (diagnosis, the same line as gr_vk.c's: to compare the two draw by draw)
      if (dl) { NLOG("   dyn vp %g %g %g %g dr %g %g sc %d %d %u %u bias %d %g %g %g st %x/%x %x/%x %u/%u bc %g %g %g %g sop %u %u %u %u / %u %u %u %u dt %u dw %u dcmp %u st %u", v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth, sc.offset.x, sc.offset.y, sc.extent.width, sc.extent.height, bias_on, S.po.units, S.po.clamp, S.po.factor, S.st_vmask[0], S.st_vmask[1], S.st_wmask[0], S.st_wmask[1], S.st_ref[0], S.st_ref[1], S.blend_color[0], S.blend_color[1], S.blend_color[2], S.blend_color[3], k.sop[0][0], k.sop[0][1], k.sop[0][2], k.sop[0][3], k.sop[1][0], k.sop[1][1], k.sop[1][2], k.sop[1][3], k.dt, k.dw, k.dcmp, k.st);
        for (int s2 = 0; s2 < 2; s2++) for (int q = 0; q < 16; q++) if (S.ubo[s2][q].addr) NLOG("   ubo %d %d %#llx %llu", s2, q, (unsigned long long)S.ubo[s2][q].addr, (unsigned long long)S.ubo[s2][q].size);
        for (int q = 0; q < 16; q++) if (S.vbuf[q].address) NLOG("   vb %d %#llx", q, (unsigned long long)S.vbuf[q].address); } }
    // vertex buffers
    for (uint32_t b = 0; b <= 16; b++) { if (!(vbm >> b & 1)) continue;
        VkBuffer vb = N.zero_buf; VkDeviceSize vo = 0, left;
        if (b < 16 && (int)b != cbnd && S.vbuf[b].address && !nr_pool_buf(S.vbuf[b].address, &vb, &vo, &left)) { vb = N.zero_buf; vo = 0; NRED_ONCE(74, "a vertex buffer in no memory pool"); }
        if ((D.vbok >> b & 1) && D.vb[b] == vb && D.vo[b] == vo) { g_dynskip++; continue; }
        nrv.vkCmdBindVertexBuffers(cb, b, 1, &vb, &vo); D.vb[b] = vb; D.vo[b] = vo; D.vbok |= 1u << b; }
    uint32_t inst = (uint32_t)(dw ? dw->instances : di->instances); if (!inst) inst = 1;
    if (dw) {
        if (dw->ind) { VkBuffer ib; VkDeviceSize io, il; if (!nr_pool_buf(dw->ind, &ib, &io, &il)) return; if (quads) { NRED_ONCE(75, "an indirect quad draw: not drawn"); return; }
            if (mgroup) { VkBuffer cbf; VkDeviceSize co, cl; uint32_t mx = nr_ind_fit(il, mmax, mstride, 16); if (!mx || !nr_pool_buf(mdi, &cbf, &co, &cl) || !nr_ind_fit(cl, 1, 4, 4)) return; nrv.vkCmdDrawIndirectCount(cb, ib, io, cbf, co, mx, mstride); }
            else if (nr_ind_fit(il, 1, 16, 16)) nrv.vkCmdDrawIndirect(cb, ib, io, 1, 16); }   // (nr_ind_fit, nr_core.c: the records the GPU may read lie inside the pool, DM_NR_IND_BOUND)
        else if (quads) {   // quads as triangles: an index list made here
            uint32_t nq = (uint32_t)dw->count / 4; if (!nq) return;
            VkBuffer ib; VkDeviceSize io; uint32_t *ix = nr_arena((VkDeviceSize)nq * 24, 4, &ib, &io); if (!ix) return;
            for (uint32_t q = 0; q < nq; q++) { uint32_t b0 = q * 4; ix[q * 6] = b0; ix[q * 6 + 1] = b0 + 1; ix[q * 6 + 2] = b0 + 2; ix[q * 6 + 3] = b0; ix[q * 6 + 4] = b0 + 2; ix[q * 6 + 5] = b0 + 3; }
            nrv.vkCmdBindIndexBuffer(cb, ib, io, VK_INDEX_TYPE_UINT32); D.ok &= ~(uint32_t)D_IB;
            nrv.vkCmdDrawIndexed(cb, nq * 6, inst, 0, dw->first, (uint32_t)dw->base_instance);
        } else nrv.vkCmdDraw(cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, (uint32_t)dw->base_instance);
    } else {
        VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == NVN_INDEX_TYPE_UNSIGNED_INT ? VK_INDEX_TYPE_UINT32 : di->itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT8_EXT;
        VkDeviceSize ibl; if (!nr_pool_buf(di->ibuf, &ib, &io, &ibl)) { NRED_ONCE(76, "an index buffer in no memory pool"); return; }
        uint32_t count = nr_idx_fit(ibl, (uint32_t)di->count, it == VK_INDEX_TYPE_UINT32 ? 4 : it == VK_INDEX_TYPE_UINT16 ? 2 : 1);   // (no index read past the pool's end, by the GPU or below)
        if (quads || (it == VK_INDEX_TYPE_UINT8_EXT && !N.u8_index)) {   // indices read now and rewritten (quads as triangles, 8-bit indices widened)
            if (di->ind) { NRED_ONCE(77, "an indirect draw of quads or 8-bit indices: not drawn"); return; }
            int bpi = it == VK_INDEX_TYPE_UINT32 ? 4 : it == VK_INDEX_TYPE_UINT16 ? 2 : 1; const uint8_t *src = (const uint8_t *)(uintptr_t)di->ibuf;
            uint32_t n = quads ? count / 4 * 6 : count; uint32_t *ix = nr_arena((VkDeviceSize)n * 4 + 4, 4, &ib, &io); if (!ix) return;
            #define IDX(i) (bpi == 4 ? ((const uint32_t *)src)[i] : bpi == 2 ? ((const uint16_t *)src)[i] : src[i])
            if (quads) for (uint32_t q = 0; q < count / 4; q++) { uint32_t a = IDX(q * 4), b = IDX(q * 4 + 1), c = IDX(q * 4 + 2), d = IDX(q * 4 + 3); ix[q * 6] = a; ix[q * 6 + 1] = b; ix[q * 6 + 2] = c; ix[q * 6 + 3] = a; ix[q * 6 + 4] = c; ix[q * 6 + 5] = d; }
            // 8-bit 0xff becomes 32-bit 0xffffffff only where this draw's pipeline restarts primitives (strips and fans: nr_shader.c pso_make), as the GPU's own 8-bit
            //   indices would. In a list it is vertex 255: widened to 0xffffffff it read vertex base_vertex - 1 (another mesh's, or past the buffer), a triangle
            //   stretched across the screen on GPUs without VK_EXT_index_type_uint8 (the older engine widens to 16 bits and keeps 255)
            else { const int rs = k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || k.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
                   for (uint32_t i = 0; i < n; i++) ix[i] = rs && IDX(i) == 0xff ? 0xffffffffu : IDX(i); }
            #undef IDX
            it = VK_INDEX_TYPE_UINT32; count = n;
        }
        if ((D.ok & D_IB) && D.ib == ib && D.io == io && D.it == it) g_dynskip++; else { nrv.vkCmdBindIndexBuffer(cb, ib, io, it); D.ib = ib; D.io = io; D.it = it; D.ok |= D_IB; }
        if (di->ind) { VkBuffer ab; VkDeviceSize ao, al; if (!nr_pool_buf(di->ind, &ab, &ao, &al)) return;
            if (mgroup) { VkBuffer cbf; VkDeviceSize co, cl; uint32_t mx = nr_ind_fit(al, mmax, mstride, 20); if (!mx || !nr_pool_buf(mdi, &cbf, &co, &cl) || !nr_ind_fit(cl, 1, 4, 4)) return; nrv.vkCmdDrawIndexedIndirectCount(cb, ab, ao, cbf, co, mx, mstride); }
            else if (nr_ind_fit(al, 1, 20, 20)) nrv.vkCmdDrawIndexedIndirect(cb, ab, ao, 1, 20); }
        else nrv.vkCmdDrawIndexed(cb, count, inst, 0, di->base_vertex, (uint32_t)di->base_instance);
    }
    gfx_bounce_finish();
    g_draws++; g_nr_draws_total++;
}
static void dispatch(const p_dispatch *d) {
    const prog_t *cp = S.bst[5]; if (!cp) { NRED_ONCE(80, "a dispatch with no compute program"); return; }
    const prog_t *only[6] = { NULL, NULL, NULL, NULL, NULL, cp };
    nr_prog *pr = nr_prog_get(only); if (!pr || !pr->sh[5]) { NRED_ONCE(81, "a dispatch whose compute shader is missing"); return; }
    VkPipeline p = nr_cpso_get(pr); if (!p) return;
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    g_dispatch_dim[0] = (uint32_t)d->x; g_dispatch_dim[1] = (uint32_t)d->y; g_dispatch_dim[2] = (uint32_t)d->z;
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    g_nbounce = 0;
    sup_prepare(pr, 1);
    WR.n = 0; stage_writes(pr->sh[5], 5, VK_NULL_HANDLE);
    g_sup_b = VK_NULL_HANDLE;
    if (g_nbounce) bar_full(cb);   // (the copies in before the dispatch reads them)
    if (!desc_bind(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pr)) return;
    if (d->ind) { VkBuffer b; VkDeviceSize o, l; if (nr_pool_buf(d->ind, &b, &o, &l) && nr_ind_fit(l, 1, 12, 12)) nrv.vkCmdDispatchIndirect(cb, b, o); }
    else if (d->x > 0 && d->y > 0 && d->z > 0) nrv.vkCmdDispatch(cb, (uint32_t)d->x, (uint32_t)d->y, (uint32_t)d->z);
    bar_full(cb);
    for (int i = 0; i < g_nbounce; i++) if (g_bounce[i].back) { VkBufferCopy c = { g_bounce[i].ao, g_bounce[i].po, g_bounce[i].n }; nrv.vkCmdCopyBuffer(cb, g_bounce[i].ab, g_bounce[i].pb, 1, &c); g_nbounced++; }
    if (g_nbounce) { bar_full(cb); g_nbounce = 0; }
}

// ---------- Copies and clears outside a pass ----------
static void snap_gpu_wrote(uint64_t dst, uint64_t n);
static void copy_b2b(uint64_t src, uint64_t dst, uint64_t n) {
    VkBuffer sb, db; VkDeviceSize so, dO, sl, dl;
    if (!n) return;
    if (!nr_pool_buf(src, &sb, &so, &sl) || !nr_pool_buf(dst, &db, &dO, &dl)) { NRED_ONCE(90, "a buffer copy outside the pools: done by the CPU"); memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n); return; }
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    VkBufferCopy c = { so, dO, n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); bar_full(cb);
    snap_gpu_wrote(dst, n);   // (DM_VK_UBO_SNAPSHOT: copies of that range taken in this submission are not bound again)
}
// ---------- Uniform snapshots (DM_VK_UBO_SNAPSHOT=1: vk_quirks.h Q_G615_SAFE sets it for a Mali-G615 MC1 / MC2 on Arm's driver before r49, nr_quirk.c) ----------
// As the older engine (nvn_vk.c ubo_snap_on, snapc_*): every uniform buffer is bound as a copy of the game's memory taken when its draw is recorded (the game's
//   bound size + 4 KB, at most 64 KB), not read by the GPU from the pool; uniform updates are then written into the game's memory as they are recorded as well
//   (nr_ubo_snap_wrote), so later draws' copies hold them. A copy is bound again by later draws of the same submission that bind the same address and length until
//   something writes into the copied range (uniform updates, buffer copies; DM_VK_UBO_SNAPSHOT_REUSE=0: a copy for every binding). gr_vk.c takes its own copies
//   into the secondary's memory (that secondary is then kept for its frame only)
int nr_ubo_snap_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_UBO_SNAPSHOT"); v = e && atoi(e) > 0;
    NLOG("uniform buffers: %s", v ? "copied when their draw is recorded, updates written through (DM_VK_UBO_SNAPSHOT)" : "read by the GPU from the pools"); } return v; }
static int snapc_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_UBO_SNAPSHOT_REUSE"); v = !(e && !strcmp(e, "0")); } return v; }
enum { SNAPC_N = 512 };
static struct { uint64_t addr, len, gen, use; VkBuffer b; VkDeviceSize o; } g_snapc[SNAPC_N]; static uint64_t g_snapc_use, g_snapc_lo = UINT64_MAX, g_snapc_hi;
static uint32_t g_snapc_gen;   // (g_nr_subgen it was filled under: the copies live in that submission's scratch memory)
static uint64_t g_snap_copies, g_snap_reused;
static pthread_mutex_t g_snapc_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t snapc_set(uint64_t a, uint64_t n) { uint64_t h = (a >> 4) * 0x9E3779B97F4A7C15ull ^ n * 0xbf58476d1ce4e5b9ull; h ^= h >> 31; return (uint32_t)(h >> 23) & (SNAPC_N - 2); }   // (even: the set's first way)
static void snapc_drop_locked(uint64_t lo, uint64_t n) {
    uint64_t hi = lo + n; if (!n || hi <= g_snapc_lo || lo >= g_snapc_hi) return;
    for (int i = 0; i < SNAPC_N; i++) if (g_snapc[i].gen && lo < g_snapc[i].addr + g_snapc[i].len && g_snapc[i].addr < hi) g_snapc[i].gen = 0;
}
int nr_ubo_snap(uint64_t addr, VkDeviceSize m, VkDeviceSize align, VkBuffer *b, VkDeviceSize *o) {
    pthread_mutex_lock(&g_snapc_mu);
    if (g_snapc_gen != g_nr_subgen) { memset(g_snapc, 0, sizeof g_snapc); g_snapc_gen = g_nr_subgen; g_snapc_lo = UINT64_MAX; g_snapc_hi = 0; }   // (a new submission: the old copies' memory is gone)
    uint32_t s = snapc_set(addr, m);
    if (snapc_on()) for (uint32_t k = s; k < s + 2; k++) if (g_snapc[k].gen && g_snapc[k].addr == addr && g_snapc[k].len == m && g_snapc[k].o % (align ? align : 1) == 0) {
        g_snapc[k].use = ++g_snapc_use; *b = g_snapc[k].b; *o = g_snapc[k].o; g_snap_reused++; pthread_mutex_unlock(&g_snapc_mu); return 1; }
    uint8_t *d = nr_arena(m, align ? align : 16, b, o);
    if (!d) { pthread_mutex_unlock(&g_snapc_mu); return 0; }
    memcpy(d, (const void *)(uintptr_t)addr, m); g_snap_copies++;
    if (snapc_on()) { if (g_snapc[s].gen && (!g_snapc[s + 1].gen || g_snapc[s + 1].use < g_snapc[s].use)) s++;
        g_snapc[s].addr = addr; g_snapc[s].len = m; g_snapc[s].b = *b; g_snapc[s].o = *o; g_snapc[s].gen = 1; g_snapc[s].use = ++g_snapc_use;
        if (addr < g_snapc_lo) g_snapc_lo = addr; if (addr + m > g_snapc_hi) g_snapc_hi = addr + m; }
    if (((g_snap_copies + g_snap_reused) & 0x3ffff) == 0) NLOG("uniform snapshots: %llu copies, %llu bound again", (unsigned long long)g_snap_copies, (unsigned long long)g_snap_reused);
    pthread_mutex_unlock(&g_snapc_mu);
    return 1;
}
void dm_guest_write_prepare(void *addr, size_t len) __attribute__((weak));
static void snap_gpu_wrote(uint64_t dst, uint64_t n) { if (!nr_ubo_snap_on()) return; pthread_mutex_lock(&g_snapc_mu); snapc_drop_locked(dst, n); pthread_mutex_unlock(&g_snapc_mu); }
void nr_ubo_snap_wrote(uint64_t dst, uint64_t n, const void *data) {
    if (!n || !nr_ubo_snap_on()) return;
    if (dm_guest_write_prepare) dm_guest_write_prepare((void *)(uintptr_t)dst, (size_t)n);
    memcpy((void *)(uintptr_t)dst, data, n);   // (the GPU's copy below lands later, with the same bytes)
    snap_gpu_wrote(dst, n);
}
static void update_ub(uint64_t dst, uint64_t n, const uint8_t *data) {   // written in order with the GPU's work (vkCmdUpdateBuffer: 4-byte aligned, at most 64 KB a call)
    VkBuffer db; VkDeviceSize dO, dl; if (!n) return;
    nr_ubo_snap_wrote(dst, n, data);   // (DM_VK_UBO_SNAPSHOT: in the game's memory now too)
    if (!nr_pool_buf(dst, &db, &dO, &dl)) { NRED_ONCE(91, "a uniform update outside the pools: written by the CPU now"); memcpy((void *)(uintptr_t)dst, data, n); return; }
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    if (dO % 4 == 0 && n % 4 == 0) { for (uint64_t o = 0; o < n; o += 65536) nrv.vkCmdUpdateBuffer(cb, db, dO + o, n - o < 65536 ? n - o : 65536, data + o); }
    else { VkBuffer sb; VkDeviceSize so; uint8_t *m = nr_arena(n, 16, &sb, &so); if (!m) return; memcpy(m, data, n); VkBufferCopy c = { so, dO, n }; nrv.vkCmdCopyBuffer(cb, sb, db, 1, &c); }
    bar_full(cb);
}
// ---------- Copies kept inside their images and pools (DM_NR_COPY_BOUND=0: as the game gave them, as before). A copy's rectangle, level and layers went to the
//   driver unchecked. Outside the image they are undefined there: validation errors on the PC, and on phones anything from nothing to a GPU fault (= a lost device).
//   Two ways to get one: the game's own (a block-compressed copy rounded up to whole blocks over a 1x1 or 2x2 level; a copy into a texture made again smaller), and
//   ours: with the 3D drawn under 100 % a rectangle is scaled into the image's own pixels edge by edge (rs_region), and on a level below the first the scaled edge
//   can land one texel past the level (540 rows at 75 %: level 3 is 67 rows, the scaled edge 68). A rectangle is cut to its level; a copy whose level or layers
//   do not exist, or whose buffer range runs past its pool, is left out ----------
static int copy_bound_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_COPY_BOUND"); v = !(e && !strcmp(e, "0")); } return v; }
static uint64_t g_copy_cut;
static void copy_cut_note(const char *what, const nr_img *x, uint32_t lvl, const NVNcopyRegion *r) {
    uint64_t k = ++g_copy_cut; if (k & (k - 1)) return;
    NLOG("[RED] a copy %s: image %ux%u, %u levels, %u layers, format %d; level %u, rectangle %d,%d,%d %dx%dx%d (%llu such so far)", what, x->w, x->h, x->levels, x->is3d ? x->depth : x->layers, x->fmt,
         lvl, r->xoffset, r->yoffset, r->zoffset, r->width, r->height, r->depth, (unsigned long long)k);
}
// r cut to level lvl of x: 1 when something of it is left (cut says whether it changed), 0 when the level or the layers are not there or nothing is left
static int copy_fit(const nr_img *x, uint32_t lvl, uint32_t layer0, NVNcopyRegion *r, int *cut) {
    if (lvl >= x->levels) return 0;
    int32_t w = (int32_t)(x->w >> lvl ? x->w >> lvl : 1), h = (int32_t)(x->h >> lvl ? x->h >> lvl : 1), nz = r->depth ? r->depth : 1;
    int32_t zs = x->is3d ? (int32_t)(x->depth >> lvl ? x->depth >> lvl : 1) : (int32_t)x->layers, z0 = (x->is3d ? 0 : (int32_t)layer0) + r->zoffset;
    if (r->zoffset < 0 || nz < 0 || z0 + nz > zs) return 0;
    if (r->xoffset < 0) { r->width += r->xoffset; r->xoffset = 0; *cut = 1; } if (r->yoffset < 0) { r->height += r->yoffset; r->yoffset = 0; *cut = 1; }
    if (r->width > w - r->xoffset) { r->width = w - r->xoffset; *cut = 1; } if (r->height > h - r->yoffset) { r->height = h - r->yoffset; *cut = 1; }
    return r->width > 0 && r->height > 0;
}
static void copy_b2t(const p_copy_b2t *c0, int to_buffer) {
    p_copy_b2t cb2_ = *c0; const p_copy_b2t *c = &cb2_;
    nr_img *x = nr_img_for(c->tex); if (x && x->drop) nr_img_undrop(x); if (!x || !x->img) return;   // (DM_NR_TEX_LOD: a copy makes it whole first)
    int bw, bh, bpb = nvn_fmt_bpb(c->tex->d.format, &bw, &bh); if (!bpb) return;
    uint32_t level = c->has_view && c->view.set_levels ? c->view.base_level : 0, layer0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    size_t row = S.copy_stride ? (size_t)S.copy_stride : (size_t)((c->r.width + bw - 1) / bw) * bpb, rows = (size_t)(c->r.height + bh - 1) / bh, img = S.copy_img_stride ? (size_t)S.copy_img_stride : row * rows;
    int nz = c->r.depth ? c->r.depth : 1;
    VkBuffer b; VkDeviceSize o, bl; if (!nr_pool_buf(c->src, &b, &o, &bl)) { NRED_ONCE(92, "a texture copy whose buffer is in no pool"); return; }
    if (row % bpb || img % row) { NRED_ONCE(93, "a texture copy pitch not a whole number of blocks"); return; }
    if (copy_bound_on()) {   // (the game's rectangle against the game's size: a scaled target is copied through its twin of that size)
        nr_img g = *x; if (x->scaled) { g.w = x->lw; g.h = x->lh; } int cut = 0; NVNcopyRegion r0 = c->r;
        if (!copy_fit(&g, level, layer0, &cb2_.r, &cut)) { copy_cut_note("outside its image: left out", &g, level, &r0); return; }
        if (cut) copy_cut_note("past its image's edge: cut to it", &g, level, &r0);
        size_t rb = (size_t)((c->r.width + bw - 1) / bw) * bpb, nr_ = (size_t)(c->r.height + bh - 1) / bh, nzz = (size_t)(c->r.depth ? c->r.depth : 1);
        if (rb > row || (nzz - 1) * img + (nr_ - 1) * row + rb > bl) { copy_cut_note(rb > row ? "whose rows are wider than its pitch: left out" : "whose buffer range runs past its pool: left out", &g, level, &r0); return; }
    }
    if (!to_buffer) { nr_img_ready(x, c->tex); nr_img_gpu_write(x); nr_img_overwritten(x); } else nr_img_read(x);
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    nr_img *sx_ = x; if (x->scaled) { nr_img *t = nr_img_twin(x); if (!t) return; nr_img_twin_sync(cb, x, level, 1); x = t; }   // (resolution scale: at the game's size; an upload may cover part of it, so the twin gets the content first)
    VkImageAspectFlags asp = x->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    VkBufferImageCopy rg = { .bufferOffset = o, .bufferRowLength = (uint32_t)(row / bpb * bw), .bufferImageHeight = (uint32_t)(img / row * bh),
        .imageSubresource = { asp, level, x->is3d ? 0 : layer0 + (uint32_t)c->r.zoffset, x->is3d ? 1 : (uint32_t)nz },
        .imageOffset = { c->r.xoffset, c->r.yoffset, x->is3d ? c->r.zoffset : 0 }, .imageExtent = { (uint32_t)c->r.width, (uint32_t)c->r.height, x->is3d ? (uint32_t)nz : 1 } };
    if (to_buffer) nrv.vkCmdCopyImageToBuffer(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &rg); else nrv.vkCmdCopyBufferToImage(cb, b, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    bar_full(cb);
    if (sx_ != x && !to_buffer) nr_img_twin_sync(cb, sx_, level, 0);
}
// ---------- A scaled / mirrored colour copy drawn, where the destination's format is no blit destination (vkCmdBlitImage into it is invalid, VUID-vkCmdBlitImage-
// dstImage-02000: B10G11R11_UFLOAT on Adreno 5xx / 615 / 616 / 630 drivers and lavapipe, 345 of the simdev profiles). One triangle into the destination level and
// layer as a colour attachment, sampling the source level and layer (blit.vert / blit.frag, overlay/blit_spv.h), nearest or linear as the copy asks; mirroring by
// the source rectangle's order. Render passes too (Vulkan 1.0). 0: not drawn (the caller blits as before). DM_NR_BLITDRAW=0: never drawn
#include "../nvn/overlay/blit_spv.h"
static struct { VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkSampler sn, sl; int failed, n; VkFormat fmt[8]; VkPipeline p[8]; } BD;
static int bd_init(void) {
    if (BD.pl) return 1; if (BD.failed) return 0;
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dl = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b };
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32 };
    VkSamplerCreateInfo sc = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 16 };
    VkSamplerCreateInfo scl = sc; scl.magFilter = scl.minFilter = VK_FILTER_LINEAR;
    if (nrv.vkCreateDescriptorSetLayout(N.dev, &dl, NULL, &BD.dsl) || nrv.vkCreateSampler(N.dev, &sc, NULL, &BD.sn) || nrv.vkCreateSampler(N.dev, &scl, NULL, &BD.sl)) { BD.failed = 1; return 0; }
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &BD.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &BD.pl)) { BD.pl = VK_NULL_HANDLE; BD.failed = 1; return 0; }
    return 1;
}
static VkPipeline bd_pipe(VkFormat fmt, int rp) {
    for (int i = 0; i < BD.n; i++) if (BD.fmt[i] == fmt) return BD.p[i];
    if (BD.n == 8) return VK_NULL_HANDLE;
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof blit_vert_spv, .pCode = blit_vert_spv }, mf = mv; mf.codeSize = sizeof blit_frag_spv; mf.pCode = blit_frag_spv;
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
    uint32_t cf[8] = { (uint32_t)fmt }; VkRenderPass rpass = rp ? nr_rp_compat(cf, 1, 0, 1) : VK_NULL_HANDLE;
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = BD.pl, .renderPass = rpass };
    VkPipeline p = VK_NULL_HANDLE; VkResult r = rp && !rpass ? VK_ERROR_INITIALIZATION_FAILED : nrv.vkCreateGraphicsPipelines(N.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    nrv.vkDestroyShaderModule(N.dev, vm, NULL); nrv.vkDestroyShaderModule(N.dev, fm, NULL);
    if (r) { NRED_ONCE(152, "drawn copy: pipeline for format %d not made (%d): blitted", fmt, r); return VK_NULL_HANDLE; }
    BD.fmt[BD.n] = fmt; BD.p[BD.n++] = p; NLOG("drawn copies into format %d (no blit destination on this GPU)", fmt);
    return p;
}
static int copy_draw(VkCommandBuffer cb, nr_img *s, nr_img *d, uint32_t sl, uint32_t sy, uint32_t dl, uint32_t dy, const p_copy_t2t *c, int linear) {
    { static int off = -1; if (off < 0) { const char *x = getenv("DM_NR_BLITDRAW"); off = x && !strcmp(x, "0"); } if (off) return 0; }
    static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGCOPY") != NULL;
#define BD_NO(why) do { if (lg) NLOG("drawn copy not used: %s", why); return 0; } while (0)
    if (s->is3d || d->is3d) BD_NO("3D"); if (!(d->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || !(fmt_feat_t(d->fmt) & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) BD_NO("the destination is no colour attachment");
    if (!(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) BD_NO("the source cannot be sampled");
    if (linear && !(fmt_feat_t(s->fmt) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) linear = 0;
    if (nr_fmt_is_int(s->fmt) || nr_fmt_is_int(d->fmt)) BD_NO("integer format");   // (the shader samples and writes float: integer copies keep the blit)
    int rp = nr_rp_on(); if (!rp && !N.dynren) BD_NO("neither render passes nor dynamic rendering");
    if (!bd_init()) BD_NO("its layout was not made");
    VkPipeline p = bd_pipe(d->fmt, rp); if (!p) BD_NO("no pipeline");
    VkImageView sv = nr_view_get(s, VK_IMAGE_VIEW_TYPE_2D_ARRAY, s->fmt, sl, 1, sy, 1, NULL, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView dv = nr_view_get(d, VK_IMAGE_VIEW_TYPE_2D, d->fmt, dl, 1, dy, 1, NULL, VK_IMAGE_ASPECT_COLOR_BIT);
    VkDescriptorSet ds = sv && dv ? nr_desc_alloc(BD.dsl) : VK_NULL_HANDLE; if (!ds) BD_NO(sv && dv ? "no descriptor set" : "no view");
    VkDescriptorImageInfo ii = { linear ? BD.sl : BD.sn, sv, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
    nrv.vkUpdateDescriptorSets(N.dev, 1, &w, 0, NULL);
    uint32_t sw = s->w >> sl ? s->w >> sl : 1, sh = s->h >> sl ? s->h >> sl : 1, dw = d->w >> dl ? d->w >> dl : 1, dh = d->h >> dl ? d->h >> dl : 1;
    float pc[8] = { (float)c->sr.xoffset, (float)c->sr.yoffset, (float)(c->sr.xoffset + c->sr.width), (float)(c->sr.yoffset + c->sr.height), 1.0f / sw, 1.0f / sh, 0.0f, 0.0f };
    if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { float t = pc[0]; pc[0] = pc[2]; pc[2] = t; }
    if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { float t = pc[1]; pc[1] = pc[3]; pc[3] = t; }
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { dw, dh } }, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
    if (rp) { uint32_t cf[8] = { (uint32_t)d->fmt }, aw[9] = { dw }, ah[9] = { dh }, al[9] = { 1 }; nr_img *ax[9] = { d };
        if (!nr_rp_begin(cb, &ri, cf, 0, 1, ax, aw, ah, al, VK_SUBPASS_CONTENTS_INLINE)) BD_NO("the render pass did not begin"); }
    else nrv.vkCmdBeginRendering(cb, &ri);
    VkViewport v = { (float)c->dr.xoffset, (float)c->dr.yoffset, (float)c->dr.width, (float)c->dr.height, 0, 1 };
    int32_t x0 = c->dr.xoffset > 0 ? c->dr.xoffset : 0, y0 = c->dr.yoffset > 0 ? c->dr.yoffset : 0;
    VkRect2D sc = { { x0, y0 }, { (uint32_t)(c->dr.xoffset + c->dr.width - x0), (uint32_t)(c->dr.yoffset + c->dr.height - y0) } };
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); nrv.vkCmdSetViewport(cb, 0, 1, &v); nrv.vkCmdSetScissor(cb, 0, 1, &sc);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, BD.pl, 0, 1, &ds, 0, NULL);
    nrv.vkCmdPushConstants(cb, BD.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    nrv.vkCmdDraw(cb, 3, 1, 0, 0);
    if (rp) nr_rp_end(cb); else nrv.vkCmdEndRendering(cb);
#undef BD_NO
    g_bd_drawn++; dyn_forget();   // (the game's pipeline, sets and dynamic state are bound again at its next draw)
    return 1;
}
static int rs_round(int v, float f) { return (int)((float)v * f + (v >= 0 ? 0.5f : -0.5f)); }
static NVNcopyRegion rs_region(NVNcopyRegion r, const nr_img *x) {   // a copy rectangle in x's own pixels (its edges rounded alike, so equal rectangles stay equal)
    if (!x->scaled) return r;
    float fx = nr_img_sx(x), fy = nr_img_sy(x); int x0 = rs_round(r.xoffset, fx), x1 = rs_round(r.xoffset + r.width, fx), y0 = rs_round(r.yoffset, fy), y1 = rs_round(r.yoffset + r.height, fy);
    r.xoffset = x0; r.yoffset = y0; r.width = x1 - x0 > 0 ? x1 - x0 : 1; r.height = y1 - y0 > 0 ? y1 - y0 : 1; return r;
}
static void copy_t2t(const p_copy_t2t *c0) {
    nr_img *s = nr_img_for(c0->src), *d = nr_img_for(c0->dst); if (s && s->drop) nr_img_undrop(s); if (d && d->drop) nr_img_undrop(d); if (!s || !d || !s->img || !d->img) return;
    p_copy_t2t cc_ = *c0; const p_copy_t2t *c = &cc_; cc_.sr = rs_region(c0->sr, s); cc_.dr = rs_region(c0->dr, d);
    if ((s->scaled != d->scaled) && (c0->flags & DM_COPY_RESOLVE || s->samples > 1 || d->samples > 1)) NRED_ONCE(163, "resolution scale: a resolve or multisampled copy between a scaled and an unscaled target: left out");
    nr_img_ready(s, c->src); nr_img_ready(d, c->dst); nr_img_gpu_write(d); nr_img_read(s); nr_img_overwritten(d);
    uint32_t sl = c->has_sv && c->sv.set_levels ? c->sv.base_level : 0, sy = c->has_sv && c->sv.set_layers ? c->sv.min_layer : 0;
    uint32_t dl = c->has_dv && c->dv.set_levels ? c->dv.base_level : 0, dy = c->has_dv && c->dv.set_layers ? c->dv.min_layer : 0;
    VkImageAspectFlags sa = s->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : s->aspect, da = d->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : d->aspect;
    int snz = c->sr.depth ? c->sr.depth : 1, dnz = c->dr.depth ? c->dr.depth : 1;
    if (copy_bound_on()) {   // (in the images' own pixels, after rs_region)
        int same = c->sr.width == c->dr.width && c->sr.height == c->dr.height, cut = 0; NVNcopyRegion s0 = c->sr, d0 = c->dr;
        if (!copy_fit(s, sl, sy, &cc_.sr, &cut)) { copy_cut_note("from outside its source: left out", s, sl, &s0); return; }
        if (!copy_fit(d, dl, dy, &cc_.dr, &cut)) { copy_cut_note("to outside its destination: left out", d, dl, &d0); return; }
        if (cut) { if (same) {   // (a 1:1 copy stays 1:1: both rectangles moved and cut alike)
                int dx = (cc_.sr.xoffset - s0.xoffset) > (cc_.dr.xoffset - d0.xoffset) ? cc_.sr.xoffset - s0.xoffset : cc_.dr.xoffset - d0.xoffset, dy_ = (cc_.sr.yoffset - s0.yoffset) > (cc_.dr.yoffset - d0.yoffset) ? cc_.sr.yoffset - s0.yoffset : cc_.dr.yoffset - d0.yoffset;
                cc_.sr.xoffset = s0.xoffset + dx; cc_.dr.xoffset = d0.xoffset + dx; cc_.sr.yoffset = s0.yoffset + dy_; cc_.dr.yoffset = d0.yoffset + dy_; cc_.sr.width = cc_.dr.width = s0.width - dx; cc_.sr.height = cc_.dr.height = s0.height - dy_;
                int c2 = 0; if (!copy_fit(s, sl, sy, &cc_.sr, &c2) || !copy_fit(d, dl, dy, &cc_.dr, &c2)) { copy_cut_note("with nothing left inside its images: left out", d, dl, &d0); return; }
                if (cc_.dr.width < cc_.sr.width) cc_.sr.width = cc_.dr.width; else cc_.dr.width = cc_.sr.width; if (cc_.dr.height < cc_.sr.height) cc_.sr.height = cc_.dr.height; else cc_.dr.height = cc_.sr.height; }
            copy_cut_note("past an image's edge: cut to it", d, dl, &d0); }
    }
    if (getenv("DM_NR_LOGCOPY")) NLOG("copy %ux%u fmt %d lvl %u -> %ux%u fmt %d lvl %u: region %d,%d %dx%d -> %d,%d %dx%d flags %#x", s->w, s->h, s->fmt, sl, d->w, d->h, d->fmt, dl,
        c->sr.xoffset, c->sr.yoffset, c->sr.width, c->sr.height, c->dr.xoffset, c->dr.yoffset, c->dr.width, c->dr.height, c->flags);
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    VkImageSubresourceLayers ss = { sa, sl, s->is3d ? 0 : sy + (uint32_t)c->sr.zoffset, s->is3d ? 1 : (uint32_t)snz }, ds = { da, dl, d->is3d ? 0 : dy + (uint32_t)c->dr.zoffset, d->is3d ? 1 : (uint32_t)dnz };
    if (c->flags & DM_COPY_RESOLVE) {
        VkImageResolve r = { ss, { c->sr.xoffset, c->sr.yoffset, 0 }, ds, { c->dr.xoffset, c->dr.yoffset, 0 }, { (uint32_t)c->sr.width, (uint32_t)c->sr.height, 1 } };
        if (s->samples > 1 && d->samples == 1) nrv.vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else if (c->sr.width == c->dr.width && c->sr.height == c->dr.height && snz == dnz && s->samples == d->samples && sa == da &&
               (s->fmt == d->fmt || (sa == VK_IMAGE_ASPECT_COLOR_BIT && nvn_fmt_bpb(c->src->d.format, NULL, NULL) == nvn_fmt_bpb(c->dst->d.format, NULL, NULL))) && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT))) {
        VkImageCopy r = { ss, { c->sr.xoffset, c->sr.yoffset, s->is3d ? c->sr.zoffset : 0 }, ds, { c->dr.xoffset, c->dr.yoffset, d->is3d ? c->dr.zoffset : 0 }, { (uint32_t)c->sr.width, (uint32_t)c->sr.height, s->is3d ? (uint32_t)snz : 1 } };
        nrv.vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else {
        int32_t x0 = c->dr.xoffset, x1 = c->dr.xoffset + c->dr.width, y0 = c->dr.yoffset, y1 = c->dr.yoffset + c->dr.height;
        if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { int32_t t = x0; x0 = x1; x1 = t; } if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { int32_t t = y0; y0 = y1; y1 = t; }
        VkImageBlit r = { ss, { { c->sr.xoffset, c->sr.yoffset, 0 }, { c->sr.xoffset + c->sr.width, c->sr.yoffset + c->sr.height, 1 } }, ds, { { x0, y0, 0 }, { x1, y1, 1 } } };
        int linear = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && sa == VK_IMAGE_ASPECT_COLOR_BIT && !nr_fmt_is_int(s->fmt);
        if (s->samples > 1 || d->samples > 1) NRED_ONCE(94, "a scaled copy between multisampled textures: not done");
        else if (sa != da || (sa != VK_IMAGE_ASPECT_COLOR_BIT && s->fmt != d->fmt)) NRED_ONCE(95, "a scaled copy between depth formats that differ: not done");
        else if (sa == VK_IMAGE_ASPECT_COLOR_BIT && !(fmt_feat_t(d->fmt) & VK_FORMAT_FEATURE_BLIT_DST_BIT) && copy_draw(cb, s, d, sl, sy, dl, dy, c, linear)) {}
        else nrv.vkCmdBlitImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    bar_full(cb);
}
static void clear_tex(const p_clear_tex *c) {
    nr_img *x = nr_img_for(c->tex);
    if (getenv("DM_NR_LOGPASS")) NLOG("clear texture %p fmt %#x %ux%u (%s)", c->tex ? (const void *)c->tex->mem : NULL, c->tex ? c->tex->d.format : 0, c->tex ? c->tex->d.width : 0, c->tex ? c->tex->d.height : 0, x && x->img ? "image" : "no image");
    if (x && x->drop) { nr_img_undrop(x); nr_img_ready(x, c->tex); }   // (DM_NR_TEX_LOD: whole again, its other levels from memory)
    if (!x || !x->img) return;
    nr_img_gpu_write(x); nr_img_overwritten(x);
    uint32_t lvl = c->has_view && c->view.set_levels ? c->view.base_level : 0, lay = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    outside(); VkCommandBuffer cb = CB(); bar_full(cb);
    VkImageSubresourceRange r = { x->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : x->aspect, lvl, 1, x->is3d ? 0 : lay + (uint32_t)c->r.zoffset, x->is3d ? 1 : (uint32_t)(c->r.depth ? c->r.depth : 1) };
    // the clear value's bits as they are (a float clear of an integer texture writes the floats' bits, as the Switch does: the outline IDs' target is cleared so)
    if (r.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue v; memcpy(&v, c->c.u, 16); nrv.vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r); }
    else { VkClearDepthStencilValue v = { c->c.f[0], x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? c->c.u[1] : c->c.u[0] }; nrv.vkCmdClearDepthStencilImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r); }
    if (c->r.xoffset || c->r.yoffset || (uint32_t)c->r.width < (x->w >> lvl) || (uint32_t)c->r.height < (x->h >> lvl)) NRED_ONCE(96, "a partial texture clear: the whole level cleared");
    bar_full(cb);
}

// ---------- The records ----------
static int g_inited_state;
static void op(uint32_t o, const void *a) {
    switch (o) {
    case OP_SIGNAL_EVENT: { uint64_t pv; uint32_t mode, v; memcpy(&pv, a, 8); memcpy(&mode, (const uint8_t *)a + 8, 4); memcpy(&v, (const uint8_t *)a + 12, 4);
        nr_cpu_write_at_end((void *)(uintptr_t)pv, mode == NVN_EVENT_SIGNAL_MODE_ADD ? 1 : 0, v); break; }
    case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8); nr_report_counter((void *)(uintptr_t)ad, (uint32_t)t, P.open); break; }
    case OP_RESET_COUNTER: break;
    case OP_FENCE_SYNC: { sync_t *s; memcpy(&s, a, 8); if (s) { s->fence = nr_next_fence(); s->fenced = 1; } break; }
    case OP_COPY_B2B: { uint64_t s, d, n; memcpy(&s, a, 8); memcpy(&d, (const uint8_t *)a + 8, 8); memcpy(&n, (const uint8_t *)a + 16, 8); copy_b2b(s, d, n); break; }
    case OP_UPDATE_UB: { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, (const uint8_t *)a + 8, 8); update_ub(d, n, (const uint8_t *)a + 16); break; }
    case OP_CLEAR_BUF: { const p_clear_buf *c = a; VkBuffer b; VkDeviceSize o2, l; if (!c->size) break;
        if (!nr_pool_buf(c->addr, &b, &o2, &l)) { NRED_ONCE(97, "a buffer fill outside the pools"); break; }
        outside(); bar_full(CB()); nrv.vkCmdFillBuffer(CB(), b, o2, (c->size + 3) & ~3ull, c->value); bar_full(CB()); break; }
    case OP_SET_RT: { const p_set_rt *rt = a;
        if (P.open && rt_same(rt)) { g_merged++; break; }   // the same targets again: the pass stays open (no store, barrier and load in between)
        pass_end(); P.rtc = *rt;
        for (int i = 0; i < 8; i++) if (i < rt->n && rt->color[i]) { P.ct[i] = *rt->color[i]; P.rtc.color[i] = &P.ct[i]; } else P.rtc.color[i] = NULL;
        if (rt->depth) { P.dt = *rt->depth; P.rtc.depth = &P.dt; }
        P.rt = &P.rtc; break; }
    case OP_CLEAR_COLOR: { const p_clear_color *c = a;
        if (getenv("DM_NR_LOGPASS")) NLOG("clear colour %d mask %#x (%g %g %g %g) on %s", c->index, c->mask, c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3], P.open ? "the open pass" : "a pass to begin");
        if (c->index < 0 || c->index >= 8) break;
        if (g_pend_off < 0) g_pend_off = getenv("DM_NR_NOPEND") != NULL;
        if (!P.open && !g_pend_off && (c->mask & 0xf) == 0xf && clear_whole()) { P.pc_on[c->index] = 1; memcpy(P.pc_rgba[c->index], c->rgba, 16); break; }   // (done by the pass's load)
        if (!pass_begin() || c->index >= P.ncolor || !P.cfmt[c->index]) break;
        if ((c->mask & 0xf) != 0xf) NRED_ONCE(98, "a colour clear of some channels only: all cleared");
        VkClearValue v; v.color = clear_color(P.cfmt[c->index], c->rgba); clear_in_pass(c->index, &v, VK_IMAGE_ASPECT_COLOR_BIT); break; }
    case OP_CLEAR_DS: { const p_clear_ds *c = a; VkClearValue v; v.depthStencil = (VkClearDepthStencilValue){ c->depth, (uint32_t)c->stencil };
        VkImageAspectFlags asp = (c->depth_mask ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (c->stencil_mask ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (g_pend_off < 0) g_pend_off = getenv("DM_NR_NOPEND") != NULL;
        if (asp && !P.open && !g_pend_off && clear_whole()) { P.pds_asp |= asp; if (asp & VK_IMAGE_ASPECT_DEPTH_BIT) P.pd = c->depth; if (asp & VK_IMAGE_ASPECT_STENCIL_BIT) P.ps = (uint32_t)c->stencil; break; }
        if (asp) clear_in_pass(-1, &v, asp); break; }
    case OP_VIEWPORTS: { const p_viewports *b = a; for (int i = 0; i < b->n && b->first + i < 16; i++) memcpy(S.vp[b->first + i], b->v[i], 16); S.has_vp = 1; break; }
    case OP_SCISSOR: S.sc = *(const p_scissor *)a; S.has_sc = 1; break;
    case OP_DEPTH_RANGE: { const p_depth_range *b = a; S.dr[0] = b->n; S.dr[1] = b->f; break; }
    case OP_DEPTH_CLAMP: S.depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_BIND_PROGRAM: { const p_bind_program *b = a; for (int st = 0; st < 6; st++) if (b->stages >> st & 1) S.bst[st] = b->prog; if (b->stages & 0x1f) S.prog_dirty = 1; break; }
    case OP_BIND_STATE: { const p_bind_state *b = a; blend_st bs;
        switch (b->kind) { case 0: memcpy(&bs, b->bytes, sizeof bs); if (bs.target < 8) S.blend[bs.target] = bs; break; case 1: memcpy(&S.color, b->bytes, sizeof S.color); break;
            case 2: memcpy(&S.chmask, b->bytes, sizeof S.chmask); break; case 3: memcpy(&S.ms, b->bytes, sizeof S.ms); break;
            case 4: memcpy(&S.poly, b->bytes, sizeof S.poly); break; case 5: memcpy(&S.ds, b->bytes, sizeof S.ds); break; }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *b = a; int n = b->n > 16 ? 16 : b->n; memcpy(S.attr, b->st, 4 * n); S.nattr = n; break; }
    case OP_BIND_VSTREAM: { const p_bind_vstream *b = a; int n = b->n > 16 ? 16 : b->n; memcpy(S.stream, b->st, 8 * n); break; }
    case OP_BIND_VBUF: { const p_bind_vbuf *b = a; if (b->first >= 0 && b->first + b->n <= 16) memcpy(&S.vbuf[b->first], b->r, sizeof *b->r * b->n); break; }
    case OP_BIND_UBO: { const p_bind_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16) S.ubo[b->stage][b->index] = *b; break; }
    case OP_BIND_SSBO: { const p_bind_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16) S.ssbo[b->stage][b->index] = *b; break; }
    case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG: { const p_bind_handles *b = a; uint64_t h[32];
        if (b->n <= 0 || b->n > 32 || b->stage < 0 || b->stage >= 6 || b->first < 0) break;
        memcpy(h, b->h, 8 * (size_t)b->n);
        if (b->defer && b->src) memcpy(h, (const void *)(uintptr_t)b->src, 8 * (size_t)b->n);   // (BindTexturesDeferred: the handles as memory holds them now)
        if (o == OP_BIND_TEX && b->first + b->n <= NTEX) memcpy(&S.tex[b->stage][b->first], h, 8 * (size_t)b->n);
        if (o == OP_BIND_SAMP && b->first + b->n <= 128) memcpy(&S.samp[b->stage][b->first], h, 8 * (size_t)b->n);
        if (o == OP_BIND_IMG && b->first + b->n <= 32) memcpy(&S.img[b->stage][b->first], h, 8 * (size_t)b->n);
        break; }
    case OP_STENCIL: { const p_stencil *b = a; for (int f = 0; f < 2; f++) if (b->face & (1 << f)) { if (b->which == 0) S.st_vmask[f] = (uint32_t)b->value_mask; else if (b->which == 1) S.st_wmask[f] = (uint32_t)b->mask; else S.st_ref[f] = (uint32_t)b->ref; } break; }
    case OP_POLY_OFFSET: S.po = *(const p_poly_offset *)a; break;
    case OP_BLEND_COLOR: memcpy(S.blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_COPY_STRIDE: { const p_copy_stride *cs = a; if (cs->image) S.copy_img_stride = cs->stride; else S.copy_stride = cs->stride; break; }
    case OP_RAST_DISCARD: S.rast_discard = ((const p_rast_discard *)a)->on; break;
    case OP_ALPHA_REF: break;   // (the alpha test is drawn by the game renderer's path, gr_vk.c; these lists come from the host's NVN, which does not record it)
    case OP_DRAW: draw((const p_draw *)a, NULL); break;
    case OP_DRAW_IDX: draw(NULL, (const p_draw_idx *)a); break;
    case OP_DISPATCH: dispatch((const p_dispatch *)a); break;
    case OP_BARRIER: { int32_t bits; memcpy(&bits, a, 4); if (bits && P.open) pass_end(); break; }   // (the pass ends: its writes are seen by what follows)
    case OP_COPY_B2T: copy_b2t((const p_copy_b2t *)a, 0); break;
    case OP_COPY_T2B: copy_b2t((const p_copy_b2t *)a, 1); break;
    case OP_COPY_T2T: copy_t2t((const p_copy_t2t *)a); break;
    case OP_CLEAR_TEX: clear_tex((const p_clear_tex *)a); break;
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: break;
    case OP_RENDER_COND: NRED_ONCE(99, "conditional rendering: everything drawn"); break;
    case OP_TF_BIND: { const p_tf_bind *b = a; if (b->index >= 0 && b->index < 4) S.tf[b->index] = *b; break; }
    case OP_TF_STATE: { const p_tf_state *b = a;   // begin writes from each buffer's start; pause / resume keep the positions (the game's control buffer is not used)
        if (b->what == 0) { S.tf_on = 1; memset(S.tf_off, 0, sizeof S.tf_off); } else S.tf_on = b->what == 3; break; }
    default: NRED_ONCE(101, "command record %u not handled", o); break;
    }
}
static void exec_list(const uint8_t *p, int depth) {
    for (int guard = 0; p && guard < (1 << 24); guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const uint8_t *a = p + sizeof h;
        if (h.op == OP_END) return;
        if (h.op == OP_JUMP) { uint64_t n; memcpy(&n, a, 8); p = (const uint8_t *)(uintptr_t)n; continue; }
        if (h.op == OP_CALL) { uint64_t n; memcpy(&n, a, 8); if (depth < 16) exec_list((const uint8_t *)(uintptr_t)n, depth + 1); else NRED_ONCE(102, "command lists called too deep"); }
        else if (h.op != OP_BEGIN) op(h.op, a);
        if (h.size < sizeof h || (h.size & 7)) { NRED_ONCE(103, "a command record of size %u: list cut there", h.size); return; }
        p += h.size;
    }
    NRED_ONCE(104, "a command list without an end");
}
void nr_exec(const uint8_t *handle) {
    if (!g_nr_sub || !handle) return;
    if (!g_inited_state) { state_reset(); g_inited_state = 1; }
    exec_list(handle, 0);
}
void nr_exec_rest(const uint64_t *handles, int n) { (void)handles; (void)n; }
void nr_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
// The game renderer's copies and texture clears (dm/gfx/gr/gr_vk.c), through the same code as the records': the resolution scale's twins and scaled regions,
//   the BC conversions and the image state (read / overwritten / SGSR) all stay in one place. Strides as the game set them (0: tightly packed)
void nr_exec_copy_b2t(const p_copy_b2t *c, int64_t row, int64_t img, int to_buffer) {
    int64_t r0 = S.copy_stride, i0 = S.copy_img_stride; S.copy_stride = row; S.copy_img_stride = img;
    copy_b2t(c, to_buffer); S.copy_stride = r0; S.copy_img_stride = i0;
}
void nr_exec_copy_t2t(const p_copy_t2t *c) { copy_t2t(c); }
void nr_exec_clear_tex(const p_clear_tex *c) { clear_tex(c); }

// ---------- Frame capture (nr.h): the older engine's (nvn_vk.c) pictures and notes for this renderer and the game renderer (gr_vk.c). Before 12-15 the menu's
//   "Capture a frame" did nothing on games drawn here (Legends: Z-A): only the older engine read capture.req ----------
#include "../nvn/framecap_zip.h"
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
enum { NCAP_N = 160 };
int g_nr_cap;   // 0 off, 1 armed (waiting), 2 recording this frame, 3 / 4 the frame's work on its way, then written
static uint32_t NCAP_W = 320, NCAP_H = 180;
static int g_ncap_wait, g_ncap_n, g_ncap_layout, g_ncap_pass; static uint64_t g_ncap_frame;
static VkImage g_ncap_img; static VkDeviceMemory g_ncap_im; static VkBuffer g_ncap_buf; static VkDeviceMemory g_ncap_bm; static uint8_t *g_ncap_map;
static char *g_ncap_meta; static size_t g_ncap_len, g_ncap_size;
static void ncap_printf(const char *f, ...) {
    va_list a; va_start(a, f); char tmp[512]; int n = vsnprintf(tmp, sizeof tmp, f, a); va_end(a); if (n <= 0) return; if (n >= (int)sizeof tmp) n = sizeof tmp - 1;
    if (g_ncap_len + (size_t)n + 1 > g_ncap_size) { size_t ns = (g_ncap_size + (size_t)n + 1) * 2; char *m = realloc(g_ncap_meta, ns); if (!m) return; g_ncap_meta = m; g_ncap_size = ns; }
    memcpy(g_ncap_meta + g_ncap_len, tmp, (size_t)n); g_ncap_len += (size_t)n; g_ncap_meta[g_ncap_len] = 0;
}
static void ncap_free(void) {
    if (g_ncap_img) nrv.vkDestroyImage(N.dev, g_ncap_img, NULL); if (g_ncap_im) nrv.vkFreeMemory(N.dev, g_ncap_im, NULL);
    if (g_ncap_buf) nrv.vkDestroyBuffer(N.dev, g_ncap_buf, NULL); if (g_ncap_bm) nrv.vkFreeMemory(N.dev, g_ncap_bm, NULL);
    g_ncap_img = VK_NULL_HANDLE; g_ncap_im = VK_NULL_HANDLE; g_ncap_buf = VK_NULL_HANDLE; g_ncap_bm = VK_NULL_HANDLE; g_ncap_map = NULL;
}
static int ncap_start(void) {
    { const char *e = getenv("DM_VK_CAPTURE_SIZE"); unsigned w, h; if (e && sscanf(e, "%ux%u", &w, &h) == 2 && w >= 64 && h >= 36 && w <= 960 && h <= 540) { NCAP_W = w; NCAP_H = h; } }
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { NCAP_W, NCAP_H, 1 }, .mipLevels = 1,
        .arrayLayers = NCAP_N, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (nrv.vkCreateImage(N.dev, &ci, NULL, &g_ncap_img)) { g_ncap_img = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; nrv.vkGetImageMemoryRequirements(N.dev, g_ncap_img, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &g_ncap_im)) { g_ncap_im = VK_NULL_HANDLE; ncap_free(); return 0; }
    nrv.vkBindImageMemory(N.dev, g_ncap_img, g_ncap_im, 0);
    void *map = NULL; g_ncap_buf = nr_buf_make((VkDeviceSize)NCAP_N * NCAP_W * NCAP_H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &map, &g_ncap_bm);
    if (!g_ncap_buf || !map) { ncap_free(); return 0; }
    g_ncap_map = map; g_ncap_n = 0; g_ncap_layout = 0; g_ncap_pass = 0; g_ncap_len = 0;
    ncap_printf("Frame capture, present %llu (native renderer). GPU %s (vendor %#x, driver %#x, Vulkan %u.%u).\n", (unsigned long long)g_ncap_frame, N.props.deviceName, N.props.vendorID,
                N.props.driverVersion, VK_API_VERSION_MAJOR(N.props.apiVersion), VK_API_VERSION_MINOR(N.props.apiVersion));
    ncap_printf("Formats are Vulkan VkFormat numbers (vk). Pictures: NNN.png, %ux%u, each a pass's colour target as the pass left it, values above 1.0 shown as white.\n"
                "Passes are the game renderer's (gr) or this renderer's own (nr), in the order the GPU runs them.\n\n", NCAP_W, NCAP_H);
    return 1;
}
void nr_cap_pass(VkCommandBuffer cb, nr_img *const ax[9], const uint32_t cfmt[8], uint32_t dfmt, const uint32_t aw[9], uint32_t w, uint32_t h, uint32_t draws, const char *who) {
    if (g_nr_cap != 2 || !g_ncap_img || !cb) return;
    ncap_printf("pass %d (%s): %ux%u, %u draws, depth vk %u\n", g_ncap_pass++, who, w, h, draws, ax[8] ? dfmt : 0);
    for (int i = 0; i < 8; i++) {
        nr_img *x = ax[i]; if (!x || !x->img) continue;
        uint32_t lv = 0; if (aw && aw[i]) for (uint32_t l = 0; l < x->levels; l++) if ((x->w >> l ? x->w >> l : 1) == aw[i]) { lv = l; break; }
        const char *skip = x->samples > 1 ? "multisampled" : nr_fmt_is_int(x->fmt) ? "integer format" : x->is3d ? "3D" : !(fmt_feat_t(x->fmt) & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ? "format cannot be blitted"
                         : g_ncap_n >= NCAP_N ? "no room left" : NULL;
        ncap_printf("  colour %d: vk %u (image vk %d) %ux%u level %u%s", i, cfmt ? cfmt[i] : 0, x->fmt, x->w, x->h, lv, x->scaled ? " (resolution-scaled)" : "");
        if (skip) { ncap_printf(", no picture (%s)\n", skip); continue; }
        nr_barrier_all(cb);
        if (!g_ncap_layout) { g_ncap_layout = 1;
            VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = g_ncap_img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, NCAP_N } };
            nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib); }
        int32_t sw = (int32_t)(x->w >> lv ? x->w >> lv : 1), sh = (int32_t)(x->h >> lv ? x->h >> lv : 1);
        VkImageBlit r = { { VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 1 }, { { 0, 0, 0 }, { sw, sh, 1 } }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)g_ncap_n, 1 }, { { 0, 0, 0 }, { (int32_t)NCAP_W, (int32_t)NCAP_H, 1 } } };
        if (N.origin_ll) { r.dstOffsets[0].y = (int32_t)NCAP_H; r.dstOffsets[1].y = 0; }   // (row 0 of a lower-left target is the bottom of the picture)
        nrv.vkCmdBlitImage(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, g_ncap_img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
        nr_barrier_all(cb);
        VkBufferImageCopy bc = { .bufferOffset = (VkDeviceSize)g_ncap_n * NCAP_W * NCAP_H * 4, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)g_ncap_n, 1 }, .imageExtent = { NCAP_W, NCAP_H, 1 } };
        nrv.vkCmdCopyImageToBuffer(cb, g_ncap_img, VK_IMAGE_LAYOUT_GENERAL, g_ncap_buf, 1, &bc);
        nr_barrier_all(cb);
        ncap_printf(" -> %03d.png\n", g_ncap_n); g_ncap_n++;
    }
}
void nr_cap_pass_nr(void) {   // (this renderer's own pass, at its end)
    nr_cap_pass(CB(), P.sx, P.cfmt, P.dfmt, P.aw, P.w, P.h, (uint32_t)(g_draws - P.draws0), "nr");
}
static void ncap_write(void) {
    const char *pc = getenv("DM_VK_PCACHE"); char dir[1024] = "."; if (pc) { snprintf(dir, sizeof dir, "%s", pc); char *sl = strrchr(dir, '/'); if (sl) *sl = 0; }
    char path[1200]; snprintf(path, sizeof path, "%s/frame-capture.zip", dir);
    fczip *z = fczip_open(path); int ok = z != NULL;
    if (z) {
        for (int i = 0; i < g_ncap_n; i++) { char nm[32]; snprintf(nm, sizeof nm, "%03d.png", i);
            uint8_t *px = g_ncap_map + (size_t)i * NCAP_W * NCAP_H * 4; for (size_t k = 3; k < (size_t)NCAP_W * NCAP_H * 4; k += 4) px[k] = 255;   // (opaque: a target's alpha is not coverage)
            ok &= fczip_add_png(z, nm, px, (int)NCAP_W, (int)NCAP_H); }
        ok &= fczip_add(z, "passes.txt", g_ncap_meta ? g_ncap_meta : "", g_ncap_len);
        ok &= fczip_close(z);
    }
    NLOG("frame capture: %d passes, %d pictures%s %s", g_ncap_pass, g_ncap_n, ok ? ", written to" : ", could NOT be written to", path);
    if (ok) {   // a copy in Download/, where a player finds it (when the app may write there)
        const char *id = getenv("DM_PROGRAM_ID"); char dl[256]; snprintf(dl, sizeof dl, "/storage/emulated/0/Download/%s-frame-capture.zip", id ? id : "game");
        FILE *in = fopen(path, "rb"), *out = in ? fopen(dl, "wb") : NULL; char b[65536]; size_t n;
        if (in && out) { while ((n = fread(b, 1, sizeof b, in)) > 0) fwrite(b, 1, n, out); NLOG("frame capture: copied to %s", dl); }
        if (in) fclose(in); if (out) fclose(out);
    }
}
void nr_cap_present(uint64_t n) {
    int st = g_nr_cap;
    if (st == 0) {
        static long at = -2; if (at == -2) { const char *e = getenv("DM_VK_CAPTURE_AT"); at = e ? atol(e) : -1; }
        int wait = -1;
        if (at > 0 && (long)n == at) wait = 0;
        else if (n % 30 == 0) {
            const char *pc = getenv("DM_VK_PCACHE"); char req[1100]; if (!pc) return; snprintf(req, sizeof req, "%s", pc); char *sl = strrchr(req, '/'); if (!sl) return;
            snprintf(sl + 1, sizeof req - (size_t)(sl + 1 - req), "capture.req");
            FILE *f = fopen(req, "r"); if (f) { if (fscanf(f, "%d", &wait) != 1 || wait < 0) wait = 90; fclose(f); unlink(req); }
        }
        if (wait >= 0) { g_ncap_wait = wait; g_nr_cap = 1; NLOG("frame capture: asked for, in %d frames", wait); }
        return;
    }
    if (st == 1) { if (g_ncap_wait-- > 0) return; g_ncap_frame = n; if (ncap_start()) g_nr_cap = 2; else { NLOG("[RED] frame capture: no memory for it"); g_nr_cap = 0; } return; }
    if (st == 2 || st == 3) { g_nr_cap = st + 1; return; }   // (two presents on: every submission of the recorded frame is in)
    nr_wait(nr_last_fence(), 3000000000ull);
    ncap_write(); ncap_free(); g_nr_cap = 0;
}
