// Shaders' code kept packed (nr_shader.c, nr_code_hold), with a game's own shader pack and its list of pipelines: every pipeline made again gets exactly the modules it got the
//   first time, none of them destroyed, while the packer runs as hard as it can beside four threads; and what it saves.   t_shader_code <data.trpfs | -> [off]   (t_shader_code.sh)
// The pipelines: the areas' list, by the game's archive (AREA_FD: a tree with nr_area_fd), or with "-" a list as the phone keeps it (nr_pipelines.bin, DM_NR_PLIST_SEED), in every tree.
// LIST_OUT=<file>: writes the pipelines as such a list.
#include "../native/nr_shader.c"
#include <malloc.h>
uint32_t gr_za_unmapped;
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
enum { NM = 1 << 16 }; static struct { uint64_t m, h; size_t n; } T[NM]; static pthread_mutex_t tm = PTHREAD_MUTEX_INITIALIZER; static uint64_t bytes, count, lost; static __thread uint64_t t_sig;   // (live modules: open-addressed, 1 a hole)
static PFN_vkCreateShaderModule R_c; static PFN_vkDestroyShaderModule R_d;
static size_t at(uint64_t m) { size_t i = (m >> 4) * 0x9e3779b1u & (NM - 1); while (T[i].m && T[i].m != m) i = (i + 1) & (NM - 1); return i; }
static VKAPI_ATTR VkResult VKAPI_CALL w_c(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    VkResult r = R_c(d, ci, a, m); if (r) return r; uint64_t h = 0xcbf29ce484222325ull; for (size_t i = 0; i < ci->codeSize / 4; i++) { h ^= ci->pCode[i]; h *= 0x100000001b3ull; h ^= h >> 29; }
    pthread_mutex_lock(&tm); size_t i = at((uint64_t)*m); T[i].m = (uint64_t)*m; T[i].h = h; T[i].n = ci->codeSize; bytes += ci->codeSize; count++; pthread_mutex_unlock(&tm); return r; }
