// Native renderer: the game's shaders (its own, compiled ahead of time to SPIR-V: shaders.pak, or <DM_SPV_DIR>/b-<chain>/<key>.spv + .vkr), programs and pipelines
#ifdef __linux__
#include <sys/prctl.h>
#endif
#ifdef __ANDROID__
#include <sys/system_properties.h>   // (ro.build.fingerprint: the pipeline cache's own header)
#endif
#ifndef PROP_VALUE_MAX
#define PROP_VALUE_MAX 92
#endif
#include <stdatomic.h>
#include "nr_badpipe.h"
#include "nr.h"
#include "../../host/cpu_roles.h"   // (thread roles by the phone's cores)
#include "dmsh_chain.h"
#include "vk_quirks.h"   // (Q_PIPE_KEEP: nr_pso_evict)
#include "vk_driver_open.h"   // (vkdrv_mark: the crash markers per driver kind)
#include <stdatomic.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

int prog_key(const prog_t *p, unsigned stage, uint8_t key[8]);   // hle_nvn.c (the PC player: golden_play.c): a program stage's shader key

// ---------- Where the SPIR-V comes from ----------
static const uint8_t *g_pak; static size_t g_pak_n; static uint32_t g_pak_count, g_pak_ver;
static pthread_once_t g_pak_once = PTHREAD_ONCE_INIT;
static void pak_open(void) {
    const char *path = getenv("DM_SPV_PAK"); if (!path) return;
    int fd = open(path, O_RDONLY); struct stat st; if (fd < 0 || fstat(fd, &st)) { NLOG("[RED] shader pack %s cannot be opened", path); if (fd >= 0) close(fd); return; }
    void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
    if (m == MAP_FAILED || st.st_size < 28 || memcmp(m, "NXSP", 4)) { NLOG("[RED] shader pack %s is not one", path); return; }
    char chain[17] = {0}; memcpy(chain, (const uint8_t *)m + 12, 16);
    if (strcmp(chain, DMSH_CHAIN)) { NLOG("[RED] shader pack %s has chain %s, this renderer expects %s", path, chain, DMSH_CHAIN); munmap(m, (size_t)st.st_size); return; }
    uint32_t ver, count; memcpy(&ver, (const uint8_t *)m + 4, 4); memcpy(&count, (const uint8_t *)m + 8, 4);
    size_t es = ver >= 3 ? 44 : 32;
    if (ver < 1 || ver > 4 || count > ((size_t)st.st_size - 28) / es) { NLOG("[RED] shader pack %s: version %u, index unreadable", path, ver); munmap(m, (size_t)st.st_size); return; }
    g_pak = m; g_pak_n = (size_t)st.st_size; g_pak_ver = ver; g_pak_count = count;
    NLOG("shader pack %s: %u shaders", path, count);
}
static void *blob(const uint8_t *p, size_t n, size_t *out) {
    if (g_pak_ver != 2 && g_pak_ver != 4) { void *b = malloc(n ? n : 1); memcpy(b, p, n); *out = n; return b; }
    if (n < 4) return NULL;
    uint32_t raw; memcpy(&raw, p, 4); uLongf dl = raw; void *b = malloc(raw ? raw : 1);
    if (uncompress(b, &dl, p + 4, (uLong)(n - 4)) != Z_OK || dl != raw) { free(b); return NULL; }
    *out = raw; return b;
}
static int pak_get(const uint8_t key[8], uint32_t **spv, size_t *ns, char **vkr, size_t *nr) {
    pthread_once(&g_pak_once, pak_open); if (!g_pak) return 0;
    size_t es = g_pak_ver >= 3 ? 44 : 32; uint32_t lo = 0, hi = g_pak_count;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; const uint8_t *e = g_pak + 28 + es * (size_t)m; int c = memcmp(e, key, 8);
        if (!c) { uint64_t so, ro; uint32_t sl, rl; memcpy(&so, e + 8, 8); memcpy(&sl, e + 16, 4); memcpy(&ro, e + 20, 8); memcpy(&rl, e + 28, 4);
                  if (so > g_pak_n || sl > g_pak_n - so || ro > g_pak_n || rl > g_pak_n - ro) return 0;
                  *spv = blob(g_pak + so, sl, ns); *vkr = blob(g_pak + ro, rl, nr);
                  if (!*spv || !*vkr) { free(*spv); free(*vkr); return 0; }
                  return 1; }
        if (c < 0) lo = m + 1; else hi = m; }
    return 0;
}
static void *file_read(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc(l > 0 ? (size_t)l : 1); if (l > 0 && fread(b, 1, (size_t)l, f) != (size_t)l) { free(b); fclose(f); return NULL; }
    fclose(f); *n = (size_t)(l > 0 ? l : 0); return b;
}
// a vertex shader's GL-depth variant (the translator's <key>.gl.spv): packs of version 3 and 4 hold it after the reflection ({gl_off, gl_len} at bytes 32-43 of the entry)
static uint32_t *spv_get_gl(const uint8_t key[8], const char *hex, size_t *n) {
    pthread_once(&g_pak_once, pak_open); *n = 0;
    if (g_pak) { if (g_pak_ver < 3) return NULL;
        uint32_t lo = 0, hi = g_pak_count;
        while (lo < hi) { uint32_t m = (lo + hi) / 2; const uint8_t *e = g_pak + 28 + 44 * (size_t)m; int c = memcmp(e, key, 8);
            if (!c) { uint64_t go; uint32_t gl; memcpy(&go, e + 32, 8); memcpy(&gl, e + 40, 4);
                      if (!gl || go > g_pak_n || gl > g_pak_n - go) return NULL;
                      return blob(g_pak + go, gl, n); }
            if (c < 0) lo = m + 1; else hi = m; }
        return NULL; }
    const char *d = getenv("DM_SPV_DIR"); char p[1200];
    snprintf(p, sizeof p, "%s/b-%s/%s.gl.spv", d ? d : ".", DMSH_CHAIN, hex); return file_read(p, n);
}
static int spv_get_(const uint8_t key[8], const char *hex, uint32_t **spv, size_t *ns, char **vkr, size_t *nr) {
    if (pak_get(key, spv, ns, vkr, nr)) return 1;
    const char *d = getenv("DM_SPV_DIR"); char p[1200];
    snprintf(p, sizeof p, "%s/b-%s/%s.spv", d ? d : ".", DMSH_CHAIN, hex); *spv = file_read(p, ns);
    snprintf(p, sizeof p, "%s/b-%s/%s.vkr", d ? d : ".", DMSH_CHAIN, hex); *vkr = file_read(p, nr);
    if (*spv && *vkr) return 1;
    free(*spv); free(*vkr); return 0;
}
// Lighter versions of the heaviest shaders, DM_NR_LIGHT_SHADERS=1 (quality_tier.h: mid and low tiers): patches to the game's own SPIR-V as it is loaded, nothing
//   of the game's in the repo. nr_spv_pcf.h: any filter summed as an Fma chain of 8+ equal-weight taps, half its taps (found, no table); nr_spv_light.h: the filters
//   written as separate compares, by shader (Legends: Arceus). DM_SPV_MOBILE=<folder>: <folder>/<key>.spv in place of the translated SPIR-V, for trying one out
#include "nr_spv_light.h"
#include "nr_spv_pcf.h"
#include "nr_spv_alpha.h"
#include "nr_spv_rim.h"
static int light_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_LIGHT_SHADERS"); v = e && *e == '1'; } return v; }
static int spv_get_l(const uint8_t key[8], const char *hex, uint32_t **spv, size_t *ns, char **vkr, size_t *nr) {
    if (!spv_get_(key, hex, spv, ns, vkr, nr)) return 0;
    const char *d = getenv("DM_SPV_MOBILE");
    if (d && *d) { char p[1200]; snprintf(p, sizeof p, "%s/%s.spv", d, hex); size_t mn = 0; uint32_t *m = file_read(p, &mn);
        if (m && mn >= 20 && m[0] == 0x07230203u) { free(*spv); *spv = m; *ns = mn; NLOG("shader %s: the version in %s", hex, p); return 1; }
        free(m); }
    if (!light_on()) return 1;
    const spv_light *l = spv_light_find(hex, DMSH_CHAIN); const char *why;
    if (l) { if (spv_light_apply(*spv, *ns / 4, l, &why)) NLOG("shader %s: lighter (%s)", hex, l->what);
             else NLOG("[RED] shader %s: its lighter version does not fit this shader (%s): the game's own", hex, why); }
    else { int k = spv_pcf_apply(*spv, *ns / 4); static int nlog; if (k && nlog++ < 8) NLOG("shader %s: its shadow filter takes %d fewer samples (lighter shaders)", hex, k); }
    return 1;
}
static int spv_get(const uint8_t key[8], const char *hex, uint32_t **spv, size_t *ns, char **vkr, size_t *nr) {
    if (!spv_get_l(key, hex, spv, ns, vkr, nr)) return 0;
    // Legends: Arceus: no coloured patches on ground and rocks in the shade (nr_spv_rim.h; after the lighter versions, which go by word offsets)
    static int rim = -1; if (rim < 0) { const char *e = getenv("DM_ARC_RIM"); rim = !(e && *e == '0'); }
    if (rim && spv_rim_is(hex)) { size_t nw; uint32_t *c = spv_rim(*spv, *ns / 4, &nw);
        if (c) { free(*spv); *spv = c; *ns = nw * 4; NLOG("shader %s: ground and rocks have their sharp outline in the sun only (DM_ARC_RIM=0: the game's)", hex); }
        else NLOG("[RED] shader %s: the outline's reads are not as expected: the game's own", hex); }
    return 1;
}

