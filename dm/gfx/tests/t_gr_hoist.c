// A dispatch or a texture copy in the middle of a pass (gr_vk.c DM_GR_HOIST), and a target a pass neither writes nor reads (DM_GR_STORE_NONE, DM_GR_LOAD_NONE), on live
//   frames on the PC: the game's part played by this program with golden_synth.c's own helpers. A frame, over targets cleared in the first one only:
//     A  window + depth, particles: a quad, then six times a compute shader that writes four vertices and a draw of them. All six can go before the pass: one pass, not seven
//     B  a draw, a dispatch that writes the uniform block this draw read, a draw with the new block: may not move (the first draw would see it), two passes
//     C  a draw, a copy between two other pictures, a draw of the copy: can move, one pass. D: the same into a picture the first draw has read: may not, two passes
//     E  another picture with the same depth, neither tested nor written: neither stored nor loaded where the device has both NONE ops. F: the depth target seen by a draw
//   Each frame prints a hash of every target (stdout); at the end the last frame's passes and their loads and stores (stderr). Whatever DM_GR_* says, the same lines must
//   come out. t_gr_hoist.sh runs it as each maker's phone.      t_gr_hoist <work folder> [frames]
#define main golden_synth_main
#include "../golden/golden_synth.c"
#undef main
#include "../native/nr.h"
int g_golden; void golden_sub_begin(int n, const uint64_t *h) { (void)n; (void)h; } void golden_sub_end(void) {} void golden_present(const tex_t *t, const int c[4]) { (void)t; (void)c; }   // (no recorder here, and nothing read back by the CPU)
void mtl_read_texels(const tex_t *t, unsigned lv, unsigned z, const NVNcopyRegion *r, uint8_t *d, size_t row, size_t img) { (void)t; (void)lv; (void)z; (void)r; (void)d; (void)row; (void)img; }
void nr_golden_frame_mark(const tex_t *t);
static struct { int pass, load, store, lnone, snone; } g_c; static PFN_vkCmdBeginRendering R_br; static PFN_vkCmdBeginRenderPass R_brp; static PFN_vkCreateRenderPass R_crp;
static void ops(VkAttachmentLoadOp l, VkAttachmentStoreOp s) { g_c.load += l == VK_ATTACHMENT_LOAD_OP_LOAD; g_c.lnone += l == VK_ATTACHMENT_LOAD_OP_NONE_EXT; g_c.store += s == VK_ATTACHMENT_STORE_OP_STORE; g_c.snone += s == VK_ATTACHMENT_STORE_OP_NONE; }
static void cnt(const VkRenderingAttachmentInfo *a) { if (a && a->imageView) ops(a->loadOp, a->storeOp); }
static struct { VkRenderPass rp; uint32_t n; VkAttachmentLoadOp l[9]; VkAttachmentStoreOp s[9]; } g_rp[256]; static int g_nrp;   // (render pass objects, Adreno's default: their ops are told when they are made)
static VKAPI_ATTR VkResult VKAPI_CALL w_crp(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *o) { VkResult r = R_crp(d, ci, a, o); if (!r && g_nrp < 256) { g_rp[g_nrp].rp = *o; for (uint32_t i = 0; i < ci->attachmentCount && i < 9; i++) { g_rp[g_nrp].l[i] = ci->pAttachments[i].loadOp; g_rp[g_nrp].s[i] = ci->pAttachments[i].storeOp; g_rp[g_nrp].n = i + 1; } g_nrp++; } return r; }
static VKAPI_ATTR void VKAPI_CALL w_br(VkCommandBuffer cb, const VkRenderingInfo *r) { g_c.pass++; for (uint32_t i = 0; i < r->colorAttachmentCount; i++) cnt(&r->pColorAttachments[i]); cnt(r->pDepthAttachment); R_br(cb, r); }
static VKAPI_ATTR void VKAPI_CALL w_brp(VkCommandBuffer cb, const VkRenderPassBeginInfo *b, VkSubpassContents c) { g_c.pass++; for (int k = 0; k < g_nrp; k++) if (g_rp[k].rp == b->renderPass) for (uint32_t i = 0; i < g_rp[k].n; i++) ops(g_rp[k].l[i], g_rp[k].s[i]); R_brp(cb, b, c); }
enum { NP = 6, MW = 288, MH = 96 };   // (over 256: a smaller picture's passes are the draw memo's (DM_GR_MEMO), which have no place in the tile levers' table)
static uint64_t fnv(const void *p, size_t n) { const uint8_t *b = p; uint64_t h = 14695981039346656037ull; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; } return h; }
static void compute(const prog_t *p, uint64_t from, uint64_t to, int n) {   // n vec4s (the shader doubles them, so one left out shows), and the barrier the game has after it
    p_bind_program b = { p, 0x20 }; cmd(OP_BIND_PROGRAM, &b, sizeof b); ubo(5, 1, from, 272); { p_bind_buf s = { 5, 0, to, (uint64_t)n * 16 }; cmd(OP_BIND_SSBO, &s, sizeof s); }
    p_dispatch d; memset(&d, 0, sizeof d); d.x = d.y = d.z = 1; cmd(OP_DISPATCH, &d, sizeof d); int32_t bar = 1; cmd(OP_BARRIER, &bar, 4); }
