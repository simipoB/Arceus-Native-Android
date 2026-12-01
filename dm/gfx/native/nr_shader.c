// Native renderer: the game's shaders (its own, compiled ahead of time to SPIR-V: shaders.pak, or <DM_SPV_DIR>/b-<chain>/<key>.spv + .vkr), programs and pipelines
#include "nr.h"
#include "dmsh_chain.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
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
static int spv_get(const uint8_t key[8], const char *hex, uint32_t **spv, size_t *ns, char **vkr, size_t *nr) {
    if (pak_get(key, spv, ns, vkr, nr)) return 1;
    const char *d = getenv("DM_SPV_DIR"); char p[1200];
    snprintf(p, sizeof p, "%s/b-%s/%s.spv", d ? d : ".", DMSH_CHAIN, hex); *spv = file_read(p, ns);
    snprintf(p, sizeof p, "%s/b-%s/%s.vkr", d ? d : ".", DMSH_CHAIN, hex); *vkr = file_read(p, nr);
    if (*spv && *vkr) return 1;
    free(*spv); free(*vkr); return 0;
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
static void patch(uint32_t **code, size_t *ns, uint32_t *(*f)(const uint32_t *, size_t, size_t *)) {
    size_t nw; uint32_t *c2 = f(*code, *ns / 4, &nw); if (c2) { free(*code); *code = c2; *ns = nw * 4; }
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
    c1_store(s, c1 ? c1 : (const uint8_t *)"", c1n); free(c1); free(meta);
    // the patches every driver needs (nvn_spv.c): bindings moved to this stage's range, unused capabilities and clip / cull arrays dropped, image capabilities,
    // vertex outputs starting at (0, 0, 0, 1) as on the hardware
    if (s->shift) spv_rebind(code, ns / 4, s->shift);
    ns = spv_strip_unused(code, ns / 4) * 4;
    ns = spv_strip_clipcull(code, ns / 4) * 4;
    patch(&code, &ns, spv_image_caps);
    if (st == 0 || st == 4) patch(&code, &ns, spv_init_outputs);   // (vertex, tess eval)
    spv_io_masks(code, ns / 4, &s->in_mask, &s->out_mask);
    if (st == 1) spv_frag_outputs(code, ns / 4, s->out_cls);
    if (st == 1) {   // DM_NR_FS_RELAXED=1 / 2 (a test, off): fragment float math 16 bits would not break marked RelaxedPrecision (Adreno and Mali run it at about twice the rate)
        static int lv = -1; if (lv < 0) { const char *e = getenv("DM_NR_FS_RELAXED"); lv = e ? atoi(e) : 0; if (lv) NLOG("fragment shaders: RelaxedPrecision level %d (DM_NR_FS_RELAXED)", lv); }
        if (lv > 0) { size_t nw; unsigned nr = 0; uint32_t *rc = spv_relaxed(code, ns / 4, lv, &nw, &nr); if (rc) { free(code); code = rc; ns = nw * 4; } } }
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = ns, .pCode = code };
    if (nrv.vkCreateShaderModule(N.dev, &ci, NULL, &s->mod)) { NLOG("[RED] shader %s: module not made", hex); free(code); free(s); return NULL; }
    if (st == 0 && (s->tf_stride[0] | s->tf_stride[1] | s->tf_stride[2] | s->tf_stride[3])) {   // transform feedback: the capture variant
        size_t tw; uint32_t *tc = spv_tf_variant(code, ns / 4, (const int (*)[2])s->tf, NR_TF_BIND, &tw);
        if (tc) { VkShaderModuleCreateInfo tci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = tw * 4, .pCode = tc }; if (nrv.vkCreateShaderModule(N.dev, &tci, NULL, &s->tfmod)) s->tfmod = VK_NULL_HANDLE; free(tc); }
        if (!s->tfmod) NLOG("[RED] shader %s: transform feedback capture variant not made", hex);
    }
    if (st == 1) { s->code = code; s->nw = ns / 4; } else free(code);
    return s;
}
static nr_shader *shader_get(const uint8_t key[8]) {
    uint32_t h = (key[0] | key[1] << 8) & 1023;
    pthread_mutex_lock(&g_shmu);
    for (shent *e = g_sh[h]; e; e = e->next) if (!memcmp(e->key, key, 8)) { pthread_mutex_unlock(&g_shmu); return e->s; }
    nr_shader *s = shader_load(key);
    shent *e = calloc(1, sizeof *e); memcpy(e->key, key, 8); e->s = s; e->next = g_sh[h]; g_sh[h] = e;   // (a missing one is remembered too)
    pthread_mutex_unlock(&g_shmu);
    return s;
}
void nr_shader_seen(const uint8_t key[8], const void *control, const void *code, uint32_t ncode) { (void)key; (void)control; (void)code; (void)ncode; }