// ---------- Shaders ----------
static uint32_t stage_shift(int st) { return st == 1 ? 64 : st == 2 ? 128 : st == 3 ? 192 : st == 4 ? 256 : 0; }   // each stage's bindings in its own range of the one set
static pthread_mutex_t g_shmu = PTHREAD_MUTEX_INITIALIZER;
typedef struct shent { uint8_t key[8]; nr_shader *s; struct shent *next; } shent;
static shent *g_sh[1024];
static VkBuffer g_cbank; static uint8_t *g_cbank_map; static VkDeviceSize g_cbank_used, g_cbank_size;
static void c1_store(nr_shader *s, const uint8_t *c1, uint32_t n) {   // the translator's compiler constants (c1): a small uniform block per shader
    VkDeviceSize need = (n + 255) & ~255u; if (!need) need = 256;
    if (!g_cbank || g_cbank_used + need > g_cbank_size) { void *m; g_cbank_size = 4u << 20;
        g_cbank = nr_buf_make(g_cbank_size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, NULL);
        g_cbank_map = m; g_cbank_used = 0; memset(m, 0, g_cbank_size); }
    memcpy(g_cbank_map + g_cbank_used, c1, n); s->c1buf = g_cbank; s->c1off = g_cbank_used; s->c1len = n ? (n + 15) & ~15u : 16; g_cbank_used += need;
}
// A fragment shader's gl_Layer as a flat varying (nvn_spv.c spv_layer_varying, as the older engine): in SPIR-V that input needs the Geometry capability, and
//   Mali-G57 under PanVK failed every pipeline with it (Legends: Z-A's colour-grading table, a black picture, 12-07 report). On Arm GPUs and GPUs without
//   geometry shaders, at the last location both stages' limits allow; vertex shaders that write gl_Layer write the same value there. DM_VK_LAYER_VARYING=1 / 0
static int layer_loc(void) {
    static int v = -2; if (v != -2) return v;
    const char *e = getenv("DM_VK_LAYER_VARYING"); int on = e && *e ? *e != '0' : (N.props.vendorID == 0x13B5 || !N.geom);
    uint32_t lim = N.props.limits.maxVertexOutputComponents < N.props.limits.maxFragmentInputComponents ? N.props.limits.maxVertexOutputComponents : N.props.limits.maxFragmentInputComponents;
    lim /= 4; if (lim > 32) lim = 32;
    v = on && lim >= 2 ? (int)lim - 1 : -1;
    if (v >= 0) NLOG("gl_Layer in fragment shaders: passed as a flat varying at location %d (DM_VK_LAYER_VARYING=0: the built-in)", v);
    return v;
}
uint32_t g_nr_lsplit;
int nr_layer_cap(void) {
    static int v = -1; if (v >= 0) return v;
    const char *e = getenv("DM_VK_LAYER_CAP"); int c = e && *e ? atoi(e) : nr_arm_own_driver() ? 8 : 0; if (c < 0) c = 0;
    if (c && layer_loc() < 0) { NLOG("[RED] layered passes: DM_VK_LAYER_CAP needs gl_Layer as a varying (DM_VK_LAYER_VARYING=0 is set): drawn in one"); c = 0; }
    if (c) NLOG("layered passes: a draw that picks its layer is drawn %d layers at a time (Arm's own driver drops the layers past 8; DM_VK_LAYER_CAP=0: in one draw)", c);
    v = c; return v;
}
// (1: the layer went as a varying; then, with nr_layer_cap, the layer store less the group's first: spv_layer_bias, the fragment stage reading the varying unshifted)
static int layer_varying(uint32_t **code, size_t *ns, const char *hex) {
    int loc = layer_loc(); if (loc < 0) return 0;
    uint64_t im, om; spv_io_masks(*code, *ns / 4, &im, &om); size_t nw;
    uint32_t *c2 = spv_layer_varying(*code, *ns / 4, (uint32_t)loc, &nw); if (!c2) return 0;
    if (((im | om) >> loc) & 1) { free(c2); NRED_ONCE(247, "shader %s: gl_Layer left as the built-in: the shader uses location %d itself", hex, loc); return 0; }
    free(*code); *code = c2; *ns = nw * 4;
    if (nr_layer_cap() && (c2 = spv_layer_bias(*code, *ns / 4, SPV_LAYER_BIAS_SPEC_ID, (uint32_t)nr_layer_cap(), &nw))) { free(*code); *code = c2; *ns = nw * 4; return 2; }
    return 1;
}
static void patch(uint32_t **code, size_t *ns, uint32_t *(*f)(const uint32_t *, size_t, size_t *)) {
    size_t nw; uint32_t *c2 = f(*code, *ns / 4, &nw); if (c2) { free(*code); *code = c2; *ns = nw * 4; }
}
// The storage buffers a shader writes, from its SPIR-V: an OpStore or atomic whose pointer comes (through access chains / copies) from the buffer's variable. The
// reflection's rw flag (.vkr "b" lines) said read-only for buffers Arceus's compute shader bc6e3004cd3db956 writes (its vertex data for the next draw), and a
// read-only buffer at a misaligned offset is bound as a snapshot, so the writes were lost on GPUs wanting 64 / 256-byte alignment (stock Adreno, Mali)
static void spv_written(const uint32_t *code, size_t words, uint8_t wb[256]) {
    memset(wb, 0, 256); if (words < 5 || code[0] != 0x07230203) return;
    uint32_t bound = code[3]; if (!bound || bound > (1u << 22)) return;
    uint32_t *root = calloc(bound, 4), *bind = calloc(bound, 4); uint8_t *isvar = calloc(bound, 1); if (!root || !bind || !isvar) { free(root); free(bind); free(isvar); return; }
    for (size_t i = 5; i < words; ) { uint32_t op = code[i] & 0xffff, n = code[i] >> 16; if (!n || i + n > words) break;
        if (op == 71 && n >= 4 && code[i + 2] == 33 && code[i + 1] < bound) bind[code[i + 1]] = code[i + 3] + 1;   // OpDecorate Binding
        else if (op == 59 && n >= 4 && code[i + 2] < bound) isvar[code[i + 2]] = 1;   // OpVariable
        else if ((op == 65 || op == 66 || op == 67 || op == 70) && n >= 4 && code[i + 2] < bound && code[i + 3] < bound) { uint32_t b = code[i + 3]; root[code[i + 2]] = isvar[b] ? b : root[b]; }   // access chains
        else if (op == 83 && n >= 4 && code[i + 2] < bound && code[i + 3] < bound) { uint32_t b = code[i + 3]; root[code[i + 2]] = isvar[b] ? b : root[b]; }   // OpCopyObject
        i += n; }
    for (size_t i = 5; i < words; ) { uint32_t op = code[i] & 0xffff, n = code[i] >> 16; if (!n || i + n > words) break;
        uint32_t ptr = 0;
        if (op == 62 && n >= 3) ptr = code[i + 1];   // OpStore
        else if (op == 228 && n >= 5) ptr = code[i + 1];   // OpAtomicStore
        else if (((op >= 229 && op <= 242) || op == 6035 || op == 5614 || op == 5615) && n >= 4) ptr = code[i + 3];   // read-modify-write atomics (float add / min / max too)
        if (ptr && ptr < bound) { uint32_t v = isvar[ptr] ? ptr : root[ptr]; if (v && v < bound && bind[v] && bind[v] <= 256) wb[bind[v] - 1] = 1; }
        i += n; }
    free(root); free(bind); free(isvar);
}
// The Switch's float rules written into every shader, on every GPU (DM_NR_SPV_NORM: a mask of the steps below, default NORM_ALL; 0 none).
// The shaders are Maxwell machine code translated to SPIR-V, and they count on Maxwell's answers where SPIR-V leaves the result to the driver: min / max / saturate
// that drop NaN, log2 (0) = -inf and exp2 of it 0, registers read before written as 0, textureQueryLod clamped to the levels there are. Mesa's compilers and Adreno's
// happen to give those answers; Arm's and Samsung's own drivers do not, and the old engine fixed it there by vendor (vk_quirks.h Q_FLOAT_CONTROLS, Q_NAN_MINMAX,
// Q_EXACT_MATH, Q_INIT_LOCALS, Q_CLAMP_ZERO: the Mali white scene, #47 #110 #111 #128). The native renderer had none of it. Here the answers are written into the SPIR-V
// itself for every driver, so every GPU runs the same defined maths and no rule asks which driver it is:
//   NORM_FCTL     the module asks for SignedZeroInfNanPreserve (where the device has it), so a driver may not assume no value is NaN or infinite and fold the rules away
//   NORM_NANMM    FMin / FMax / FClamp → NMin / NMax / NClamp (the NaN rule by definition; same length)
//   NORM_CLAMP0   a clamp's constant zero hidden from the compiler (Arm erratum 3779215 compiles it away; elsewhere one load, the same answer)
//   NORM_NANSEL   the NaN rule also written out as isnan + select after each min / max / clamp (Arm's driver ignored the N forms, #111): only with NORM_FCTL in effect
//   NORM_EXACT    log2 / exp2 / inversesqrt / sqrt / float→int at their edge cases as Maxwell gives them (scalar ops, as the translator writes them)
//   NORM_INITLOC  the translator's registers (Function variables) start at zero
//   NORM_QLOD     textureQueryLod's level clamped to the texture's levels
//   NORM_FMZ      (off by default: a multiply by 0 gives 0 even for inf / NaN, on every multiply; the shader no longer says which ones Maxwell marked)
// Cost: selects and compares, a few % more instructions in the shaders that have such ops; on the Adreno 830 shader arithmetic cuts of 40 % moved nothing (11-25).
enum { NORM_FCTL = 1, NORM_NANMM = 2, NORM_CLAMP0 = 4, NORM_NANSEL = 8, NORM_EXACT = 16, NORM_INITLOC = 32, NORM_QLOD = 64, NORM_FMZ = 128, NORM_ALL = 127 };
// Float controls proven by the driver before every shader asks for them (the older engine's self-test, nvn_vk.c mtl_init): an empty compute shader patched by
//   spv_float_controls must make a pipeline. A marker file beside the pipeline cache is written before and removed after, so a driver that crashed building it
//   is not asked again at the next start (DM_NR_FCTL_RETRY=1 tries again). Decided by what the driver does, not by its name
static int fctl_proven(void) {
    if (!N.fctl) return 0;
    char mk[1200] = ""; const char *pc = getenv("DM_VK_PCACHE"); const char *sl = pc ? strrchr(pc, '/') : NULL;
    { char b[64]; if (sl) snprintf(mk, sizeof mk, "%.*s/%s.mark", (int)(sl - pc), pc, vkdrv_mark(b, sizeof b, "nr_float_controls")); }   // (one per driver kind: vk_driver_open.h)
    FILE *f = *mk ? fopen(mk, "r") : NULL;
    if (f) { fclose(f); if (!getenv("DM_NR_FCTL_RETRY")) { NLOG("[RED] float controls: the driver crashed on their test shader at an earlier start: not asked for (DM_NR_FCTL_RETRY=1 tries again)"); return 0; } }
    f = *mk ? fopen(mk, "w") : NULL; if (f) { fputs("building the float-controls test shader; if this file is still here the driver crashed doing so\n", f); fclose(f); }
    static const uint32_t tiny[] = { 0x07230203, 0x00010300, 0, 5, 0, 2u << 16 | 17, 1, 3u << 16 | 14, 0, 1, 5u << 16 | 15, 5, 1, 0x6e69616d, 0, 6u << 16 | 16, 1, 17, 1, 1, 1,
                                     2u << 16 | 19, 2, 3u << 16 | 33, 3, 2, 5u << 16 | 54, 2, 1, 0, 3, 2u << 16 | 248, 4, 1u << 16 | 253, 1u << 16 | 56 };   // (main(): local size 1, returns)
    size_t nw; uint32_t *c = spv_float_controls(tiny, sizeof tiny / 4, &nw); VkShaderModule m = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkPipeline pp = VK_NULL_HANDLE; VkResult r = VK_ERROR_UNKNOWN;
    VkShaderModuleCreateInfo mci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = c };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    if (c && !nrv.vkCreateShaderModule(N.dev, &mci, NULL, &m) && !nrv.vkCreatePipelineLayout(N.dev, &pli, NULL, &pl)) {
        VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" } };
        r = nrv.vkCreateComputePipelines(N.dev, VK_NULL_HANDLE, 1, &ci, NULL, &pp); }
    if (pp) nrv.vkDestroyPipeline(N.dev, pp, NULL); if (pl) nrv.vkDestroyPipelineLayout(N.dev, pl, NULL); if (m) nrv.vkDestroyShaderModule(N.dev, m, NULL); free(c);
    if (*mk) remove(mk);
    if (r != VK_SUCCESS) { NLOG("[RED] float controls: the driver refused a test shader asking for them (%d): not this start", (int)r); return 0; }
    return 1;
}
static unsigned norm_mask(void) {
    static int v = -1;
    if (__atomic_load_n(&v, __ATOMIC_ACQUIRE) < 0) { const char *e = getenv("DM_NR_SPV_NORM"); int m = e && *e ? (int)strtol(e, NULL, 0) : NORM_ALL;
        // DM_VK_FLOAT_CONTROLS=0 (the older engine's switch; safe_start.h level 5 after starts that crashed in the driver, or the player's): none asked for
        { const char *fe = getenv("DM_VK_FLOAT_CONTROLS"); if (fe && *fe && !atoi(fe) && N.fctl) { N.fctl = 0; NLOG("float controls: not asked for (DM_VK_FLOAT_CONTROLS=0%s)", getenv("DM_SAFE_START_LEVEL") ? ", a safe start" : ""); } }
        if ((m & (NORM_FCTL | NORM_NANSEL)) && !fctl_proven()) { N.fctl = 0; }
        if (!N.fctl) m &= ~(NORM_FCTL | NORM_NANSEL);   // (without float controls a driver may drop the isnan selects: no point adding them)
        NLOG("shaders: the Switch's float rules written in (mask %#x%s)", m, N.fctl ? "" : "; no float controls on this GPU: the NaN selects left out");
        __atomic_store_n(&v, m, __ATOMIC_RELEASE); }
    return (unsigned)v;
}
static unsigned g_norm_n; static unsigned long long g_norm_w0, g_norm_w1;   // (under g_shload: loads are serialised)
static void spv_norm(uint32_t **code, size_t *ns, const char *hex) {
    unsigned m = norm_mask(); if (!m) return;
    { static unsigned seq; const char *r = getenv("DM_NR_SPV_NORM_RANGE"); unsigned a = 0, b = 0; seq++;   // (a test: only the a-th to b-th modules rewritten, to find one shader)
      if (r && sscanf(r, "%u-%u", &a, &b) == 2 && (seq < a || seq > b)) return;
      if (r && getenv("DM_NR_SPV_NORM_LOG") && seq >= a && seq <= b) NLOG("spv_norm #%u: %s", seq, hex); }
    size_t w0 = *ns / 4, nw; uint32_t *c2;
#define STEP(bit, call) if ((m & (bit)) && (c2 = (call))) { free(*code); *code = c2; *ns = nw * 4; }
    STEP(NORM_FCTL, spv_float_controls(*code, *ns / 4, &nw))
    STEP(NORM_NANMM, spv_nan_minmax(*code, *ns / 4, &nw))      // (before spv_clamp_zero, which knows both forms)
    STEP(NORM_CLAMP0, spv_clamp_zero(*code, *ns / 4, &nw))
    STEP(NORM_NANSEL, spv_nan_select(*code, *ns / 4, &nw))     // (after spv_clamp_zero: its zero is the operand selected)
    STEP(NORM_FMZ, spv_fmz(*code, *ns / 4, &nw))
    STEP(NORM_EXACT, spv_exact_math(*code, *ns / 4, &nw, EXACT_ALL))
    STEP(NORM_INITLOC, spv_init_locals(*code, *ns / 4, &nw))
    STEP(NORM_QLOD, spv_query_lod(*code, *ns / 4, &nw))
#undef STEP
    unsigned n = ++g_norm_n; g_norm_w0 += w0; g_norm_w1 += *ns / 4;
    if (n == 64 || n == 1024 || n == 8192) NLOG("shaders: %u written with the Switch's float rules, %.1f %% more words", n, 100.0 * ((double)g_norm_w1 - (double)g_norm_w0) / (double)g_norm_w0);
}
static void spv_dump(const uint32_t *code, size_t ns) {   // DM_NR_SPV_DUMP=<folder> (a test): every module as it goes to the driver, for spirv-val
    const char *d = getenv("DM_NR_SPV_DUMP"); if (!d || !*d) return;
    static unsigned k; char p[1200]; snprintf(p, sizeof p, "%s/%u.spv", d, ++k); FILE *f = fopen(p, "wb"); if (f) { fwrite(code, 1, ns, f); fclose(f); }
}
static int pcache_path(char *out, size_t n);
// The rewritten shaders kept on disk (DM_NR_NORM_CACHE=0: off): spv_norm's result depends only on the shader, the mask (this phone's float controls, its test
//   and DM_NR_SPV_NORM) and the rewrite code, so it is made once per phone: nr_norm_cache.bin beside the pipeline cache. A file made under another mask or
//   NR_NORM_VER is started again. Each entry carries the input's length and a hash of its words, so a shader whose SPIR-V changed (a new pack) is rewritten
//   again rather than taken from the file. Grows to NC_MAX at most; under g_shload like every load. Bump NR_NORM_VER when nvn_spv.c's output for these steps changes
#define NR_NORM_VER 1u
#define NC_MAX (192u << 20)
struct nc_ent { uint8_t key[8]; uint32_t gl, inh, inw, nw; long off; };
static struct nc_ent *g_nc; static size_t g_ncn, g_ncc; static uint32_t *g_nct; static size_t g_nctn;   // (entries; open-addressed index of entry + 1)
static FILE *g_ncf; static long g_nc_end; static int g_nc_st; static unsigned g_nc_hit, g_nc_miss;   // (st: 0 not opened, 1 on, -1 off)
static uint32_t nc_hash(const uint32_t *w, size_t n) { uint32_t h = 0x811c9dc5u ^ (uint32_t)n; for (size_t i = 0; i < n; i++) { h = (h ^ w[i]) * 0x9e3779b1u; h ^= h >> 15; } return h; }
static size_t nc_slot(const uint8_t key[8], uint32_t gl) { uint32_t k; memcpy(&k, key, 4); return (size_t)((k ^ gl * 0x85ebca6bu) * 0x9e3779b1u) & (g_nctn - 1); }
static void nc_index(size_t i) {
    if (g_ncn * 2 >= g_nctn) { size_t on = g_nctn; uint32_t *ot = g_nct; g_nctn = on ? on * 2 : 4096; g_nct = calloc(g_nctn, 4);
        for (size_t j = 0; j < on; j++) if (ot[j]) { size_t s = nc_slot(g_nc[ot[j] - 1].key, g_nc[ot[j] - 1].gl); while (g_nct[s]) s = (s + 1) & (g_nctn - 1); g_nct[s] = ot[j]; }
        free(ot); }
    size_t s = nc_slot(g_nc[i].key, g_nc[i].gl);
    while (g_nct[s]) { struct nc_ent *o = &g_nc[g_nct[s] - 1]; if (!memcmp(o->key, g_nc[i].key, 8) && o->gl == g_nc[i].gl) { g_nct[s] = (uint32_t)i + 1; return; } s = (s + 1) & (g_nctn - 1); }   // (a newer entry for the same shader wins)
    g_nct[s] = (uint32_t)i + 1;
}
static struct nc_ent *nc_add(void) { if (g_ncn == g_ncc) { g_ncc = g_ncc ? g_ncc * 2 : 1024; g_nc = realloc(g_nc, g_ncc * sizeof *g_nc); } return &g_nc[g_ncn++]; }
static void nc_open(unsigned mask) {
    g_nc_st = -1; const char *e = getenv("DM_NR_NORM_CACHE"); if ((e && !strcmp(e, "0")) || getenv("DM_NR_SPV_NORM_RANGE")) return;
    char p[1100]; if (!pcache_path(p, sizeof p)) return;
    char *sl = strrchr(p, '/'); size_t at = sl ? (size_t)(sl + 1 - p) : 0; snprintf(p + at, sizeof p - at, "nr_norm_cache.bin");
    uint32_t hd[4] = { 0x4d524f4e, NR_NORM_VER, mask, 0 }, fh[4];
    FILE *f = fopen(p, "r+b"); long end = 16;
    if (f && fread(fh, 4, 4, f) == 4 && !memcmp(fh, hd, 16)) {
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 16, SEEK_SET);
        for (;;) { uint32_t r[6]; if (fread(r, 4, 6, f) != 6) break; long body = end + 24;
            if (!r[5] || r[5] > (1u << 22) || body + (long)r[5] * 4 > len) break;
            struct nc_ent *x = nc_add(); memcpy(x->key, r, 8); x->gl = r[2]; x->inh = r[3]; x->inw = r[4]; x->nw = r[5]; x->off = body; nc_index(g_ncn - 1);
            end = body + (long)r[5] * 4; if (fseek(f, end, SEEK_SET)) break; }
        if (end < len && ftruncate(fileno(f), end)) {}   // (a record cut short by the app being killed: dropped)
    } else {
        if (f) { fclose(f); NLOG("shader rewrite cache %s is from another mask or version: started again", p); }
        f = fopen(p, "w+b"); if (!f || fwrite(hd, 4, 4, f) != 4) { if (f) fclose(f); NLOG("[RED] shader rewrite cache %s: cannot be written", p); return; } }
    g_ncf = f; g_nc_end = end; g_nc_st = 1;
    NLOG("shader rewrite cache: %zu shaders on disk (%.1f MB)", g_ncn, end / 1048576.0);
}
static int nc_get(const uint8_t key[8], uint32_t gl, uint32_t inh, uint32_t inw, uint32_t **code, size_t *ns) {
    if (!g_nctn) return 0;
    for (size_t s = nc_slot(key, gl); g_nct[s]; s = (s + 1) & (g_nctn - 1)) { struct nc_ent *x = &g_nc[g_nct[s] - 1];
        if (memcmp(x->key, key, 8) || x->gl != gl) continue;
        if (x->inh != inh || x->inw != inw) return 0;   // (the shader's SPIR-V changed: rewritten again, the new entry then wins)
        uint32_t *c = malloc((size_t)x->nw * 4);
        if (!c || fseek(g_ncf, x->off, SEEK_SET) || fread(c, 4, x->nw, g_ncf) != x->nw || c[0] != 0x07230203) { free(c); return 0; }
        free(*code); *code = c; *ns = (size_t)x->nw * 4; return 1; }
    return 0;
}
static void nc_put(const uint8_t key[8], uint32_t gl, uint32_t inh, uint32_t inw, const uint32_t *code, size_t nw) {
    if ((unsigned long)g_nc_end + 24 + nw * 4 > NC_MAX) return;
    uint32_t r[6]; memcpy(r, key, 8); r[2] = gl; r[3] = inh; r[4] = inw; r[5] = (uint32_t)nw;
    if (fseek(g_ncf, g_nc_end, SEEK_SET) || fwrite(r, 4, 6, g_ncf) != 6 || fwrite(code, 4, nw, g_ncf) != nw || fflush(g_ncf)) {
        NLOG("[RED] shader rewrite cache: a write failed, not written to again this run"); g_nc_st = -1; return; }
    struct nc_ent *x = nc_add(); memcpy(x->key, key, 8); x->gl = gl; x->inh = inh; x->inw = inw; x->nw = (uint32_t)nw; x->off = g_nc_end + 24; nc_index(g_ncn - 1);
    g_nc_end += 24 + (long)nw * 4;
}
// The level of 16-bit fragment maths: DM_NR_FS_RELAXED (the player's, or the quality tier's on mid / low). Not set at the top tier, a Mali takes DM_NR_FS_RELAXED_MALI (12-31, quality_tier.h):
//   it runs 16 bits at about twice the rate, where the Adreno that the top tier was measured on gained 1 %
int nr_fs_relaxed(void);
int nr_fs_relaxed(void) {
    const char *e = getenv("DM_NR_FS_RELAXED"), *m = N.props.vendorID == 0x13B5 && !(e && *e) ? getenv("DM_NR_FS_RELAXED_MALI") : NULL; int lv = m ? atoi(m) : e ? atoi(e) : 0;
    if (lv) NLOG("fragment shaders: RelaxedPrecision level %d (%s)", lv, m ? "a Mali at the top quality tier; DM_NR_FS_RELAXED=0 in env.txt: off" : "DM_NR_FS_RELAXED");
    return lv;
}
// spv_norm through the cache: gl 1 for the GL-depth variant (the same key, other code)
static __thread int t_plain;   // (shader_plain below: this load keeps the translator's code)
static void spv_norm_c(uint32_t **code, size_t *ns, const char *hex, const uint8_t key[8], uint32_t gl) {
    if (t_plain) return;
    unsigned m = norm_mask(); if (!m) return;
    if (!g_nc_st) nc_open(m);
    if (g_nc_st < 0) { spv_norm(code, ns, hex); return; }
    uint32_t inw = (uint32_t)(*ns / 4), inh = nc_hash(*code, inw);
    if (nc_get(key, gl, inh, inw, code, ns)) g_nc_hit++;
    else { spv_norm(code, ns, hex); g_nc_miss++; if (g_nc_st > 0) nc_put(key, gl, inh, inw, *code, *ns / 4); }
    unsigned n = g_nc_hit + g_nc_miss; if (n == 64 || n == 1024 || n == 8192) NLOG("shader rewrite cache: %u from disk, %u rewritten", g_nc_hit, g_nc_miss);
}
// ---------- Shaders' code kept packed (12-30) ----------
// Each shader's code was in memory twice for good, here (for its variants) and in the driver's module: Scarlet's start alone 1,017 shaders, 43.5 MB each time. Only a
//   pipeline being made needs either. A shader nothing asked for in CODE_IDLE seconds is packed once (zlib, a thread of its own in the background) and its code, module and
//   variants' modules go; the next pipeline that wants it (nr_code_hold) has them made again from the packed copy, the same words, so the pipeline cache still knows them.
//   DM_NR_CODE_PACK=0: all kept, as before
enum { CODE_IDLE = 4 };
typedef struct fvar { uint64_t drop; uint32_t um, sm; int af, base; VkShaderModule m; struct fvar *next; } fvar;   // (base: the shader's own module does)
static pthread_mutex_t g_codemu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_code_raw, g_code_pk; static uint32_t g_code_out, g_code_all; static _Atomic unsigned g_code_back;
static uint32_t code_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)t.tv_sec; }
static uint32_t **code_raw(nr_shader *s) { return s->vnw ? &s->vcode : &s->code; }
static size_t code_words(const nr_shader *s) { return s->vnw ? s->vnw : s->nw; }
static uint8_t *code_deflate(const uint32_t *w, size_t nw, uint32_t *n) {
    uLongf l = compressBound((uLong)nw * 4); uint8_t *b = malloc(l); if (!b || compress2(b, &l, (const Bytef *)w, (uLong)nw * 4, 1) != Z_OK) { free(b); return NULL; }
    uint8_t *e = malloc(l); if (e) memcpy(e, b, l); free(b); *n = (uint32_t)l; return e;   // (an exact block: a shrunk one keeps its size class)
}
static uint32_t *code_inflate(const uint8_t *b, uint32_t n, size_t nw) {
    uLongf l = (uLongf)nw * 4; uint32_t *w = b ? malloc(l) : NULL; if (w && (uncompress((Bytef *)w, &l, b, n) != Z_OK || l != nw * 4)) { free(w); w = NULL; } return w;
}
static int code_module(const uint32_t *w, size_t nw, VkShaderModule *m) {
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = w };
    if (*m || !nrv.vkCreateShaderModule(N.dev, &ci, NULL, m)) return 1; *m = VK_NULL_HANDLE; return 0;
}
int nr_code_hold(nr_shader *s) {
    if (!s) return 1; int ok = 1;
    pthread_mutex_lock(&g_codemu); s->pins++; s->used = code_now();
    if (!*code_raw(s)) {
        uint32_t *w = code_inflate(s->pk, s->pkn, code_words(s)), *g = s->glnw ? code_inflate(s->gpk, s->gpkn, s->glnw) : NULL;
        ok = w && (g || !s->glnw) && code_module(w, code_words(s), &s->mod) && (!g || code_module(g, s->glnw, &s->glmod));
        if (ok) { *code_raw(s) = w; s->glcode = g; g_code_raw += (code_words(s) + s->glnw) * 4; g_code_out--; atomic_fetch_add(&g_code_back, 1); }
        else { free(w); free(g); s->pins--; if (s->mod) nrv.vkDestroyShaderModule(N.dev, s->mod, NULL); if (s->glmod) nrv.vkDestroyShaderModule(N.dev, s->glmod, NULL); s->mod = s->glmod = VK_NULL_HANDLE; NRED_ONCE(6, "shader %s: its code could not be taken out of its packed copy", s->hex); } }
    pthread_mutex_unlock(&g_codemu); return ok;
}
void nr_code_let(nr_shader *s) { if (!s) return; pthread_mutex_lock(&g_codemu); s->pins--; s->used = code_now(); pthread_mutex_unlock(&g_codemu); }
void nr_code_stats(uint64_t *raw, uint64_t *packed, uint32_t *out, uint32_t *all) { pthread_mutex_lock(&g_codemu); *raw = g_code_raw; *packed = g_code_pk; *out = g_code_out; *all = g_code_all; pthread_mutex_unlock(&g_codemu); }
static int code_drop(nr_shader *s, uint32_t idle) {   // 1: packed, its code and modules gone
    pthread_mutex_lock(&g_codemu); int go = *code_raw(s) && !s->pins && code_now() - s->used >= idle; if (go) s->pins++; pthread_mutex_unlock(&g_codemu); if (!go) return 0;
    if (!s->pk) { uint32_t n = 0, gn = 0; uint8_t *p = code_deflate(*code_raw(s), code_words(s), &n), *g = p && s->glnw ? code_deflate(s->glcode, s->glnw, &gn) : NULL;   // (without the lock: only this thread packs)
        if (!p || (s->glnw && !g)) { free(p); free(g); nr_code_let(s); return 0; }
        pthread_mutex_lock(&g_codemu); s->pk = p; s->pkn = n; s->gpk = g; s->gpkn = gn; g_code_pk += n + gn; pthread_mutex_unlock(&g_codemu); }
    pthread_mutex_lock(&g_codemu); go = !--s->pins && code_now() - s->used >= idle;
    if (go) { free(*code_raw(s)); *code_raw(s) = NULL; free(s->glcode); s->glcode = NULL; g_code_raw -= (code_words(s) + s->glnw) * 4; g_code_out++;
        nrv.vkDestroyShaderModule(N.dev, s->mod, NULL); s->mod = VK_NULL_HANDLE; if (s->glmod) { nrv.vkDestroyShaderModule(N.dev, s->glmod, NULL); s->glmod = VK_NULL_HANDLE; }
        for (int i = 0; i < s->nvraw; i++) if (s->vraw[i].m) { nrv.vkDestroyShaderModule(N.dev, s->vraw[i].m, NULL); s->vraw[i].m = VK_NULL_HANDLE; s->vraw[i].gone = 1; }
        for (fvar *v = s->fv; v; v = v->next) if (v->m) { nrv.vkDestroyShaderModule(N.dev, v->m, NULL); v->m = VK_NULL_HANDLE; } }
    pthread_mutex_unlock(&g_codemu); return go;
}
static void code_sweep(uint32_t idle) {
    nr_shader *v[256]; for (int h = 0; h < 1024; ) {   // (entries are never freed)
        int n = 0; pthread_mutex_lock(&g_shmu); for (; h < 1024 && n < 128; h++) for (shent *e = g_sh[h]; e && n < 256; e = e->next) if (e->s) v[n++] = e->s; pthread_mutex_unlock(&g_shmu);
        for (int i = 0; i < n; i++) code_drop(v[i], idle); }
}
static void *code_main(void *a) { (void)a;
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#endif
#ifdef __linux__
    prctl(PR_SET_NAME, "shader-pack", 0, 0, 0);
#endif
    DM_CPU_ROLE(DM_ROLE_BG, 0);
    for (;;) { sleep(1); code_sweep(CODE_IDLE); }
    return NULL;
}
static void code_new(nr_shader *s) {   // (shader_load, under g_shload: nobody else knows it yet)
    s->used = code_now(); pthread_mutex_lock(&g_codemu); g_code_raw += (code_words(s) + s->glnw) * 4; g_code_all++; pthread_mutex_unlock(&g_codemu);
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_CODE_PACK"); on = !(e && *e == '0'); NLOG("shaders' code: %s", on ? "packed once their pipelines are made (DM_NR_CODE_PACK=0: kept)" : "kept (DM_NR_CODE_PACK=0)");
        pthread_t t; if (on && !pthread_create(&t, NULL, code_main, NULL)) pthread_detach(t); }
}
static nr_shader *shader_load(const uint8_t key[8]) {
    char hex[17]; for (int i = 0; i < 8; i++) sprintf(hex + 2 * i, "%02x", key[i]);
    uint32_t *code = NULL; char *meta = NULL; size_t ns = 0, nr = 0;
    if (!spv_get(key, hex, &code, &ns, &meta, &nr)) { NLOG("[RED] shader %s: no SPIR-V", hex); return NULL; }
    meta = realloc(meta, nr + 1); meta[nr] = 0;
    nr_shader *s = calloc(1, sizeof *s); memcpy(s->key, key, 8); strcpy(s->hex, hex);
    int spst; uint32_t ls[3];
    if (spv_reflect(code, ns / 4, s->res, 64, &s->nres, s->in, 32, &s->nin, &spst, ls)) { NLOG("[RED] shader %s: SPIR-V not readable", hex); free(code); free(meta); free(s); return NULL; }
    static const int NVN_ST[6] = { 0, 3, 4, 2, 1, 5 };   // SPIR-V execution model (vertex, tess control, tess eval, geometry, fragment, compute) → NVN's stage order
    int st = spst >= 0 && spst < 6 ? NVN_ST[spst] : 0; s->stage = st; s->shift = stage_shift(st);
    static const VkShaderStageFlagBits VS[6] = { VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT };
    s->vkstage = spst >= 0 && spst < 6 ? VS[spst] : VK_SHADER_STAGE_VERTEX_BIT;
    // the reflection (.vkr): what each binding is on the Switch ("b <name> <kind> <reg> <off> <bank> <rw> <n>"), the compiler constants ("c1 <hex>")
    struct { char name[48], kind[16]; int reg, off, bank, rw, n; } b[96]; int nb = 0; uint8_t *c1 = NULL; uint32_t c1n = 0; char *sv = NULL;
    for (char *ln = strtok_r(meta, "\n", &sv); ln; ln = strtok_r(NULL, "\n", &sv)) {
        if (!strncmp(ln, "b ", 2) && nb < 96) { if (sscanf(ln + 2, "%47s %15s %d %d %d %d %d", b[nb].name, b[nb].kind, &b[nb].reg, &b[nb].off, &b[nb].bank, &b[nb].rw, &b[nb].n) == 7) nb++; }
        else if (!strncmp(ln, "c1 ", 3)) { const char *h = ln + 3; size_t l = strlen(h) / 2; c1 = malloc(l ? l : 1); for (size_t i = 0; i < l; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); c1[i] = (uint8_t)v; } c1n = (uint32_t)l; }
        else if (!strncmp(ln, "colors ", 7)) { int m, k; if (sscanf(ln + 7, "%d %d", &m, &k) == 2) { s->color_mask = (uint8_t)m; s->color_known = (uint8_t)k; } }
        else if (!strncmp(ln, "tf ", 3)) { int bb, l, nc, sd; if (sscanf(ln + 3, "%d %d %d %d", &bb, &l, &nc, &sd) == 4 && bb >= 0 && bb < 4 && nc >= 1 && nc <= 4) { s->tf[bb][0] = l; s->tf[bb][1] = nc; s->tf_stride[bb] = (uint16_t)sd; } }
        else if (!strncmp(ln, "unfill ", 7)) NLOG("[RED] shader %s reads driver data the renderer cannot fill", hex);
    }
    for (int i = 0; i < s->nres; i++) {
        spv_res *r = &s->res[i]; nr_how *h = &s->how[i];
        if (!strcmp(r->name, "support_buffer")) { h->what = NW_SUPPORT; continue; }
        int j = -1; for (int k = 0; k < nb; k++) if (!strcmp(b[k].name, r->name)) { j = k; break; }
        if (j < 0) { NRED_ONCE(40, "shader %s: binding %s has no reflection (first case)", hex, r->name); continue; }
        const char *k = b[j].kind; h->reg = (uint16_t)(b[j].reg < 0 ? 0 : b[j].reg); h->off = (uint16_t)b[j].off; h->rw = (uint8_t)b[j].rw;
        if (!strcmp(k, "cbuf")) h->what = NW_CBUF;
        else if (!strcmp(k, "c1")) h->what = NW_C1;
        else if (!strcmp(k, "drvcb")) h->what = b[j].bank == 2 ? NW_DRV2 : NW_DRV0;
        else if (!strcmp(k, "sbuf")) h->what = NW_SSBO;
        else if (!strcmp(k, "ubo_ptr")) h->what = NW_UBOP;
        else if (!strcmp(k, "sbuf_ubo")) h->what = NW_SBUFU;
        else if (!strcmp(k, "img")) h->what = NW_IMG;
        else if (!strcmp(k, "tbuf")) h->what = NW_TBUF;
        else if (!strcmp(k, "tex") || !strcmp(k, "tex_ubo")) {
            h->what = !strcmp(k, "tex") ? NW_TEX : NW_TEXU;
            char sn[64]; snprintf(sn, sizeof sn, "%sSmplr", r->name);
            for (int q = 0; q < nb; q++) if (!strcmp(b[q].name, sn)) { const char *sk = b[q].kind; h->sreg = (uint16_t)(b[q].reg < 0 ? 0 : b[q].reg); h->soff = (uint16_t)b[q].off;
                h->skind = !strcmp(sk, "samp_tex") ? NS_TEX : !strcmp(sk, "samp") ? NS_SEP : !strcmp(sk, "samp_ubo") ? NS_UBO : !strcmp(sk, "samp_id") ? NS_ID : NS_NONE; }
            if (!h->skind) h->skind = NS_TEX;
        }
        else NRED_ONCE(41, "shader %s: binding kind %s not handled (%s)", hex, k, r->name);
    }
    // the render-scale slots (Ryujinx ResourceManager.GetTextureDescriptors / GetImageDescriptors: textures, then images, each in binding order, arrays left out;
    // TexturePass.InsertTexelFetchScale reads RenderScale[1 + that index]). 100: past the table, read as 1
    { memset(s->sidx, -1, sizeof s->sidx); int n = 0;
      for (int pass = 0; pass < 2; pass++) for (;;) { int best = -1;
          for (int i = 0; i < s->nres; i++) { const spv_res *r = &s->res[i]; if (s->sidx[i] >= 0 || r->count > 1) continue;
              int is_t = r->kind == SPV_RES_TEX || r->kind == SPV_RES_SIMG || r->kind == SPV_RES_TBUF, is_i = r->kind == SPV_RES_IMG || r->kind == SPV_RES_IBUF;
              if (!(pass ? is_i : is_t)) continue;
              if (best < 0 || r->binding < s->res[best].binding) best = i; }
          if (best < 0) break;
          s->sidx[best] = (int8_t)(n < 72 ? n : 100); n++; }
      s->nsidx = (uint8_t)(n < 72 ? n : 72); }
    { uint8_t wb[256]; spv_written(code, ns / 4, wb); for (int i = 0; i < s->nres; i++) if (s->res[i].kind == SPV_RES_SSBO && s->res[i].binding < 256 && wb[s->res[i].binding] && !s->how[i].rw) { s->how[i].rw = 1; NLOG("shader %s: storage buffer %s is written (its reflection said read-only)", hex, s->res[i].name); } }
    c1_store(s, c1 ? c1 : (const uint8_t *)"", c1n); free(c1); free(meta);
    // the patches every driver needs (nvn_spv.c): bindings moved to this stage's range, unused capabilities and clip / cull arrays dropped, image capabilities,
    // vertex outputs starting at (0, 0, 0, 1) as on the hardware
    spv_norm_c(&code, &ns, hex, key, 0);
    if (s->shift) spv_rebind(code, ns / 4, s->shift);
    ns = spv_strip_unused(code, ns / 4) * 4;
    ns = spv_strip_clipcull(code, ns / 4) * 4;
    patch(&code, &ns, spv_image_caps);
    if (st == 0 || st == 4) patch(&code, &ns, spv_init_outputs);   // (vertex, tess eval)
    if (layer_varying(&code, &ns, hex) == 2) s->lbias = 1;   // (gl_Layer as a flat varying: Arm GPUs, GPUs without geometry shaders; its store shifted for layered passes in groups)
    spv_io_masks(code, ns / 4, &s->in_mask, &s->out_mask);
    if (st == 1) spv_frag_outputs(code, ns / 4, s->out_cls);
    if (st == 1) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = (const uint8_t *)code; for (size_t i = 0; i < ns; i++) { h ^= b[i]; h *= 0x100000001b3ull; } s->fnv = h; }
    if (st == 1) {   // DM_NR_FS_RELAXED=1 / 2 (a test, off): fragment float math 16 bits would not break marked RelaxedPrecision (Adreno and Mali run it at about twice the rate)
        static int lv = -1; if (lv < 0) lv = nr_fs_relaxed();
        if (lv > 0) { size_t nw; unsigned nr = 0; uint32_t *rc = spv_relaxed(code, ns / 4, lv, &nw, &nr); if (rc) { free(code); code = rc; ns = nw * 4; }
            static unsigned nfs, nrel, nnone; nfs++; nrel += nr; nnone += !rc;   // (under g_shload)
            if (nfs == 64 || nfs == 512 || nfs == 4096) NLOG("fragment shaders: %u loaded, %u ops at 16 bits, %u left all 32-bit", nfs, nrel, nnone); } }
    if (N.props.apiVersion < VK_API_VERSION_1_1) patch(&code, &ns, spv_to_10);   // (a Vulkan 1.0 GPU takes SPIR-V 1.0 only (VUID-VkShaderModuleCreateInfo-pCode-08737): the older engine's converter, nvn_spv.c; its variants are made from this)
    spv_dump(code, ns);
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = ns, .pCode = code };
    if (nrv.vkCreateShaderModule(N.dev, &ci, NULL, &s->mod)) { NLOG("[RED] shader %s: module not made", hex); free(code); free(s); return NULL; }
    if (st == 0 && (s->tf_stride[0] | s->tf_stride[1] | s->tf_stride[2] | s->tf_stride[3])) {   // transform feedback: the capture variant
        size_t tw; uint32_t *tc = spv_tf_variant(code, ns / 4, (const int (*)[2])s->tf, NR_TF_BIND, &tw);
        if (tc) { VkShaderModuleCreateInfo tci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = tw * 4, .pCode = tc }; if (nrv.vkCreateShaderModule(N.dev, &tci, NULL, &s->tfmod)) s->tfmod = VK_NULL_HANDLE; free(tc); }
        if (!s->tfmod) NLOG("[RED] shader %s: transform feedback capture variant not made", hex);
        if (nr_tfp_on()) {   // the point route (nr_tfp.c): on drivers whose vertex shaders cannot store
            size_t pw; uint32_t *pc = spv_tf_points_variant(code, ns / 4, (const int (*)[2])s->tf, nr_tfp_width(), &pw);
            if (pc) { VkShaderModuleCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = pw * 4, .pCode = pc }; if (nrv.vkCreateShaderModule(N.dev, &pci, NULL, &s->ptsmod)) s->ptsmod = VK_NULL_HANDLE; free(pc); }
            if (!s->ptsmod) NLOG("[RED] shader %s: transform feedback point variant not made", hex);
        }
    }
    // No VK_EXT_depth_clip_control (Mali: the older engine keeps it off there even where listed): NVN's GL depth (z in [-w, w]) comes from the translator's variant
    // of each vertex shader, z remapped in the shader, with the same patches as the shader itself; GL-depth draws use it (pso_make). Missing: logged once
    if (st == 0 && !N.clip_control) { size_t ng = 0; uint32_t *gc = spv_get_gl(key, hex, &ng);
        if (gc && ng >= 20) {
            { spv_res gr[64]; int ngr = 0, gst; uint32_t gls[3]; if (spv_reflect(gc, ng / 4, gr, 64, &ngr, s->glin, 32, &s->nglin, &gst, gls)) s->nglin = -1; }   // (-1: unreadable, the shader's own inputs then)
            spv_norm_c(&gc, &ng, hex, key, 1);
            ng = spv_strip_unused(gc, ng / 4) * 4; ng = spv_strip_clipcull(gc, ng / 4) * 4;
            patch(&gc, &ng, spv_image_caps); patch(&gc, &ng, spv_init_outputs);
            layer_varying(&gc, &ng, hex);
            if (N.props.apiVersion < VK_API_VERSION_1_1) patch(&gc, &ng, spv_to_10);   // (a Vulkan 1.0 GPU: SPIR-V 1.0, as the shader itself)
            VkShaderModuleCreateInfo gci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = ng, .pCode = gc };
            if (nrv.vkCreateShaderModule(N.dev, &gci, NULL, &s->glmod)) { s->glmod = VK_NULL_HANDLE; NRED_ONCE(145, "shader %s: GL depth variant module not made", hex); }
            else { s->glcode = gc; s->glnw = ng / 4; gc = NULL; } }   // (kept: its integer-read variants, vraw_module)
        else NRED_ONCE(146, "vertex shader %s has no GL depth variant (.gl.spv): GL-depth draws keep Vulkan's depth range on this GPU", hex);
        free(gc); }
    if (st) { s->code = code; s->nw = ns / 4; }
    else { s->vcode = code; s->vnw = ns / 4; }   // (kept: its integer-read variants, vraw_module)
    code_new(s);
    return s;
}
// Loads run under a lock of their own (g_shload: they share the constant bank, c1_store), not under g_shmu, so a draw finding its program or pipeline never
// waits for a shader read from disk by the pre-build thread (nr_prewarm below)
static pthread_mutex_t g_shload = PTHREAD_MUTEX_INITIALIZER;
static nr_shader *shader_find(uint32_t h, const uint8_t key[8], int *found) {
    pthread_mutex_lock(&g_shmu); nr_shader *s = NULL; *found = 0;
    for (shent *e = g_sh[h]; e; e = e->next) if (!memcmp(e->key, key, 8)) { s = e->s; *found = 1; break; }
    pthread_mutex_unlock(&g_shmu); return s;
}
static nr_shader *shader_get(const uint8_t key[8]) {
    uint32_t h = (key[0] | key[1] << 8) & 1023; int found;
    nr_shader *s = shader_find(h, key, &found); if (found) return s;
    pthread_mutex_lock(&g_shload);
    s = shader_find(h, key, &found);   // (loaded meanwhile by the other thread)
    if (!found) { s = shader_load(key);
        shent *e = calloc(1, sizeof *e); memcpy(e->key, key, 8); e->s = s;
        pthread_mutex_lock(&g_shmu); e->next = g_sh[h]; g_sh[h] = e; pthread_mutex_unlock(&g_shmu); }   // (a missing one is remembered too)
    pthread_mutex_unlock(&g_shload);
    return s;
}
// A shader without the float rules, for a pipeline that crashed the driver with them (nr_badpipe.h): the same bindings, stage and names, other code. Made once, kept
static nr_shader *shader_plain(nr_shader *s) {
    if (!s) return NULL;
    pthread_mutex_lock(&g_shload);
    if (!s->plain) { t_plain = 1; s->plain = shader_load(s->key); t_plain = 0; }
    nr_shader *p = s->plain; pthread_mutex_unlock(&g_shload); return p;
}
// Shaders the game builds in memory (the profile's /nvn_capture/ slots; Shield: 46) match no game file, so a setup cannot translate them from the dump. The first
//   time the game hands one over that the pack lacks, its 0x880-byte control section and its code are saved in DM_NVN_CAPTURE, as the older engine does (nvn_vk.c
//   mtl_shader_seen); the app translates them into the pack, in the background while the game runs (GameActivity liveShaders) or at the next start (SetupActivity
//   startCaptures), and they draw from the next start on. Before, this was empty: a phone set up under the native renderer never got them (Galar #455 #456: the same
//   34 pixel shaders missing at every start, a black screen). <dir>/.native tells the app the native renderer captured, so it says a restart brings them in
static int pak_has(const uint8_t key[8]) {
    pthread_once(&g_pak_once, pak_open); if (!g_pak) return -1;
    size_t es = g_pak_ver >= 3 ? 44 : 32; uint32_t lo = 0, hi = g_pak_count;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; int c = memcmp(g_pak + 28 + es * (size_t)m, key, 8); if (!c) return 1; if (c < 0) lo = m + 1; else hi = m; }
    return 0;
}
void nr_shader_seen(const uint8_t key[8], const void *control, const void *code, uint32_t ncode) {
    static const char *dir; static int init, n; static uint8_t done[512][8]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!control || !code || !ncode || ncode >= (1u << 24)) return;
    if (pak_has(key)) return;   // (in the pack, or no pack at all: a run from DM_SPV_DIR has nothing to add to)
    pthread_mutex_lock(&mu);
    if (!init) { dir = getenv("DM_NVN_CAPTURE"); if (dir && *dir) mkdir(dir, 0755); else dir = NULL; init = 1; }
    int i = 0; while (i < n && memcmp(done[i], key, 8)) i++;
    if (dir && i == n && n < 512) {   // 512 a run: a game that builds shaders without end does not fill the storage
        memcpy(done[n++], key, 8);
        char hex[17], p[1200], q[1200]; for (int k = 0; k < 8; k++) sprintf(hex + 2 * k, "%02x", key[k]);
        struct stat st; snprintf(q, sizeof q, "%s/%s.code", dir, hex);
        if (stat(q, &st)) {
            FILE *f; snprintf(p, sizeof p, "%s/%s.ctl", dir, hex);
            if ((f = fopen(p, "wb"))) { fwrite(control, 1, 0x880, f); fclose(f); }
            snprintf(p, sizeof p, "%s/%s.code.tmp", dir, hex);
            if ((f = fopen(p, "wb"))) { int ok = fwrite(code, 1, ncode, f) == ncode; ok &= !fclose(f); if (ok) rename(p, q); else unlink(p); }
            snprintf(p, sizeof p, "%s/.native", dir); if ((f = fopen(p, "w"))) fclose(f);
            NLOG("shader %s: not in the pack, saved for the app to translate (%s): it draws from the next start", hex, dir);
        }
    }
    pthread_mutex_unlock(&mu);
}

