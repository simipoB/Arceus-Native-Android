// CPU topology → thread roles (host/cpu_roles.c; unit test android/app/jni/tests/t_cpu_topo.c). Pure: no system calls, so the plan can be checked on a PC.
//
// Phones mix core designs: a Galaxy S25+ has 2 prime + 6 performance cores, a Snapdragon 8 Gen 3 1 + 5 + 2 little, a Tensor G3 1 + 4 + 4 little, a Helio G99
//   2 big + 6 little, a Snapdragon 680 4 + 4. Before this only the two threads a frame waits on (the game's main thread and the presenting thread) were placed
//   (android_main.c pin_update); everything else ran where the scheduler put it, so a shader build or a texture upload could take a prime core from the frame,
//   and the game's job threads could land on a little core. Each core's capacity (the kernel's cpu_capacity: the scheduler's own measure, design and clock
//   together, 1024 for the strongest) decides; the top clock (cpuinfo_max_freq) only where a capacity is missing.
//   top     the strongest cores (within 3 % of the strongest)
//   little  under half the strongest's capacity (under 80 % of its clock without capacities: a clock alone hides the design)
//   worker  every core but the little ones, for the threads that share a frame's work (the game's job threads, the render workers); all cores when that leaves
//           fewer than 4, so a 2 big + 6 little phone does not crowd its job threads onto the 2 cores the frame's own two threads hold
//   assist  worker cores the frame's two threads are not on, for work a frame may wait for (pipeline builds, texture uploads): fast cores, not the frame's; where the
//           frame is on every fast core, beside it (topo_beside)
//   bg      every core the frame's two threads are not on, for work nothing waits for (prewarm, the shader cache, movie decode, the touch scans); little ones included
//   uniform every core alike: nothing is placed (as before)
// "Not on the frame's cores" needs at least 2 cores left, else all cores (a quad-core phone keeps its threads together).
#ifndef CPU_TOPO_H
#define CPU_TOPO_H
#include <stdint.h>

#define TOPO_MAX 32
typedef struct { uint32_t all, top, little, worker; int uniform, by_clock, apart; } topo_plan_t;   // apart: assist never beside the frame (DM_CPU_ASSIST_BIG=0)

static inline int topo_count(uint32_t m) { return __builtin_popcount(m); }

static inline topo_plan_t topo_plan(const long *cap, const long *fmax, int n) {
    topo_plan_t p = { 0, 0, 0, 0, 1, 0, 0 };
    if (n > TOPO_MAX) n = TOPO_MAX;
    int use_cap = 1, any = 0;
    for (int i = 0; i < n; i++) if (cap[i] > 0 || fmax[i] > 0) { any = 1; if (cap[i] <= 0) use_cap = 0; }
    if (!any) return p;
    long key[TOPO_MAX], K = 0;
    for (int i = 0; i < n; i++) { key[i] = use_cap ? cap[i] : fmax[i]; if (key[i] > 0) { p.all |= 1u << i; if (key[i] > K) K = key[i]; } }
    p.by_clock = !use_cap;
    long little_pct = use_cap ? 50 : 80;
    for (int i = 0; i < n; i++) if (key[i] > 0) {
        if (key[i] * 100 >= K * 97) p.top |= 1u << i;
        if (key[i] * 100 < K * little_pct) p.little |= 1u << i;
    }
    p.uniform = p.top == p.all;
    p.worker = p.all & ~p.little; if (topo_count(p.worker) < 4) p.worker = p.all;
    return p;
}
// Each core's speed now, for the frame's two threads (android_main.c pin_update): its capacity scaled by the clock it may run at now (scaling_max_freq over
//   cpuinfo_max_freq), the kernel's own model; the clock alone where any core with a clock lacks a capacity or a top clock. Galar #442 / #453, a Dimensity 8300
//   (1 + 3 Cortex-A715, 4 Cortex-A510): MediaTek capped the three A715s under the A510s' 2.2 GHz, and by clock alone the frame went to the four little cores
//   (30-45 ms of CPU a frame outdoors) while the A715s, still about twice as fast at that clock, took the shader builds. 0 for a core with no clock now (off)
static inline void topo_speed(const long *cap, const long *cur, const long *fmax, long *out, int n) {
    int use = 1; if (n > TOPO_MAX) n = TOPO_MAX;
    for (int i = 0; i < n; i++) if (cur[i] > 0 && (cap[i] <= 0 || fmax[i] <= 0)) use = 0;
    for (int i = 0; i < n; i++) out[i] = cur[i] <= 0 ? 0 : use ? (long)((long long)cap[i] * 1000 * (cur[i] < fmax[i] ? cur[i] : fmax[i]) / fmax[i]) : cur[i];
}
// the frame's two threads are on <frame> (0: not placed yet: the top cores stand in)
static inline uint32_t topo_off_frame(uint32_t from, uint32_t all, uint32_t frame) { uint32_t m = from & ~frame; return topo_count(m) >= 2 ? m : topo_count(all & ~frame) >= 2 ? all & ~frame : all; }
static inline uint32_t topo_bg(const topo_plan_t *p, uint32_t frame) { return topo_off_frame(p->all, p->all, frame ? frame : p->top); }
// Is every fast core the frame's, so that only little ones are left? One strongest core is one too few for two threads, so on 1 + 3 + 4 cores (Snapdragon 8 Gen 1 / 2, 888, 870, 778G, 7 Gen 3,
//   Dimensity 8300 / 9200, Exynos 2200, Tensor G4) the three next to it join the frame, and on 4 + 4 (Snapdragon 6 Gen 1, Exynos 1480) the four big ones are its place anyway. A pipeline that draws
//   wait for, left out of the picture meanwhile, was then built on the little cores, by their capacity two to four times slower (12-31). It goes beside the frame's threads now, on every worker core
//   but one of the strongest, which stays theirs alone; its lower priority (nice 4, theirs is -10) keeps them first. One fast core free (the frame on the middle ones, DM_CPU_ECO): as before
static inline int topo_beside(const topo_plan_t *p, uint32_t frame) { return !p->apart && p->top && topo_count(p->worker) > 2 && !(topo_off_frame(p->worker, p->all, frame ? frame : p->top) & p->worker); }
static inline uint32_t topo_assist(const topo_plan_t *p, uint32_t frame) {
    return topo_beside(p, frame) ? p->worker & ~(1u << (31 - __builtin_clz(p->top))) : topo_off_frame(p->worker, p->all, frame ? frame : p->top); }
#endif