static void half(uint64_t to, const float *v, int n) { float *o = (float *)(uintptr_t)to; o[0] = (float)n; o[1] = 2; o[2] = o[3] = 0; for (int i = 0; i < 4 * n; i++) o[4 + i] = v[i] * 0.5f; }
static void quad(float *v, float x, float y, float s, float z, float r, float g, float b) { static const float c[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } }; for (int i = 0; i < 4; i++) { float q[8] = { x + s * c[i][0], y + s * c[i][1], z, r, g, b, 0, 0 }; memcpy(v + 8 * i, q, sizeof q); } }
static void block(uint64_t to, float x, float s, float tint) { struct { mat4 mvp, model; float tint[4]; } u = { ident(), ident(), { tint, 1, 1, 1 } }; u.mvp.m[0] = s; u.mvp.m[5] = 0.8f; u.mvp.m[12] = x; memcpy((void *)(uintptr_t)to, &u, sizeof u); }
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: t_gr_hoist <work folder> [frames]\n"); return 2; }
    int nf = argc > 2 ? atoi(argv[2]) : 16; char exe[1024], in[1100], dir[1100]; ssize_t el = readlink("/proc/self/exe", exe, sizeof exe - 1); if (el <= 0) return 2; exe[el] = 0; *strrchr(exe, '/') = 0;
    g_b10 = 1; g_sh[7] = (shader_def){ "hoist.comp", "compute", "b cp_c1 cbuf 1 0 0 0 1\nb cp_s0 sbuf 0 0 0 1 1\n", { 'G', 'L', 'D', 'H', 'O', 'S', 'T', 1 } };   // (made by the .sh, in the place of the compute shader that writes images)
    snprintf(in, sizeof in, "%s", getenv("T_SYNTH") ? getenv("T_SYNTH") : exe); snprintf(dir, sizeof dir, "%s/shaders", argv[1]); mkdir(argv[1], 0755); setenv("DM_PROGRAM_ID", DM_GAME_ID, 1); if (!shaders_setup(in, dir)) return 2;
    g_pool_mem = mmap((void *)(uintptr_t)POOL_ADDR, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0); g_heap = mmap((void *)(uintptr_t)HEAP_ADDR, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g_pool_mem != (void *)(uintptr_t)POOL_ADDR || g_heap != (void *)(uintptr_t)HEAP_ADDR) { SLOG("cannot map the test memory"); return 2; }
    g_pool = heap_alloc_(sizeof *g_pool); g_pool->magic = MAGIC('P', 'O', 'O', 'L'); g_pool->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED; g_pool->mem = g_pool_mem; g_pool->size = POOL_SIZE;
    mtl_set_depth_zero(1); mtl_set_origin_lower_left(0); mtl_pool_add(g_pool_mem, POOL_SIZE); nvn_dirty_add_range(g_pool_mem, POOL_SIZE);
    // (memory: commands to 0x100000, what the CPU writes to 0x200000, what the compute shader writes to 0x300000, textures from 0x400000, the pictures read back from 0x1000000)
    const uint64_t P = POOL_ADDR, IB = P + 0x100000, QV = P + 0x110000, QL = P + 0x111000, QE = P + 0x112000, U1 = P + 0x120000, U2 = P + 0x121000, U3 = P + 0x122000, UF = P + 0x123000, CU = P + 0x130000, CX = P + 0x140000, CHK = P + 0x150000, SV = P + 0x200000, UX = P + 0x280000, BACK = P + 0x1000000;
    static const uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 }; memcpy((void *)(uintptr_t)IB, qi, sizeof qi);
    static const float ql[32] = { -1, -1, 0.5f, 0, 0, 1, 0, 0,  1, -1, 0.5f, 0, 0, 1, 1, 0,  1, 1, 0.5f, 0, 0, 1, 1, 1,  -1, 1, 0.5f, 0, 0, 1, 0, 1 }; memcpy((void *)(uintptr_t)QL, ql, sizeof ql);
    static const float fu[12] = { -0.4f, -0.5f, -1, 0,  1, 0.95f, 0.8f, 1,  0.25f, 0.25f, 0.3f, 1 }; memcpy((void *)(uintptr_t)UF, fu, sizeof fu); block(U1, -0.5f, 0.45f, 1); block(U2, 0.5f, 0.45f, 0.7f); block(U3, 0, 1, 1);
    for (int k = 0; k < 2; k++) for (int y = 0; y < CW; y++) for (int x = 0; x < CW; x++) { uint8_t *p = (uint8_t *)(uintptr_t)(CHK + 4 * (uint64_t)(k * CW * CW + y * CW + x)); int on = ((x >> (3 - k)) ^ (y >> 3)) & 1; p[0] = on ? 240 : 30; p[1] = on ? 200 : 60; p[2] = k ? 220 : 40; p[3] = 255; }
    tex_t *W = mk_tex(NVN_FORMAT_RGBA8, WW, WH), *E = mk_tex(NVN_FORMAT_RGBA8, WW, WH), *D = mk_tex(NVN_FORMAT_DEPTH32F, WW, WH), *T[2] = { mk_tex(NVN_FORMAT_RGBA8, CW, CW), mk_tex(NVN_FORMAT_RGBA8, CW, CW) }, *K[2] = { mk_tex(NVN_FORMAT_RGBA8, CW, CW), mk_tex(NVN_FORMAT_RGBA8, CW, CW) }, *M[4]; for (int i = 0; i < 4; i++) M[i] = mk_tex(NVN_FORMAT_RGBA8, MW, MH);
    mtl_reg_tex(1, T[0], NULL); mtl_reg_tex(2, K[0], NULL); mtl_reg_tex(3, K[1], NULL); mtl_reg_tex(4, D, NULL); mtl_set_tex_pool_n(64);
    samp_par pt = { NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, 0, 0, 0, 0, 1000, 0, 1, { 0, 0, 0, 0 } }; mtl_reg_samp(1, &pt);
    prog_t *flat = mk_prog(0, 1), *lit = mk_prog(2, 3), *cp = mk_cprog(7); static const int ff[2] = { NVN_FORMAT_RGB32F, NVN_FORMAT_RGB32F }, fo[2] = { 0, 12 }, lf[3] = { NVN_FORMAT_RGB32F, NVN_FORMAT_RGB32F, NVN_FORMAT_RG32F }, lo[3] = { 0, 12, 24 };
    mtl_finish(); if (!nrv.vkCmdBeginRenderPass) { SLOG("no device yet"); return 2; }