// ---------- Programs ----------
static uint32_t key_hash_p(nr_shader *const sh[6]) { uint64_t h = 1469598103934665603ull; for (int i = 0; i < 6; i++) { h ^= (uint64_t)(uintptr_t)sh[i]; h *= 1099511628211ull; h ^= h >> 29; } return (uint32_t)h; }
static VkDescriptorType desc_type(int kind) {
    switch (kind) { case SPV_RES_UBO: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; case SPV_RES_SSBO: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; case SPV_RES_TEX: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        case SPV_RES_TBUF: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; case SPV_RES_IMG: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; case SPV_RES_IBUF: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        case SPV_RES_SAMP: return VK_DESCRIPTOR_TYPE_SAMPLER; case SPV_RES_SIMG: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; }
    return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
}
static nr_prog *g_progs[1024];
static int dynubo_on(void);
// Programs whose set has the same bindings (and push flag, capture constants) share one set layout and pipeline layout: their sets are then compatible, so a draw
//   of another program with the same kinds of resources can keep the set the draw before bound (gr_vk.c wg_draw). Layouts are never destroyed (programs are not)
typedef struct lay_ent { uint64_t h; uint32_t n; int push, tf, dyn; VkDescriptorSetLayoutBinding *b; VkDescriptorSetLayout dsl; VkPipelineLayout pl; struct lay_ent *next; } lay_ent;
static lay_ent *g_lay[512]; static pthread_mutex_t g_lay_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t lay_hash(const VkDescriptorSetLayoutBinding *b, uint32_t n, const nr_prog *o) {
    uint64_t h = 1469598103934665603ull ^ (uint64_t)(o->push * 3 + o->tf * 5 + o->dyn * 7);
    for (uint32_t i = 0; i < n; i++) { uint64_t v = (uint64_t)b[i].binding | (uint64_t)b[i].descriptorType << 16 | (uint64_t)b[i].descriptorCount << 32 | (uint64_t)b[i].stageFlags << 48; h = (h ^ v) * 1099511628211ull; h ^= h >> 31; }
    return h;
}
static int lay_same(const lay_ent *e, const VkDescriptorSetLayoutBinding *b, uint32_t n, const nr_prog *o) {
    if (e->n != n || e->push != o->push || e->tf != o->tf || e->dyn != o->dyn) return 0;
    for (uint32_t i = 0; i < n; i++) if (e->b[i].binding != b[i].binding || e->b[i].descriptorType != b[i].descriptorType || e->b[i].descriptorCount != b[i].descriptorCount || e->b[i].stageFlags != b[i].stageFlags) return 0;
    return 1;
}
static int share_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_LAYSHARE"); v = !(e && !strcmp(e, "0")); } return v; }
static int layout_shared(const VkDescriptorSetLayoutBinding *b, uint32_t n, nr_prog *o) {
    if (!share_on()) return 0;
    uint64_t h = lay_hash(b, n, o); int got = 0;
    pthread_mutex_lock(&g_lay_mu);
    for (lay_ent *e = g_lay[h & 511]; e; e = e->next) if (e->h == h && lay_same(e, b, n, o)) { o->dsl = e->dsl; o->pl = e->pl; got = 1; break; }
    pthread_mutex_unlock(&g_lay_mu); return got;
}
static void layout_keep(const VkDescriptorSetLayoutBinding *b, uint32_t n, nr_prog *o) {
    if (!share_on() || !o->dsl || !o->pl) return;
    lay_ent *e = calloc(1, sizeof *e); if (!e) return; e->b = malloc((n ? n : 1) * sizeof *b); if (!e->b) { free(e); return; }
    memcpy(e->b, b, n * sizeof *b); e->n = n; e->push = o->push; e->tf = o->tf; e->dyn = o->dyn; e->h = lay_hash(b, n, o); e->dsl = o->dsl; e->pl = o->pl;
    pthread_mutex_lock(&g_lay_mu);
    for (lay_ent *x = g_lay[e->h & 511]; x; x = x->next) if (x->h == e->h && lay_same(x, b, n, o)) { pthread_mutex_unlock(&g_lay_mu);   // (another thread's came first: ours stays private)
        free(e->b); free(e); return; }
    e->next = g_lay[e->h & 511]; g_lay[e->h & 511] = e; pthread_mutex_unlock(&g_lay_mu);
}
int nr_dynubo_on(void) { return dynubo_on(); }
static int dynubo_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_DYNUBO"); v = e && atoi(e) > 0; } return v; }
int nr_dyn_fix(const nr_prog *pr, VkWriteDescriptorSet *w, uint32_t n, uint32_t *offs) {
    if (!pr->dyn) return 0;
    for (int j = 0; j < pr->dyn; j++) offs[j] = 0;
    for (uint32_t i = 0; i < n; i++) { if (w[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || !w[i].pBufferInfo) continue;
        int lo = 0, hi = pr->dyn - 1, j = -1; while (lo <= hi) { int md = (lo + hi) / 2; if (pr->dynb[md] == w[i].dstBinding) { j = md; break; } if (pr->dynb[md] < w[i].dstBinding) lo = md + 1; else hi = md - 1; }
        VkDescriptorBufferInfo *bi = (VkDescriptorBufferInfo *)w[i].pBufferInfo;   // (the caller's own array)
        if (j < 0 || w[i].descriptorCount != 1 || bi->offset > 0xffffffffull) return -1;
        offs[j] = (uint32_t)bi->offset; bi->offset = 0; w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; }
    return pr->dyn;
}
// the program a draw runs: the shaders of the programs bound per stage (NVN binds programs to some stages only: a draw may combine several), made once per combination
static nr_prog *prog_make(const prog_t *const bst[6]);
static nr_prog *prog_for(nr_shader *const shin[6]);
// In front of it, per thread: the bound programs' serials (each nvnProgramSetShaders gives a new one, never reused: hle_nvn.c) → the result. Without it every
// program change asked prog_key for each stage (a lock and a table lookup apiece on the phone) and shader_get (another lock): about 35 000 instructions a draw.
// (A combination with no program, a shader missing, is remembered too: shader_get remembers a missing shader, so the answer cannot change.)
// 8192 entries, two places each (a field frame binds a few hundred combinations: 512 single places evicted 211 of them every frame), on the heap per thread.
typedef struct { uint64_t s[6]; nr_prog *p; int set; } prog_memo;
enum { PM_N = 8192 };
static __thread prog_memo *t_pm;
nr_prog *nr_prog_get(const prog_t *const bst[6]) {
    static __thread uint64_t t_ls[6]; static __thread nr_prog *t_lp;   // (the last combination asked for: gr asks up to six times a draw, and draws come in runs of one program)
    uint64_t s[6], h = 0x9e3779b97f4a7c15ull, df = 0;
    for (int i = 0; i < 6; i++) { s[i] = bst[i] ? bst[i]->serial : 0; df |= s[i] ^ t_ls[i]; }
    if (!df && t_lp) return t_lp;
    for (int i = 0; i < 6; i++) { h = (h ^ s[i]) * 0x100000001b3ull; h ^= h >> 31; }
    if (!t_pm && !(t_pm = calloc(PM_N, sizeof *t_pm))) return prog_make(bst);
    prog_memo *a = &t_pm[h & (PM_N - 1)], *b = &t_pm[(h & (PM_N - 1)) ^ 1];
    if (a->set && !memcmp(a->s, s, sizeof s)) { memcpy(t_ls, s, sizeof s); return t_lp = a->p; }
    if (b->set && !memcmp(b->s, s, sizeof s)) { memcpy(t_ls, s, sizeof s); return t_lp = b->p; }
    nr_prog *p = prog_make(bst);
    prog_memo *m = !a->set ? a : !b->set ? b : (h >> 40 & 1) ? b : a;
    memcpy(m->s, s, sizeof s); m->p = p; m->set = 1;
    return p;
}
static nr_prog *prog_make(const prog_t *const bst[6]) {
    nr_shader *sh[6] = {0}; int any = 0;
    for (int st = 0; st < 6; st++) { if (!bst[st]) continue;   // (a program's shaders are numbered in the order the game gave them: each one's stage is its SPIR-V's)
        for (unsigned i = 0; i < 6; i++) { uint8_t key[8]; if (!prog_key(bst[st], i, key)) break; nr_shader *s = shader_get(key); if (s && s->stage == st) { sh[st] = s; any = 1; break; } } }
    if (!any) return NULL;
    return prog_for(sh);
}
// the program of these per-stage shaders, made once (the render thread and the pre-build thread may ask at once: the second to finish keeps the first's, so a
// pipeline pre-built for a program is the one the draws find)
static nr_prog *prog_for(nr_shader *const shin[6]) {
    nr_shader *sh[6]; memcpy(sh, shin, sizeof sh);
    uint32_t h = key_hash_p(sh) & 1023;
    pthread_mutex_lock(&g_shmu);
    for (nr_prog *o = g_progs[h]; o; o = o->next) if (!memcmp(o->sh, sh, sizeof sh)) { pthread_mutex_unlock(&g_shmu); return o; }
    pthread_mutex_unlock(&g_shmu);
    nr_prog *o = calloc(1, sizeof *o); memcpy(o->sh, sh, sizeof sh);
    o->compute = o->sh[5] != NULL;
    VkDescriptorSetLayoutBinding b[384]; uint32_t n = 0;
    for (int st = 0; st < 6; st++) { nr_shader *s = o->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres && n < 384; i++) b[n++] = (VkDescriptorSetLayoutBinding){ s->res[i].binding + s->shift, desc_type(s->res[i].kind), s->res[i].count ? s->res[i].count : 1, s->vkstage, NULL }; }
    o->tf = o->sh[0] && (o->sh[0]->tfmod || o->sh[0]->ptsmod);
    if (o->tf) for (int k = 0; k < 4 && n < 384; k++) if (o->sh[0]->tf_stride[k]) b[n++] = (VkDescriptorSetLayoutBinding){ NR_TF_BIND + (uint32_t)k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL };
    // a capture program (the vertex stage alone, nr_prog_of_vs) under the compute route (nr_tfc.c): the same layout serves its compute variants, so every binding is
    // visible to compute too, the vertex streams are storage buffers NR_TFC_VB + slot, and the push constants 64 bytes for both stages. (Not the programs that draw:
    // their fragment shader's resources would count against compute's per-stage limits)
    int tfc = o->tf && !o->sh[1] && !o->sh[2] && !o->sh[3] && !o->sh[4] && !o->sh[5] && o->sh[0]->vnw && nr_tfc_on();
    if (tfc) { uint32_t nsb = NR_TFC_NVB; for (uint32_t i = 0; i < n; i++) if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) nsb += b[i].descriptorCount;   // (Vulkan promises only 4 a stage)
        if (nsb > N.props.limits.maxPerStageDescriptorStorageBuffers || nsb > N.props.limits.maxDescriptorSetStorageBuffers) {
            tfc = 0; NRED_ONCE(156, "vertex %s's capture as compute would bind %u storage buffers, past this GPU's %u: the vertex route", o->sh[0]->hex, nsb, N.props.limits.maxPerStageDescriptorStorageBuffers); } }
    if (tfc) { for (uint32_t i = 0; i < n; i++) b[i].stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
        for (uint32_t s = 0; s < NR_TFC_NVB && n < 384; s++) b[n++] = (VkDescriptorSetLayoutBinding){ NR_TFC_VB + s, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }; }
    o->pcst = VK_SHADER_STAGE_VERTEX_BIT | (tfc ? VK_SHADER_STAGE_COMPUTE_BIT : 0);
    uint32_t nd = 0; for (uint32_t i = 0; i < n; i++) nd += b[i].descriptorCount;
    // DM_NR_DYNUBO=1: uniform buffers as dynamic ones. A draw then binds the set the draw before made (most of a frame's draws differ only in where their constants
    //   are) with its offsets, rather than pushing or writing every descriptor again (gr_vk.c wg_commit, nr_exec.c desc_bind). Programs with more than the device's
    //   limit of them stay as before
    { uint32_t nu = 0; for (uint32_t i = 0; i < n; i++) if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) nu += b[i].descriptorCount;
      int ones = 1; for (uint32_t i = 0; i < n; i++) if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && (b[i].descriptorCount != 1 || b[i].binding > 0xffff)) ones = 0;
      if (nu && ones && nu <= 64 && dynubo_on() && nu <= N.props.limits.maxDescriptorSetUniformBuffersDynamic) {
          for (uint32_t i = 0; i < n; i++) if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) { b[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; o->dynb[o->dyn++] = (uint16_t)b[i].binding; }
          for (int i = 1; i < o->dyn; i++) { uint16_t t = o->dynb[i]; int j = i; while (j > 0 && o->dynb[j - 1] > t) { o->dynb[j] = o->dynb[j - 1]; j--; } o->dynb[j] = t; } } }
    o->push = N.maxpush && nd <= N.maxpush && !o->dyn;   // (its descriptors pushed into the command buffer, no set: nr_exec.c desc_bind; a layout with dynamic ones cannot be pushed)
    for (uint32_t i = 1; i < n; i++) { VkDescriptorSetLayoutBinding t = b[i]; uint32_t j = i; while (j > 0 && b[j - 1].binding > t.binding) { b[j] = b[j - 1]; j--; } b[j] = t; }   // (binding order: one layout per kind of set)
    VkDescriptorSetLayoutCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = o->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = n, .pBindings = b };
    VkPushConstantRange pcr = { o->pcst, 0, tfc ? 64u : 20u };   // (a capture: the first vertex and each buffer's starting word; the compute route's, nr_tfc.c, past them)
    VkPipelineLayoutCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &o->dsl, .pushConstantRangeCount = o->tf ? 1u : 0u, .pPushConstantRanges = &pcr };
    if (!layout_shared(b, n, o)) { nrv.vkCreateDescriptorSetLayout(N.dev, &dci, NULL, &o->dsl); nrv.vkCreatePipelineLayout(N.dev, &pci, NULL, &o->pl); layout_keep(b, n, o); }
    pthread_mutex_lock(&g_shmu);
    for (nr_prog *e = g_progs[h]; e; e = e->next) if (!memcmp(e->sh, sh, sizeof sh)) {   // (made meanwhile by another thread: that one, ours dropped; its layouts stay, shared)
        pthread_mutex_unlock(&g_shmu); free(o); return e; }
    o->next = g_progs[h]; g_progs[h] = o; pthread_mutex_unlock(&g_shmu);
    return o;
}

