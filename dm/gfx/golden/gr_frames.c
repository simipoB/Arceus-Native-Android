// Many live frames through the game renderer's executor (dm/gfx/gr) on the PC, shaped like Sword / Shield's: the game's part played by this program (as
// golden_synth.c does, through mtl_*), so what gr does between frames is exercised, which one recorded frame repeated is not.
//   gr_frames <work folder> <frames> <scenario> [draws a frame]
//     built by dm/pc/Makefile (bash build.sh frames). Each frame: two reflection cubes (6 faces x 8 levels, 128 px) blended from two cubes of the CPU's, a pass, a
//     144-byte constant copy and a draw each; then a scene of [draws] draws in 50 passes with constants of their own, 64 textures, two programs, state changes.
//   Scenarios: still (the light stands), move (changes every frame), step (changes every 5th), and still with one thing done to a cube now and then, each of which a
//     renderer that leaves out repeated draws must notice: source (the CPU rewrites a source cube), clear (a target cleared), over (another draw over a face),
//     copyin (texels copied in), sampler (the sampler registered again with another filter), weight1 (one face's weight only), bufwrite (the constants' place filled
//     by an update between the copy and the draw)
//   Every frame prints a hash of both cubes and the window, read back by a copy into the game's memory: the same lines must come out whatever DM_GR_* says.
//   GR_FRAMES_HASH=0: no reading back (timing). GR_FRAMES_BLEND=<folder>: the game's own 146599750002be2a.spv / .vkr as the blend shader
#define _GNU_SOURCE 1
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "nvn_mtl.h"
#include "nvn_dirty.h"
#include "golden_rec.h"
#include "dmsh_chain.h"
#include "game_profile.h"
#include "../tex/nvn_deswizzle.h"
#include "../native/nr.h"
#define SLOG(...) do { fprintf(stderr, "[gr_frames] " __VA_ARGS__); fputc('\n', stderr); } while (0)
enum { WW = 640, WH = 360, CUBE = 128, CLV = 8, NTEXS = 64, NPASS = 50 };
#define POOL_ADDR 0x3000000000ull
#define POOL_SIZE (96u << 20)
#define HEAP_ADDR 0x3100000000ull
static uint8_t *g_pm, *g_heap; static pool_t *g_pool; static size_t g_hu;
static void *halloc(size_t n) { void *p = g_heap + g_hu; g_hu += (n + 63) & ~(size_t)63; memset(p, 0, n); return p; }
typedef struct { const char *file, *stage, *vkr; uint8_t key[8]; } shader_def;
static shader_def g_sh[] = {
    { "flat.vert", "vertex", "", { 'G', 'L', 'D', 'F', 'L', 'T', 'V', 1 } },
    { "lit.vert", "vertex", "b vp_c1 cbuf 1 0 0 0 1\n", { 'G', 'L', 'D', 'L', 'I', 'T', 'V', 1 } },
    { "lit.frag", "pixel", "b fp_c1 cbuf 1 0 0 0 1\nb fp_t0 tex 0 0 0 0 1\n", { 'G', 'L', 'D', 'L', 'I', 'T', 'F', 1 } },
    { "flat.frag", "pixel", "", { 'G', 'L', 'D', 'F', 'L', 'T', 'F', 1 } },
    { "cubeblend.frag", "pixel", "b c cbuf 0 0 0 0 1\nb a tex 0 0 0 0 1\nb b tex 1 0 0 0 1\n", { 0x14, 0x65, 0x99, 0x75, 0, 2, 0xbe, 0x2a } },
};
enum { NSH = sizeof g_sh / sizeof *g_sh };
static int cp(const char *a, const char *b) { FILE *f = fopen(a, "rb"), *g = f ? fopen(b, "wb") : NULL; static uint8_t t[1 << 20]; if (!g) return 0; size_t n = fread(t, 1, sizeof t, f); fwrite(t, 1, n, g); fclose(f); fclose(g); return 1; }
static int shaders(const char *in, const char *dir) {
    char p[1400], q[1400], hex[17]; const char *real = getenv("GR_FRAMES_BLEND"); mkdir(dir, 0755); snprintf(p, sizeof p, "%s/b-%s", dir, DMSH_CHAIN); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/shader_map.tsv", dir); FILE *map = fopen(p, "w"); if (!map) return 0; fprintf(map, "package\tindex\tstage\tkey\tsource\n");
    for (int i = 0; i < NSH; i++) { for (int k = 0; k < 8; k++) sprintf(hex + 2 * k, "%02x", g_sh[i].key[k]); int r = real && i == 4;
        snprintf(q, sizeof q, "%s/%s.spv", r ? real : in, r ? hex : g_sh[i].file); snprintf(p, sizeof p, "%s/b-%s/%s.spv", dir, DMSH_CHAIN, hex); if (!cp(q, p)) { SLOG("no %s", q); fclose(map); return 0; }
        snprintf(p, sizeof p, "%s/b-%s/%s.vkr", dir, DMSH_CHAIN, hex);
        if (r) { snprintf(q, sizeof q, "%s/%s.vkr", real, hex); if (!cp(q, p)) { fclose(map); return 0; } } else { FILE *f = fopen(p, "wb"); if (!f) return 0; fputs(*g_sh[i].vkr ? g_sh[i].vkr : "# no resources\n", f); fclose(f); }
        fprintf(map, "synth\t%d\t%s\t%s\tgr_frames/%s\n", i, g_sh[i].stage, hex, g_sh[i].file); }
    fclose(map); snprintf(p, sizeof p, "%s/shader_map.tsv", dir); setenv("DM_NVN_SHMAP", p, 1); setenv("DM_SPV_DIR", dir, 1); if (!getenv("GR_FRAMES_PAK")) unsetenv("DM_SPV_PAK"); return 1;   // (GR_FRAMES_PAK=1: the game's pack too, for the areas' pipeline list, nr_shader.c DM_NR_AREA_*)
}
static struct { uint64_t serial; int vs, fs; } g_pk[8]; static int g_npk;
int prog_key(const prog_t *p, unsigned stage, uint8_t key[8]) { for (int i = 0; i < g_npk; i++) if (g_pk[i].serial == p->serial) { if (stage > 1) return 0; memcpy(key, g_sh[stage ? g_pk[i].fs : g_pk[i].vs].key, 8); return 1; } return 0; }
static prog_t *mk_prog(int vs, int fs) { prog_t *p = halloc(sizeof *p); p->magic = MAGIC('P', 'R', 'O', 'G'); p->nstage = 2; p->serial = nvn_new_serial(); g_pk[g_npk].serial = p->serial; g_pk[g_npk].vs = vs; g_pk[g_npk++].fs = fs; return p; }
static uint64_t g_off = 0x2000000;
static tex_t *mk_tex(int fmt, int target, uint32_t w, uint32_t h, uint32_t d, uint32_t lv) {
    tex_t *t = halloc(sizeof *t); t->magic = MAGIC('T', 'E', 'X', 0); t->d.target = target; t->d.format = fmt; t->d.width = w; t->d.height = h; t->d.depth = d; t->d.levels = lv; t->d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    nvn_tex_layout(&t->d, &t->L); g_off = (g_off + 0xffff) & ~0xffffull; t->pool = g_pool; t->off = (int64_t)g_off; t->mem = g_pm + g_off; g_off += t->L.size; t->serial = nvn_new_serial(); mtl_tex_init(t);
    if (g_off > POOL_SIZE) { SLOG("the pool is full"); exit(2); } return t; }