#define HK(f, r, w) do { if (nrv.f) { r = nrv.f; nrv.f = w; } } while (0)
    HK(vkCmdBeginRendering, R_br, w_br); HK(vkCmdBeginRenderPass, R_brp, w_brp); HK(vkCreateRenderPass, R_crp, w_crp);
#define LIT(u, tid) do { program(lit); vlayout(3, lf, lo, 32); vbuf(QL, 128); ubo(0, 1, u, 256); ubo(1, 1, UF, 256); tex_handle(1, 0, tid, 1); draw_idx(6, IB); } while (0)
    for (int f = 0; f < nf; f++) {
        float v[36], t = (float)f / (float)nf; quad(v, 0, 0, 0.9f, 0.95f - 0.4f * t, t, 0.3f, 1 - t); memcpy((void *)(uintptr_t)QV, v, 128); quad(v, t - 0.5f, 0.6f, 0.1f, 0.5f, 1, 1, t); memcpy((void *)(uintptr_t)QE, v, 128);
        for (int k = 0; k < NP; k++) { quad(v, -0.75f + 0.3f * (float)k, 0.5f * t - 0.4f, 0.2f, 0.94f - 0.4f * t - 0.01f * (float)(k % 3), 0.15f * (float)k, 1 - t, 0.5f); half(CU + 0x200 * (uint64_t)k, v, 8); }
        block(UX, -0.5f, 0.3f + 0.1f * t, 1 - t); { float x[36]; block(CX + 0x400, 0.5f - 0.2f * t, 0.4f, t); memcpy(x, (void *)(uintptr_t)(CX + 0x400), sizeof x); half(CX, x, 9); }
        g_cmd = g_pool_mem + (f & 1) * 0x80000; cmd_begin(); if (!f) { copy_tb(OP_COPY_B2T, T[0], CHK, CW, CW); copy_tb(OP_COPY_B2T, T[1], CHK + CW * CW * 4, CW, CW); copy_tt(T[1], CW, CW, K[1], CW, CW); }
        set_rt(W, D); viewport(WW, WH); if (!f) { clear(0.1f, 0.2f, 0.3f); p_clear_ds c = { 1, 1, 0, 0xff }; cmd(OP_CLEAR_DS, &c, sizeof c); }   // A
        depth_state(1); program(flat); vlayout(2, ff, fo, 32); vbuf(QV, 128); draw_idx(6, IB); for (int k = 0; k < NP; k++) { uint64_t s = SV + 0x1000 * (uint64_t)k; compute(cp, CU + 0x200 * (uint64_t)k, s, 8); vbuf(s, 128); draw_idx(6, IB); }
        depth_state(0); set_rt(M[0], NULL); viewport(MW, MH); if (!f) clear(0, 0, 0.5f); LIT(UX, 1); compute(cp, CX, UX, 9); LIT(UX, 1);   // B
        for (int k = 0; k < 2; k++) { set_rt(M[1 + k], NULL); viewport(MW, MH); if (!f) clear(0.5f, 0, 0); LIT(U1, k ? 3 : 1); copy_tt(T[(f + k) & 1], CW, CW, K[k], CW, CW); int32_t bar = 1; cmd(OP_BARRIER, &bar, 4); LIT(U2, 2 + k); }   // C, D
        set_rt(E, D); viewport(WW, WH); if (!f) clear(0, 0.2f, 0); program(flat); vlayout(2, ff, fo, 32); vbuf(QE, 128); draw_idx(6, IB); set_rt(M[3], NULL); viewport(MW, MH); if (!f) clear(0, 0, 0); LIT(U3, 4);   // E, F
        copy_tb(OP_COPY_T2B, W, BACK, WW, WH); copy_tb(OP_COPY_T2B, E, BACK + 0x80000, WW, WH); for (int i = 0; i < 4; i++) copy_tb(OP_COPY_T2B, M[i], BACK + 0x100000 + 0x20000 * (uint64_t)i, MW, MH);
        memset(&g_c, 0, sizeof g_c); submit(cmd_end()); int n = g_c.pass; nr_golden_frame_mark(W); mtl_finish();   // (a frame, as the golden player counts them: the places are numbered from 0 again)
        printf("%d %016llx %016llx", f, (unsigned long long)fnv((void *)(uintptr_t)BACK, WW * WH * 4), (unsigned long long)fnv((void *)(uintptr_t)(BACK + 0x80000), WW * WH * 4)); for (int i = 0; i < 4; i++) printf(" %016llx", (unsigned long long)fnv((void *)(uintptr_t)(BACK + 0x100000 + 0x20000 * (uint64_t)i), MW * MH * 4)); putchar('\n');
        if (f == nf - 1) SLOG("the last frame: %d passes, %d loads, %d stores, %d with a load NONE, %d with a store NONE", n, g_c.load, g_c.store, g_c.lnone, g_c.snone);
    }
    return 0;
}