// ---------- Pipelines ----------
// The driver's pipeline cache, kept on disk between runs: nr_pipeline_cache.bin beside the older engine's cache (DM_VK_PCACHE; DM_NR_PCACHE names it, "0": none).
// Read at the first pipeline made, written when the app goes to the background (nr_cache_save) if it grew. A file whose header is not this GPU's and driver's
// (vendor, device, pipelineCacheUUID) is left out: the driver starts empty and the next save replaces it.
static VkPipelineCache g_pcache; static pthread_once_t g_pc_once = PTHREAD_ONCE_INIT; static size_t g_pc_disk; static pthread_mutex_t g_pc_mu = PTHREAD_MUTEX_INITIALIZER;
static void prewarm_start(void); static void area_start(void);
static int pcache_path(char *out, size_t n) {
    const char *e = getenv("DM_NR_PCACHE"); if (e) { if (!*e || !strcmp(e, "0")) return 0; snprintf(out, n, "%s", e); return 1; }
    const char *v = getenv("DM_VK_PCACHE"); if (!v) return 0;
    snprintf(out, n, "%s", v); char *sl = strrchr(out, '/'); size_t at = sl ? (size_t)(sl + 1 - out) : 0;
    snprintf(out + at, n - at, "nr_pipeline_cache.bin"); return 1;
}
// ---------- Pipelines that crashed the driver (Paldea #23 / #5, Lumiose #1: Qualcomm's shader compiler, libllvm-qgl CreateQGLCShader, at every start): the thread
//   making a pipeline keeps its shaders' names; the crash handler (crash.c dm_crash_extra) adds them to nr_bad_pipelines.txt beside the pipeline cache, and later
//   starts make that pipeline in a plainer form, or at last leave it out (nr_badpipe.h), instead of crashing in the same place again. Deleting the file, or DM_NR_BADPIPE=0, tries them again
// The whole file is taken (Arceus #205): it only grows (each crash appends what was being built, up to NBUSY names when a driver's compiler thread crashed), and
//   only its first 32 lines were read, so once a phone had crashed often enough the newest names, the pipelines it had just crashed on, were never skipped again
static __thread const char *t_bv, *t_bf; static char g_bad_path[1100], g_cc_path[1100]; static bp_list g_bad;
static void bad_load(void) {
    const char *pc = getenv("DM_VK_PCACHE"); const char *sl = pc ? strrchr(pc, '/') : NULL; if (!sl) return;
    { char b[64]; snprintf(g_bad_path, sizeof g_bad_path, "%.*s/%s.txt", (int)(sl - pc), pc, vkdrv_mark(b, sizeof b, "nr_bad_pipelines")); }   // (a driver package's crashes are its own: vk_driver_open.h)
    snprintf(g_cc_path, sizeof g_cc_path, "%.*s/nr_compiler_crash", (int)(sl - pc), pc);   // (nr_fallback.h nr_fallback_compiler: counted with lost GPUs at the next start)
    const char *e = getenv("DM_NR_BADPIPE"); if (e && !strcmp(e, "0")) return;
    FILE *f = fopen(g_bad_path, "r"); char ln[80]; if (!f) return;
    while (fgets(ln, sizeof ln, f)) bp_add(&g_bad, ln);
    fclose(f);
    static const char *W[] = { "", "tried without the float rules", "tried without the float rules and the driver's optimizer", "left out (its draws skipped; DM_NR_BADPIPE=0 tries it)" };
    int left = 0; for (int i = 0; i < g_bad.n; i++) { int fm = bp_form_n(g_bad.e[i].n, N.props.vendorID == 0x13B5); left += fm == BP_SKIP;
        if (i < 16) NLOG("[RED] pipeline %s crashed the driver at %d earlier start%s: %s", g_bad.e[i].k, g_bad.e[i].n, g_bad.e[i].n == 1 ? "" : "s", W[fm]); }
    if (g_bad.n > 16) NLOG("[RED] %d pipelines in all crashed the driver at earlier starts (%d lines in %s): %d left out", g_bad.n, g_bad.lines, g_bad_path, left);
}
// the form a pipeline is made in (nr_badpipe.h). DM_NR_BADPIPE_FORM=1 / 2 (a test): every pipeline in that form
static int bad_form(const char *v, const char *f) {
    static int all = -1; if (all < 0) { const char *e = getenv("DM_NR_BADPIPE_FORM"); all = e ? atoi(e) : 0; if (all) NLOG("pipelines: all in form %d (DM_NR_BADPIPE_FORM)", all); }
    return g_bad.n ? bp_form_n(bp_crashes(&g_bad, v, f), N.props.vendorID == 0x13B5) | (all & 3) : all & 3;
}
static void bad_made(const char *v, const char *f, int form) {   // (the log says which form a driver takes: nothing else shows it)
    static _Atomic int n; if (g_bad.n && n++ < 16) NLOG("pipeline %s %s: made %s", v, f ? f : "-", form == BP_PLAIN ? "without the float rules" : "without the float rules and the driver's optimizer");
}
// Pipelines being made now, on any thread (Arceus #176 / #177: Arm's Mali driver compiles on its own "mali-compiler" thread while ours waits in vkCreate*Pipelines,
//   so the crashed thread had no names of its own and the same crash came back at every start). Used only when the crashed thread is a driver's compiler thread
#define NBUSY 8
static struct { const char *_Atomic v, *_Atomic f; } g_busy[NBUSY];
static int busy_enter(const char *v, const char *f) {
    for (int i = 0; i < NBUSY; i++) { const char *z = NULL; if (atomic_compare_exchange_strong(&g_busy[i].v, &z, v)) { atomic_store(&g_busy[i].f, f); return i; } }
    return -1;
}
static void busy_leave(int i) { if (i >= 0) { atomic_store(&g_busy[i].f, NULL); atomic_store(&g_busy[i].v, NULL); } }
static void bad_write(int fd, const char *v, const char *f) {
    if (!f) f = "-"; (void)!write(fd, v, strlen(v)); (void)!write(fd, " ", 1); (void)!write(fd, f, strlen(f)); (void)!write(fd, "\n", 1);
}
void nr_crash_pipeline_note(void) {   // (from the crash handler: open / write only)
    if (!g_bad_path[0]) return;
    int drv = 0;
    if (!t_bv) { char nm[17] = { 0 };
#ifdef __linux__
        prctl(PR_GET_NAME, (unsigned long)nm, 0, 0, 0);   // (a driver's compiler thread: mali-compiler, ...)
#endif
        for (int i = 0; nm[i] && i < 12; i++) if (!strncmp(nm + i, "compil", 6)) { drv = 1; break; }
        if (!drv) return; }
    int fd = open(g_bad_path, O_WRONLY | O_APPEND | O_CREAT, 0644); if (fd < 0) return;
    if (t_bv) bad_write(fd, t_bv, t_bf);
    else { const char *sv[NBUSY], *sf[NBUSY]; int ns = 0;   // (a pair being made on two threads counts as one crash)
        for (int i = 0; i < NBUSY; i++) { const char *v = atomic_load(&g_busy[i].v), *f = atomic_load(&g_busy[i].f); if (!v) continue;
            int dup = 0; for (int j = 0; j < ns; j++) if (sv[j] == v && sf[j] == f) dup = 1; if (dup) continue;
            sv[ns] = v; sf[ns++] = f; bad_write(fd, v, f); } }
    close(fd);
    // and a marker for the older-engine fallback (Arceus #192, a Mali-G925 on r49p1: the skip list learns one pipeline a start, and the next one crashed Arm's
    //   compiler at the following start, so the game never got in; the older engine played on that phone before). nr_fallback.h counts it like a lost GPU
    if (g_cc_path[0]) { int cf = open(g_cc_path, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (cf >= 0) { (void)!write(cf, "1\n", 2); close(cf); } }
}
// The file's own header, before the driver's data. The driver's header (vendor, device, pipelineCacheUUID) is not enough: some drivers keep their UUID across an
//   update (a system update with a new GPU driver, an updatable driver, a different custom driver build) and then crash reading the older driver's data. So the file
//   also names the driver version and the Android build (ro.build.fingerprint), and carries its size and a CRC of the data: a file written by another driver or
//   system, or cut short / damaged (a full storage, a kill during a save before the atomic rename was there), is left out instead of handed to the driver.
//   A file without this header (written by an earlier version) is still taken once, on the driver header check alone, and the next save writes the header
typedef struct { char magic[4]; uint32_t ver, drv, ven, dev, os; uint64_t size; uint32_t crc, pad; } pc_head;   // (40 bytes)
static uint32_t pcache_os(void) {
    static uint32_t h; if (h) return h;
    char fp[PROP_VALUE_MAX + 1] = "";
#ifdef __ANDROID__
    __system_property_get("ro.build.fingerprint", fp);
#endif
    h = (uint32_t)crc32(0, (const Bytef *)fp, (uInt)strlen(fp)) | 1; return h;
}
static void pcache_head(pc_head *ph, const void *d, size_t n) {
    memset(ph, 0, sizeof *ph); memcpy(ph->magic, "DMPC", 4); ph->ver = 1;
    ph->drv = N.props.driverVersion; ph->ven = N.props.vendorID; ph->dev = N.props.deviceID; ph->os = pcache_os();
    ph->size = n; ph->crc = (uint32_t)crc32(0, d, (uInt)n);
}
// And a marker beside the file while the driver reads it (<cache>.loading): a start that ended there (the driver crashed on the data) leaves it, and the next start
//   drops the cache and builds a new one, instead of crashing in the same place at every start
static void pcache_open(void) {
    bad_load();
    char path[1100], mark[1120] = ""; void *buf = NULL; const uint8_t *d = NULL; size_t n = 0; int legacy = 0;
    if (pcache_path(path, sizeof path)) {
        snprintf(mark, sizeof mark, "%s.loading", path);
        if (!access(mark, F_OK)) { NLOG("[RED] the last start ended while the driver read the pipeline cache: %s dropped, a new one is built", path); remove(path); remove(mark); }
        FILE *f = fopen(path, "rb");
        if (f) { fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f); if (l > 32) { buf = malloc((size_t)l); if (buf) n = fread(buf, 1, (size_t)l, f); } fclose(f); }
        d = buf;
        if (d && n >= sizeof(pc_head) && !memcmp(d, "DMPC", 4)) {
            pc_head ph, want; memcpy(&ph, d, sizeof ph); d += sizeof ph; n -= sizeof ph; pcache_head(&want, d, n);
            const char *why = ph.ver != 1 ? "another version's" : ph.size != n ? "cut short or damaged"
                : ph.ven != want.ven || ph.dev != want.dev ? "another GPU's" : ph.drv != want.drv ? "another driver version's" : ph.os != want.os ? "from before a system update"
                : ph.crc != want.crc ? "damaged" : NULL;
            if (why) { NLOG("pipeline cache %s is %s: not used (driver version %#x then, %#x now)", path, why, ph.drv, want.drv); n = 0; } }
        else if (d && n > 32 && (legacy = 1)) NLOG("pipeline cache %s has no header of ours (an earlier version's file): taken on the driver's header, saved with ours next time", path);
        if (d && n > 32) { const uint8_t *h = d; uint32_t hs, ver, ven, dev; memcpy(&hs, h, 4); memcpy(&ver, h + 4, 4); memcpy(&ven, h + 8, 4); memcpy(&dev, h + 12, 4);
            if (hs < 32 || hs > n || ver != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || ven != N.props.vendorID || dev != N.props.deviceID || memcmp(h + 16, N.props.pipelineCacheUUID, 16)) {
                NLOG("pipeline cache %s is another GPU's or driver's: not used", path); n = 0; } }
        else n = 0; }
    if (!n) d = NULL;
    int mk = n ? open(mark, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1; if (mk >= 0) { (void)!write(mk, "1\n", 2); close(mk); }
    VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = n, .pInitialData = d };
    if (nrv.vkCreatePipelineCache(N.dev, &ci, NULL, &g_pcache)) { ci.initialDataSize = 0; ci.pInitialData = NULL; n = 0; nrv.vkCreatePipelineCache(N.dev, &ci, NULL, &g_pcache); }
    free(buf);
    size_t have = 0; if (g_pcache) nrv.vkGetPipelineCacheData(N.dev, g_pcache, &have, NULL);
    if (mk >= 0) remove(mark);
    g_pc_disk = n && !legacy ? have : 0;   // (a file without our header counts as not saved: the first save writes it with the header, even when the cache did not grow)
    if (n) NLOG("pipeline cache read: %.1f MB", n / 1048576.0);
    prewarm_start(); area_start();
}
void nr_cache_save(void) {   // (the app going to the background: rsel_select.c's nvn_vk_cache_save)
    char path[1100]; if (!g_pcache || !N.dev || !pcache_path(path, sizeof path)) return;
    pthread_mutex_lock(&g_pc_mu);
    size_t n = 0; void *d = NULL;
    if (!nrv.vkGetPipelineCacheData(N.dev, g_pcache, &n, NULL) && n && n != g_pc_disk && (d = malloc(n)) && !nrv.vkGetPipelineCacheData(N.dev, g_pcache, &n, d)) {
        char tmp[1110]; snprintf(tmp, sizeof tmp, "%s.tmp", path); FILE *f = fopen(tmp, "wb");
        pc_head ph; pcache_head(&ph, d, n);
        if (f) { int ok = fwrite(&ph, sizeof ph, 1, f) == 1 && fwrite(d, 1, n, f) == n; ok &= !fclose(f); if (ok && !rename(tmp, path)) { g_pc_disk = n; NLOG("pipeline cache saved: %.1f MB", n / 1048576.0); } else remove(tmp); } }
    free(d); pthread_mutex_unlock(&g_pc_mu);
}
// Saved during play too, on a helper thread: after each 32 new pipelines, at most once every 15 s. A run that ends without going to the background
// (killed, crashed, force-stopped as the tests do) kept nothing before, so the next run compiled the same pipelines again on the render thread.
// (The cache needs no lock of ours against pipelines being made: Vulkan pipeline caches are synchronized inside the driver.)
static void *pcache_save_main(void *a) { (void)a; nr_cache_save(); return NULL; }   // (nr_cache_save takes g_pc_mu: two saves never overlap)
static void pcache_note_new(void) {   // (pipelines are made on several threads: the count and the time are swapped atomically, so one thread starts each save)
    static int news; static int64_t last;
    if (__atomic_add_fetch(&news, 1, __ATOMIC_RELAXED) < 32) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t now = ts.tv_sec, was = __atomic_load_n(&last, __ATOMIC_RELAXED);
    if (was && now - was < 15) return;
    if (!__atomic_compare_exchange_n(&last, &was, now, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&news, 0, __ATOMIC_RELAXED);
    pthread_t t; if (!pthread_create(&t, NULL, pcache_save_main, NULL)) pthread_detach(t);
}
static VkBlendFactor bfac(int f) {
    switch (f) { case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE; case 3: return VK_BLEND_FACTOR_SRC_COLOR; case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 5: return VK_BLEND_FACTOR_SRC_ALPHA; case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; case 7: return VK_BLEND_FACTOR_DST_ALPHA; case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 9: return VK_BLEND_FACTOR_DST_COLOR; case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR; case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR; case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR; case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA; case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
        case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR; case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendFactor bfac_dev(int f) {   // without dual-source blending the second output's factor becomes the first's
    VkBlendFactor v = bfac(f);
    if (N.dual_src || v < VK_BLEND_FACTOR_SRC1_COLOR || v > VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA) return v;
    NRED_ONCE(42, "dual-source blending without the feature: the first output's factor instead");
    return v == VK_BLEND_FACTOR_SRC1_COLOR ? VK_BLEND_FACTOR_SRC_COLOR : v == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR ? VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR : v == VK_BLEND_FACTOR_SRC1_ALPHA ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
}
static VkBlendOp bop(int e) { switch (e) { case 2: return VK_BLEND_OP_SUBTRACT; case 3: return VK_BLEND_OP_REVERSE_SUBTRACT; case 4: return VK_BLEND_OP_MIN; case 5: return VK_BLEND_OP_MAX; } return VK_BLEND_OP_ADD; }

// the fragment module a pipeline gets: inputs the vertex stage never writes become (0, 0, 0, 1) (the Switch reads that; Vulkan refuses the pipeline), and float
// outputs into integer colour targets hand over their bits as integers (the translated shaders write an integer target's bits through a float output: the outline
// IDs and packed normals). A variant per shader, dropped inputs and integer targets, kept
// NVN's alpha test (nr_spv_alpha.h): on by default, DM_NR_ALPHA_TEST=0 leaves it out (every fragment drawn, as before 12-10)
int nr_alpha_test_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_ALPHA_TEST"); v = !(e && *e == '0'); NLOG("alpha test: %s", v ? "drawn (the game's function and reference written into its pixel shaders; DM_NR_ALPHA_TEST=0 off)" : "left out (DM_NR_ALPHA_TEST=0)"); } return v; }
static _Atomic unsigned g_alpha_n;
static VkShaderModule frag_module_(nr_shader *fs, uint64_t written, const uint32_t cfmt[8], int af);
static VkShaderModule frag_module(nr_shader *fs, uint64_t written, const uint32_t cfmt[8], int af) {   // (under a lock: pipelines are made on several threads, and the list of variants is shared)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pthread_mutex_lock(&mu); VkShaderModule m = frag_module_(fs, written, cfmt, af); pthread_mutex_unlock(&mu); return m;
}
// af: the alpha test's NVN function (1-7; 0 none), its reference the pipeline's specialization constant NR_ALPHA_SPEC
static VkShaderModule frag_module_(nr_shader *fs, uint64_t written, const uint32_t cfmt[8], int af) {
    uint64_t drop = fs->in_mask & ~written; uint32_t um = 0, sm = 0;
    for (int i = 0; i < 8; i++) { int c = cfmt[i] ? nr_fmt_is_int((VkFormat)cfmt[i]) : 0; if (c && fs->out_cls[i] == 0) { if (c == 1) um |= 1u << i; else sm |= 1u << i; } }
    if ((um | sm) & 1) af = 0;   // (an integer target at 0: no alpha to test)
    if ((!drop && !um && !sm && !af) || !fs->code) return fs->mod;
    fvar *v = fs->fv; while (v && !(v->drop == drop && v->um == um && v->sm == sm && v->af == af)) v = v->next;
    if (v && (v->m || v->base)) return v->m ? v->m : fs->mod;   // (else its module went with the shader's: made again)
    uint32_t *code = fs->code; size_t nw = fs->nw; uint32_t *own = NULL;
    if (drop) { size_t n2; uint32_t *c2 = spv_drop_inputs(code, nw, drop, &n2); if (c2) { own = c2; code = c2; nw = n2; } }
    if (um | sm) { size_t n2; uint32_t *c2 = spv_int_outputs(code, nw, um, sm, &n2); if (c2) { free(own); own = c2; code = c2; nw = n2; } else NRED_ONCE(45, "shader %s: float outputs into integer targets could not be rewritten", fs->hex); }
    if (af) { size_t n2; uint32_t *c2 = spv_alpha_test(code, nw, af, &n2);
        if (c2) { free(own); own = c2; code = c2; nw = n2; unsigned n = ++g_alpha_n; if (n == 1 || n == 16 || n == 128) NLOG("alpha test: %u pixel shader variants made so far (the last: %s, function %d)", n, fs->hex, af); }
        else NRED_ONCE(262, "shader %s: under an alpha test with no float colour output 0 to read: the test left out", fs->hex); }
    VkShaderModule m = VK_NULL_HANDLE;
    if (own) { spv_dump(own, nw * 4); VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = own }; if (nrv.vkCreateShaderModule(N.dev, &ci, NULL, &m)) m = VK_NULL_HANDLE; free(own); }
    if (getenv("DM_NR_LOGVAR")) NLOG("fragment %s variant: inputs dropped %#llx, uint outputs %#x, sint outputs %#x", fs->hex, (unsigned long long)drop, um, sm);
    if (!v) { v = calloc(1, sizeof *v); v->drop = drop; v->um = um; v->sm = sm; v->af = af; v->next = fs->fv; fs->fv = v; }
    v->m = m; v->base = !m; return m ? m : fs->mod;
}
// a vertex format of the same size and components in the numeric type an input wants (0 float, 1 unsigned, 2 signed); as it is when there is none
static VkFormat vfmt_class(VkFormat f, int cls) {
    if (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT) { int fi = (int)(f - VK_FORMAT_R32_UINT), base = fi / 3 * 3, want = cls == 0 ? 2 : cls == 1 ? 0 : 1; return (VkFormat)(VK_FORMAT_R32_UINT + base + want); }
    static const VkFormat U[] = { VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT };
    static const VkFormat I[] = { VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT };
    for (int i = 0; i < 8; i++) if (U[i] == f || I[i] == f) return cls == 1 ? U[i] : cls == 2 ? I[i] : f;
    return f;
}
static int vfmt_int(VkFormat f) {   // 1 an 8 / 16-bit UINT vertex format, 2 SINT, 0 other
    switch (f) { case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT:
                 case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT: return 1;
                 case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT:
                 case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT: return 2; default: return 0; }
}
// 8 / 16-bit integer vertex formats under float shader inputs (no format hands a float input the same bits): read as integers and bitcast in the vertex shader
// (nvn_spv.c spv_vin_raw), as the older engine does on Arm's GPUs (nvn_vk.c intbits: the Mali white picture); DM_VK_VFMT_INTBITS=1 / 0 on any GPU / off
static int intbits_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_VFMT_INTBITS"); v = e && *e ? *e != '0' : N.props.vendorID == 0x13B5;
    NLOG("vertex attributes: 8 / 16-bit integer formats under float inputs %s", v ? "read as integers and bitcast in the vertex shader" : "left as they are (Arm's GPUs only; DM_VK_VFMT_INTBITS=1 on any)"); } return v; }
// Vertex outputs the fragment stage never reads, dropped (spv_drop_outputs): on every GPU, DM_NR_VDROP=0 off. The game's vertex shaders write every attribute
//   their material might need (nine vec4 in Pikachu's); a pipeline whose fragment shader reads fewer then has no varying memory spent on the rest (Mali writes
//   each one out per vertex). The picture cannot change: what is dropped is never read
static int vdrop_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_VDROP"); v = !(e && *e == '0'); } return v; }
static _Atomic unsigned g_vdrop_n, g_vdrop_slots;
// the vertex module variant a pipeline gets: integer reads (um / sm) and dropped outputs (drop), made once per combination, kept per shader (16 at most:
//   past that a drop-only variant is not made, the shader's own module serves; an integer-read one is made and not kept, as before)
static VkShaderModule vraw_module(nr_shader *vs, int gl, uint32_t um, uint32_t sm, uint64_t drop, int lay) {   // (under g_vrmu: pipelines are made on several threads)
    static pthread_mutex_t g_vrmu = PTHREAD_MUTEX_INITIALIZER; VkShaderModule m = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_vrmu);
    int at = 0; while (at < vs->nvraw && !(vs->vraw[at].um == um && vs->vraw[at].sm == sm && vs->vraw[at].gl == gl && vs->vraw[at].drop == drop && vs->vraw[at].lay == lay)) at++;
    if (at < vs->nvraw && !vs->vraw[at].gone) { m = vs->vraw[at].m; pthread_mutex_unlock(&g_vrmu); return m; }   // (gone: its module went with the shader's, made again)
    if (at == vs->nvraw && !(um | sm) && !lay && vs->nvraw >= 16) { pthread_mutex_unlock(&g_vrmu); return VK_NULL_HANDLE; }
    const uint32_t *c = gl ? vs->glcode : vs->vcode; size_t cw = gl ? vs->glnw : vs->vnw, nw = 0; uint32_t *rc = NULL;
    if (c && (um | sm)) { rc = spv_vin_raw(c, cw, 0, um, sm, &nw); if (!rc) NRED_ONCE(147, "vertex shader %s: integer-read variant not made: the integer formats read as they are", vs->hex); }
    if (c && drop) { size_t n2; uint32_t *d = spv_drop_outputs(rc ? rc : c, rc ? nw : cw, drop, &n2);
        if (d) { free(rc); rc = d; nw = n2; g_vdrop_n++; g_vdrop_slots += (unsigned)__builtin_popcountll(drop);
                 unsigned n = g_vdrop_n; if (n == 16 || n == 256 || n == 2048) NLOG("vertex shaders: %u pipelines' variants without the outputs their fragment shader never reads (%.1f slots each)", n, (double)g_vdrop_slots / n); } }
    if (c && lay) { size_t n2; uint32_t *d = spv_layer_out(rc ? rc : c, rc ? nw : cw, NR_LAYER_SPEC, &n2); free(rc); rc = d; nw = n2;   // (no variant: no module, the pipeline is not made)
        if (!d) NRED_ONCE(218, "vertex shader %s: its gl_Layer variant not made", vs->hex); }
    if (rc) { VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = rc }; spv_dump(rc, nw * 4); if (nrv.vkCreateShaderModule(N.dev, &ci, NULL, &m)) m = VK_NULL_HANDLE; free(rc); }
    if (at < 16) { vs->vraw[at].um = um; vs->vraw[at].sm = sm; vs->vraw[at].gl = gl; vs->vraw[at].lay = lay; vs->vraw[at].drop = drop; vs->vraw[at].m = m; vs->vraw[at].gone = 0; if (at == vs->nvraw) vs->nvraw++; }
    pthread_mutex_unlock(&g_vrmu);
    return m;
}
// (gr_vk.c DM_GR_LAYERED: asked before a draw goes into a layered pass, so a shader whose variant cannot be made ends that pass instead of drawing on layer 0)
int nr_vs_layer_ok(struct nr_shader *vs) {
    if (!vs || !N.out_layer) return 0;
    if (!vs->lay_ok) { if (!nr_code_hold(vs)) return 0; size_t n = 0; uint32_t *d = vs->vcode ? spv_layer_out(vs->vcode, vs->vnw, NR_LAYER_SPEC, &n) : NULL; uint32_t *g = d && vs->glcode ? spv_layer_out(vs->glcode, vs->glnw, NR_LAYER_SPEC, &n) : NULL;
        vs->lay_ok = d && (!vs->glcode || g) ? 1 : -1; free(d); free(g); nr_code_let(vs); }
    return vs->lay_ok > 0;
}
static __thread uint32_t t_pso_us;   // the last build on this thread (0: none)
static uint64_t pso_clock(void);
static VkPipeline pso_make_(const nr_pkey *k);
static VkPipeline pso_make(const nr_pkey *k) {   // (its shaders' code and modules there until it is made)
    int n = 0; while (n < 5 && nr_code_hold(k->prog->sh[n])) n++; VkPipeline p = n == 5 ? pso_make_(k) : VK_NULL_HANDLE; while (n) nr_code_let(k->prog->sh[--n]); return p;
}
static VkPipeline pso_make_(const nr_pkey *k) {
    { static int lk = -1; if (lk < 0) lk = getenv("DM_NR_LOGPSO") != NULL;   // (diagnosis: each new pipeline's key, to compare the game renderer's with the native renderer's)
      if (lk) NLOG("pso: cfmt %u %u %u %u dfmt %u topo %u poly %u cull %u front %u clamp %u discard %u dz %u a2c %u blend %#x dt %u dw %u dcmp %u st %u chmask %#x tfcap %u fs %s colors %#x/%u", k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3], k->dfmt, k->topo, k->poly, k->cull, k->front, k->clamp, k->discard, k->depth_zero, k->a2c, k->blend_en, k->dt, k->dw, k->dcmp, k->st, k->chmask, k->tfcap, k->prog && k->prog->sh[1] ? k->prog->sh[1]->hex : "-", k->prog && k->prog->sh[1] ? k->prog->sh[1]->color_mask : 0, k->prog && k->prog->sh[1] ? k->prog->sh[1]->color_known : 0); }
    nr_prog *pr = k->prog; nr_shader *vs = pr->sh[0], *fs = k->tfcap ? NULL : pr->sh[1];   // (a capture never runs the game's fragment shader)
    if (!vs) return VK_NULL_HANDLE;
    // a pipeline that crashed the driver's compiler at an earlier start (nr_badpipe.h): in a plainer form, or not at all
    pthread_once(&g_pc_once, pcache_open);
    int form = bad_form(vs->hex, pr->sh[1] ? pr->sh[1]->hex : NULL); if (form == BP_SKIP) return VK_NULL_HANDLE;
    nr_shader *sh[5]; for (int i = 0; i < 5; i++) { sh[i] = pr->sh[i]; if (form && sh[i]) { nr_shader *p = shader_plain(sh[i]); if (p) sh[i] = p; } }
    vs = sh[0]; if (fs) fs = sh[1];
    int glv = !k->tfcap && !N.clip_control && !k->depth_zero && vs->glmod && !sh[2] && !sh[3] && !sh[4];   // (the vertex stage's GL-depth variant, chosen below)
    const spv_input *vin = glv && vs->nglin > 0 ? vs->glin : vs->in; int nvin = glv && vs->nglin > 0 ? vs->nglin : vs->nin;   // (the inputs of the vertex code used)
    uint32_t raw_u = 0, raw_s = 0;   // (locations whose integer format goes under a float input: the integer-read variant)
    VkVertexInputBindingDescription vb[17]; VkVertexInputAttributeDescription va[32]; VkVertexInputBindingDivisorDescriptionEXT vd[16]; uint32_t nvb = 0, nva = 0, nvd = 0, have = 0;
    for (uint32_t loc = 0; loc < 32; loc++) { if (!k->attr[loc].used) continue;
        uint32_t b = k->attr[loc].bind;
        VkFormat af = (VkFormat)k->attr[loc].fmt;
        for (int i = 0; i < nvin; i++) if (vin[i].location == loc) {
            if (glv) af = vfmt_class(af, vin[i].sclass);   // (the variant's own input types)
            int ik = vfmt_int(af); if (vin[i].sclass == 0 && ik && !k->tfcap && intbits_on()) { if (ik == 1) raw_u |= 1u << loc; else raw_s |= 1u << loc; }
            break; }
        va[nva++] = (VkVertexInputAttributeDescription){ loc, b, af, b == 16 ? 0 : k->attr[loc].off };
        if (have >> b & 1) continue; have |= 1u << b;
        vb[nvb++] = (VkVertexInputBindingDescription){ b, b == 16 ? 0 : k->stride[b], b != 16 && k->attr[loc].inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX };
        if (b != 16 && k->attr[loc].inst && k->attr[loc].div > 1) { if (N.divisor) vd[nvd++] = (VkVertexInputBindingDivisorDescriptionEXT){ b, k->attr[loc].div }; else NRED_ONCE(43, "instance divisor without VK_EXT_vertex_attribute_divisor"); } }
    VkPipelineVertexInputDivisorStateCreateInfoEXT vds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, .vertexBindingDivisorCount = nvd, .pVertexBindingDivisors = vd };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = nvd ? &vds : NULL, .vertexBindingDescriptionCount = nvb, .pVertexBindingDescriptions = vb, .vertexAttributeDescriptionCount = nva, .pVertexAttributeDescriptions = va };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = (VkPrimitiveTopology)k->topo,
        .primitiveRestartEnable = k->topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || k->topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || k->topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN };
    VkPipelineViewportDepthClipControlCreateInfoEXT dcc = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, .negativeOneToOne = !k->depth_zero };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .pNext = N.clip_control && !k->depth_zero ? &dcc : NULL, .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .depthClampEnable = k->clamp && N.depth_clamp, .rasterizerDiscardEnable = k->discard,
        .polygonMode = !N.nonsolid ? VK_POLYGON_MODE_FILL : k->poly == 1 ? VK_POLYGON_MODE_LINE : k->poly == 2 ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL,
        .cullMode = k->cull, .frontFace = (VkFrontFace)k->front, .depthBiasEnable = VK_TRUE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1),
        .alphaToCoverageEnable = k->a2c && fs && !k->discard && fs->out_cls[0] != 255 };   // (alpha to coverage needs an output at location 0 to take the alpha from, VUID 08891)
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = k->dt, .depthWriteEnable = k->dw, .depthCompareOp = (VkCompareOp)k->dcmp, .stencilTestEnable = k->st,
        .front = { (VkStencilOp)k->sop[0][0], (VkStencilOp)k->sop[0][1], (VkStencilOp)k->sop[0][2], (VkCompareOp)k->sop[0][3], 0, 0, 0 },
        .back = { (VkStencilOp)k->sop[1][0], (VkStencilOp)k->sop[1][1], (VkStencilOp)k->sop[1][2], (VkCompareOp)k->sop[1][3], 0, 0, 0 } };
    VkPipelineColorBlendAttachmentState cb[8]; uint32_t ncb = 0; VkFormat cf[8];
    for (int i = 0; i < 8; i++) if (k->cfmt[i]) ncb = (uint32_t)i + 1;
    for (uint32_t i = 0; i < ncb; i++) {
        cf[i] = (VkFormat)k->cfmt[i]; memset(&cb[i], 0, sizeof cb[i]);
        uint32_t m = k->chmask >> (4 * i) & 0xf;
        if (fs && fs->color_known && !(fs->color_mask >> i & 1)) m = 0;   // (an output the shader never writes: the target keeps its content, as on the Switch)
        cb[i].colorWriteMask = cf[i] ? m : 0;
        blend_st bl; memcpy(&bl, &k->blend[i], sizeof bl);
        if ((k->blend_en >> i & 1) && m && cf[i] && !nr_fmt_is_int(cf[i])) { cb[i].blendEnable = VK_TRUE;
            cb[i].srcColorBlendFactor = bfac_dev(bl.src_rgb); cb[i].dstColorBlendFactor = bfac_dev(bl.dst_rgb); cb[i].srcAlphaBlendFactor = bfac_dev(bl.src_a); cb[i].dstAlphaBlendFactor = bfac_dev(bl.dst_a);
            cb[i].colorBlendOp = bop(bl.eq_rgb); cb[i].alphaBlendOp = bop(bl.eq_a); }
    }
    // (no independent blending: every attachment takes one state. The first slot WITH a target gives it (12-10): before, slot 0's, whose write mask is 0 when it
    //   has no target, so Legends: Arceus's G-buffer passes (slot 0 unset, the targets in slots 1..3) would have written no colour at all on such a device)
    if (!N.ind_blend && ncb > 1) { uint32_t f0 = 0; while (f0 < ncb && !cf[f0]) f0++; if (f0 == ncb) f0 = 0; for (uint32_t i = 0; i < ncb; i++) if (i != f0) cb[i] = cb[f0]; }
    VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .logicOpEnable = k->logic_en && N.logic_op, .logicOp = (VkLogicOp)k->logic_op, .attachmentCount = ncb, .pAttachments = cb };
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                             VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = N.vrs ? 8 : 7, .pDynamicStates = dyn };   // (N.vrs: the shading rate too, set at each command buffer's start and per pass, gr_vk.c)
    VkPipelineShaderStageCreateInfo st[5]; uint32_t nst = 0; uint64_t written = vs->out_mask;
    int af = nr_alpha_test_on() && k->pad_[2] >= 1 && k->pad_[2] <= 7 ? k->pad_[2] : 0; uint32_t aref = k->aref; VkSpecializationMapEntry ame = { NR_ALPHA_SPEC, 0, 4 }; VkSpecializationInfo asi = { 1, &ame, 4, &aref };   // (the alpha test's reference)
    uint32_t lval = k->pad_[1] ? (uint32_t)k->pad_[1] - 1 : 0; VkSpecializationMapEntry lme = { NR_LAYER_SPEC, 0, 4 }; VkSpecializationInfo lsi = { 1, &lme, 4, &lval };   // (DM_GR_LAYERED)
    int lgrp = k->pad_[1] >= 0x80; int32_t lbv = (int32_t)(k->pad_[1] & 0x7f) * nr_layer_cap(); VkSpecializationMapEntry lbe = { SPV_LAYER_BIAS_SPEC_ID, 0, 4 }; VkSpecializationInfo lbsi = { 1, &lbe, 4, &lbv };   // (a layered pass's group: nr_layer_cap)
    for (int i = 2; i <= 4; i++) if (sh[i]) written = sh[i]->out_mask;   // (the last stage before the fragment one)
    if (k->tfcap == 2) {   // a capture as points (nr_tfp.c): the point variant, and the fragment shader copying its outputs into the targets
        VkShaderModule f = nr_tfp_frag(k->pad_[0]); if (!vs->ptsmod || !f) return VK_NULL_HANDLE;
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs->ptsmod, .pName = "main" };
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = f, .pName = "main" };
    } else
    if (k->tfcap) {   // a capture: the vertex stage's variant alone
        if (!vs->tfmod) return VK_NULL_HANDLE;
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs->tfmod, .pName = "main" };
    } else
    for (int i = 0; i < 5; i++) { nr_shader *s = sh[i]; if (!s || (i == 1 && k->discard)) continue;
        if ((i == 2 && !N.geom) || ((i == 3 || i == 4) && !N.tess)) { NRED_ONCE(44, "a program with a geometry / tessellation stage this device lacks: not drawn"); return VK_NULL_HANDLE; }
        VkShaderModule m = i == 1 ? frag_module(s, written, k->cfmt, af) : s->mod;
        if (i == 0 && glv) m = s->glmod;   // (GL depth on a GPU without clip control: the vertex stage's variant)
        int lay = i == 0 && k->pad_[1] && !lgrp && !sh[2] && !sh[3] && !sh[4];   // (DM_GR_LAYERED: the draw's layer from the specialization constant)
        if (i == 0) { uint64_t vdrop = 0;   // (outputs the fragment stage never reads; a program with tessellation / geometry stages keeps them all)
            if (vdrop_on() && sh[1] && !k->discard && !sh[2] && !sh[3] && !sh[4]) vdrop = s->out_mask & ~sh[1]->in_mask;
            if (raw_u | raw_s | vdrop | lay) { VkShaderModule rm = vraw_module(s, glv, raw_u, raw_s, vdrop, lay); if (rm) m = rm; else if (lay) return VK_NULL_HANDLE; } }   // (its integer-read / fewer-outputs / layer variant)
        if (i == 0 && k->pad_[1] && !lgrp && !lay) { NRED_ONCE(219, "DM_GR_LAYERED: a layered draw with geometry / tessellation stages: not drawn"); return VK_NULL_HANDLE; }
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = s->vkstage, .module = m, .pName = "main", .pSpecializationInfo = lay ? &lsi : i == 1 && af ? &asi : lgrp && i != 1 ? &lbsi : NULL }; }
    VkPipelineTessellationStateCreateInfo ts = { .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = 3 };
    VkFormat dsf = (VkFormat)k->dfmt;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = ncb, .pColorAttachmentFormats = cf,
        .depthAttachmentFormat = nr_fmt_depth(dsf) ? dsf : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = nr_fmt_stencil(dsf) ? dsf : VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = nst, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pTessellationState = sh[3] ? &ts : NULL, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &bs, .pDynamicState = &dy, .layout = pr->pl };
    if (nr_rp_on()) {   // render passes in place of dynamic rendering (nr_rp.c): made against the compatible pass of the same shape
        uint32_t kc[8] = { 0 }; for (uint32_t i = 0; i < ncb; i++) kc[i] = (uint32_t)cf[i];
        gi.pNext = NULL; gi.subpass = 0; gi.renderPass = nr_rp_compat(kc, ncb, (uint32_t)dsf, (uint32_t)ms.rasterizationSamples);
        if (!gi.renderPass) return VK_NULL_HANDLE; }
    if (form == BP_NOOPT) gi.flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;
    t_bv = pr->sh[0]->hex; t_bf = pr->sh[1] ? pr->sh[1]->hex : NULL; int busy = busy_enter(t_bv, t_bf);
    VkPipelineCache pc = form == BP_NOOPT ? VK_NULL_HANDLE : g_pcache;   // (vk_quirks.h Q_PCACHE_GAPS_OFF, PowerVR: a pipeline with a colour gap made without the cache, its driver crashes otherwise; the older engine's rule,
    //   here with dynamic rendering too, which this renderer uses on PowerVR: Galar #431, BXM-8-256, PVRSRVSubAllocDeviceMemMIW from pso_make. DM_VK_PCACHE_GAPS_OFF decides)
    { static int gaps = -1; if (gaps < 0) { const char *e = getenv("DM_VK_PCACHE_GAPS_OFF"); gaps = nr_qnote(Q_PCACHE_GAPS_OFF, e ? atoi(e) != 0 : nr_q(Q_PCACHE_GAPS_OFF), e != NULL); }
      if (gaps && pc) for (uint32_t i = 0; i < ncb; i++) if (!cf[i]) { pc = VK_NULL_HANDLE; break; } }
    VkPipeline p = VK_NULL_HANDLE; VkResult r = nrv.vkCreateGraphicsPipelines(N.dev, pc, 1, &gi, NULL, &p);
    t_bv = t_bf = NULL; busy_leave(busy);
    if (r) { NLOG("[RED] pipeline (vertex %s, fragment %s) not made (%d)", vs->hex, sh[1] ? sh[1]->hex : "-", r); return VK_NULL_HANDLE; }
    if (form) bad_made(vs->hex, sh[1] ? sh[1]->hex : NULL, form);
    return p;
}
typedef struct pent { nr_pkey k; VkPipeline p; int pending; struct pent *next; uint64_t last; } pent;   // (pending: a worker is making it, async_push; last: pso_lru.h's stamp, the cap)
static uint64_t pso_now1(void);           // (the cap's clock: the present after now)
static _Atomic uint32_t g_pso_evgen;      // (moves when the cap destroyed pipelines: every thread's last-pipeline memory is void)
enum { PHASH = 8192 };
static pent *g_ps[PHASH];
_Static_assert(sizeof(nr_pkey) % 8 == 0, "nr_pkey is hashed 8 bytes at a time");
static uint32_t key_hash(const nr_pkey *k) {   // (8 bytes a step: the key is ~720 bytes and hashed on every draw)
    const uint64_t *w = (const uint64_t *)k; uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof *k / 8; i++) { h ^= w[i]; h *= 0x100000001b3ull; h ^= h >> 29; }
    return (uint32_t)(h ^ h >> 32);
}
static uint64_t g_npso;
// Pipelines made and the time spent making them, for the game layer's long-frame log (hle_nvn.c "new pipelines N, X ms": rsel_select.c's mtl_create_stats /
// mtl_create_ns). Before these the native renderer left the log's numbers unset (garbage). No shader libraries here: lib is always 0.
static uint64_t g_pso_made, g_pso_ns;
static uint64_t pso_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static __thread int t_prewarm;          // (the pre-build thread: its pipelines are not the frame's, and they are in the list already)
static void pso_count(uint64_t t0) { if (t_prewarm) return; __atomic_add_fetch(&g_pso_ns, pso_clock() - t0, __ATOMIC_RELAXED); __atomic_add_fetch(&g_pso_made, 1, __ATOMIC_RELAXED); }
void nr_create_stats(uint64_t *lib, uint64_t *pso) { if (lib) *lib = 0; if (pso) *pso = __atomic_load_n(&g_pso_made, __ATOMIC_RELAXED); }
void nr_create_ns(uint64_t *lib, uint64_t *pso) { if (lib) *lib = 0; if (pso) *pso = __atomic_load_n(&g_pso_ns, __ATOMIC_RELAXED); }
void nr_pso_stats(uint64_t *made, uint64_t *ns);   // (gr_exec.c: how much of a long submission was new pipelines)
void nr_pso_stats(uint64_t *made, uint64_t *ns) { *made = __atomic_load_n(&g_pso_made, __ATOMIC_RELAXED); *ns = __atomic_load_n(&g_pso_ns, __ATOMIC_RELAXED); }
static VkPipeline nr_pso_find(const nr_pkey *k);
static __thread nr_pkey t_lastk; static __thread VkPipeline t_lastp; static __thread int t_last_ok; static __thread uint32_t t_last_gen;   // (the last pipeline this thread got: most draws repeat the state before them)
// draws left out on a drawing thread for want of a pipeline (still being made): the stores-left-out learning (nr_exec.c st_warm) holds while they happen
static uint64_t g_pso_absent;
uint64_t nr_pso_absent(void) { return __atomic_load_n(&g_pso_absent, __ATOMIC_RELAXED); }
uint32_t nr_pso_gen(void) { return atomic_load_explicit(&g_pso_evgen, memory_order_acquire); }
VkPipeline nr_pso_get(const nr_pkey *k) {
    uint32_t gen = atomic_load_explicit(&g_pso_evgen, memory_order_acquire);
    if (t_last_ok && t_last_gen == gen && !memcmp(&t_lastk, k, sizeof *k)) return t_lastp;
    VkPipeline r = nr_pso_find(k);
    if (!r && !t_prewarm) __atomic_add_fetch(&g_pso_absent, 1, __ATOMIC_RELAXED);
    if (r) { t_lastk = *k; t_lastp = r; t_last_ok = 1; t_last_gen = gen; }   // (a pipeline still being made is not remembered: asked again next time)
    return r;
}
// ---------- The pipeline list and the pre-build (nr_pipelines.bin beside the pipeline cache; DM_NR_PLIST=<path>, "0": off) ----------
// Why: entering the field on the S25+ built 258 pipelines and loaded their shaders inside one 288 ms frame (fix22, 12-01; the older engine's frame there was
// 73 ms: it builds its list at boot). Each pipeline made in play is written here as its shaders' keys and its state (no game code: hashes and Vulkan state);
// at the next start a thread of low priority loads those shaders and makes those pipelines while the game boots, so the draws find them made. The record holds
// sizeof(nr_pkey) as its version: a build with another key layout reads nothing and starts a new list.
typedef struct { uint32_t magic, ver; uint8_t sk[6][8]; uint8_t has, pad_[7]; nr_pkey k; } plist_rec;
enum { PLIST_MAGIC = 0x4c50524eu };   // "NRPL"

