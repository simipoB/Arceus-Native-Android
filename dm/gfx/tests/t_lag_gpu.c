// The fence lag as nvn_frame.c has it (the whole part, cut out by t_lag_gpu.sh) on a made-up GPU and clock: whose frame job waits for the frame before in full, has that wait put off or cut short;
//   that a wait put off is made in full before the next frame may be written; and whether it is taken out of the frame's work (nvn_work.h). Scarlet / Violet: a Mali and an Xclipse have it put
//   off without a setting since 12-31. Each case is a process of its own (the code asks once).   bash t_lag_gpu.sh
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>
typedef struct { uint32_t magic, fenced; uint64_t fence, rq_pos; } sync_t;
typedef enum { NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED, NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED } NVNsyncWaitResult;
// what the part takes from the rest of the file and the renderer
static char said[4096]; static int nsaid;
static void say(const char *f, ...) { va_list a; va_start(a, f); size_t n = strlen(said); vsnprintf(said + n, sizeof said - n, f, a); va_end(a); n = strlen(said); snprintf(said + n, sizeof said - n, "\n"); nsaid++; }
#define LOG(...) say(__VA_ARGS__)
static uint64_t clk = 1000000, done_at[64]; static const char *gpu; static int at30;
static uint64_t now_ns(void) { return clk; }
static int mtl_wait(uint64_t f, uint64_t timeout) { if (done_at[f] <= clk) return 1; if (!timeout) return 0; clk = done_at[f]; return 1; }
static int rq_present_fence(uint64_t p, uint64_t t, uint64_t *f) { (void)p; (void)t; (void)f; return 0; }
static int rq_sync_fence(const sync_t *s, uint64_t t, uint64_t *f) { (void)s; (void)t; (void)f; return 0; }
static void rq_drain(void) {}
static _Atomic uint64_t t_sync_ns, g_wait_sync_ns, g_st_sync_ns; static __thread int g_lag_here = 1;
static int za_lag_default(void) { return 0; }
int g_gr_game; const char *nvn_vk_gpu_name(void) { return gpu; }
#include CUT
static int arc_at30(void) { return at30; }