static uint8_t *g_cmd, *g_cs;
static void cmd(uint32_t op, const void *a, size_t n) { uint32_t sz = (uint32_t)((8 + n + 7) & ~(size_t)7); op_hdr h = { op, sz }; memcpy(g_cmd, &h, 8); memset(g_cmd + 8, 0, sz - 8); if (n) memcpy(g_cmd + 8, a, n); g_cmd += sz; }
static void begin(int f) { g_cs = g_cmd = g_pm + (size_t)(f & 1) * 0x600000; cmd(OP_BEGIN, NULL, 0); }
static void submit(void) { cmd(OP_END, NULL, 0); uint64_t h = (uint64_t)(uintptr_t)g_cs; mtl_sub_begin(); mtl_sub_index(&h, 1); mtl_exec_rest(NULL, 0); mtl_exec(g_cs); mtl_exec_rest(NULL, 0); mtl_sub_commit(); }
static void rt(const tex_t *c, int lv, int lay, const tex_t *d) { p_set_rt r; memset(&r, 0, sizeof r); r.n = 1; r.color[0] = c; r.depth = d; if (lv >= 0) { r.has_cview[0] = 1; r.cview[0].set_levels = 1; r.cview[0].base_level = (uint8_t)lv; r.cview[0].nlevels = 1; r.cview[0].set_layers = 1; r.cview[0].min_layer = (uint16_t)lay; r.cview[0].nlayers = 1; } cmd(OP_SET_RT, &r, sizeof r); }
static void vp(int w, int h) { p_viewports v; memset(&v, 0, sizeof v); v.n = 1; v.v[0][2] = (float)w; v.v[0][3] = (float)h; v.v[0][5] = 1; cmd(OP_VIEWPORTS, &v, sizeof v); p_scissor s = { 0, 0, w, h }; cmd(OP_SCISSOR, &s, sizeof s); p_depth_range r = { 0, 1 }; cmd(OP_DEPTH_RANGE, &r, sizeof r); }
static void clear(float r, float g, float b) { p_clear_color c = { 0, 0xf, { r, g, b, 1 } }; cmd(OP_CLEAR_COLOR, &c, sizeof c); }
static void vbuf(uint64_t a, uint64_t n) { p_bind_vbuf b; memset(&b, 0, sizeof b); b.n = 1; b.r[0].address = a; b.r[0].size = n; cmd(OP_BIND_VBUF, &b, sizeof b); }
static void layout(int n, const int *fmt, const int *off, uint32_t stride) { p_bind_vattr a; memset(&a, 0, sizeof a); a.n = n; for (int i = 0; i < n; i++) { va_st s = { (uint32_t)fmt[i], (uint32_t)off[i], 0 }; memcpy(&a.st[i], &s, 4); } cmd(OP_BIND_VATTR, &a, sizeof a);
    p_bind_vstream v; memset(&v, 0, sizeof v); v.n = 1; v.st[0].stride = stride; cmd(OP_BIND_VSTREAM, &v, sizeof v); }