// ---------- Programs ----------
static uint32_t key_hash_p(nr_shader *const sh[6]) { uint64_t h = 1469598103934665603ull; for (int i = 0; i < 6; i++) { h ^= (uint64_t)(uintptr_t)sh[i]; h *= 1099511628211ull; h ^= h >> 29; } return (uint32_t)h; }
static VkDescriptorType desc_type(int kind) {
    switch (kind) { case SPV_RES_UBO: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; case SPV_RES_SSBO: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; case SPV_RES_TEX: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        case SPV_RES_TBUF: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; case SPV_RES_IMG: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; case SPV_RES_IBUF: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        case SPV_RES_SAMP: return VK_DESCRIPTOR_TYPE_SAMPLER; case SPV_RES_SIMG: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; }
    return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
}
static nr_prog *g_progs[1024];
// the program a draw runs: the shaders of the programs bound per stage (NVN binds programs to some stages only: a draw may combine several), made once per combination
nr_prog *nr_prog_get(const prog_t *const bst[6]) {
    nr_shader *sh[6] = {0}; int any = 0;
    for (int st = 0; st < 6; st++) { if (!bst[st]) continue;   // (a program's shaders are numbered in the order the game gave them: each one's stage is its SPIR-V's)
        for (unsigned i = 0; i < 6; i++) { uint8_t key[8]; if (!prog_key(bst[st], i, key)) break; nr_shader *s = shader_get(key); if (s && s->stage == st) { sh[st] = s; any = 1; break; } } }
    if (!any) return NULL;
    uint32_t h = key_hash_p(sh) & 1023;
    pthread_mutex_lock(&g_shmu);
    for (nr_prog *o = g_progs[h]; o; o = o->next) if (!memcmp(o->sh, sh, sizeof sh)) { pthread_mutex_unlock(&g_shmu); return o; }
    pthread_mutex_unlock(&g_shmu);
    nr_prog *o = calloc(1, sizeof *o); memcpy(o->sh, sh, sizeof sh);
    o->compute = o->sh[5] != NULL;
    VkDescriptorSetLayoutBinding b[384]; uint32_t n = 0;
    for (int st = 0; st < 6; st++) { nr_shader *s = o->sh[st]; if (!s) continue;
        for (int i = 0; i < s->nres && n < 384; i++) b[n++] = (VkDescriptorSetLayoutBinding){ s->res[i].binding + s->shift, desc_type(s->res[i].kind), s->res[i].count ? s->res[i].count : 1, s->vkstage, NULL }; }
    o->tf = o->sh[0] && o->sh[0]->tfmod;
    if (o->tf) for (int k = 0; k < 4 && n < 384; k++) if (o->sh[0]->tf_stride[k]) b[n++] = (VkDescriptorSetLayoutBinding){ NR_TF_BIND + (uint32_t)k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL };
    uint32_t nd = 0; for (uint32_t i = 0; i < n; i++) nd += b[i].descriptorCount;
    o->push = N.maxpush && nd <= N.maxpush;   // (its descriptors pushed into the command buffer, no set: nr_exec.c desc_bind)
    VkDescriptorSetLayoutCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = o->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = n, .pBindings = b };
    nrv.vkCreateDescriptorSetLayout(N.dev, &dci, NULL, &o->dsl);
    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 20 };   // (a capture: the first vertex and each buffer's starting word)
    VkPipelineLayoutCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &o->dsl, .pushConstantRangeCount = o->tf ? 1u : 0u, .pPushConstantRanges = &pcr };
    nrv.vkCreatePipelineLayout(N.dev, &pci, NULL, &o->pl);
    pthread_mutex_lock(&g_shmu); o->next = g_progs[h]; g_progs[h] = o; pthread_mutex_unlock(&g_shmu);
    return o;
}

