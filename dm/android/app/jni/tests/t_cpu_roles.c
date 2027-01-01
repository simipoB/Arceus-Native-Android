// Which cores the threads really get (host/cpu_roles.c), on a chip of this test's choice: the kernel's files and sched_setaffinity are played here. The pipeline builder on a Snapdragon 8 Gen 1 (every
//   fast core the frame's), as the frame moves with eco, and with DM_CPU_ASSIST_BIG=0; on a Snapdragon 8 Elite Gen 5 nothing differs, the log line neither. The layouts themselves: t_cpu_topo.c
// Linux / WSL: cc -o /tmp/t_cpu_roles t_cpu_roles.c -lpthread && /tmp/t_cpu_roles
#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
static FILE *t_fopen(const char *p, const char *m); static int t_setaffinity(int tid, size_t n, const cpu_set_t *s);
#define fopen t_fopen
#define sched_setaffinity t_setaffinity
#include "../../../../host/cpu_roles.c"
#undef fopen
static const long *g_cap, *g_khz; static uint32_t g_got[8];   // (g_got: the last mask of thread 0..7)
static FILE *t_fopen(const char *p, const char *m) {
    int c; char w[64]; static char b[32]; if (sscanf(p, "/sys/devices/system/cpu/cpu%d/%63s", &c, w) != 2) return fopen(p, m);
    if (c > 7) return NULL;
    snprintf(b, sizeof b, "%ld\n", !strcmp(w, "cpu_capacity") ? g_cap[c] : g_khz[c]); return fmemopen(b, strlen(b), "r");
}
static int t_setaffinity(int tid, size_t n, const cpu_set_t *s) { (void)n; uint32_t m = 0; for (int i = 0; i < 32; i++) if (CPU_ISSET(i, s)) m |= 1u << i; if (tid > 0 && tid < 8) g_got[tid] = m; return 0; }
static int fails; static void check(int ok, const char *what) { printf("%s %s\n", ok ? "✓" : "✗", what); fails += !ok; }
enum { BUILDER = 1, PREWARM, JOB };
static int one(const char *chip, const long *cap, const long *khz, const char *sw, const uint32_t want[4], const char *line) {   // want: the builder's cores at first, with the frame on fr[0], fr[1], and how many threads its work gets
    fflush(stdout); int st = 0; pid_t c = fork(); if (c) { waitpid(c, &st, 0); return !WIFEXITED(st) || WEXITSTATUS(st); }
    g_cap = cap; g_khz = khz; if (sw) setenv("DM_CPU_ASSIST_BIG", sw, 1); else unsetenv("DM_CPU_ASSIST_BIG"); char log[] = "/tmp/t_cpu_roles.XXXXXX", s[400], l[800] = ""; int fd = mkstemp(log); if (fd < 0) _exit(2);
    dup2(fd, 2); setvbuf(stderr, NULL, _IONBF, 0); int gen1 = cap[4] == 807; const uint32_t fr[2] = { gen1 ? 0xf0 : 0xc0, gen1 ? 0x70 : 0x3f }, bg[2] = { gen1 ? 0x0f : 0x3f, gen1 ? 0x8f : 0xc0 };
    dm_cpu_role_tid(BUILDER, DM_ROLE_ASSIST, 1); dm_cpu_role_tid(PREWARM, DM_ROLE_BG, 1); dm_cpu_role_tid(JOB, DM_ROLE_WORKER, 1); uint32_t a = g_got[BUILDER], w = g_got[JOB];
    dm_cpu_roles_frame(fr[0]); uint32_t b = g_got[BUILDER], pb = g_got[PREWARM]; int n = dm_cpu_role_cores(DM_ROLE_ASSIST); dm_cpu_roles_frame(fr[1]); uint32_t d = g_got[BUILDER], pd = g_got[PREWARM];
    snprintf(s, sizeof s, "%s%s%s: the builder on %#x at first, %#x with the frame on %#x, %#x with it on %#x; %d threads for such work", chip, sw ? ", DM_CPU_ASSIST_BIG=" : "", sw ? sw : "", a, b, fr[0], d, fr[1], n);
    check(a == want[0] && b == want[1] && d == want[2] && (uint32_t)n == want[3], s);
    check(pb == bg[0] && pd == bg[1] && g_got[JOB] == w && w == (gen1 ? 0xf0u : 0xffu), "  the background work and the game's job threads as before");
    FILE *f = fopen(log, "r"); int hit = 0; while (f && fgets(l, sizeof l, f)) { l[strcspn(l, "\n")] = 0; hit |= !strcmp(l, line); } if (f) fclose(f); remove(log); snprintf(s, sizeof s, "  it says: %s", line); check(hit, s);
    fflush(stdout); _exit(fails != 0);
}
int main(void) {
    static const long cap1[8] = { 330, 330, 330, 330, 807, 807, 807, 1024 }, khz1[8] = { 1785600, 1785600, 1785600, 1785600, 2496000, 2496000, 2496000, 2995200 };
    static const long cap5[8] = { 780, 780, 780, 780, 780, 780, 1024, 1024 }, khz5[8] = { 3628800, 3628800, 3628800, 3628800, 3628800, 3628800, 4742400, 4742400 };
    int bad = 0;
    bad += one("Snapdragon 8 Gen 1", cap1, khz1, NULL, (const uint32_t[]){ 0x70, 0x70, 0x8f, 3 }, "[cpu] roles: the frame's threads on 4,5,6,7: pipeline builds and uploads on 4,5,6 beside them, only little cores are left (DM_CPU_ASSIST_BIG=0: on those), background on 0,1,2,3 (2 threads moved)");
    bad += one("Snapdragon 8 Gen 1", cap1, khz1, "0", (const uint32_t[]){ 0x70, 0x0f, 0x8f, 4 }, "[cpu] roles: the frame's threads on 4,5,6,7: pipeline builds and uploads on 0,1,2,3, background on 0,1,2,3 (2 threads moved)");
    for (int i = 0; i < 2; i++) bad += one("Snapdragon 8 Elite Gen 5", cap5, khz5, i ? "0" : NULL, (const uint32_t[]){ 0x3f, 0x3f, 0xc0, 6 }, "[cpu] roles: the frame's threads on 6,7: pipeline builds and uploads on 0,1,2,3,4,5, background on 0,1,2,3,4,5 (2 threads moved)");
    printf("SUMMARY: %s\n", bad ? "FAILED" : "all right"); return bad != 0;
}