static void ubo(int st, int i, uint64_t a, uint64_t n) { p_bind_buf b = { st, i, a, n }; cmd(OP_BIND_UBO, &b, sizeof b); }
static void texh(int slot, int tid, int sid) { p_bind_handles b; memset(&b, 0, sizeof b); b.stage = 1; b.first = slot; b.n = 1; b.h[0] = (uint64_t)tid | (uint64_t)sid << 20; cmd(OP_BIND_TEX, &b, sizeof b); }
static void prog(const prog_t *p) { p_bind_program b = { p, 3 }; cmd(OP_BIND_PROGRAM, &b, sizeof b); }
static void depth(int on) { p_bind_state b = { 5 }; ds_st d = { (uint64_t)on, (uint64_t)on, NVN_DEPTH_FUNC_LEQUAL, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1 }; memcpy(b.bytes, &d, sizeof d); cmd(OP_BIND_STATE, &b, sizeof b); }
static void blend(int on) { p_bind_state b = { 0 }; blend_st bs = { 0, NVN_BLEND_FUNC_SRC_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD }; memcpy(b.bytes, &bs, sizeof bs); cmd(OP_BIND_STATE, &b, sizeof b);
    p_bind_state c = { 1 }; color_st cs = { (uint32_t)on, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS }; memcpy(c.bytes, &cs, sizeof cs); cmd(OP_BIND_STATE, &c, sizeof c); }
