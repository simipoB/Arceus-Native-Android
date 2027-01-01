// Thread roles by the phone's cores (cpu_topo.h has the plan and why; android_main.c pin_update places the frame's own two threads and tells this file where).
//   dm_cpu_role(role, keep): the calling thread takes its role's cores now; keep=1 for a thread that lives as long as the game (it is moved again when the frame's
//   threads move, a hot phone capping its prime cores). keep=0 for threads that end (per-image transcode helpers, a prewarm), so no thread id is kept that the
//   system may give to another thread later. dm_cpu_role_tid: the same for another thread (the game's job threads, android_main.c). DM_CPU_ROLES=0, or
//   DM_CPU_PIN=off, leaves every thread where the scheduler puts it, as before. Linux / Android only: elsewhere nothing is done
#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <sys/syscall.h>
#include "cpu_topo.h"
#include "cpu_roles.h"

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static topo_plan_t g_p; static int g_on;
static uint32_t g_frame;   // the cores the frame's two threads are on now (pin_update), 0 until it has run
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { pid_t tid; int role; } g_reg[48]; static int g_nreg;

static long rd_long(int c, const char *what) {
    char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/%s", c, what); FILE *f = fopen(p, "r"); long v = 0;
    if (f) { if (fscanf(f, "%ld", &v) != 1) v = 0; fclose(f); } return v;
}
static void mask_text(uint32_t m, char *b, size_t n) {
    size_t a = 0; b[0] = 0;
    for (int i = 0; i < TOPO_MAX && a + 4 < n; i++) if (m >> i & 1) a += (size_t)snprintf(b + a, n - a, a ? ",%d" : "%d", i);
}
static void init(void) {
    const char *e = getenv("DM_CPU_ROLES"), *pin = getenv("DM_CPU_PIN");
    g_on = !(e && !strcmp(e, "0")) && !(pin && !strcmp(pin, "off"));
    long cap[TOPO_MAX], f[TOPO_MAX]; int n = 0;
    for (int c = 0; c < TOPO_MAX; c++) { cap[c] = rd_long(c, "cpu_capacity"); f[c] = rd_long(c, "cpufreq/cpuinfo_max_freq"); if (cap[c] > 0 || f[c] > 0) n = c + 1; }
    g_p = topo_plan(cap, f, n); { const char *b = getenv("DM_CPU_ASSIST_BIG"); g_p.apart = b && !strcmp(b, "0"); }
    if (!g_on) { fprintf(stderr, "[cpu] roles: off (%s): threads where the scheduler puts them\n", e && !strcmp(e, "0") ? "DM_CPU_ROLES=0" : "DM_CPU_PIN=off"); return; }
    if (g_p.uniform) { fprintf(stderr, "[cpu] roles: %d cores alike%s: threads where the scheduler puts them\n", topo_count(g_p.all), g_p.all ? "" : " (none readable)"); return; }
    char t[100], l[100], w[100], b[100]; mask_text(g_p.top, t, sizeof t); mask_text(g_p.little, l, sizeof l); mask_text(g_p.worker, w, sizeof w); mask_text(topo_bg(&g_p, 0), b, sizeof b);
    fprintf(stderr, "[cpu] roles (%s): strongest cores %s, little %s; frame workers on %s, background on %s while the frame is on the strongest (DM_CPU_ROLES=0: off)\n",
            g_p.by_clock ? "by clock: no cpu_capacity" : "by cpu_capacity", t, l[0] ? l : "none", w, b);
}
static uint32_t mask_of(int role) {
    switch (role) {
    case DM_ROLE_WORKER: return g_p.worker;
    case DM_ROLE_ASSIST: return topo_assist(&g_p, g_frame);
    case DM_ROLE_BG:     return topo_bg(&g_p, g_frame);
    default:             return g_p.all;
    }
}
static int place(pid_t tid, uint32_t m) {
    if (!m) return 0;
    cpu_set_t s; CPU_ZERO(&s); for (int i = 0; i < TOPO_MAX; i++) if (m >> i & 1) CPU_SET(i, &s);
    return sched_setaffinity(tid, sizeof s, &s) == 0 ? 1 : errno == ESRCH ? -1 : 0;
}
int dm_cpu_roles_on(void) { pthread_once(&g_once, init); return g_on && !g_p.uniform; }
void dm_cpu_role_tid(int tid, int role, int keep) {
    if (!dm_cpu_roles_on() || tid <= 0) return;
    pthread_mutex_lock(&g_mu);
    place((pid_t)tid, mask_of(role));
    if (keep) { int i = 0; for (; i < g_nreg; i++) if (g_reg[i].tid == tid) { g_reg[i].role = role; break; }
                if (i == g_nreg && g_nreg < (int)(sizeof g_reg / sizeof *g_reg)) { g_reg[g_nreg].tid = tid; g_reg[g_nreg].role = role; g_nreg++; } }
    pthread_mutex_unlock(&g_mu);
}
void dm_cpu_role(int role, int keep) { dm_cpu_role_tid((int)syscall(SYS_gettid), role, keep); }
// pin_update (android_main.c): the frame's two threads are now on <cpus> (a mask of core numbers). The kept threads whose cores depend on it move
void dm_cpu_roles_frame(uint32_t cpus) {
    if (!dm_cpu_roles_on()) return;
    pthread_mutex_lock(&g_mu);
    if (cpus != g_frame) {
        g_frame = cpus; int moved = 0;
        for (int i = 0; i < g_nreg; i++) {
            if (g_reg[i].role != DM_ROLE_ASSIST && g_reg[i].role != DM_ROLE_BG) continue;
            int r = place((pid_t)g_reg[i].tid, mask_of(g_reg[i].role));
            if (r < 0) { g_reg[i--] = g_reg[--g_nreg]; continue; }   // (the thread has ended)
            moved += r;
        }
        char f[100], a[100], b[100]; mask_text(cpus, f, sizeof f); mask_text(topo_assist(&g_p, cpus), a, sizeof a); mask_text(topo_bg(&g_p, cpus), b, sizeof b);
        fprintf(stderr, "[cpu] roles: the frame's threads on %s: pipeline builds and uploads on %s%s, background on %s (%d threads moved)\n", f, a,
                topo_beside(&g_p, cpus) ? " beside them, only little cores are left (DM_CPU_ASSIST_BIG=0: on those)" : "", b, moved);
    }
    pthread_mutex_unlock(&g_mu);
}
// how many threads a pool of <role> work should have at most: its cores (at least 1)
int dm_cpu_role_cores(int role) {
    if (!dm_cpu_roles_on()) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
    pthread_mutex_lock(&g_mu); int n = topo_count(mask_of(role)); pthread_mutex_unlock(&g_mu); return n > 0 ? n : 1;
}
#else
#include "cpu_roles.h"
#include <unistd.h>
int dm_cpu_roles_on(void) { return 0; }
void dm_cpu_role_tid(int tid, int role, int keep) { (void)tid; (void)role; (void)keep; }
void dm_cpu_role(int role, int keep) { (void)role; (void)keep; }
void dm_cpu_roles_frame(uint32_t cpus) { (void)cpus; }
int dm_cpu_role_cores(int role) { (void)role; long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
#endif