static VKAPI_ATTR void VKAPI_CALL w_d(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { if (!m) return; pthread_mutex_lock(&tm); size_t i = at((uint64_t)m); if (!T[i].m || !T[i].n) lost++; else { bytes -= T[i].n; count--; T[i].n = 0; } pthread_mutex_unlock(&tm); R_d(d, m, a); }
static void sig(const VkPipelineShaderStageCreateInfo *s) { pthread_mutex_lock(&tm); size_t i = at((uint64_t)s->module); if (!T[i].m || !T[i].n) lost++; else t_sig = (t_sig ^ T[i].h) * 0x100000001b3ull + (uint64_t)s->stage; pthread_mutex_unlock(&tm); }
static VKAPI_ATTR VkResult VKAPI_CALL w_g(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) { t_sig = 7; for (uint32_t i = 0; i < ci->stageCount; i++) sig(&ci->pStages[i]); *p = (VkPipeline)(uintptr_t)64; return VK_SUCCESS; }   // (the driver itself not asked: only what it would be given matters)
static VKAPI_ATTR void VKAPI_CALL w_dp(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {}
static nr_pkey *K; static uint64_t *S; static uint32_t nk; static _Atomic uint32_t made, wrong; static _Atomic int stop;
static void *maker(void *a) { uint32_t s = (uint32_t)(uintptr_t)a; for (uint32_t i = 0; i < nk; i++) { uint32_t j = (i * 7u + s * 997u) % nk; VkPipeline p = pso_make(&K[j]); made++; if (!p || t_sig != S[j]) wrong++; } return NULL; }
static void *packer(void *a) { while (!stop) code_sweep(0); return NULL; }
static double heap(void) { malloc_trim(0); struct mallinfo2 h = mallinfo2(); return (double)(h.uordblks + h.hblkhd) / 1048576.0; }
int main(int c, char **v) {
    int off = c > 2 && !strcmp(v[2], "off"); if (off) setenv("DM_NR_CODE_PACK", "0", 1);
    setenv("DM_PROGRAM_ID", getenv("GAME"), 1); setenv("DM_NR_NORM_CACHE", "0", 0); nr_init(); if (!N.dev) return 2;
    R_c = nrv.vkCreateShaderModule; R_d = nrv.vkDestroyShaderModule; nrv.vkCreateShaderModule = w_c; nrv.vkDestroyShaderModule = w_d; nrv.vkCreateGraphicsPipelines = w_g; nrv.vkDestroyPipeline = w_dp;
#ifdef AREA_FD
    if (strcmp(v[1], "-")) { int fd = open(v[1], O_RDONLY); nr_area_fd(fd, v[1]); }
#endif
    pthread_once(&g_pc_once, pcache_open);
    for (int i = 0, q = 0; i < 1800 && q < 3; i++) { usleep(50000); int b = __atomic_load_n(&g_prewarm_live, __ATOMIC_ACQUIRE) != 0;
#ifdef AREA_FD
        pthread_mutex_lock(&g_ar_mu); for (uint32_t s = g_ar_head; s != g_ar_tail; s++) b |= g_arq[s % ARQ].live || g_arq[s % ARQ].next < g_ar.ar[g_arq[s % ARQ].area].n; pthread_mutex_unlock(&g_ar_mu);
#endif
        q = b ? 0 : q + 1; }
    uint32_t cap = (uint32_t)g_npso; K = calloc(cap, sizeof *K); S = calloc(cap, 8); pthread_mutex_lock(&g_shmu); for (int h = 0; h < PHASH; h++) for (pent *e = g_ps[h]; e; e = e->next) if (nk < cap && e->p) K[nk++] = e->k; pthread_mutex_unlock(&g_shmu);
    { const char *o = getenv("LIST_OUT"); FILE *f = o ? fopen(o, "wb") : NULL; for (uint32_t i = 0; f && i < nk; i++) { plist_rec r; rec_of(&r, &K[i]); fwrite(&r, sizeof r, 1, f); } if (f) fclose(f); }
    for (uint32_t i = 0; i < nk; i++) { if (!pso_make(&K[i])) wrong++; S[i] = t_sig; } CHECK(nk > 500 && !wrong && !lost, "%u pipelines", nk);
    uint64_t raw, pk; uint32_t out, all; nr_code_stats(&raw, &pk, &out, &all);
    if (off) { sleep(CODE_IDLE + 4); nr_code_stats(&raw, &pk, &out, &all); CHECK(!out && !pk && raw, "off: %u shaders kept, %.1f MB here, %.1f MB of modules", all, raw / 1048576.0, bytes / 1048576.0); printf("SUMMARY: %s\n", fails ? "FAILED" : "all right"); fflush(stdout); _exit(fails != 0); }
    for (uint32_t i = 0; i < nk; i++) pso_make(&K[i]); double h0 = heap(); uint64_t b0 = bytes; nr_code_stats(&raw, &pk, &out, &all); printf("in use: %u shaders, %u packed, %.1f MB of code here, %.1f MB in %llu modules, heap %.1f MB\n", all, out, raw / 1048576.0, b0 / 1048576.0, (unsigned long long)count, h0);
    uint64_t t0 = pso_clock(); for (int i = 0; i < 90; i++) { usleep(100000); nr_code_stats(&raw, &pk, &out, &all); if (out == all) break; }
    double h1 = heap(); CHECK(out == all && !raw && !count, "left alone for %.1f s: all %u packed (%.1f MB), modules left %llu, heap %.1f MB", (pso_clock() - t0) / 1e9, all, pk / 1048576.0, (unsigned long long)count, h1);
    t0 = pso_clock(); for (uint32_t i = 0; i < nk; i++) { pso_make(&K[i]); if (t_sig != S[i]) wrong++; } CHECK(!wrong && !lost, "made again from the packed code: the same modules (%.2f ms each)", (pso_clock() - t0) / 1e6 / nk);
    pthread_t p, m[4]; pthread_create(&p, NULL, packer, NULL); made = 0; for (int i = 0; i < 4; i++) pthread_create(&m[i], NULL, maker, (void *)(uintptr_t)i); for (int i = 0; i < 4; i++) pthread_join(m[i], NULL); stop = 1; pthread_join(p, NULL);
    CHECK(!wrong && !lost && made == nk * 4, "four threads and the packer: %u made, %u wrong, %llu destroyed modules used; taken out %u times", (unsigned)made, (unsigned)wrong, (unsigned long long)lost, (unsigned)g_code_back);
    int pins = 0, bad = 0; for (int h = 0; h < 1024; h++) for (shent *e = g_sh[h]; e; e = e->next) if (e->s) { pins += e->s->pins != 0; if (nr_code_hold(e->s)) { bad += (*code_raw(e->s))[0] != 0x07230203; nr_code_let(e->s); } else bad++; } CHECK(!pins && !bad, "nobody holds one, every one comes back");
    printf("SUMMARY: %s\n", fails ? "FAILED" : "all right"); fflush(stdout); _exit(fails != 0);
}
