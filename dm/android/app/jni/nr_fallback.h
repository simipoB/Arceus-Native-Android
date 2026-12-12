// The older engine after the native renderer lost the GPU (tests: dm/android/app/jni/tests/t_nr_fallback.c). On Arm's own Mali driver a native-renderer run can end
// in a lost device well after 30 s of play (#146: a Mali-G615 MC2 on r44p1, about 40 s in at every start), where boot_state, gone once a start played 30 s, saw
// nothing and safe_start never moved. Here:
//   nr_fallback_lost   the native renderer lost the device (nr_core.c nr_device_lost, before it ends the run): one more such start in <files>/nr_lost, kept for
//                      this driver and app version like safe_start's level; only on the phone's own driver and a Mali / Immortalis GPU
//   nr_fallback_good   a run played 10 minutes without that: the count starts over (unless the switch is already made)
//   nr_fallback        at start, after env.txt and before the native renderer becomes the default: from NRF_AT such starts on, DM_RENDERER=old (the NVN->Vulkan
//                      engine), unless the player set DM_RENDERER in env.txt. An update or another driver starts over with the native renderer
// Returns 1 from nr_fallback_lost when this loss made the switch (the caller tells the player), and from nr_fallback when this start uses the older engine.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define NRF_AT 2
static void nrf_key(char *k, size_t n) {
    const char *drv = getenv("DM_VK_DRIVER"), *ver = getenv("DM_APP_VERSION");
    snprintf(k, n, "%s|%s", drv && *drv ? drv : "stock", ver ? ver : "?");
}
static int nrf_count(const char *files, int *other) {   // the starts counted for this driver and version; *other: the file was for another one
    char p[1200], line[64] = "", had[512] = "", key[512]; snprintf(p, sizeof p, "%s/nr_lost", files); nrf_key(key, sizeof key); *other = 0;
    FILE *f = fopen(p, "r"); if (!f) return 0;
    int n = 0; if (fgets(line, sizeof line, f)) n = atoi(line); if (fgets(had, sizeof had, f)) had[strcspn(had, "\r\n")] = 0; fclose(f);
    if (strcmp(had, key)) { *other = 1; return 0; }
    return n < 0 ? 0 : n;
}
static int nrf_applies(const char *files) {   // the phone's own driver on a Mali / Immortalis (gpu.txt, boot_guard_main)
    const char *drv = getenv("DM_VK_DRIVER"); if (drv && *drv) return 0;
    char p[1200], gpu[256] = ""; snprintf(p, sizeof p, "%s/gpu.txt", files); FILE *f = fopen(p, "r"); if (f) { if (!fgets(gpu, sizeof gpu, f)) gpu[0] = 0; fclose(f); }
    return strcasestr(gpu, "mali") != NULL || strcasestr(gpu, "immortalis") != NULL;
}
static int nr_fallback_lost(const char *files) {
#ifdef DM_NATIVE_ONLY
    (void)files; return 0;   // (a build without the older engine: nothing to fall back to)
#endif
    if (!nrf_applies(files)) return 0;
    int other, n = nrf_count(files, &other) + 1; char p[1200], key[512]; snprintf(p, sizeof p, "%s/nr_lost", files); nrf_key(key, sizeof key);
    FILE *f = fopen(p, "w"); if (!f) return 0; fprintf(f, "%d\n%s\n", n, key); fclose(f);
    fprintf(stderr, "boot: the native renderer lost the GPU on this phone's own Mali driver (%d start%s so far%s)\n", n, n == 1 ? "" : "s",
            n == NRF_AT ? ": the next start uses the older engine" : n > NRF_AT ? "" : "; at 2 the older engine takes over");
    return n == NRF_AT;
}
static void nr_fallback_good(const char *files) {
    int other, n = nrf_count(files, &other); if (n <= 0 || n >= NRF_AT) return;
    char p[1200]; snprintf(p, sizeof p, "%s/nr_lost", files); unlink(p);
    fprintf(stderr, "boot: 10 min of play without a lost GPU: the native renderer's count starts over\n");
}
static int nr_fallback(const char *files) {
#ifdef DM_NATIVE_ONLY
    (void)files; return 0;
#endif
    int other, n = nrf_count(files, &other); char p[1200]; snprintf(p, sizeof p, "%s/nr_lost", files);
    if (other) { unlink(p); fprintf(stderr, "boot: the older-engine fallback was for another driver or app version: the native renderer again\n"); return 0; }
    if (n < NRF_AT) return 0;
    const char *rr = getenv("DM_RENDERER");
    if (rr && *rr) { fprintf(stderr, "boot: the native renderer lost the GPU at %d starts, but env.txt sets DM_RENDERER=%s: kept\n", n, rr); return 0; }
    setenv("DM_RENDERER", "old", 1); setenv("DM_NR_FALLBACK", "1", 1);
    fprintf(stderr, "boot: the native renderer lost the GPU at %d starts on this phone's own Mali driver: the older engine draws this version (DM_RENDERER=native in env.txt, a driver package or an update tries the native renderer again)\n", n);
    return 1;
}
