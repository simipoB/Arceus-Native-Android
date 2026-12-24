// The game renderer's store / load op NONE (gr_vk.c DM_GR_STORE_NONE, DM_GR_LOAD_NONE) and its shared support blocks (gr_sup), on many random live frames on the PC:
//   passes over two colour targets and a depth / stencil one, at places that mostly repeat from frame to frame and now and then do not (a depth or stencil test, a
//   write, a clear, a draw sampling the pass's own targets), some with slots masked. Each frame prints a hash of both colour targets and of what a later pass
//   sees in the depth target: the lines must be the same with the levers on and off (t_gr_loadnone.sh).
//   T_POISON=1: a software driver loads and stores whatever the op says, which would hide a mistake, so here a NONE is made what it may be on a tiler: the image is
//   set aside before the pass, a target begun with load NONE is filled with garbage inside it, and both kinds are put back after it (dynamic rendering only).
//   T_COVER=1: every draw covers the targets, as DM_GR_LOADSKIP takes a pass's first full-viewport draw to; T_D32=1: a depth target without stencil
//   DM_NR_RES_SCALE=0.7: the draws' support blocks too (supscale.frag, made by the .sh, reads the render scales)
//     t_gr_loadnone <work folder> <frames> <seed>
#define main gr_frames_main
#include "../golden/gr_frames.c"
#undef main
// ---------- the driver's calls watched ----------
typedef struct { VkImage img, bak; VkImageCreateInfo ci; int bak_ok; } wimg; static wimg g_wi[1024]; static int g_nwi;
typedef struct { VkImageView v; VkImage img; VkImageSubresourceRange r; VkFormat f; } wview; static wview g_wv[4096]; static int g_nwv;
static PFN_vkCreateImage R_ci; static PFN_vkCreateImageView R_cv; static PFN_vkCmdBeginRendering R_br; static PFN_vkCmdEndRendering R_er; static PFN_vkCreateRenderPass R_rp;
static struct { int img; VkImageAspectFlags asp; } g_put[9]; static int g_nput; static unsigned long g_nl, g_nld, g_ns, g_nrp;
static VKAPI_ATTR VkResult VKAPI_CALL w_ci(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *o) { VkImageCreateInfo c = *ci; if (c.imageType == VK_IMAGE_TYPE_2D && !(c.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) c.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkResult r = R_ci(d, &c, a, o); if (!r && g_nwi < 1024) { g_wi[g_nwi] = (wimg){ .img = *o, .ci = c }; g_wi[g_nwi++].ci.pNext = NULL; } return r; }
static VKAPI_ATTR VkResult VKAPI_CALL w_cv(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *o) { VkResult r = R_cv(d, ci, a, o); if (!r && g_nwv < 4096) g_wv[g_nwv++] = (wview){ *o, ci->image, ci->subresourceRange, ci->format }; return r; }
static VKAPI_ATTR VkResult VKAPI_CALL w_rp(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *o) {
    for (uint32_t i = 0; i < ci->attachmentCount; i++) { const VkAttachmentDescription *x = &ci->pAttachments[i]; int bad = (unsigned)x->loadOp > 2 && x->loadOp != VK_ATTACHMENT_LOAD_OP_NONE_EXT; if (bad) SLOG("a render pass with load op %d", (int)x->loadOp);
        if (x->loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT || x->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) { g_nrp++; if (x->storeOp != VK_ATTACHMENT_STORE_OP_NONE && x->storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) SLOG("load NONE with store op %d", (int)x->storeOp); } }
    return R_rp(d, ci, a, o); }
static VkImageAspectFlags fasp(VkFormat f) { return (nr_fmt_depth(f) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (nr_fmt_stencil(f) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0); }
static void ibar(VkCommandBuffer cb, VkImage im, VkImageAspectFlags asp) { VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im, .subresourceRange = { asp, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b); }
static void whole(VkCommandBuffer cb, const wimg *w, VkImage s, VkImage d, VkImageAspectFlags asp) { VkImageCopy c[16]; uint32_t n = 0;
    for (; n < w->ci.mipLevels && n < 16; n++) c[n] = (VkImageCopy){ { asp, n, 0, w->ci.arrayLayers }, { 0, 0, 0 }, { asp, n, 0, w->ci.arrayLayers }, { 0, 0, 0 }, { w->ci.extent.width >> n ? w->ci.extent.width >> n : 1, w->ci.extent.height >> n ? w->ci.extent.height >> n : 1, 1 } };
    nr_barrier_all(cb); nrv.vkCmdCopyImage(cb, s, VK_IMAGE_LAYOUT_GENERAL, d, VK_IMAGE_LAYOUT_GENERAL, n, c); nr_barrier_all(cb); }
static int aside(VkCommandBuffer cb, VkImageView v) {   // the view's image copied to its spare
    wview *q = NULL; for (int i = g_nwv - 1; i >= 0 && !q; i--) if (g_wv[i].v == v) q = &g_wv[i]; if (!q) { SLOG("unknown view"); exit(3); }
    int k = g_nwi - 1; while (k >= 0 && g_wi[k].img != q->img) k--; if (k < 0) { SLOG("unknown image"); exit(3); }
    wimg *w = &g_wi[k]; VkImageAspectFlags asp = fasp(w->ci.format); if (!asp) asp = VK_IMAGE_ASPECT_COLOR_BIT;
    if (!w->bak) { VkMemoryRequirements mr; VkDeviceMemory m; if (R_ci(N.dev, &w->ci, NULL, &w->bak)) exit(3); nrv.vkGetImageMemoryRequirements(N.dev, w->bak, &mr);
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = nr_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &m) || nrv.vkBindImageMemory(N.dev, w->bak, m, 0)) exit(3); ibar(cb, w->bak, asp); }
    whole(cb, w, w->img, w->bak, asp); g_put[g_nput].img = k; g_put[g_nput++].asp = asp; return k; }