static FILE *g_plf; static pthread_mutex_t g_plmu = PTHREAD_MUTEX_INITIALIZER; static int g_pl_off;
static int plist_path(char *out, size_t n) {
    const char *e = getenv("DM_NR_PLIST"); if (e) { if (!*e || !strcmp(e, "0")) return 0; snprintf(out, n, "%s", e); return 1; }
    char pc[1100]; if (!pcache_path(pc, sizeof pc)) return 0;
    char *sl = strrchr(pc, '/'); size_t at = sl ? (size_t)(sl + 1 - pc) : 0; snprintf(out, n, "%.*snr_pipelines.bin", (int)at, pc); return 1;
}
// The list in memory (read whole at the start, before anything is added) and a set of its records' hashes: a pipeline already listed is not written again,
// even when the draws make it before the pre-build gets to it (a run then added a third of the list again on the PC)
static plist_rec *g_pl; static size_t g_npl;
static uint64_t *g_plset; static size_t g_plcap, g_plused;
static uint64_t rec_hash(const plist_rec *r) { const uint8_t *b = (const uint8_t *)r; uint64_t h = 0xcbf29ce484222325ull; for (size_t i = 0; i < sizeof *r; i++) { h ^= b[i]; h *= 0x100000001b3ull; } return h ? h : 1; }
static int plset_add(uint64_t h) {   // 1: added; 0: there already (under g_plmu)
    if (g_plused * 2 >= g_plcap) { size_t nc = g_plcap ? g_plcap * 2 : 8192; uint64_t *ns = calloc(nc, 8); if (!ns) return 1;
        for (size_t i = 0; i < g_plcap; i++) if (g_plset[i]) { size_t j = g_plset[i] & (nc - 1); while (ns[j]) j = (j + 1) & (nc - 1); ns[j] = g_plset[i]; }
        free(g_plset); g_plset = ns; g_plcap = nc; }
    size_t j = h & (g_plcap - 1); while (g_plset[j]) { if (g_plset[j] == h) return 0; j = (j + 1) & (g_plcap - 1); }
    g_plset[j] = h; g_plused++; return 1;
}
static void rec_of(plist_rec *r, const nr_pkey *k) {
    memset(r, 0, sizeof *r); r->magic = PLIST_MAGIC; r->ver = (uint32_t)sizeof(nr_pkey);
    for (int st = 0; st < 6; st++) if (k->prog->sh[st]) { memcpy(r->sk[st], k->prog->sh[st]->key, 8); r->has |= (uint8_t)(1u << st); }
    r->k = *k; r->k.prog = NULL;
}
static void plist_add(const nr_pkey *k) {
    if (t_prewarm || g_pl_off || !k->prog) return;
    plist_rec r; rec_of(&r, k); uint64_t h = rec_hash(&r);
    pthread_mutex_lock(&g_plmu);
    if (plset_add(h)) {
        if (!g_plf) { char p[1200]; if (!plist_path(p, sizeof p) || !(g_plf = fopen(p, "ab"))) g_pl_off = 1; }
        if (g_plf) { fwrite(&r, sizeof r, 1, g_plf); fflush(g_plf); } }
    pthread_mutex_unlock(&g_plmu);
}
// Compute pipelines in the same lists: a record with the compute stage alone and no state. A compute pipeline was only ever made at its first dispatch, on the
//   drawing thread: 53 ms in one frame at the first dash in Legends: Arceus (Galaxy S26+, 12-24). The shipped list names every compute shader of the game's
//   shader pack (tools/compute_seed.py; Arceus 83, Sword / Shield 72), and one it does not have goes into this phone's own list. DM_NR_PREWARM_COMPUTE=0: off
enum { PLIST_CS = 1u << 5 };
static void plist_add_cs(nr_shader *cs) { nr_prog p = { 0 }; nr_pkey k; p.sh[5] = cs; memset(&k, 0, sizeof k); k.prog = &p; plist_add(&k); }
static int prewarm_cs_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PREWARM_COMPUTE"); v = !(e && !strcmp(e, "0")); } return v; }
static unsigned g_cs_made;
static VkPipeline nr_pso_find(const nr_pkey *k);
static int g_prewarm_live;   // (pre-build threads still running)
static int pso_cap(void); static int async_waiting(void);
static void *prewarm_main(void *a) {
    (void)a; t_prewarm = 1;
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);   // (below the game's and the render thread's)
#endif
    DM_CPU_ROLE(DM_ROLE_BG, 0);
    static uint64_t t0; static size_t next; static unsigned made; static int full; if (!t0) __atomic_store_n(&t0, pso_clock(), __ATOMIC_RELAXED);
    int room = pso_cap(); room -= room / 10;   // (a phone with a cap on kept pipelines: the pre-build stops at 90 % of it, the rest is for what the draws ask for)
    for (;;) {
        while (async_waiting()) usleep(2000);   // (a pipeline a draw is waiting for goes first: the driver's compiler is not shared with the pre-build then)
        if (room > 0 && __atomic_load_n(&g_npso, __ATOMIC_RELAXED) >= (uint64_t)room) { __atomic_store_n(&full, 1, __ATOMIC_RELAXED); break; }
        size_t i = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED); if (i >= g_npl) break;   // (the list shared by the pre-build threads)
        plist_rec r = g_pl[i]; nr_shader *sh[6] = {0}; int ok = 1;
        for (int st = 0; st < 6; st++) if (r.has >> st & 1) { sh[st] = shader_get(r.sk[st]); if (!sh[st] || sh[st]->stage != st) ok = 0; }
        if (!ok) continue;
        if (r.has == PLIST_CS) { nr_prog *pr = prewarm_cs_on() ? prog_for(sh) : NULL; if (pr && nr_cpso_get(pr)) __atomic_add_fetch(&g_cs_made, 1, __ATOMIC_RELAXED); continue; }
        if (N.props.limits.maxVertexInputBindings <= 16) {   // (a list made where constant attributes sit at binding 16: here, the first free stream, as the draw picks it, nr_exec.c const_bind)
            uint32_t used = 0; int cst = 0; for (int l = 0; l < 32; l++) if (r.k.attr[l].used) { if (r.k.attr[l].bind == 16) cst = 1; else used |= 1u << r.k.attr[l].bind; }
            uint32_t b = 0; while (b < N.props.limits.maxVertexInputBindings && (used >> b & 1)) b++;
            if (cst && b < N.props.limits.maxVertexInputBindings) for (int l = 0; l < 32; l++) if (r.k.attr[l].used && r.k.attr[l].bind == 16) r.k.attr[l].bind = (uint8_t)b; }
        r.k.prog = prog_for(sh);
        uint64_t before = __atomic_load_n(&g_npso, __ATOMIC_RELAXED);
        nr_pso_find(&r.k);
        if (__atomic_load_n(&g_npso, __ATOMIC_RELAXED) != before) __atomic_add_fetch(&made, 1, __ATOMIC_RELAXED);
    }
    if (__atomic_sub_fetch(&g_prewarm_live, 1, __ATOMIC_ACQ_REL) == 0) {   // (the last thread out: the record, the list freed)
        NLOG("pipelines pre-built: %u made (and %u compute) of %zu listed (%s), %.0f ms", made, __atomic_load_n(&g_cs_made, __ATOMIC_RELAXED), g_npl, full ? "stopped at 90 % of this phone's cap" : "the rest the draws made first", (pso_clock() - t0) / 1e6);
        free(g_pl); g_pl = NULL; g_npl = 0; }
    return NULL;
}
// a list file's records into g_pl (new ones only: the set, plset_add). -1: another build's records, else how many taken
//   A shipped list comes from another GPU: its 24-bit depth is this one's 32-bit where 24 bits are not rendered to (AMD's architecture, so Exynos's Xclipse),
//   as the format table picks it for the game's own depth buffers (nvn_fmt_vk.c)
static uint32_t seed_dfmt(uint32_t dfmt) {
    static int no24 = -1;
    if (no24 < 0) { VkFormatProperties p; nrv.vkGetPhysicalDeviceFormatProperties(N.pd, VK_FORMAT_D24_UNORM_S8_UINT, &p); no24 = !(p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
        const char *e = getenv("DM_NR_SEED_NO24"); if (e) no24 = atoi(e) > 0; }   // (DM_NR_SEED_NO24=1: tests)
    return no24 && dfmt == VK_FORMAT_D24_UNORM_S8_UINT ? VK_FORMAT_D32_SFLOAT_S8_UINT : dfmt;
}
static long plist_load(const char *p, size_t *n, size_t *cap, size_t *dup, int seed) {
    FILE *f = fopen(p, "rb"); if (!f) return 0; plist_rec r; long got = 0;
    while (fread(&r, sizeof r, 1, f) == 1) {
        if (r.magic != PLIST_MAGIC || r.ver != sizeof(nr_pkey)) { fclose(f); return -1; }
        if (seed) r.k.dfmt = seed_dfmt(r.k.dfmt);
        pthread_mutex_lock(&g_plmu); int fresh = plset_add(rec_hash(&r)); pthread_mutex_unlock(&g_plmu);
        if (!fresh) { (*dup)++; continue; }
        if (*n == *cap) { *cap = *cap ? *cap * 2 : 1024; plist_rec *nl = realloc(g_pl, *cap * sizeof *nl); if (!nl) break; g_pl = nl; }
        g_pl[(*n)++] = r; got++; }
    fclose(f); return got;
}
// The shipped list (Galaxy-Android's shader manifest; here the cooked one, made offline from the game's own materials and passes): nr_pipelines_seed.bin beside
// the shader pack (DM_SPV_PAK), or DM_NR_PLIST_SEED=<path> ("0": none). Read-only; pre-built with this device's own list, and its pipelines are never written
// to that list again (they are in the set). A seed of another key layout is left out (logged)
static int seed_path(char *out, size_t n) {
    const char *e = getenv("DM_NR_PLIST_SEED"); if (e) { if (!*e || !strcmp(e, "0")) return 0; snprintf(out, n, "%s", e); return 1; }
    const char *pk = getenv("DM_SPV_PAK"); if (!pk) return 0;
    snprintf(out, n, "%s", pk); char *sl = strrchr(out, '/'); size_t at = sl ? (size_t)(sl + 1 - out) : 0; snprintf(out + at, n - at, "nr_pipelines_seed.bin"); return 1;
}
static void prewarm_start(void) {   // (from pcache_open: the cache is read first, so the pre-build finds what it holds)
    char p[1200]; if (!plist_path(p, sizeof p)) { g_pl_off = 1; return; }
    size_t n = 0, cap = 0, dup = 0; long own = plist_load(p, &n, &cap, &dup, 0), seed = 0;
    if (own < 0) { NLOG("pipeline list %s is another build's: started again", p); pthread_mutex_lock(&g_plmu); g_plf = fopen(p, "wb"); if (!g_plf) g_pl_off = 1; pthread_mutex_unlock(&g_plmu); }
    char sp[1200]; if (seed_path(sp, sizeof sp)) { seed = plist_load(sp, &n, &cap, &dup, 1);
        if (seed < 0) NLOG("[RED] shipped pipeline list %s is another build's (key layout): not used", sp); else if (seed) NLOG("shipped pipeline list %s: %ld pipelines", sp, seed); }
    // a phone with a cap: no more than fits below it. This phone's own come first; more of those than fit: the first quarter (the start of the game, needed every time)
    //   and the newest three (where the player is now). The shipped ones left out go from the set again, so one a draw needs is written to this phone's own list
    { size_t lim = (size_t)pso_cap(), o = own > 0 ? (size_t)own : 0; lim -= lim / 10;
      if (lim && n > lim) {
          size_t was = n;
          if (o > lim) { size_t q = lim / 4; memmove(g_pl + q, g_pl + o - (lim - q), (lim - q) * sizeof *g_pl); }
          n = lim; seed = o < lim ? (long)(lim - o) : 0;
          pthread_mutex_lock(&g_plmu);
          if (g_plcap) memset(g_plset, 0, g_plcap * sizeof *g_plset); g_plused = 0;
          pthread_mutex_unlock(&g_plmu);
          size_t n2 = 0, c2 = 0, d2 = 0; plist_rec *keep = g_pl; g_pl = NULL;
          if (own > 0) plist_load(p, &n2, &c2, &d2, 0);   // (the own file's records all count as written)
          free(g_pl); g_pl = keep;
          pthread_mutex_lock(&g_plmu); for (size_t i = 0; i < n; i++) plset_add(rec_hash(&g_pl[i])); pthread_mutex_unlock(&g_plmu);
          NLOG("pipeline list: %zu listed, %zu fit below this phone's cap of %d", was, n, pso_cap()); } }
    g_npl = n;
    if (n) NLOG("pipeline list: %zu pipelines to pre-build (%ld this device's, %ld shipped)%s", n, own > 0 ? own : 0L, seed > 0 ? seed : 0L, dup ? " (repeats left out)" : "");
    if (!n) return;
    if (getenv("DM_NR_PREWARM") && !strcmp(getenv("DM_NR_PREWARM"), "0")) { NLOG("pipelines: no pre-build (DM_NR_PREWARM=0)"); return; }
    // (DM_NR_PREWARM_THREADS, default 2: Galaxy-Android compiles on 4 at boot; ours run below the game's priority, so two keep the game's cores free)
    int nt = 2; { const char *e = getenv("DM_NR_PREWARM_THREADS"); if (e && atoi(e) > 0 && atoi(e) <= 8) nt = atoi(e); }
    __atomic_store_n(&g_prewarm_live, nt, __ATOMIC_RELEASE);
    for (int i = 0; i < nt; i++) { pthread_t t; if (!pthread_create(&t, NULL, prewarm_main, NULL)) pthread_detach(t); else __atomic_sub_fetch(&g_prewarm_live, 1, __ATOMIC_ACQ_REL); }
}
// ---------- Pipelines made off the render thread (as Galaxy-Android does: a miss never stalls a frame) ----------
// A pipeline the draws need and nobody made yet is queued for a worker of low priority; the draw is left out meanwhile (the "placeholder": a generic pipeline
// would draw the game's real shaders' work wrong, so nothing for the frame or two it takes), and the entry says "being made" so the same key is not queued
// twice. The worker makes it, puts it in place and writes it into the list for the next start (nr_pipelines.bin, pre-built at boot). Captures (their results are
// read back) and the pre-build thread make theirs at once. Every 10 s: made in the background, draws left out. DM_NR_ASYNC_PSO=1 / 0 (default: on Android)
static int async_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_ASYNC_PSO");
#ifdef __ANDROID__
    v = !(e && !strcmp(e, "0"));
#else
    v = e && atoi(e) > 0;   // (PC golden checks: every draw drawn, pictures comparable)
#endif
    NLOG("pipelines: %s (DM_NR_ASYNC_PSO)", v ? "a missing one made by a worker, its draws left out until it is there" : "made when first needed, on the drawing thread"); } return v; }