// ---------- Pipelines ----------
// The driver's pipeline cache, kept on disk between runs: nr_pipeline_cache.bin beside the older engine's cache (DM_VK_PCACHE; DM_NR_PCACHE names it, "0": none).
// Read at the first pipeline made, written when the app goes to the background (nr_cache_save) if it grew. A file whose header is not this GPU's and driver's
// (vendor, device, pipelineCacheUUID) is left out: the driver starts empty and the next save replaces it.
static VkPipelineCache g_pcache; static pthread_once_t g_pc_once = PTHREAD_ONCE_INIT; static size_t g_pc_disk; static pthread_mutex_t g_pc_mu = PTHREAD_MUTEX_INITIALIZER;
static int pcache_path(char *out, size_t n) {
    const char *e = getenv("DM_NR_PCACHE"); if (e) { if (!*e || !strcmp(e, "0")) return 0; snprintf(out, n, "%s", e); return 1; }
    const char *v = getenv("DM_VK_PCACHE"); if (!v) return 0;
    snprintf(out, n, "%s", v); char *sl = strrchr(out, '/'); size_t at = sl ? (size_t)(sl + 1 - out) : 0;
    snprintf(out + at, n - at, "nr_pipeline_cache.bin"); return 1;
}
static void pcache_open(void) {
    char path[1100]; void *d = NULL; size_t n = 0;
    if (pcache_path(path, sizeof path)) { FILE *f = fopen(path, "rb");
        if (f) { fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f); if (l > 32) { d = malloc((size_t)l); if (d) n = fread(d, 1, (size_t)l, f); } fclose(f); }
        if (d && n > 32) { const uint8_t *h = d; uint32_t hs, ver, ven, dev; memcpy(&hs, h, 4); memcpy(&ver, h + 4, 4); memcpy(&ven, h + 8, 4); memcpy(&dev, h + 12, 4);
            if (hs < 32 || hs > n || ver != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || ven != N.props.vendorID || dev != N.props.deviceID || memcmp(h + 16, N.props.pipelineCacheUUID, 16)) {
                NLOG("pipeline cache %s is another GPU's or driver's: not used", path); free(d); d = NULL; n = 0; } }
        else { free(d); d = NULL; n = 0; } }
    VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = n, .pInitialData = d };
    if (nrv.vkCreatePipelineCache(N.dev, &ci, NULL, &g_pcache)) { ci.initialDataSize = 0; ci.pInitialData = NULL; n = 0; nrv.vkCreatePipelineCache(N.dev, &ci, NULL, &g_pcache); }
    free(d);
    size_t have = 0; if (g_pcache) nrv.vkGetPipelineCacheData(N.dev, g_pcache, &have, NULL);
    g_pc_disk = n ? have : 0;
    if (n) NLOG("pipeline cache read: %.1f MB", n / 1048576.0);
}
void nr_cache_save(void) {   // (the app going to the background: rsel_select.c's nvn_vk_cache_save)
    char path[1100]; if (!g_pcache || !N.dev || !pcache_path(path, sizeof path)) return;
    pthread_mutex_lock(&g_pc_mu);
    size_t n = 0; void *d = NULL;
    if (!nrv.vkGetPipelineCacheData(N.dev, g_pcache, &n, NULL) && n && n != g_pc_disk && (d = malloc(n)) && !nrv.vkGetPipelineCacheData(N.dev, g_pcache, &n, d)) {
        char tmp[1110]; snprintf(tmp, sizeof tmp, "%s.tmp", path); FILE *f = fopen(tmp, "wb");
        if (f) { int ok = fwrite(d, 1, n, f) == n; ok &= !fclose(f); if (ok && !rename(tmp, path)) { g_pc_disk = n; NLOG("pipeline cache saved: %.1f MB", n / 1048576.0); } else remove(tmp); } }
    free(d); pthread_mutex_unlock(&g_pc_mu);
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
typedef struct fvar { nr_shader *fs; uint64_t drop; uint32_t um, sm; VkShaderModule m; struct fvar *next; } fvar;
static fvar *g_fvars;
static VkShaderModule frag_module(nr_shader *fs, uint64_t written, const uint32_t cfmt[8]) {
    uint64_t drop = fs->in_mask & ~written; uint32_t um = 0, sm = 0;
    for (int i = 0; i < 8; i++) { int c = cfmt[i] ? nr_fmt_is_int((VkFormat)cfmt[i]) : 0; if (c && fs->out_cls[i] == 0) { if (c == 1) um |= 1u << i; else sm |= 1u << i; } }
    if ((!drop && !um && !sm) || !fs->code) return fs->mod;
    for (fvar *v = g_fvars; v; v = v->next) if (v->fs == fs && v->drop == drop && v->um == um && v->sm == sm) return v->m;
    uint32_t *code = fs->code; size_t nw = fs->nw; uint32_t *own = NULL;
    if (drop) { size_t n2; uint32_t *c2 = spv_drop_inputs(code, nw, drop, &n2); if (c2) { own = c2; code = c2; nw = n2; } }
    if (um | sm) { size_t n2; uint32_t *c2 = spv_int_outputs(code, nw, um, sm, &n2); if (c2) { free(own); own = c2; code = c2; nw = n2; } else NRED_ONCE(45, "shader %s: float outputs into integer targets could not be rewritten", fs->hex); }
    VkShaderModule m = fs->mod;
    if (own) { VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = own }; if (nrv.vkCreateShaderModule(N.dev, &ci, NULL, &m)) m = fs->mod; free(own); }
    if (getenv("DM_NR_LOGVAR")) NLOG("fragment %s variant: inputs dropped %#llx, uint outputs %#x, sint outputs %#x", fs->hex, (unsigned long long)drop, um, sm);
    fvar *v = calloc(1, sizeof *v); v->fs = fs; v->drop = drop; v->um = um; v->sm = sm; v->m = m; v->next = g_fvars; g_fvars = v;
    return m;
}
static VkPipeline pso_make(const nr_pkey *k) {
    nr_prog *pr = k->prog; nr_shader *vs = pr->sh[0], *fs = pr->sh[1];
    if (!vs) return VK_NULL_HANDLE;
    VkVertexInputBindingDescription vb[17]; VkVertexInputAttributeDescription va[32]; VkVertexInputBindingDivisorDescriptionEXT vd[16]; uint32_t nvb = 0, nva = 0, nvd = 0, have = 0;
    for (uint32_t loc = 0; loc < 32; loc++) { if (!k->attr[loc].used) continue;
        uint32_t b = k->attr[loc].bind;
        va[nva++] = (VkVertexInputAttributeDescription){ loc, b, (VkFormat)k->attr[loc].fmt, b == 16 ? 0 : k->attr[loc].off };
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
    if (!N.ind_blend && ncb > 1) for (uint32_t i = 1; i < ncb; i++) cb[i] = cb[0];
    VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .logicOpEnable = k->logic_en && N.logic_op, .logicOp = (VkLogicOp)k->logic_op, .attachmentCount = ncb, .pAttachments = cb };
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                             VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 7, .pDynamicStates = dyn };
    VkPipelineShaderStageCreateInfo st[5]; uint32_t nst = 0; uint64_t written = vs->out_mask;
    for (int i = 2; i <= 4; i++) if (pr->sh[i]) written = pr->sh[i]->out_mask;   // (the last stage before the fragment one)
    if (k->tfcap) {   // a capture: the vertex stage's variant alone
        if (!vs->tfmod) return VK_NULL_HANDLE;
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs->tfmod, .pName = "main" };
    } else
    for (int i = 0; i < 5; i++) { nr_shader *s = pr->sh[i]; if (!s || (i == 1 && k->discard)) continue;
        if ((i == 2 && !N.geom) || ((i == 3 || i == 4) && !N.tess)) { NRED_ONCE(44, "a program with a geometry / tessellation stage this device lacks: not drawn"); return VK_NULL_HANDLE; }
        st[nst++] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = s->vkstage, .module = i == 1 ? frag_module(s, written, k->cfmt) : s->mod, .pName = "main" }; }
    VkPipelineTessellationStateCreateInfo ts = { .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = 3 };
    VkFormat dsf = (VkFormat)k->dfmt;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = ncb, .pColorAttachmentFormats = cf,
        .depthAttachmentFormat = nr_fmt_depth(dsf) ? dsf : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = nr_fmt_stencil(dsf) ? dsf : VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = nst, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pTessellationState = pr->sh[3] ? &ts : NULL, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &bs, .pDynamicState = &dy, .layout = pr->pl };
    if (nr_rp_on()) {   // render passes in place of dynamic rendering (nr_rp.c): made against the compatible pass of the same shape
        uint32_t kc[8] = { 0 }; for (uint32_t i = 0; i < ncb; i++) kc[i] = (uint32_t)cf[i];
        gi.pNext = NULL; gi.subpass = 0; gi.renderPass = nr_rp_compat(kc, ncb, (uint32_t)dsf, (uint32_t)ms.rasterizationSamples);
        if (!gi.renderPass) return VK_NULL_HANDLE; }
    pthread_once(&g_pc_once, pcache_open);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = nrv.vkCreateGraphicsPipelines(N.dev, g_pcache, 1, &gi, NULL, &p);
    if (r) { NLOG("[RED] pipeline (vertex %s, fragment %s) not made (%d)", vs->hex, pr->sh[1] ? pr->sh[1]->hex : "-", r); return VK_NULL_HANDLE; }
    return p;
}
typedef struct pent { nr_pkey k; VkPipeline p; struct pent *next; } pent;
enum { PHASH = 8192 };
static pent *g_ps[PHASH];
_Static_assert(sizeof(nr_pkey) % 8 == 0, "nr_pkey is hashed 8 bytes at a time");
static uint32_t key_hash(const nr_pkey *k) {   // (8 bytes a step: the key is ~720 bytes and hashed on every draw)
    const uint64_t *w = (const uint64_t *)k; uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof *k / 8; i++) { h ^= w[i]; h *= 0x100000001b3ull; h ^= h >> 29; }
    return (uint32_t)(h ^ h >> 32);
}
static uint64_t g_npso;
static VkPipeline nr_pso_find(const nr_pkey *k);
static __thread nr_pkey t_lastk; static __thread VkPipeline t_lastp; static __thread int t_last_ok;   // (the last pipeline this thread got: most draws repeat the state before them)
VkPipeline nr_pso_get(const nr_pkey *k) {
    if (t_last_ok && !memcmp(&t_lastk, k, sizeof *k)) return t_lastp;
    VkPipeline r = nr_pso_find(k); t_lastk = *k; t_lastp = r; t_last_ok = 1; return r;
}
static VkPipeline nr_pso_find(const nr_pkey *k) {
    uint32_t h = key_hash(k) % PHASH;
    pthread_mutex_lock(&g_shmu);
    for (pent *e = g_ps[h]; e; e = e->next) if (!memcmp(&e->k, k, sizeof *k)) { pthread_mutex_unlock(&g_shmu); return e->p; }
    pthread_mutex_unlock(&g_shmu);
    VkPipeline p = pso_make(k);
    pent *e = calloc(1, sizeof *e); e->k = *k; e->p = p;
    pthread_mutex_lock(&g_shmu); e->next = g_ps[h]; g_ps[h] = e; g_npso++; pthread_mutex_unlock(&g_shmu);
    return p;
}
VkPipeline nr_cpso_get(nr_prog *pr) {
    if (pr->cpipe || !pr->sh[5]) return pr->cpipe;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pr->pl,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = pr->sh[5]->mod, .pName = "main" } };
    pthread_once(&g_pc_once, pcache_open);
    if (nrv.vkCreateComputePipelines(N.dev, g_pcache, 1, &ci, NULL, &pr->cpipe)) { NLOG("[RED] compute pipeline %s not made", pr->sh[5]->hex); pr->cpipe = VK_NULL_HANDLE; }
    return pr->cpipe;
}
