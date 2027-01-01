// The older engine after the native renderer lost the GPU (tests: dm/android/app/jni/tests/t_nr_fallback.c). On Arm's own Mali driver a native-renderer run can end
// in a lost device well after 30 s of play (#146: a Mali-G615 MC2 on r44p1, about 40 s in at every start), where boot_state, gone once a start played 30 s, saw
// nothing and safe_start never moved. Here:
//   nr_fallback_lost   the native renderer lost the device (nr_core.c nr_device_lost, before it ends the run): one more such start in <files>/nr_lost, kept for
//                      this driver and app version like safe_start's level; only on the phone's own driver and a Mali / Immortalis, PowerVR or Xclipse GPU
//   nr_fallback_good   a run played 10 minutes without that: the count starts over (unless the switch is already made)
//   nr_fallback        at start, after env.txt and before the native renderer becomes the default: from NRF_AT such starts on, DM_RENDERER=old (the NVN->Vulkan
//                      engine), unless the player set DM_RENDERER in env.txt. An update or another driver starts over with the native renderer
// Returns 1 from nr_fallback_lost when this loss made the switch (the caller tells the player), and from nr_fallback when this start uses the older engine.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>

#define NRF_AT 2
static void nrf_key(char *k, size_t n) {
    const char *drv = getenv("DM_VK_DRIVER"), *ver = getenv("DM_APP_VERSION");
    snprintf(k, n, "%s|%s", drv && *drv ? drv : "stock", ver ? ver : "?");
}
static int nrf_count_in(const char *files, const char *name, int *other) {   // the starts counted for this driver and version; *other: the file was for another one
    char p[1200], line[64] = "", had[512] = "", key[512]; snprintf(p, sizeof p, "%s/%s", files, name); nrf_key(key, sizeof key); *other = 0;
    FILE *f = fopen(p, "r"); if (!f) return 0;
    int n = 0; if (fgets(line, sizeof line, f)) n = atoi(line); if (fgets(had, sizeof had, f)) had[strcspn(had, "\r\n")] = 0; fclose(f);
    if (strcmp(had, key)) { *other = 1; return 0; }
    return n < 0 ? 0 : n;
}
static int nrf_count(const char *files, int *other) { return nrf_count_in(files, "nr_lost", other); }   // (the lost GPUs)
// Which GPUs the count is for, by the name in gpu.txt (boot_guard_main), on the phone's own driver only. PowerVR and Xclipse since 12-31: such a phone started the same way
//   for ever, and a player on an Xclipse 940 had to find the older engine by hand (Paldea #50). What is Mali's alone stays Mali's: the older engine's Vulkan 1.1 floor
//   (nr_fallback, #438). Not an Adreno. The old rule on the others: DM_RENDERER=native in env.txt
enum { NRF_OTHER, NRF_MALI, NRF_POWERVR, NRF_XCLIPSE };
static const char *nrf_gpu(const char *files) {   // its name, for the rule, the log and the player
    static char gpu[256]; char p[1200]; snprintf(p, sizeof p, "%s/gpu.txt", files); gpu[0] = 0;
    FILE *f = fopen(p, "r"); if (f) { if (!fgets(gpu, sizeof gpu, f)) gpu[0] = 0; fclose(f); } gpu[strcspn(gpu, "\r\n")] = 0;
    return gpu[0] ? gpu : "?";
}
static int nrf_family(const char *files) {
    const char *drv = getenv("DM_VK_DRIVER"), *gpu; if (drv && *drv) return NRF_OTHER;
    gpu = nrf_gpu(files);
    return strcasestr(gpu, "mali") || strcasestr(gpu, "immortalis") ? NRF_MALI : strcasestr(gpu, "powervr") ? NRF_POWERVR : strcasestr(gpu, "xclipse") ? NRF_XCLIPSE : NRF_OTHER;
}
static int nrf_applies(const char *files) { return nrf_family(files) != NRF_OTHER; }
// Two that are never switched (12-31): a Switch 2 program (title ID 04...: choose_game's DM_PROGRAM_ID) has no older engine, which never ran it (GameMenu.java leaves the choice out
//   for it too); and an engine the player chose (DM_RENDERER in env.txt, the menu's Graphics engine) stays: counted, but nobody is told of a switch. Read at start: the default is
//   set under the same name later
static int nrf_s2(void) { const char *id = getenv("DM_PROGRAM_ID"); return id && !strncmp(id, "04", 2); }
static int g_nrf_own;
static void nrf_own(void) { const char *rr = getenv("DM_RENDERER"); g_nrf_own = rr && *rr; }
// What the player is told when the switch is made (android_main.c, a notice): after lost GPUs, or after crashes of the driver's shader compiler. Driver packages: Mali's only
#define NRF_TOLD 1
static void nr_fallback_told(const char *files, int crashed, char *out, size_t n) {   // (crashed 2: on the dma-buf heap, nr_fallback_heap)
    if (crashed == 2) { snprintf(out, n, "The new renderer closed the game on this phone's GPU driver (%s), so the older engine is used from now on. An update or DM_RENDERER=native in env.txt brings the new renderer back.", nrf_gpu(files)); return; }
    int mali = nrf_family(files) == NRF_MALI; const char *pk = mali ? ", a driver package" : "";
    if (crashed) snprintf(out, n, "The new renderer crashed this phone's own GPU driver (%s) at %s starts, so the older engine is used from now on. An update%s or DM_RENDERER=native in env.txt brings the new renderer back.", nrf_gpu(files), mali ? "two" : "three", pk);
    else snprintf(out, n, "The new renderer lost the GPU twice on this phone's own driver (%s), so the older engine is used from now on. An update%s or DM_RENDERER=native in env.txt brings the new renderer back.", nrf_gpu(files), pk);
}
static int nr_fallback_lost(const char *files) {
#ifdef DM_NATIVE_ONLY
    (void)files; return 0;   // (a build without the older engine: nothing to fall back to)
#endif
    if (!nrf_applies(files)) return 0;
    if (nrf_s2()) { fprintf(stderr, "boot: the native renderer lost the GPU (%s): not counted, a Switch 2 program has no older engine\n", nrf_gpu(files)); return 0; }
    int other, n = nrf_count(files, &other) + 1; char p[1200], key[512]; snprintf(p, sizeof p, "%s/nr_lost", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "w"); if (!f) return 0; fprintf(f, "%d\n%s\n", n, key); fclose(f);
    fprintf(stderr, "boot: the native renderer lost the GPU on this phone's own driver (%s; %d start%s so far%s)\n", nrf_gpu(files), n, n == 1 ? "" : "s",
            n > NRF_AT ? "" : g_nrf_own ? "; DM_RENDERER in env.txt keeps the engine" : n == NRF_AT ? ": the next start uses the older engine" : "; at 2 the older engine takes over");
    return n == NRF_AT && !g_nrf_own;
}
// A Mali that lost the GPU with the 3D under 70 % (nr_tex.c mali_floor: seen on a G610 with PanVK) first gets a floor, not the older engine: <files>/nr_lost_scale,
//   kept for this driver and app version, and every start after it sets DM_NR_RES_MALI_MIN=0.7 unless env.txt has its own. That loss is not counted above; a loss with
//   the floor in place is. scale: the 3D's scale when the GPU went (0: not known). nr_fallback_scale_lost returns 1 when this loss made the marker
#define NRF_FLOOR "0.7"
static int nrf_scale_gpu(const char *files) {   // (a Mali by its name: nr_tex.c has the floor for no other GPU, whatever else comes to count above)
    char p[1200], gpu[256] = ""; snprintf(p, sizeof p, "%s/gpu.txt", files); FILE *f = fopen(p, "r"); if (f) { if (!fgets(gpu, sizeof gpu, f)) gpu[0] = 0; fclose(f); }
    return nrf_applies(files) && (strcasestr(gpu, "mali") || strcasestr(gpu, "immortalis"));
}
static int nrf_scale_marked(const char *files) {
    char p[1200], key[512], had[512] = ""; snprintf(p, sizeof p, "%s/nr_lost_scale", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "r"); if (!f) return 0; if (!fgets(had, sizeof had, f)) had[0] = 0; fclose(f); had[strcspn(had, "\r\n")] = 0;
    return !strcmp(had, key);
}
static int nr_fallback_scale_lost(const char *files, float scale) {
    if (!nrf_scale_gpu(files) || !(scale > 0 && scale < 0.695f) || nrf_scale_marked(files)) return 0;
    const char *e = getenv("DM_NR_RES_MALI_MIN"); if (e && *e) return 0;   // (the player's own floor: nothing for us to change)
    char p[1200], key[512]; snprintf(p, sizeof p, "%s/nr_lost_scale", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "w"); if (!f) return 0; fprintf(f, "%s\n", key); fclose(f);
    fprintf(stderr, "boot: the GPU was lost with the 3D at %d %%: from the next start it stays at 70 %% or more on this phone\n", (int)(scale * 100 + 0.5f));
    return 1;
}
static int nr_fallback_scale(const char *files) {   // at start, after env.txt: 1 = the floor set
    const char *e = getenv("DM_NR_RES_MALI_MIN"); if ((e && *e) || !nrf_scale_gpu(files) || !nrf_scale_marked(files)) return 0;
    setenv("DM_NR_RES_MALI_MIN", NRF_FLOOR, 1); fprintf(stderr, "boot: this phone lost the GPU with the 3D under 70 %% before: not under it now (DM_NR_RES_MALI_MIN)\n"); return 1;
}
// A run that crashed in the driver while the native renderer made a pipeline (nr_shader.c nr_crash_pipeline_note leaves <files>/nr_compiler_crash): the skip list
//   leaves that pipeline out next time (or makes it in a plainer form, not on Mali: nr_badpipe.h), but Arm's compiler can crash on the next one at the next start (Arceus
//   #192, Mali-G925 r49p1; #187 / #190 / #193), so such a start also counts as a lost GPU: from the second one on, the older engine. Called at start, before nr_fallback.
//   Returns 1 when this made the switch
// On a PowerVR or Xclipse the pipeline gets its plainer forms first (nr_badpipe.h: after one crash without the float rules, after two also without the driver's optimizer), and only
//   a third crash, where it would be left out and what it draws be missing, brings the older engine, which draws it. So these are counted apart from the lost GPUs, in
//   <files>/nr_ccrash. In one count with them the older engine came at the second, and the last form was never tried
#define NRF_CC_AT 3
static int nrf_ccrash(const char *files) {
    int other, n = nrf_count_in(files, "nr_ccrash", &other) + 1, now = n >= NRF_CC_AT; char p[1200], key[512]; nrf_key(key, sizeof key); nrf_own();
    fprintf(stderr, "boot: the last run crashed in the GPU driver's shader compiler while the native renderer made a pipeline (%s; %d start%s so far%s)\n", nrf_gpu(files), n, n == 1 ? "" : "s",
            !now ? "; that pipeline is made in a plainer form now, at 3 the older engine takes over" : g_nrf_own ? "; DM_RENDERER in env.txt keeps the engine" : ": the older engine from now on");
    snprintf(p, sizeof p, "%s/nr_ccrash", files); if (now) { unlink(p); snprintf(p, sizeof p, "%s/nr_lost", files); }   // (the switch is the lost GPUs': nr_fallback reads it there)
    FILE *f = fopen(p, "w"); if (!f) return 0; fprintf(f, "%d\n%s\n", now ? NRF_AT : n, key); fclose(f);
    return now && !g_nrf_own;
}
static int nr_fallback_compiler(const char *files) {
    char p[1200]; snprintf(p, sizeof p, "%s/nr_compiler_crash", files);
    if (access(p, F_OK)) return 0;
    unlink(p);
#ifdef DM_NATIVE_ONLY
    return 0;
#endif
    if (!nrf_applies(files) || nrf_s2()) return 0;
    if (nrf_family(files) != NRF_MALI) return nrf_ccrash(files);
    fprintf(stderr, "boot: the last run crashed in the GPU driver's shader compiler while the native renderer made a pipeline: counted with lost GPUs\n");
    nrf_own(); return nr_fallback_lost(files);
}
// The pools from the dma-buf heap as the second choice (nr_pool_fd.c g_heap_next, 12-31), on phones that went to the older engine at once until then (nr_fallback_nopool below). Nobody has
//   played on it yet, so one crash within its first 10 minutes sends the phone back there: <files>/nr_heap2 names the driver and version from before the driver gets the first
//   dma-buf (nr_fallback_heap_on), the crash handler adds "crashed" (nr_fallback_heap_crash: write only), and the next start reads it (nr_fallback_heap, before nr_fallback: 1 = the
//   older engine from now on, the caller tells the player)
static int g_nrf_heap = -1;
static void nr_fallback_heap_on(const char *files) {
    char p[1200], key[512]; snprintf(p, sizeof p, "%s/nr_heap2", files); nrf_key(key, sizeof key);
    if (g_nrf_heap < 0 && (g_nrf_heap = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) { (void)!write(g_nrf_heap, key, strlen(key)); (void)!write(g_nrf_heap, "\n", 1); }
}
static void nr_fallback_heap_crash(void) { if (g_nrf_heap >= 0) (void)!write(g_nrf_heap, "crashed\n", 8); }
static void nr_fallback_good(const char *files) {
    if (g_nrf_heap >= 0) { int fd = g_nrf_heap; char p[1200]; g_nrf_heap = -1; close(fd); snprintf(p, sizeof p, "%s/nr_heap2", files); unlink(p);
        fprintf(stderr, "boot: 10 min of play with the game's memory from the dma-buf heap: a crash from here on does not count against it\n"); }
    int other, n; char p[1200]; if (nrf_count_in(files, "nr_ccrash", &other) > 0) { snprintf(p, sizeof p, "%s/nr_ccrash", files); unlink(p);
        fprintf(stderr, "boot: 10 min of play without a crash in the GPU driver's shader compiler: their count starts over\n"); }
    n = nrf_count(files, &other); if (n <= 0 || n >= NRF_AT) return;
    snprintf(p, sizeof p, "%s/nr_lost", files); unlink(p);
    fprintf(stderr, "boot: 10 min of play without a lost GPU: the native renderer's count starts over\n");
}
// The native renderer found no way to give the GPU the game's memory pools (nr_core.c nr_pool_add: no host-pointer import, and the driver's exported memory
//   cannot be mapped over them): Galar #431 / #441, a PowerVR BXM-8-256 (MediaTek, Vulkan 1.1): the 216 MB pool "not backed", then a crash in the driver's
//   own allocator from vkCreateGraphicsPipelines at every start. The older engine copies pools into GPU memory itself and needs neither route. One such start
//   is enough (it is what the driver offers, not luck): <files>/nr_nopool, kept for this driver and app version, makes the next start use the older engine
static int nrf_nopool_mark(const char *files) {   // 1 = written now
    char p[1200], key[512], had[512] = ""; snprintf(p, sizeof p, "%s/nr_nopool", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "r"); if (f) { if (!fgets(had, sizeof had, f)) had[0] = 0; fclose(f); had[strcspn(had, "\r\n")] = 0; if (!strcmp(had, key)) return 0; }
    f = fopen(p, "w"); if (!f) return 0; fprintf(f, "%s\n", key); fclose(f);
    return 1;
}
static int nr_fallback_nopool(const char *files) {   // 1 = written now (the caller tells the player)
#ifdef DM_NATIVE_ONLY
    (void)files; return 0;
#endif
    if (!nrf_nopool_mark(files)) return 0;
    fprintf(stderr, "boot: the native renderer cannot give this GPU the game's memory: the next start uses the older engine\n");
    return 1;
}
static int nr_fallback_heap(const char *files) {   // (nr_fallback_heap_on, above)
    char p[1200], key[512], had[512] = "", say[64] = ""; snprintf(p, sizeof p, "%s/nr_heap2", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    if (!fgets(had, sizeof had, f)) had[0] = 0;
    if (!fgets(say, sizeof say, f)) say[0] = 0;
    fclose(f); unlink(p); had[strcspn(had, "\r\n")] = 0;
#ifdef DM_NATIVE_ONLY
    return 0;
#endif
    nrf_own(); if (strcmp(had, key) || strncmp(say, "crashed", 7) || g_nrf_own || nrf_s2() || !nrf_nopool_mark(files)) return 0;
    fprintf(stderr, "boot: the last run crashed with the game's memory from the dma-buf heap, the second choice on this driver (%s): the older engine from now on\n", nrf_gpu(files));
    return 1;
}
static int nrf_nopool(const char *files) {   // at start: 1 = the marker is for this driver and version (a stale one is removed)
    char p[1200], key[512], had[512] = ""; snprintf(p, sizeof p, "%s/nr_nopool", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "r"); if (!f) return 0; if (!fgets(had, sizeof had, f)) had[0] = 0; fclose(f); had[strcspn(had, "\r\n")] = 0;
    if (strcmp(had, key)) { unlink(p); fprintf(stderr, "boot: the no-pool-route fallback was for another driver or app version: the native renderer again\n"); return 0; }
    return 1;
}
static int nr_fallback(const char *files) {
#ifdef DM_NATIVE_ONLY
    (void)files; return 0;
#endif
    nrf_own();
    if (nrf_nopool(files)) {
        const char *rr = getenv("DM_RENDERER");
        if (rr && *rr) { fprintf(stderr, "boot: the native renderer could not back the game's memory on this driver, but env.txt sets DM_RENDERER=%s: kept\n", rr); return 0; }
        setenv("DM_RENDERER", "old", 1); setenv("DM_NR_FALLBACK", "2", 1);
        fprintf(stderr, "boot: the native renderer could not give this GPU the game's memory at the last start: the older engine draws this version (DM_RENDERER=native in env.txt, a driver package or an update tries the native renderer again)\n");
        return 1; }
    int other, n = nrf_count(files, &other); char p[1200]; snprintf(p, sizeof p, "%s/nr_lost", files);
    if (other) { unlink(p); fprintf(stderr, "boot: the older-engine fallback was for another driver or app version: the native renderer again\n"); return 0; }
    if (n < NRF_AT) return 0;
    const char *rr = getenv("DM_RENDERER");
    if (rr && *rr) { fprintf(stderr, "boot: the native renderer lost the GPU at %d starts, but env.txt sets DM_RENDERER=%s: kept\n", n, rr); return 0; }
    setenv("DM_RENDERER", "old", 1); setenv("DM_NR_FALLBACK", "1", 1);
    // and the older engine's Vulkan 1.1 floor (nvn_vk.c DM_VK_BASELINE: render passes, draw state in each pipeline): Galar #438, a Mali-G615 MC6 on r44p1 moved
    //   here by this fallback showed a black screen until the player turned on Old-driver mode, which drew it. The player's own choice in env.txt wins. Mali only: it was
    //   chosen for that phone, and nothing shows yet that a PowerVR or a Xclipse needs it (Old-driver mode in the menu turns it on there)
    if (nrf_family(files) == NRF_MALI) { const char *bl = getenv("DM_VK_BASELINE"); if (!bl || !*bl) { setenv("DM_VK_BASELINE", "1", 1); fprintf(stderr, "boot: the older engine at its Vulkan 1.1 floor (DM_VK_BASELINE=1, Old-driver mode), as Mali needs it there (#438)\n"); } }
    fprintf(stderr, "boot: the native renderer lost the GPU at %d starts on this phone's own driver (%s): the older engine draws this version (DM_RENDERER=native in env.txt, a driver package or an update tries the native renderer again)\n", n, nrf_gpu(files));
    return 1;
}