static pthread_mutex_t g_aq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_aq_cv = PTHREAD_COND_INITIALIZER;
static nr_pkey *g_aq; static unsigned g_aq_head, g_aq_tail; enum { AQN = 1024 };
static uint64_t g_async_made, g_async_skipped;
static int async_waiting(void) { return __atomic_load_n(&g_aq_head, __ATOMIC_RELAXED) != __atomic_load_n(&g_aq_tail, __ATOMIC_RELAXED); }
static void pso_publish(uint32_t h, const nr_pkey *k, VkPipeline p);
static void *async_main(void *a) {
    (void)a; t_prewarm = 2;   // (2: not the pre-build, but its pipelines are not the frame's either: pso_count leaves them out)
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, (id_t)gettid(), 4);   // (a piece of the picture is missing until it is done: above the pre-build and the other helpers (10), below the frame's threads)
#endif
    DM_CPU_ROLE(DM_ROLE_ASSIST, 1);
    for (;;) {
        pthread_mutex_lock(&g_aq_mu); while (g_aq_head == g_aq_tail) pthread_cond_wait(&g_aq_cv, &g_aq_mu);
        nr_pkey k = g_aq[g_aq_head % AQN]; __atomic_store_n(&g_aq_head, g_aq_head + 1, __ATOMIC_RELAXED); pthread_mutex_unlock(&g_aq_mu);
        VkPipeline p = pso_make(&k);
        pso_publish(key_hash(&k) % PHASH, &k, p);
        __atomic_add_fetch(&g_async_made, 1, __ATOMIC_RELAXED);
        if (p) { pcache_note_new(); t_prewarm = 0; plist_add(&k); t_prewarm = 2; }
    }
    return NULL;
}
static int async_push(const nr_pkey *k) {   // 1: queued (0: the queue is full or no worker: made here)
    static int started; static pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&smu);
    if (!started) { started = 1; g_aq = calloc(AQN, sizeof *g_aq); pthread_t t; if (!g_aq || pthread_create(&t, NULL, async_main, NULL)) { free(g_aq); g_aq = NULL; } else pthread_detach(t);
        // (a second worker where the phone has the memory for it: an area's burst of new pipelines is there in about half the time. DM_NR_ASYNC_THREADS=1..4)
        const char *e = getenv("DM_NR_ASYNC_THREADS"); int nt = e && atoi(e) > 0 && atoi(e) <= 4 ? atoi(e) : pso_cap() ? 1 : 2;
        for (int i = 1; i < nt && g_aq; i++) if (!pthread_create(&t, NULL, async_main, NULL)) pthread_detach(t); }
    pthread_mutex_unlock(&smu);
    if (!g_aq) return 0;
    pthread_mutex_lock(&g_aq_mu); int ok = g_aq_tail - g_aq_head < AQN; if (ok) { g_aq[g_aq_tail % AQN] = *k; __atomic_store_n(&g_aq_tail, g_aq_tail + 1, __ATOMIC_RELAXED); pthread_cond_signal(&g_aq_cv); } pthread_mutex_unlock(&g_aq_mu);
    return ok;
}
static void async_report(void) {
    static uint64_t last; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec;
    if (!last) { last = now; return; } if (now - last < 10) return; last = now;
    uint64_t m = __atomic_exchange_n(&g_async_made, 0, __ATOMIC_RELAXED), s = __atomic_exchange_n(&g_async_skipped, 0, __ATOMIC_RELAXED);
    if (m || s) NLOG("pipelines made in the background in 10 s: %llu, draws left out waiting for one: %llu", (unsigned long long)m, (unsigned long long)s);
}
// the made pipeline (or none) into its entry: the one the draws found "being made", else a new entry (the synchronous route)
static void pso_publish(uint32_t h, const nr_pkey *k, VkPipeline p) {
    pthread_mutex_lock(&g_shmu);
    for (pent *e = g_ps[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) {
        if (__atomic_load_n(&e->pending, __ATOMIC_ACQUIRE)) { __atomic_store_n(&e->p, p, __ATOMIC_RELEASE); __atomic_store_n(&e->pending, 0, __ATOMIC_RELEASE); e->last = pso_now1(); }
        else if (p) nrv.vkDestroyPipeline(N.dev, p, NULL);   // (made meanwhile on another route: that one)
        pthread_mutex_unlock(&g_shmu); return; }
    pent *e = calloc(1, sizeof *e); e->k = *k; e->p = p; e->last = pso_now1(); e->next = g_ps[h]; g_ps[h] = e; __atomic_add_fetch(&g_npso, 1, __ATOMIC_RELAXED);   // (a pipeline counts as used when it is built: pso_lru.h)
    pthread_mutex_unlock(&g_shmu);
}
// Mali: a pipeline the cap destroyed (nr_pso_evict: unused for 30 s) that a draw needs again is made on the drawing thread from the pipeline cache (~2.6 ms on a
//   Mali-G615) instead of queued with its draws left out until the worker gets to it: Sword / Shield keep ~810-850 in use against the cap's 800, and on area
//   changes the ones destroyed come back (Galar #469: 1218 made in the background in 14 min, 15819 draws left out, patches of the scene missing). At most
//   DM_NR_PSO_REBUILD_SYNC a present (default 4 on Arm's Mali, 2 on any other phone with a cap, 0 without one), the rest through the worker as before. DM_NR_PSO_REBUILD_SYNC=0: as 1.1.12
static uint8_t g_pso_gone[PHASH];   // (a bit per key hash: destroyed by the cap once; a collision only makes one more here, within the allowance)
static uint64_t g_rb_at, g_rb_sync; static int g_rb_n;   // (under g_shmu)
static int rebuild_sync_max(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PSO_REBUILD_SYNC"); v = e && *e ? atoi(e) : N.props.vendorID == 0x13B5 ? 4 : pso_cap() ? 2 : 0;
    if (v < 0) v = 0; if (v) NLOG("pipelines the cap destroyed: up to %d a frame made again at once, their draws not left out (DM_NR_PSO_REBUILD_SYNC)", v); } return v; }