static void didx(int n, uint64_t ib) { p_draw_idx d; memset(&d, 0, sizeof d); d.prim = NVN_DRAW_PRIMITIVE_TRIANGLES; d.itype = NVN_INDEX_TYPE_UNSIGNED_SHORT; d.count = n; d.instances = 1; d.ibuf = ib; cmd(OP_DRAW_IDX, &d, sizeof d); }
static void copy_tb(int op, const tex_t *t, int lv, int z, int nz, uint64_t buf, int w, int h) { p_copy_b2t c; memset(&c, 0, sizeof c); c.src = buf; c.tex = t; c.has_view = 1; c.view.set_levels = 1; c.view.base_level = (uint8_t)lv; c.view.nlevels = 1; c.r.zoffset = z; c.r.width = w; c.r.height = h; c.r.depth = nz; cmd(op, &c, sizeof c); }
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; } return h; }
// GR_FRAMES_NULL=1: the driver's recording calls do nothing, so the time is the renderer's own (a software driver's is most of it otherwise, and grows with its heap)
static void nop(void) {}
static void null_driver(void) {
#define NO(f) nrv.f = (__typeof__(nrv.f))(void *)nop
    NO(vkCmdBindPipeline); NO(vkCmdSetViewport); NO(vkCmdSetScissor); NO(vkCmdSetDepthBias); NO(vkCmdSetBlendConstants); NO(vkCmdSetStencilCompareMask); NO(vkCmdSetStencilWriteMask); NO(vkCmdSetStencilReference);
    NO(vkCmdBindVertexBuffers); NO(vkCmdBindIndexBuffer); NO(vkCmdDraw); NO(vkCmdDrawIndexed); NO(vkCmdBindDescriptorSets); NO(vkCmdPushDescriptorSetKHR); NO(vkCmdPushConstants); NO(vkCmdBeginRendering); NO(vkCmdEndRendering);
    NO(vkCmdPipelineBarrier); NO(vkCmdCopyBuffer); NO(vkCmdUpdateBuffer); NO(vkCmdWriteTimestamp); NO(vkCmdResetQueryPool); NO(vkUpdateDescriptorSets);
}
static uint32_t rnd(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static void fill(tex_t *t, uint32_t seed) { uint32_t s = seed; for (size_t i = 0; i + 4 <= t->L.size; i += 4) { uint32_t v = rnd(&s); memcpy(t->mem + i, &v, 4); } mtl_tex_cpu_written(t); }

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: gr_frames <work folder> <frames> <scenario> [draws]\n"); return 2; }
    int nf = atoi(argv[2]), nd = argc > 4 ? atoi(argv[4]) : 200, hash = !(getenv("GR_FRAMES_HASH") && !strcmp(getenv("GR_FRAMES_HASH"), "0")); const char *sc = argv[3];
    char exe[1024], in[1100], dir[1100]; ssize_t el = readlink("/proc/self/exe", exe, sizeof exe - 1); if (el <= 0) return 2; exe[el] = 0; *strrchr(exe, '/') = 0;
    snprintf(in, sizeof in, "%s/synth", exe); snprintf(dir, sizeof dir, "%s/frames-shaders", argv[1]); mkdir(argv[1], 0755); setenv("DM_PROGRAM_ID", DM_GAME_ID, 1); if (!shaders(in, dir)) return 2;
    g_pm = mmap((void *)(uintptr_t)POOL_ADDR, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0); g_heap = mmap((void *)(uintptr_t)HEAP_ADDR, 1 << 18, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g_pm != (void *)(uintptr_t)POOL_ADDR || g_heap != (void *)(uintptr_t)HEAP_ADDR) { SLOG("cannot map the test memory (errno %d)", errno); return 2; }
    g_pool = halloc(sizeof *g_pool); g_pool->magic = MAGIC('P', 'O', 'O', 'L'); g_pool->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED; g_pool->mem = g_pm; g_pool->size = POOL_SIZE;
    mtl_set_depth_zero(1); mtl_set_origin_lower_left(0); mtl_pool_add(g_pm, POOL_SIZE); nvn_dirty_add_range(g_pm, POOL_SIZE);
    const uint64_t P = POOL_ADDR, VB = P + 0xC00000, IB = P + 0xC80000, CB = P + 0xD00000, UBF = P + 0xD10000, OBJ = P + 0xE00000, RING = P + 0x1200000, BACK = P + 0x1400000, TXL = P + 0x1C00000;   // (OBJ, RING: two frames' halves)
    float fq[] = { -1, -1, 0.5f, 1, 1, 1, 0, 0,  1, -1, 0.5f, 1, 1, 1, 1, 0,  1, 1, 0.5f, 1, 1, 1, 1, 1,  -1, 1, 0.5f, 1, 1, 1, 0, 1 }; memcpy((void *)(uintptr_t)VB, fq, sizeof fq);
    uint16_t qi[] = { 0, 1, 2, 0, 2, 3 }; memcpy((void *)(uintptr_t)IB, qi, sizeof qi);
    float fu[12] = { -0.4f, -0.5f, -1, 0, 1, 0.95f, 0.8f, 1, 0.25f, 0.25f, 0.3f, 1 }; memcpy((void *)(uintptr_t)UBF, fu, sizeof fu);
    for (int i = 0; i < 64 * 64; i++) { uint32_t v = 0xff000000u | (uint32_t)i * 2654435761u >> 8; memcpy((void *)(uintptr_t)(TXL + 4 * (uint64_t)i), &v, 4); }
    tex_t *W = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *D = mk_tex(NVN_FORMAT_DEPTH32F, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *M = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, WW, WH, 1, 1), *K[2], *Q[2], *T[NTEXS];
    for (int i = 0; i < 2; i++) { K[i] = mk_tex(NVN_FORMAT_R11G11B10F, NVN_TEXTURE_TARGET_CUBEMAP, CUBE, CUBE, 6, CLV); Q[i] = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_CUBEMAP, CUBE, CUBE, 6, CLV); fill(Q[i], 77u + (uint32_t)i); mtl_reg_tex(1 + i, Q[i], NULL); }
    for (int i = 0; i < NTEXS; i++) { T[i] = mk_tex(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 32, 32, 1, 1); fill(T[i], 1000u + (uint32_t)i); mtl_reg_tex(8 + i, T[i], NULL); }
    mtl_set_tex_pool_n(128);
    samp_par lin = { NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, NVN_MAG_FILTER_LINEAR, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_EDGE, 0, 0, 0, 0, 1000, 0, 1, { 0 } }, nea = lin; nea.minf = NVN_MIN_FILTER_NEAREST; nea.magf = NVN_MAG_FILTER_NEAREST;
    mtl_reg_samp(1, &lin); mtl_reg_samp(2, &nea);
    prog_t *flat = mk_prog(0, 3), *lit = mk_prog(1, 2), *cb = mk_prog(0, 4);
    static const int f2[2] = { NVN_FORMAT_RGB32F, NVN_FORMAT_RGB32F }, o2[2] = { 0, 12 }, f3[3] = { NVN_FORMAT_RGB32F, NVN_FORMAT_RGB32F, NVN_FORMAT_RG32F }, o3[3] = { 0, 12, 24 };
    struct timespec t0, t1; double rec = 0;
    for (int f = 0; f < nf; f++) {
        uint64_t ring = RING + (uint64_t)(f & 1) * 0x40000, obj = OBJ + (uint64_t)(f & 1) * 0x200000; int ev = f % 7 == 5;   // (ev: the odd thing happens)
        float w = !strcmp(sc, "move") ? 0.3f + 0.001f * (float)f : !strcmp(sc, "step") ? 0.3f + 0.05f * (float)(f / 5) : 0.3f;
        if (f && ev && !strcmp(sc, "source")) { mtl_finish(); fill(Q[1], 500u + (uint32_t)f); }
        if (ev && !strcmp(sc, "sampler")) { mtl_finish(); samp_par p = f % 2 ? nea : lin; mtl_reg_samp(1, &p); }
        if (f == 8 && getenv("GR_FRAMES_NULL")) null_driver();   // (pipelines and uploads made)
        begin(f); blend(0); depth(0); prog(cb); layout(2, f2, o2, 32); vbuf(VB, sizeof fq);
        for (int c = 0; c < 2; c++) for (int lv = 0; lv < CLV; lv++) for (int face = 0; face < 6; face++) {
            static const float B[6][3][3] = { { {0,0,-1}, {0,-1,0}, {1,0,0} }, { {0,0,1}, {0,-1,0}, {-1,0,0} }, { {1,0,0}, {0,0,1}, {0,1,0} }, { {1,0,0}, {0,0,-1}, {0,-1,0} }, { {1,0,0}, {0,-1,0}, {0,0,1} }, { {-1,0,0}, {0,-1,0}, {0,0,-1} } };
            float u[36]; memset(u, 0, sizeof u); u[0] = (float)(CUBE >> lv); u[2] = (float)lv; u[3] = c ? 1 - w : w; if (ev && !strcmp(sc, "weight1") && c == 1 && lv == 2 && face == 3) u[3] += 0.25f;
            for (int k = 0; k < 3; k++) for (int j = 0; j < 3; j++) u[4 + 4 * k + j] = B[face][k][j]; u[19] = 1; for (int k = 0; k < 4; k++) u[20 + 4 * k + k] = 1.25f;
            uint64_t s = ring + (uint64_t)((c * CLV + lv) * 6 + face) * 256; memcpy((void *)(uintptr_t)s, u, 144);
            { uint64_t r[3] = { s, CB, 144 }; cmd(OP_COPY_B2B, r, sizeof r); }
            { int32_t b = 1; cmd(OP_BARRIER, &b, 4); }
            if (ev && !strcmp(sc, "bufwrite") && c == 0 && lv == 1) { struct { uint64_t d, n; float v[4]; } up = { CB, 16, { (float)(CUBE >> lv), 0, 3, 0.9f } }; cmd(OP_UPDATE_UB, &up, sizeof up); }
            if (ev && !strcmp(sc, "clear") && c == 0 && lv == 0 && face == 2) { rt(K[0], 1, 4, NULL); vp(CUBE / 2, CUBE / 2); clear(1, 0, 0.5f); }
            rt(K[c], lv, face, NULL); vp(CUBE >> lv, CUBE >> lv); ubo(1, 0, CB, 144); texh(0, 1, 1); texh(1, 2, 1); didx(6, IB); }
        if (ev && !strcmp(sc, "clear")) { rt(K[1], 0, 1, NULL); vp(CUBE, CUBE); clear(0, 1, 0); }
        if (ev && !strcmp(sc, "over")) { rt(K[0], 2, 5, NULL); vp(CUBE / 8, CUBE / 8); prog(flat); didx(6, IB); }
        if (ev && !strcmp(sc, "copyin")) copy_tb(OP_COPY_B2T, K[1], 1, 2, 1, TXL, 64, 64);
        prog(lit); layout(3, f3, o3, 32); ubo(1, 1, UBF, 256); depth(1);
        for (int i = 0, p = -1; i < nd; i++) {   // the scene
            if (i * NPASS / nd != p) { p = i * NPASS / nd; rt(p % 5 == 4 ? M : W, -1, 0, D); vp(WW, WH); if (p == 0 || p == 4) clear(0.1f, 0.2f, 0.3f); if (!p) { p_clear_ds c = { 1, 1, 0, 0xff }; cmd(OP_CLEAR_DS, &c, sizeof c); } }
            struct { float mvp[16], model[16], tint[4]; } v; memset(&v, 0, sizeof v); uint32_t s = (uint32_t)i * 7919u + 3; float x = (float)(rnd(&s) % 1000) / 500 - 1, y = (float)(rnd(&s) % 1000) / 500 - 1; float k = 0.05f;
            v.mvp[0] = v.mvp[5] = k; v.mvp[10] = 1; v.mvp[15] = 1; v.mvp[12] = x + 0.001f * (float)(f % 100); v.mvp[13] = y; v.model[0] = v.model[5] = v.model[10] = v.model[15] = 1; v.tint[0] = v.tint[1] = v.tint[2] = v.tint[3] = 1;
            uint64_t o = obj + (uint64_t)i * 256; memcpy((void *)(uintptr_t)o, &v, sizeof v); ubo(0, 1, o, 256); texh(0, 8 + (i * 5 / 3) % NTEXS, 1 + (i / 40) % 2);
            if (i % 30 == 0) blend(i / 30 % 2); if (i % 11 == 0) depth(i / 11 % 3 != 0); if (i % 7 == 0) vbuf(VB, sizeof fq); didx(6, IB); }
        if (hash) { uint64_t o = BACK; for (int c = 0; c < 2; c++) for (int lv = 0; lv < CLV; lv++) { copy_tb(OP_COPY_T2B, K[c], lv, 0, 6, o, CUBE >> lv, CUBE >> lv); o += (uint64_t)(CUBE >> lv) * (CUBE >> lv) * 24; } copy_tb(OP_COPY_T2B, W, 0, 0, 1, o, WW, WH); }
        clock_gettime(CLOCK_MONOTONIC, &t0); submit(); clock_gettime(CLOCK_MONOTONIC, &t1); if (f >= nf / 4) rec += (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        { static double acc, ref; static int k; acc += (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;   // (every 500 frames: beside a fixed piece of work, so a PC that slows down is not taken for a renderer that does)
          static uint8_t a[4096], b[4096]; clock_gettime(CLOCK_MONOTONIC, &t0); uint64_t h = 1; for (int q = 0; q < 40; q++) { memcpy(a, b, sizeof a); b[q] ^= (uint8_t)h; h = fnv(h, a, 512); } static volatile uint64_t sink; sink = h; (void)sink;
          clock_gettime(CLOCK_MONOTONIC, &t1); ref += (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
          if (!hash && ++k == 500) { long pg = 0, rs = 0; FILE *sm = fopen("/proc/self/statm", "r"); if (sm) { if (fscanf(sm, "%ld %ld", &pg, &rs) != 2) rs = 0; fclose(sm); }
              SLOG("frames to %d: %.3f ms each, %.1f times the reference work; %ld MB resident", f + 1, acc / k, acc / ref, rs / 256); acc = ref = 0; k = 0; } }
        int crop[4] = { 0, 0, WW, WH }; mtl_present(W, 0, crop); mtl_finish();
        if (hash) { uint64_t n = 0; for (int lv = 0; lv < CLV; lv++) n += (uint64_t)(CUBE >> lv) * (CUBE >> lv) * 48; printf("%d %016llx %016llx\n", f, (unsigned long long)fnv(14695981039346656037ull, (void *)(uintptr_t)BACK, n), (unsigned long long)fnv(14695981039346656037ull, (void *)(uintptr_t)(BACK + n), WW * WH * 4)); }
    }
    SLOG("%s: %d frames, %d scene draws: %.3f ms a frame in gr and its commit (after the first quarter)", sc, nf, nd, rec / (nf - nf / 4)); return 0;
}