static VKAPI_ATTR void VKAPI_CALL w_br(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    VkRenderingInfo r = *ri; VkRenderingAttachmentInfo c[8], d, s; g_nput = 0;
    for (uint32_t i = 0; i < r.colorAttachmentCount; i++) { c[i] = r.pColorAttachments[i]; if (!c[i].imageView) continue;
        if (c[i].storeOp == VK_ATTACHMENT_STORE_OP_NONE) { aside(cb, c[i].imageView); c[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE; g_ns++; } else if (c[i].loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) SLOG("colour load NONE with store op %d", (int)c[i].storeOp);
        if (c[i].loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) { c[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; c[i].clearValue.color = (VkClearColorValue){ { 0.9f, 0.1f, 0.8f, 0.3f } }; g_nl++; } }
    r.pColorAttachments = c; if (r.pDepthAttachment) { d = *r.pDepthAttachment; r.pDepthAttachment = &d; } if (r.pStencilAttachment) { s = *r.pStencilAttachment; r.pStencilAttachment = &s; }
    if (r.pDepthAttachment && r.pStencilAttachment && (d.loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) != (s.loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT)) SLOG("depth and stencil load ops apart");
    if (r.pDepthAttachment) { if (d.storeOp == VK_ATTACHMENT_STORE_OP_NONE) { aside(cb, d.imageView); d.storeOp = VK_ATTACHMENT_STORE_OP_STORE; if (r.pStencilAttachment) s.storeOp = VK_ATTACHMENT_STORE_OP_STORE; g_ns++; } else if (d.loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) SLOG("depth load NONE with store op %d", (int)d.storeOp);
        if (d.loadOp == VK_ATTACHMENT_LOAD_OP_NONE_EXT) { d.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; d.clearValue.depthStencil = (VkClearDepthStencilValue){ 0.123f, 0x5a }; if (r.pStencilAttachment) { s.loadOp = d.loadOp; s.clearValue = d.clearValue; } g_nld++; } }
    R_br(cb, &r); }
static VKAPI_ATTR void VKAPI_CALL w_er(VkCommandBuffer cb) { R_er(cb); for (int i = 0; i < g_nput; i++) { wimg *w = &g_wi[g_put[i].img]; whole(cb, w, w->bak, w->img, g_put[i].asp); } g_nput = 0; }
void nr_golden_frame_mark(const tex_t *t);
// ---------- the frames ----------
static void rt2(const tex_t *a, const tex_t *b, const tex_t *d) { p_set_rt r; memset(&r, 0, sizeof r); r.n = b ? 2 : 1; r.color[0] = a; r.color[1] = b; r.depth = d; cmd(OP_SET_RT, &r, sizeof r); }
static void chm(uint32_t m) { p_bind_state b = { 2 }; memcpy(b.bytes, &m, 4); cmd(OP_BIND_STATE, &b, sizeof b); }
static void dss(int t, int w, int st, int zp) { p_bind_state b = { 5 }; ds_st d; memset(&d, 0, sizeof d); d.dt = (uint64_t)t & 1; d.dw = (uint64_t)w & 1; d.df = NVN_DEPTH_FUNC_LEQUAL; d.st = (uint64_t)st & 1; d.sf_f = d.sf_b = st == 2 ? NVN_STENCIL_FUNC_LEQUAL : NVN_STENCIL_FUNC_ALWAYS;
    if (st == 2) d.st = 1; d.fail_f = d.fail_b = d.zfail_f = d.zfail_b = NVN_STENCIL_OP_KEEP; d.zpass_f = d.zpass_b = zp ? NVN_STENCIL_OP_INCR : NVN_STENCIL_OP_KEEP; memcpy(b.bytes, &d, sizeof d); cmd(OP_BIND_STATE, &b, sizeof b); }
typedef struct { int tg, n; struct { int kind, ds, st, zp, tex, prog, sc; uint32_t mask, pos; } op[6]; } place;
static void roll_op(place *p, int i, uint32_t *s) {   // (most draws use neither depth nor stencil)
    uint32_t r = rnd(s) % 100; p->op[i].kind = rnd(s) % 16 == 0 ? 1 + (int)(rnd(s) % 3) : 0; p->op[i].ds = r < 70 ? 0 : r < 90 ? 1 : 2; r = rnd(s) % 100; p->op[i].st = r < 80 ? 0 : r < 90 ? 1 : 2; p->op[i].zp = rnd(s) % 3 == 0;
    r = rnd(s) % 100; p->op[i].tex = r < 80 ? 0 : r < 90 ? 1 : r < 95 ? 2 : 3; p->op[i].prog = (int)(rnd(s) % 3); r = rnd(s) % 8; p->op[i].mask = r < 4 ? 0xffffffffu : r == 4 ? 0xfffffff0u : r == 5 ? 0xffffff0fu : r == 6 ? 0x77u : 0xffffff00u; p->op[i].pos = rnd(s); p->op[i].sc = rnd(s) % 4 == 0; }
static void roll(place *p, uint32_t *s) { p->tg = (int)(rnd(s) % 5); p->n = 1 + (int)(rnd(s) % 6); for (int i = 0; i < 6; i++) roll_op(p, i, s); }
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: t_gr_loadnone <work folder> <frames> <seed>\n"); return 2; }
    int nf = atoi(argv[2]); uint32_t seed = (uint32_t)atoi(argv[3]) * 2654435761u | 1; enum { NP = 14 };
    char exe[1024], in[1100], dir[1100]; ssize_t el = readlink("/proc/self/exe", exe, sizeof exe - 1); if (el <= 0) return 2; exe[el] = 0; *strrchr(exe, '/') = 0;
    g_sh[2].vkr = "b fp_c1 cbuf 1 0 0 0 1\nb fp_t0 tex 0 0 0 0 1\ncolors 1 1\n"; g_sh[3].vkr = "colors 1 1\n"; g_sh[4] = (shader_def){ "supscale.frag", "pixel", "b fp_t0 tex 0 0 0 0 1\ncolors 1 1\n", { 'G', 'L', 'D', 'S', 'U', 'P', 'F', 1 } };
    snprintf(in, sizeof in, "%s/synth", exe); snprintf(dir, sizeof dir, "%s/frames-shaders", argv[1]); mkdir(argv[1], 0755); setenv("DM_PROGRAM_ID", DM_GAME_ID, 1); if (!shaders(in, dir)) return 2;
    g_pm = mmap((void *)(uintptr_t)POOL_ADDR, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0); g_heap = mmap((void *)(uintptr_t)HEAP_ADDR, 1 << 18, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g_pm != (void *)(uintptr_t)POOL_ADDR || g_heap != (void *)(uintptr_t)HEAP_ADDR) return 2;
    g_pool = halloc(sizeof *g_pool); g_pool->magic = MAGIC('P', 'O', 'O', 'L'); g_pool->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED; g_pool->mem = g_pm; g_pool->size = POOL_SIZE;
    mtl_set_depth_zero(1); mtl_set_origin_lower_left(0); mtl_pool_add(g_pm, POOL_SIZE); nvn_dirty_add_range(g_pm, POOL_SIZE); mtl_finish();
#define HK(f, r, w) do { r = nrv.f; nrv.f = w; } while (0)
    int poison = getenv("T_POISON") != NULL; if (!nrv.vkCreateImage) { SLOG("no device yet"); return 2; } HK(vkCreateRenderPass, R_rp, w_rp); HK(vkCreateImage, R_ci, w_ci); HK(vkCreateImageView, R_cv, w_cv); if (poison) { HK(vkCmdBeginRendering, R_br, w_br); HK(vkCmdEndRendering, R_er, w_er); }
    const uint64_t A = POOL_ADDR, VB = A + 0xC00000, IB = A + 0xC80000, UBF = A + 0xD10000, OBJ = A + 0xE00000, BACK = A + 0x1400000;
    float fq[] = { -1, -1, 0.5f, 1, 1, 1, 0, 0,  1, -1, 0.5f, 1, 1, 0, 1, 0,  1, 1, 0.5f, 1, 0, 1, 1, 1,  -1, 1, 0.5f, 0, 1, 1, 0, 1 }; memcpy((void *)(uintptr_t)VB, fq, sizeof fq);
    uint16_t qi[] = { 0, 1, 2, 0, 2, 3 }; memcpy((void *)(uintptr_t)IB, qi, sizeof qi); float fu[12] = { -0.4f, -0.5f, -1, 0, 1, 0.95f, 0.8f, 1, 0.25f, 0.25f, 0.3f, 1 }; memcpy((void *)(uintptr_t)UBF, fu, sizeof fu);
    tex_t *W = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *D = mk_tex(getenv("T_D32") ? NVN_FORMAT_DEPTH32F : NVN_FORMAT_DEPTH24_STENCIL8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *M = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1),
          *V = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *T = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 32, 32, 1, 1); fill(T, 5); mtl_reg_tex(1, T, NULL); mtl_reg_tex(2, D, NULL); mtl_reg_tex(3, W, NULL); mtl_reg_tex(4, M, NULL); mtl_reg_tex(5, V, NULL); mtl_set_tex_pool_n(128);
    samp_par nea = { NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, 0, 0, 0, 0, 1000, 0, 1, { 0 } }; mtl_reg_samp(1, &nea);
    prog_t *pg[3] = { mk_prog(1, 2), mk_prog(1, 3), mk_prog(1, 4) }; static const int f3[3] = { NVN_FORMAT_RGB32F, NVN_FORMAT_RGB32F, NVN_FORMAT_RG32F }, o3[3] = { 0, 12, 24 };
    static place pl[NP]; uint32_t s = seed; for (int i = 0; i < NP; i++) roll(&pl[i], &s);
    for (int f = 0; f < nf; f++) {
        uint64_t obj = OBJ + (uint64_t)(f & 1) * 0x200000; int no = 0; begin(f); blend(0); layout(3, f3, o3, 32); vbuf(VB, sizeof fq); ubo(1, 1, UBF, 256); vp(WW, WH);
        cmd(OP_STENCIL, &(p_stencil){ .face = 3, .which = 0, .value_mask = 0xff }, sizeof(p_stencil)); cmd(OP_STENCIL, &(p_stencil){ .face = 3, .which = 1, .mask = 0xff }, sizeof(p_stencil)); cmd(OP_STENCIL, &(p_stencil){ .face = 3, .which = 2, .ref = 2 }, sizeof(p_stencil));
        chm(0xffffffffu);
        if (f % 50 == 0) { rt2(W, NULL, D); clear(0.1f, 0.2f, 0.3f); p_clear_ds c = { 0.7f, 1, 1, 0xff }; cmd(OP_CLEAR_DS, &c, sizeof c); rt2(M, NULL, NULL); clear(0.3f, 0.2f, 0.1f); }
        if (f % 41 == 40) roll(&pl[rnd(&s) % NP], &s);   // (a place that changes for good)
        for (int p = 0; p < NP; p++) { place q = pl[p]; if (rnd(&s) % 12 == 0) roll_op(&q, (int)(rnd(&s) % (uint32_t)q.n), &s);   // (and once in a while for a frame)
#define TARGETS() do { if (q.tg == 4) rt2(W, NULL, NULL); else if (q.tg == 3) rt2(M, W, D); else if (q.tg == 2) rt2(W, M, D); else rt2(q.tg ? M : W, NULL, D); } while (0)
            TARGETS(); unsigned smp = 0;   // (smp: the textures sampled since these targets were set: a later write to one, in the same pass, would race with that read, so the targets are set again first)
#define RACE(t) do { if (smp >> (t) & 1) { rt2(V, NULL, NULL); TARGETS(); smp = 0; } } while (0)
            { int32_t b = 1; cmd(OP_BARRIER, &b, 4); }
            for (int i = 0; i < q.n; i++) { uint32_t ps = q.op[i].pos;
                if (q.op[i].sc) { p_scissor sc = { (int)(ps % 300), (int)(ps / 300 % 150), 100 + (int)(ps >> 20) % 200, 60 + (int)(ps >> 24) % 100 }; cmd(OP_SCISSOR, &sc, sizeof sc); } else { p_scissor sc = { 0, 0, WW, WH }; cmd(OP_SCISSOR, &sc, sizeof sc); }
                int w0 = q.tg == 1 || q.tg == 3 ? 3 : 2, w1 = q.tg == 2 ? 3 : q.tg == 3 ? 2 : 0;   // (the textures its colour slots are)
                if (q.op[i].kind == 1) { RACE(w0); clear((float)(ps & 255) / 255, 0.5f, 0.25f); continue; } if (q.op[i].kind == 2 && q.tg != 4) { RACE(1); p_clear_ds c = { 0.3f + (float)(ps & 255) / 512, 1, 0, 0 }; cmd(OP_CLEAR_DS, &c, sizeof c); continue; } if (q.op[i].kind == 3 && q.tg != 4) { RACE(1); p_clear_ds c = { 0, 0, (int)(ps & 3), 0xff }; cmd(OP_CLEAR_DS, &c, sizeof c); continue; }
                prog(pg[q.op[i].prog]); chm(q.op[i].mask); dss(q.op[i].ds != 0, q.op[i].ds == 2, q.op[i].st, q.op[i].zp); int t = q.op[i].tex, dwr = q.tg != 4 && (q.op[i].ds == 2 || (q.op[i].st && q.op[i].zp)); if (w1 && ps >> 29 < 3) t = !(q.op[i].mask & 0xf) ? w0 : !(q.op[i].mask & 0xf0) ? w1 : t;   // (never the slot this draw writes: a true feedback loop has no one result)
                if ((t == w0 && (q.op[i].mask & 0xf)) || (t && t == w1 && (q.op[i].mask & 0xf0)) || (t == 1 && dwr)) t = 0;
                if (q.op[i].mask & 0xf) RACE(w0); if (w1 && (q.op[i].mask & 0xf0)) RACE(w1); if (dwr) RACE(1); if (t) smp |= 1u << t;
                texh(0, 1 + t, 1);
                struct { float mvp[16], model[16], tint[4]; } v; memset(&v, 0, sizeof v); float k = getenv("T_COVER") ? 2.5f : 0.1f + (float)(ps & 7) * 0.08f; v.mvp[0] = v.mvp[5] = k; v.mvp[10] = 1; v.mvp[15] = 1; v.mvp[12] = (float)(ps >> 3 & 255) / 128 - 1 + 0.002f * (float)(f % 50); v.mvp[13] = (float)(ps >> 11 & 255) / 128 - 1; v.mvp[14] = (float)(ps >> 19 & 63) / 64 * 0.8f - 0.4f;
                v.model[0] = v.model[5] = v.model[10] = v.model[15] = 1; v.tint[0] = (float)(ps >> 5 & 31) / 31; v.tint[1] = v.tint[2] = v.tint[3] = 1; uint64_t o = obj + (uint64_t)no++ * 256; memcpy((void *)(uintptr_t)o, &v, sizeof v); ubo(0, 1, o, 256); didx(6, IB); } }
        rt2(V, NULL, NULL); { p_scissor sc = { 0, 0, WW, WH }; cmd(OP_SCISSOR, &sc, sizeof sc); } chm(0xffffffffu); dss(0, 0, 0, 0); prog(pg[0]); texh(0, 2, 1);   // (the depth target, seen by a later pass)
        { struct { float mvp[16], model[16], tint[4]; } v; memset(&v, 0, sizeof v); v.mvp[0] = v.mvp[5] = v.mvp[10] = v.mvp[15] = 1; v.model[0] = v.model[5] = v.model[10] = v.model[15] = 1; v.tint[0] = v.tint[1] = v.tint[2] = v.tint[3] = 1; uint64_t o = obj + (uint64_t)no++ * 256; memcpy((void *)(uintptr_t)o, &v, sizeof v); ubo(0, 1, o, 256); didx(6, IB); }
        copy_tb(OP_COPY_T2B, W, 0, 0, 1, BACK, WW, WH); copy_tb(OP_COPY_T2B, M, 0, 0, 1, BACK + WW * WH * 4, WW, WH); copy_tb(OP_COPY_T2B, V, 0, 0, 1, BACK + WW * WH * 8, WW, WH);
        submit(); nr_golden_frame_mark(W); mtl_finish();   // (a frame, as the golden player counts them: the places are numbered from 0 again)
        printf("%d", f); for (int i = 0; i < 3; i++) printf(" %016llx", (unsigned long long)fnv(14695981039346656037ull, (void *)(uintptr_t)(BACK + (uint64_t)i * WW * WH * 4), WW * WH * 4)); putchar('\n');
    }
    SLOG("begun with NONE: %lu stores, %lu colour loads, %lu depth loads poisoned; %lu render passes made with a load NONE", g_ns, g_nl, g_nld, g_nrp); return 0;
}