static int rebuild_now(uint32_t kh) {   // (under g_shmu) 1: one the cap destroyed, made here within this present's allowance
    if (!(g_pso_gone[(kh >> 3) % PHASH] >> (kh & 7) & 1) || !rebuild_sync_max()) return 0;
    uint64_t now = pso_now1(); if (now != g_rb_at) { g_rb_at = now; g_rb_n = 0; }
    if (g_rb_n >= rebuild_sync_max()) return 0;
    g_rb_n++; g_rb_sync++; return 1;
}
// A missing pipeline of a pass over the whole picture (colour, no depth buffer, nothing blended: the lighting's composition, tone mapping, the copies between them) is
//   made at once too: left out, the whole screen is wrong for those frames (a white or black flash), worse than one long frame. At most DM_NR_PSO_PASS_SYNC a present
//   (default 2; 0: left out as any other)
static int pass_now(const nr_pkey *k) {   // (under g_shmu)
    static int mx = -1; if (mx < 0) { const char *e = getenv("DM_NR_PSO_PASS_SYNC"); mx = e && *e ? atoi(e) : 2; if (mx < 0) mx = 0; }
    if (!mx || k->dfmt || k->blend_en || !k->cfmt[0]) return 0;
    static uint64_t at; static int n; uint64_t now = pso_now1(); if (now != at) { at = now; n = 0; }
    if (n >= mx) return 0;
    n++; return 1;
}
static VkPipeline nr_pso_find(const nr_pkey *k) {
    uint32_t kh = key_hash(k), h = kh % PHASH;
    pthread_mutex_lock(&g_shmu);
    for (pent *e = g_ps[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) {
        e->last = pso_now1();   // (the cap: its last use)
        int pend = __atomic_load_n(&e->pending, __ATOMIC_ACQUIRE); VkPipeline p = __atomic_load_n(&e->p, __ATOMIC_ACQUIRE); pthread_mutex_unlock(&g_shmu);
        if (pend && !t_prewarm) { __atomic_add_fetch(&g_async_skipped, 1, __ATOMIC_RELAXED); async_report(); }
        return pend ? VK_NULL_HANDLE : p; }
    if (!t_prewarm && !k->tfcap && async_on() && !rebuild_now(kh) && !pass_now(k)) {   // a miss on a drawing thread: the worker makes it, this draw is left out (one the cap destroyed: made here)
        pent *e = calloc(1, sizeof *e); e->k = *k; e->pending = 1; e->next = g_ps[h]; g_ps[h] = e; __atomic_add_fetch(&g_npso, 1, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&g_shmu);
        if (async_push(k)) { __atomic_add_fetch(&g_async_skipped, 1, __ATOMIC_RELAXED); async_report(); return VK_NULL_HANDLE; }
        VkPipeline p = pso_make(k); pso_publish(h, k, p); if (p) { pcache_note_new(); plist_add(k); } return p;   // (queue full: made here)
    }
    pthread_mutex_unlock(&g_shmu);
    uint64_t t0 = pso_clock();
    VkPipeline p = pso_make(k);
    pent *e = calloc(1, sizeof *e); e->k = *k; e->p = p;
    pthread_mutex_lock(&g_shmu);
    for (pent *o = g_ps[h]; o; o = o->next) if (!memcmp(&o->k, k, sizeof *k)) {   // (made meanwhile by the other thread: that one)
        pthread_mutex_unlock(&g_shmu); if (p) nrv.vkDestroyPipeline(N.dev, p, NULL); free(e); return o->p; }
    e->last = pso_now1(); e->next = g_ps[h]; g_ps[h] = e; __atomic_add_fetch(&g_npso, 1, __ATOMIC_RELAXED); pthread_mutex_unlock(&g_shmu);
    pso_count(t0);
    if (p) { pcache_note_new(); plist_add(k); }
    return p;
}
// ---------- The pipeline cap (vk_quirks.h Q_PIPE_KEEP: 800 on Mali and Xclipse, or a phone under 9 GB; DM_VK_PIPE_KEEP=<n>, 0 never), as the older engine (nvn_vk.c
//   pso_evict, pso_lru.h): each pipeline holds driver memory and a GPU mapping (5500 were 2.3 GB of malloc and 61k mappings when a Mali-G720 closed after ~30 minutes
//   in another Android port of a Switch game; the Mali players' apps held 1.7-2.6 GB against 1 GB on an Adreno). Every 300 presents, over the cap, the pipelines
//   unused for 900 presents go, least recently used first, at most half the cap a check (DM_VK_PIPE_EVICT_STEP) and down to 90 % of it; a pipeline counts as used
//   when it is built (the pre-build's are as recent as the game's start: DM_VK_PIPE_LRU=0 the old rule). Destroyed 8 presents later (the GPU is done with every
//   frame that may have used it; drawing threads' last-pipeline memory is voided at once, g_pso_evgen); one needed again is built again (the driver's pipeline
//   cache makes that quick), in the background where pipelines are. The game renderer's kept secondaries (DM_GR_CACHE=1) are dropped then: they may hold one.
//   DM_NR_PIPE_LRU_TEST=1 (PC tests): a check at every present, a pipeline unused since the last present may go
uint64_t nr_present_count(void);
static int g_pso_lru_test = -1;
static uint64_t pso_now1(void) { return nr_present_count() + 1; }
#include "pso_lru.h"
static int pso_cap(void) {
    static int cap = -2; if (cap > -2) return cap;
    const char *e = getenv("DM_VK_PIPE_KEEP");
    cap = nr_qnote(Q_PIPE_KEEP, e ? atoi(e) : nr_q(Q_PIPE_KEEP), e != NULL);   // (the phone's memory: nr_quirk.c's description reads /proc/meminfo)
    if (cap > 0) NLOG("pipelines kept: at most %d (the least recently used ones destroyed when unused for 30 s)", cap); else cap = 0;
    return cap;
}
// ---------- The areas' pipelines (Sword / Shield: nr_area_pipelines.bin, gfx/tools/area_pipelines.py) ----------
// The lists above hold what someone played. A place nobody recorded (the Isle of Armor, the Crown Tundra) built each pipeline when it came into view, its draws left
// out meanwhile. This list is made offline from the game's own models, for every field area; when the game opens an area's shader archive (hle_fs.c OpenFile: well
// before the area is shown) two threads make that area's pipelines, most of it behind the door's black screen. A pipeline a draw waits for still goes first, and with
// a cap they stop at 90 % of it. Not written to this phone's list (they come back with the area; the driver's cache keeps them). DM_NR_AREA=0: off;
// DM_NR_AREA_CHECK=1 (tests): every area's keys against the listed pipelines, nothing built; DM_NR_AREA_TEST=<group>: that one at the start.
// The places its doors, roads and battles lead to follow, when nothing else is asked for (their files read ahead too; DM_NR_AREA_NEXT=0: not).
// Also the characters and Pokemon ("common", at the start: few pipelines for 2,100 archives), each cutscene, object and camp archive (named by its path below archive/) and each particle file
typedef struct { uint8_t vs[8], ps[8], pass, cull, dt, dw, cmp, blend, pos, lay; } area_rec;
typedef struct { char name[92]; uint32_t first, n, lfirst, ln; } area_ent;
#pragma pack(push, 1)
typedef struct { uint32_t stride; struct { uint16_t off, fmt; } a[16]; } area_lay;
typedef struct { uint32_t cf[5], df, chmask; uint8_t st, clamp, a2c, dev, sop[2][4]; } area_pass;   // (dev: bit 0 clockwise front faces, bit 1 depth 0 to 1, as the game sets its device)
typedef struct { uint64_t b[2]; uint32_t en, spare; } area_blend;
#pragma pack(pop)
static struct { uint8_t *buf; const area_ent *ar; const area_rec *rec; const uint32_t *idx, *link; const area_lay *lay; const area_pass *pass; const area_blend *blend; uint32_t nar, nrec, nidx, nlay; int state; } g_ar;   // (state: 0 not read, 1 there, -1 none)
static pthread_mutex_t g_ar_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ar_cv = PTHREAD_COND_INITIALIZER;
enum { ARQ = 128 };   // (an area opens dozens of object archives at once)
static struct { uint32_t area, next, made, live, low; uint64_t t0; } g_arq[ARQ]; static uint32_t g_ar_head, g_ar_tail;   // (groups asked for, oldest first, made newest first; next: the next of its pipelines to make)
static uint8_t g_ar_done[4096];   // (areas made already: without a cap they stay)
static int area_open(void) {   // (under g_ar_mu)
    if (g_ar.state) return g_ar.state > 0;
    g_ar.state = -1; const char *e = getenv("DM_NR_AREA"), *pk = getenv("DM_SPV_PAK"); if ((e && !strcmp(e, "0")) || !pk) return 0;
    char p[1200]; snprintf(p, sizeof p, "%s", pk); char *sl = strrchr(p, '/'); size_t at = sl ? (size_t)(sl + 1 - p) : 0; snprintf(p + at, sizeof p - at, "nr_area_pipelines.bin");
    { const char *l = getenv("DM_NR_AREA_LIST"); if (l && *l) snprintf(p, sizeof p, "%s", l); }   // (android_main.c seed_asset: where the app unpacked it)
    FILE *f = fopen(p, "rb"); if (!f) { NLOG("areas' pipeline list: none at %s", p); return 0; }
    fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f); uint32_t h[9]; uint8_t *b = l > 36 ? malloc((size_t)l) : NULL; int ok = b && fread(b, 1, (size_t)l, f) == (size_t)l; fclose(f);
    if (ok) { memcpy(h, b, 36); ok = !memcmp(b, "NRAR", 4) && h[1] == 6 && h[2] <= sizeof g_ar_done && h[5] < 256 && h[3] < 1u << 20 && h[4] < 1u << 22 && h[6] < 1u << 20 && h[7] < 256 && h[8] < 256
        && (uint64_t)l == 36 + (uint64_t)h[5] * sizeof(area_lay) + h[7] * sizeof(area_pass) + h[8] * sizeof(area_blend) + (uint64_t)h[2] * sizeof(area_ent) + ((uint64_t)h[4] + h[6]) * 4 + (uint64_t)h[3] * sizeof(area_rec); }
    if (ok) { uint8_t *q = b + 36; g_ar.nar = h[2]; g_ar.nrec = h[3]; g_ar.nidx = h[4]; g_ar.nlay = h[5]; g_ar.lay = (const area_lay *)q; q += h[5] * sizeof(area_lay); g_ar.pass = (const area_pass *)q; q += h[7] * sizeof(area_pass); g_ar.blend = (const area_blend *)q; q += h[8] * sizeof(area_blend);
        g_ar.ar = (const area_ent *)q; q += h[2] * sizeof(area_ent); g_ar.idx = (const uint32_t *)q; q += (size_t)h[4] * 4; g_ar.link = (const uint32_t *)q; q += (size_t)h[6] * 4; g_ar.rec = (const area_rec *)q;
        for (uint32_t i = 0; ok && i < h[2]; i++) ok = (uint64_t)g_ar.ar[i].first + g_ar.ar[i].n <= h[4] && (uint64_t)g_ar.ar[i].lfirst + g_ar.ar[i].ln <= h[6] && !g_ar.ar[i].name[91];
        for (uint32_t i = 0; ok && i < h[4]; i++) ok = g_ar.idx[i] < h[3];
        for (uint32_t i = 0; ok && i < h[6]; i++) ok = g_ar.link[i] < h[2];
        for (uint32_t i = 0; ok && i < h[3]; i++) ok = g_ar.rec[i].lay < h[5] && g_ar.rec[i].pass < h[7] && g_ar.rec[i].blend < h[8] && g_ar.rec[i].pos <= 5; }
    if (!ok) { NLOG("[RED] areas' pipeline list %s: not this version's, not used", p); free(b); return 0; }
    g_ar.buf = b; g_ar.state = 1; NLOG("areas' pipeline list: %u areas, %u pipelines", g_ar.nar, g_ar.nrec); return 1;
}
// The key a draw of it asks for (gr_vk.c fills the same from the draw's state). 0: a shader is missing
static int area_key(const area_rec *r, nr_pkey *k) {
    static const uint8_t none[8]; nr_shader *sh[6] = { 0 }; const area_pass *pa = &g_ar.pass[r->pass];
    sh[0] = shader_get(r->vs); if (!sh[0] || sh[0]->stage != 0) return 0;
    if (memcmp(r->ps, none, 8)) { sh[1] = shader_get(r->ps); if (!sh[1] || sh[1]->stage != 1) return 0; }
    memset(k, 0, sizeof *k); k->prog = prog_for(sh); if (!k->prog) return 0;
    for (int i = 0; i < 5; i++) k->cfmt[i] = pa->cf[i];
    k->dfmt = seed_dfmt((VkFormat)pa->df);
    k->samples = 1; k->topo = r->pos == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; k->cull = r->cull; k->front = (uint8_t)(pa->dev & 1 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
    k->depth_zero = pa->dev >> 1 & 1; k->a2c = pa->a2c; k->chmask = pa->chmask; k->clamp = pa->clamp; k->st = pa->st; memcpy(k->sop, pa->sop, sizeof k->sop);
    k->logic_op = 3;   // (NVN_LOGIC_OP_COPY: the draws' key holds it with the logic operation off too)
    k->dt = r->dt; k->dw = r->dw; k->dcmp = r->cmp;
    k->blend_en = (uint8_t)g_ar.blend[r->blend].en; k->blend[0] = g_ar.blend[r->blend].b[0]; k->blend[1] = g_ar.blend[r->blend].b[1];
    const area_lay *l = &g_ar.lay[r->lay]; int cst = 0; uint32_t inst0 = r->pos < 2 || r->pos == 5 ? 32 : r->pos == 2 ? 0 : r->pos == 3 ? 2 : 4, b0 = r->pos == 2 ? 0 : 1;   // (particles: from this input on, one vec4 per instance, a stream each)
    for (int i = 0; i < sh[0]->nin; i++) { uint32_t loc = sh[0]->in[i].location; int cls = sh[0]->in[i].sclass; if (loc >= 32) continue;
        k->attr[loc].used = 1;
        if (loc >= inst0 && loc - inst0 + b0 < 16) { uint32_t b = loc - inst0 + b0; k->attr[loc].bind = (uint8_t)b; k->attr[loc].inst = 1; k->attr[loc].div = 1;
            k->attr[loc].fmt = vfmt_class(VK_FORMAT_R32G32B32A32_SFLOAT, cls); k->stride[b] = 16; continue; }
        if (r->pos == 5 && loc < 16 && l->a[loc].fmt) {   // (skinned ahead by a compute or capture pass: position, normal, tangent each on its own; the rest from the mesh)
            int b = loc == 0 ? 0 : loc == 1 ? 1 : loc == 3 ? 2 : 3; k->attr[loc].bind = (uint8_t)b; k->attr[loc].off = b == 3 ? l->a[loc].off : 0; k->stride[b] = b == 3 ? l->stride : b ? 4 : 12;
            k->attr[loc].fmt = vfmt_class(b == 3 ? (VkFormat)l->a[loc].fmt : b ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : VK_FORMAT_R32G32B32_SFLOAT, cls); continue; }
        if (loc < 16 && l->a[loc].fmt && (r->pos != 1 || !loc)) { k->attr[loc].fmt = vfmt_class((VkFormat)l->a[loc].fmt, cls); k->attr[loc].off = l->a[loc].off; k->stride[0] = l->stride; }
        else { k->attr[loc].fmt = cls == 1 ? VK_FORMAT_R32G32B32A32_UINT : cls == 2 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT; k->attr[loc].bind = 16; cst = 1; } }
    if (cst && N.props.limits.maxVertexInputBindings <= 16) for (int i = 0; i < 32; i++) if (k->attr[i].bind == 16) k->attr[i].bind = 1;   // (the first free stream, as the draw picks it: the mesh is stream 0)
    return 1;
}
static char g_ar_root[900];   // (under g_ar_mu: the game's folder with archive/ and field/, from the area file it opened)
static void area_ahead(const char *root, const char *nm) {   // a neighbour's own files into the page cache (the kernel reads on its own; nothing waits for it)
#ifdef __linux__
    const char *a = strrchr(nm, '/'); if (!*root || !a) return; a++; char p[1200]; static const char *const K[3] = { "shader", "texture", "other" };
    for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, "%s/archive/field/area/%s/%s.gfpak", root, K[i], a); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd >= 0) { posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED); close(fd); } }
    snprintf(p, sizeof p, "%s/field/model/%s", root, a); DIR *d = opendir(p); struct dirent *e;
    while (d && (e = readdir(d))) { if (e->d_name[0] == '.') continue; char q[1500]; snprintf(q, sizeof q, "%s/%s", p, e->d_name); int fd = open(q, O_RDONLY | O_CLOEXEC);   /* (by its path: inside the APKs there is no openat) */ if (fd >= 0) { posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED); close(fd); } }
    if (d) closedir(d);