enum { FULL, PUT_OFF, SHORT };
static const char *const names[] = { "waits in full", "wait put off", "wait cut short" };
static const struct kase { const char *gpu, *lag, *safe; int game, at30, want, counted, lines; const char *what; } K[] = {   // counted: the wait put off is no frame work; lines: what is said about it in the log, -1: any
#if DM_PORT_PALDEA
    { "Mali-G720-Immortalis MC12", NULL, NULL, 4, 0, PUT_OFF, 1, 2, "Dimensity 9300" }, { "Mali-G57", NULL, NULL, 4, 0, PUT_OFF, 1, 2, "Mali-G57" }, { "Mali-G610 MC4", NULL, NULL, 4, 0, PUT_OFF, 1, 2, "PanVK" },
    { "Samsung Xclipse 940", NULL, NULL, 4, 0, PUT_OFF, 1, 2, "Exynos 2400" }, { "Mali-G720-Immortalis MC12", "0", NULL, 4, 0, FULL, 0, 0, "Mali, DM_NVN_SYNC_LAG=0" },
    { "Mali-G720-Immortalis MC12", NULL, "0", 4, 0, FULL, 0, 1, "Mali, DM_NVN_LAG_SAFE=0: not the plain lag" }, { "Mali-G720-Immortalis MC12", NULL, NULL, 6, 0, FULL, 0, 1, "Mali, Scarlet's Switch 2 program" },
    { "Adreno (TM) 840", "1", NULL, 4, 0, PUT_OFF, 0, -1, "a top Snapdragon, on by the quality tier: as before" }, { "Adreno (TM) 840", "1", "0", 4, 0, SHORT, 0, -1, "a top Snapdragon, DM_NVN_LAG_SAFE=0: as before" },
    { "Adreno (TM) 840", NULL, NULL, 4, 0, FULL, 0, 0, "a top Snapdragon without the tier: as before" }, { "Adreno (TM) 730", NULL, NULL, 4, 0, FULL, 0, 0, "another Snapdragon: as before" },
    { "PowerVR D-Series DXT-48-1536 MC1", NULL, NULL, 4, 0, FULL, 0, 0, "Tensor G5: as before" },
#else
    { "Mali-G925-Immortalis MC12", "1", NULL, 3, 0, PUT_OFF, 1, -1, "Dimensity 9400, on by the quality tier" }, { "Samsung Xclipse 950", "1", NULL, 3, 0, PUT_OFF, 1, -1, "Exynos 2500, on by the quality tier" },
    { "Mali-G925-Immortalis MC12", "1", NULL, 3, 1, FULL, 0, -1, "Dimensity 9400 held at 30" }, { "Mali-G925-Immortalis MC12", NULL, NULL, 3, 0, FULL, 0, 0, "Dimensity 9400 without the tier" },
    { "Adreno (TM) 840", "1", NULL, 3, 0, PUT_OFF, 0, -1, "a top Snapdragon: as before" }, { "Adreno (TM) 840", "1", "0", 3, 0, SHORT, 0, -1, "a top Snapdragon, DM_NVN_LAG_SAFE=0: as before" },
    { "Adreno (TM) 840", NULL, NULL, 3, 0, FULL, 0, 0, "a top Snapdragon without the tier: as before" },
#endif
};
// the frame job of frame n: the frame before is waited for, frame n goes to the GPU, the wait put off is made, the next frame may be written. 20 ms of GPU a frame, the job comes 5 ms after the last
static int job(int n, uint64_t *counted, int *over) {
    sync_t s = { .fenced = 1, .fence = (uint64_t)n - 1 }; clk += 5000000;
    nvn_lag_site(1); sync_wait_(&s, UINT64_MAX); nvn_lag_site(0); int early = done_at[n - 1] > clk;   // (the frame before is still being drawn here)
    done_at[n] = (done_at[n - 1] > clk ? done_at[n - 1] : clk) + 20000000;
    uint64_t c0 = t_sync_ns, t1 = clk; nvn_lag_finish(); *over = done_at[n - 1] > clk; *counted = t_sync_ns - c0;
    if (*counted && *counted != clk - t1) *counted = 1;   // (not the whole wait)
    return !early ? FULL : *over ? SHORT : PUT_OFF;
}
static int one(const struct kase *k) {
    if (k->lag) setenv("DM_NVN_SYNC_LAG", k->lag, 1); else unsetenv("DM_NVN_SYNC_LAG");
    if (k->safe) setenv("DM_NVN_LAG_SAFE", k->safe, 1); else unsetenv("DM_NVN_LAG_SAFE");
    g_gr_game = k->game; at30 = k->at30; done_at[9] = clk + 20000000; uint64_t c; int over;
    if (!k->lag) { gpu = NULL; int r = job(10, &c, &over); if (r != FULL || c) { printf("FAIL %s: before the device is made: %s\n", k->what, names[r]); return 1; } }   // (the name comes later: not decided yet)
    else done_at[10] = done_at[9] + 20000000;
    gpu = k->gpu; int bad = 0, r = 0; uint64_t cs = 0;
    for (int n = 11; n < 20; n++) { r = job(n, &c, &over); cs += c; bad |= r != k->want || (k->counted ? c < 10000000 : c != 0) || over != (k->want == SHORT); }
    sync_t s = { .fenced = 1, .fence = 19 }; clk += 1000000; sync_wait_(&s, UINT64_MAX); int other = done_at[19] <= clk; bad |= other != (k->want != SHORT);   // (a wait of the game that is none of the job's: in full, but under the plain lag)
    int lines = k->lines < 0 || nsaid == k->lines; bad |= !lines;
    printf("%s %s (%s): %s%s%s\n", bad ? "FAIL" : "ok  ", k->what, k->gpu, names[r], cs ? ", not counted as work" : "", lines ? "" : ", other log lines than wanted"); if (said[0]) printf("%s", said);
    return bad;
}
int main(void) {
    int bad = 0, n = (int)(sizeof K / sizeof *K);
    for (int i = 0; i < n; i++) { fflush(stdout); pid_t p = fork(); if (!p) { int r = one(&K[i]); fflush(stdout); _exit(r); } int st; waitpid(p, &st, 0); bad += !WIFEXITED(st) || WEXITSTATUS(st); }
    printf("%d of %d\n", n - bad, n); return bad != 0;
}