#else
    (void)root; (void)nm;
#endif
}
static int area_room(void) {   // (by the phone's memory. 2,500 for all, until 12-23: this phone's own list and "common" came to 1,500, where the places next door stop, so none was ever made)
    long mb = sysconf(_SC_PHYS_PAGES) / 1024 * (sysconf(_SC_PAGESIZE) / 1024); int n = mb > 9500 ? 6000 : mb > 7000 ? 4000 : 2500;
    static int said; if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED)) NLOG("areas' pipelines: up to %d kept in all, %d with the places next door (%ld MB of memory; DM_NR_AREA_MAX)", n, n * 6 / 10, mb);
    return n;
}
static void *area_main(void *a) {
    (void)a; t_prewarm = 1;
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS, (id_t)gettid(), 8);   // (below the frame's threads and the worker a draw waits for, above the start-up pre-build)
#endif
    DM_CPU_ROLE(DM_ROLE_ASSIST, 2);
    // (no cap: 2,500 pipelines in all, DM_NR_AREA_MAX; past that the draws ask for their own, or a long tour of the whole region would keep gigabytes of them)
    int cap = pso_cap(), room = cap - cap / 10; if (!cap) { const char *e = getenv("DM_NR_AREA_MAX"); room = e && atoi(e) > 0 ? atoi(e) : area_room(); }
    for (;;) {
        pthread_mutex_lock(&g_ar_mu);
        uint32_t s; for (;;) { int got = 0;   // the newest first (it is on the screen soonest); then the places the doors lead to, in their order
            for (s = g_ar_tail; !got && s != g_ar_head; ) { s--; got = !g_arq[s % ARQ].low && g_arq[s % ARQ].next < g_ar.ar[g_arq[s % ARQ].area].n; }
            if (!got) for (s = g_ar_head; s != g_ar_tail; s++) if (g_arq[s % ARQ].next < g_ar.ar[g_arq[s % ARQ].area].n) { got = 1; break; }
            if (got) break; pthread_cond_wait(&g_ar_cv, &g_ar_mu); }
        s %= ARQ; const area_ent *e = &g_ar.ar[g_arq[s].area]; uint32_t i = g_arq[s].next++; if (!g_arq[s].t0) g_arq[s].t0 = pso_clock(); g_arq[s].live++;
        int low = (int)g_arq[s].low; char root[sizeof g_ar_root]; root[0] = 0; if (low && !i) memcpy(root, g_ar_root, sizeof root);
        pthread_mutex_unlock(&g_ar_mu);
        if (*root) area_ahead(root, e->name);
        while (async_waiting()) usleep(2000);
        // (what moves and appears on the screen keeps some room when the places have used theirs; the places next door stop earlier)
        nr_pkey k; int full = room > 0 && __atomic_load_n(&g_npso, __ATOMIC_RELAXED) >= (uint64_t)(cap ? (strcmp(e->name, "common") ? room : cap / 2) : strncmp(e->name, "field/area/", 11) ? room + 1000 : room) * (low ? 6u : 10u) / 10; uint64_t before = __atomic_load_n(&g_npso, __ATOMIC_RELAXED);
        if (!full && area_key(&g_ar.rec[g_ar.idx[e->first + i]], &k)) nr_pso_find(&k);
        pthread_mutex_lock(&g_ar_mu);
        if (__atomic_load_n(&g_npso, __ATOMIC_RELAXED) != before) g_arq[s].made++;
        if (full) g_arq[s].next = e->n;
        if (!--g_arq[s].live && g_arq[s].next >= e->n) { if (!cap && !full) g_ar_done[g_arq[s].area] = 1;
            NLOG("area %s%s: %u of its %u pipelines made ahead in %.0f ms%s", low ? "next door " : "", e->name, g_arq[s].made, e->n, (pso_clock() - g_arq[s].t0) / 1e6, full ? " (stopped: enough pipelines kept)" : "");
            while (g_ar_head != g_ar_tail && !g_arq[g_ar_head % ARQ].live && g_arq[g_ar_head % ARQ].next >= g_ar.ar[g_arq[g_ar_head % ARQ].area].n) g_ar_head++; }
        pthread_mutex_unlock(&g_ar_mu);
    }
    return NULL;
}
static int area_put(uint32_t i, uint32_t low) {   // (under g_ar_mu) 0: no room
    if (g_ar_done[i]) return 1;
    for (uint32_t s = g_ar_head; s != g_ar_tail; s++) if (g_arq[s % ARQ].area == i) {
        if (!low) g_arq[s % ARQ].low = 0;
        if (g_arq[s % ARQ].next >= g_ar.ar[i].n && !g_arq[s % ARQ].live && !g_arq[s % ARQ].made) { g_arq[s % ARQ].next = 0; g_arq[s % ARQ].t0 = 0; pthread_cond_broadcast(&g_ar_cv); }   // (let go before)
        return 1; }
    if (g_ar_tail - g_ar_head >= ARQ) return 0;
    static int started; if (!started) { started = 1; for (int t = pso_cap() ? 1 : 2; t > 0; t--) { pthread_t th; if (!pthread_create(&th, NULL, area_main, NULL)) pthread_detach(th); } }
    memset(&g_arq[g_ar_tail % ARQ], 0, sizeof g_arq[0]); g_arq[g_ar_tail % ARQ].area = i; g_arq[g_ar_tail % ARQ].low = low; g_ar_tail++; pthread_cond_broadcast(&g_ar_cv); return 1;
}
static void area_ask(const char *root, size_t nr, const char *nm, size_t n) {
    static int near_ = -1; if (near_ < 0) { const char *e = getenv("DM_NR_AREA_NEXT"); near_ = !e || atoi(e) != 0; }
    pthread_mutex_lock(&g_ar_mu);
    if (n && n < sizeof g_ar.ar[0].name && area_open()) {
        uint32_t i = 0; while (i < g_ar.nar && (strncmp(g_ar.ar[i].name, nm, n) || g_ar.ar[i].name[n])) i++;
        if (i < g_ar.nar) { const area_ent *e = &g_ar.ar[i]; area_put(i, 0);
            if (near_ && e->ln) {   // the place's neighbours, once nothing else is asked for; those of the place before that were not started are let go
                if (nr && nr < sizeof g_ar_root) { memcpy(g_ar_root, root, nr); g_ar_root[nr] = 0; }
                for (uint32_t s = g_ar_head; s != g_ar_tail; s++) if (g_arq[s % ARQ].low && !g_arq[s % ARQ].next) g_arq[s % ARQ].next = g_ar.ar[g_arq[s % ARQ].area].n;
                while (g_ar_head != g_ar_tail && !g_arq[g_ar_head % ARQ].live && g_arq[g_ar_head % ARQ].next >= g_ar.ar[g_arq[g_ar_head % ARQ].area].n) g_ar_head++;
                for (uint32_t j = 0; j < e->ln; j++) if (!area_put(g_ar.link[e->lfirst + j], 1)) break; } }
    }
    pthread_mutex_unlock(&g_ar_mu);
}
static int g_ar_ready;   // (the device is there: pcache_open ran; an area asked for before is left to the draws)
void nr_area_file(const char *path) {   // (hle_fs.c h_fs_OpenFile, the game's thread: a look at the name, no work here)
    if (!path || !__atomic_load_n(&g_ar_ready, __ATOMIC_ACQUIRE)) return;
    const char *p = strstr(path, "/archive/"), *e;
    if (!p) { if ((e = strstr(path, ".ptcl")) && (p = strstr(path, "/bin/"))) area_ask(NULL, 0, p + 5, (size_t)(e - p - 5)); return; }   // (a particle file by its path below bin/)
    size_t nr = (size_t)(p - path); p += 9; if (strncmp(p, "field/", 6) && strncmp(p, "demo/", 5) && strncmp(p, "app/", 4) && strncmp(p, "battle/", 7)) return;   // (Pokemon and characters: "common", made at the start)
    if ((e = strstr(p, ".gfpak"))) area_ask(path, nr, p, (size_t)(e - p));
}
static void area_check(void) {   // DM_NR_AREA_CHECK: the listed pipelines whose vertex shader is an area's: how many of them the areas' list makes exactly
    plist_rec *g = NULL; size_t ng = 0, cap = 0; char sp[1200]; FILE *f = seed_path(sp, sizeof sp) ? fopen(sp, "rb") : NULL; plist_rec r; unsigned hit = 0, near_ = 0, bad = 0;
    pthread_mutex_lock(&g_ar_mu); int on = area_open(); pthread_mutex_unlock(&g_ar_mu);
    for (uint32_t i = 0; on && i < g_ar.nrec; i++) { nr_pkey k; if (!area_key(&g_ar.rec[i], &k)) { bad++; continue; }
        if (ng == cap) { cap = cap ? cap * 2 : 4096; g = realloc(g, cap * sizeof *g); } rec_of(&g[ng++], &k); }
    unsigned diff[sizeof(plist_rec)] = { 0 };   // (not exact: where the closest one differs, by byte)
    while (f && fread(&r, sizeof r, 1, f) == 1) { size_t best = 0, bd = sizeof r + 1; int vs = 0; const uint8_t *q = (const uint8_t *)&r;
        for (size_t i = 0; i < ng && bd; i++) if (!memcmp(g[i].sk[0], r.sk[0], 8)) { vs = 1; const uint8_t *w = (const uint8_t *)&g[i]; size_t d = 0; for (size_t j = 0; j < sizeof r; j++) d += w[j] != q[j]; if (d < bd) { bd = d; best = i; } }
        near_ += (unsigned)vs; hit += (unsigned)(vs && !bd);
        if (vs && bd) { const uint8_t *w = (const uint8_t *)&g[best]; for (size_t j = 0; j < sizeof r; j++) diff[j] += w[j] != q[j]; } }
    for (size_t j = 0; j < sizeof r; j++) if (diff[j] > 1) NLOG("areas' pipelines check: byte %zu of the record differs in %u", j, diff[j]);
    if (f) fclose(f); free(g);
    NLOG("areas' pipelines check: %u of the %u listed ones with an area's vertex shader come out exactly; %u of the areas' without their shaders", hit, near_, bad);
}
static void area_start(void) {   // (from pcache_open)
    pthread_mutex_lock(&g_ar_mu); int on = area_open(); pthread_mutex_unlock(&g_ar_mu); if (!on) return;   // (read here, not on the game's thread)
    __atomic_store_n(&g_ar_ready, 1, __ATOMIC_RELEASE);
    const char *e = getenv("DM_NR_AREA_CHECK"); if (e && atoi(e) > 0) area_check();
    area_ask(NULL, 0, "common", 6);
    e = getenv("DM_NR_AREA_TEST"); if (e && *e) { const char *t = getenv("DM_NR_AREA_ROOT"); area_ask(t, t ? strlen(t) : 0, e, strlen(e)); };
}
typedef struct { VkPipeline p; uint64_t at; } pso_dead;
static pso_dead *g_pdead; static int g_npdead, g_cpdead; static uint64_t g_pso_evicted;
void gr_pipes_gone(void) __attribute__((weak));   // (gr_exec.c: its kept secondaries go at the next submission)
void nr_pso_evict(void) {   // nr_exec.c nr_exec_frame_end, at each present
    if (!N.dev) return;
    uint64_t now = nr_present_count();
    { int k = 0; for (int i = 0; i < g_npdead; i++) { if (now - g_pdead[i].at < 8) g_pdead[k++] = g_pdead[i]; else nrv.vkDestroyPipeline(N.dev, g_pdead[i].p, NULL); } g_npdead = k; }
    if (g_pso_lru_test < 0) { const char *e = getenv("DM_NR_PIPE_LRU_TEST"); g_pso_lru_test = e && atoi(e) > 0; }
    if (!g_pso_lru_test && now % 300) return;
    int cap = pso_cap(); if (!cap) return;
    static int step = -2; if (step == -2) { const char *e = getenv("DM_VK_PIPE_EVICT_STEP"), *l = getenv("DM_VK_PIPE_LRU"); int lru = !(l && !strcmp(l, "0"));
        step = !lru ? 0 : e && *e ? atoi(e) : pso_lru_step_default(cap); if (step < 0) step = 0;
        NLOG("pipelines over the cap: %s; at most %d destroyed per check", step ? "the least recently used first (DM_VK_PIPE_LRU, DM_VK_PIPE_EVICT_STEP)" : "all destroyed at once (DM_VK_PIPE_LRU=0)", step); }
    pthread_mutex_lock(&g_shmu);
    uint32_t live = 0; for (int h = 0; h < PHASH; h++) for (pent *e = g_ps[h]; e; e = e->next) live += !e->pending && e->p;
    if (live <= (uint32_t)cap) { pthread_mutex_unlock(&g_shmu); return; }
    pso_lru_ent *L = malloc(live * sizeof *L); pent **P = malloc(live * sizeof *P); uint32_t n = 0;
    if (!L || !P) { free(L); free(P); pthread_mutex_unlock(&g_shmu); return; }
    for (int h = 0; h < PHASH; h++) for (pent *e = g_ps[h]; e; e = e->next) if (!e->pending && e->p && n < live) { L[n] = (pso_lru_ent){ e->last, n }; P[n++] = e; }
    // (DM_NR_PIPE_LRU_TEST: no pipeline counts as recent, so even the frame's own may go: the next frame builds them again, which a golden check compares)
    uint32_t drop = pso_lru_pick(L, n, pso_now1() + (g_pso_lru_test ? PSO_LRU_RECENT + 1 : 0), cap, step);
    for (uint32_t i = 0; i < drop; i++) { pent *e = P[L[i].id]; e->pending = 2; }   // (marked: unlinked below)
    uint32_t gone = 0;
    for (int h = 0; h < PHASH; h++) { pent **pp = &g_ps[h]; while (*pp) { pent *e = *pp; if (e->pending == 2) { *pp = e->next;
        { uint32_t kh = key_hash(&e->k); g_pso_gone[(kh >> 3) % PHASH] |= (uint8_t)(1u << (kh & 7)); }   // (rebuild_now)
       
        if (g_npdead == g_cpdead) { g_cpdead = g_cpdead ? 2 * g_cpdead : 256; g_pdead = realloc(g_pdead, g_cpdead * sizeof *g_pdead); }
        g_pdead[g_npdead++] = (pso_dead){ e->p, now }; free(e); __atomic_sub_fetch(&g_npso, 1, __ATOMIC_RELAXED); gone++; } else pp = &e->next; } }
    if (gone) atomic_fetch_add_explicit(&g_pso_evgen, 1, memory_order_release);
    pthread_mutex_unlock(&g_shmu);
    free(L); free(P);
    if (gone) { g_pso_evicted += gone; if (gr_pipes_gone) gr_pipes_gone();
        NLOG("pipelines kept: %u of %u left (%u destroyed, %llu so far)", live - gone, live, gone, (unsigned long long)g_pso_evicted); }
}
static VkPipeline cpso_make(nr_prog *pr);
VkPipeline nr_cpso_get(nr_prog *pr) {
    VkPipeline have = __atomic_load_n(&pr->cpipe, __ATOMIC_ACQUIRE); if (have || !pr->sh[5]) return have;
    if (!nr_code_hold(pr->sh[5])) return VK_NULL_HANDLE; have = cpso_make(pr); nr_code_let(pr->sh[5]); return have;
}
static VkPipeline cpso_make(nr_prog *pr) {
    VkPipeline have = VK_NULL_HANDLE, made = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pr->pl,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = pr->sh[5]->mod, .pName = "main" } };
    pthread_once(&g_pc_once, pcache_open);
    uint64_t t0 = pso_clock();
    int form = bad_form(pr->sh[5]->hex, NULL); if (form == BP_SKIP) { pso_count(t0); return VK_NULL_HANDLE; }
    if (form) { nr_shader *p = shader_plain(pr->sh[5]); if (p) ci.stage.module = p->mod; if (form == BP_NOOPT) ci.flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT; }
    t_bv = pr->sh[5]->hex; t_bf = NULL; int busy = busy_enter(t_bv, NULL);
    if (nrv.vkCreateComputePipelines(N.dev, form == BP_NOOPT ? VK_NULL_HANDLE : g_pcache, 1, &ci, NULL, &made)) { NLOG("[RED] compute pipeline %s not made", pr->sh[5]->hex); made = VK_NULL_HANDLE; }
    else if (form) bad_made(pr->sh[5]->hex, NULL, form);
    t_bv = NULL; busy_leave(busy);
    pso_count(t0);
    if (!made) return VK_NULL_HANDLE;
    // (the pre-build and the drawing thread may make the same one at once: the first is kept)
    if (!__atomic_compare_exchange_n(&pr->cpipe, &have, made, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { nrv.vkDestroyPipeline(N.dev, made, NULL); return have; }
    pcache_note_new(); plist_add_cs(pr->sh[5]);
    return made;
}
// ---------- Captures as compute (nr_tfc.c): the capture variant of a program's vertex shader as a compute shader reading the vertex streams in f (spv_tf_compute), made
// once per program layout and fetch list (a capture's formats rarely change: Arceus's field recording has one); a failure is remembered too, and that capture goes
// the vertex route. Synchronous, as the vertex route's capture pipelines are (a capture left out would leave its buffers stale for the draws that read them) ----------
typedef struct tfc_ent { nr_shader *vs; VkPipelineLayout pl; nr_tfc_fetch f; VkShaderModule m; VkPipeline p; struct tfc_ent *next; } tfc_ent;
static tfc_ent *g_tfc[256]; static pthread_mutex_t g_tfc_mu = PTHREAD_MUTEX_INITIALIZER;
VkPipeline nr_tfc_pso(nr_prog *pr, const nr_tfc_fetch *f) {
    nr_shader *vs = pr ? pr->sh[0] : NULL; if (!vs || !vs->vnw || !(pr->pcst & VK_SHADER_STAGE_COMPUTE_BIT)) return VK_NULL_HANDLE;
    uint64_t h = 1469598103934665603ull ^ (uint64_t)(uintptr_t)vs ^ (uint64_t)(uintptr_t)pr->pl * 31; const uint8_t *fb = (const uint8_t *)f;
    for (size_t i = 0; i < sizeof *f; i++) { h ^= fb[i]; h *= 1099511628211ull; }
    h ^= h >> 29; tfc_ent **head = &g_tfc[h & 255];
    pthread_mutex_lock(&g_tfc_mu);
    for (tfc_ent *e = *head; e; e = e->next) if (e->vs == vs && e->pl == pr->pl && !memcmp(&e->f, f, sizeof *f)) { pthread_mutex_unlock(&g_tfc_mu); return e->p; }
    tfc_ent *e = calloc(1, sizeof *e); if (!e) { pthread_mutex_unlock(&g_tfc_mu); return VK_NULL_HANDLE; }
    if (!nr_code_hold(vs)) { free(e); pthread_mutex_unlock(&g_tfc_mu); return VK_NULL_HANDLE; }
    e->vs = vs; e->pl = pr->pl; e->f = *f;
    size_t tw = 0, cw = 0; uint32_t *tc = spv_tf_variant(vs->vcode, vs->vnw, (const int (*)[2])vs->tf, NR_TF_BIND, &tw), *cc = tc ? spv_tf_compute(tc, tw, f->vf, f->nvf, NR_TF_BIND, NR_TFC_VB, NR_TFC_LOCAL, &cw) : NULL;
    { const char *d = getenv("DM_NR_TFC_DUMP");   // (diagnosis: the variants as files, <dir>/<shader>.tf.spv and .tfc.spv, for spirv-val / spirv-dis)
      if (d && *d) { char p[1100]; FILE *fo; snprintf(p, sizeof p, "%s/%s.tf.spv", d, vs->hex); if (tc && (fo = fopen(p, "wb"))) { fwrite(tc, 4, tw, fo); fclose(fo); }
                     snprintf(p, sizeof p, "%s/%s.tfc.spv", d, vs->hex); if (cc && (fo = fopen(p, "wb"))) { fwrite(cc, 4, cw, fo); fclose(fo); } } }
    if (cc) { VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = cw * 4, .pCode = cc };
        if (!nrv.vkCreateShaderModule(N.dev, &mi, NULL, &e->m)) {
            VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pr->pl,
                .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = e->m, .pName = "main" } };
            pthread_once(&g_pc_once, pcache_open);
            uint64_t t0 = pso_clock();
            if (nrv.vkCreateComputePipelines(N.dev, g_pcache, 1, &ci, NULL, &e->p)) e->p = VK_NULL_HANDLE;
            pso_count(t0); } }
    free(tc); free(cc); nr_code_let(vs);
    if (e->p) NLOG("transform feedback: vertex %s's capture as compute made (%d inputs, %d streams)", vs->hex, f->nvf, f->nslot);
    else NLOG("[RED] transform feedback: vertex %s's capture as compute %s: the vertex route for it", vs->hex, !tc ? "has no capture variant" : !cc ? "could not be made from it (a format or built-in it does not know)" : "was refused by the driver");
    e->next = *head; *head = e;
    pthread_mutex_unlock(&g_tfc_mu);
    return e->p;
}
// a capture's program: its vertex shader alone (the capture runs only that stage; the fragment shader the game left bound made one capture many pipeline keys)
nr_prog *nr_prog_of_vs(nr_shader *vs) { nr_shader *sh[6] = { vs, NULL, NULL, NULL, NULL, NULL }; return vs ? prog_for(sh) : NULL; }
