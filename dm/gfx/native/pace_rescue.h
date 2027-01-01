// The present gate's rescue (nr_api.c vsync_gate): when the GPU can not fit the interval, holding presents to the display's vsyncs starves it, so the gate stands
//   aside for a while (10 s, doubled at each failed try up to 160 s), and the game paces by its own clock for the rest of the run. Pure, tests/t_pace_rescue.c.
// 12-24: judged over 2 s, not 30 frames: those are one second at 30 fps but half a second at 60, and a menu opening tripped it (16 of 30 late, S26+ Arceus).
//   Tried and left out: giving the game the vsync link back after 20 s of steady frames. On Shield at 40 fps all 5 returns tripped the gate again at once, but the
//   link waited 50 ms a frame there instead of 25 (vsync_period.h vp_link_iv), so those runs say nothing about a return with the right interval. Arceus, whose
//   interval was right, showed no clear gain from one. Not tried again since: it stays out until phone runs with a real trip show fewer uneven frames with it.
#pragma once
#include <stdint.h>
#define PR_S 1000000000ull
typedef struct { uint64_t until, len, t0; int n, late, tries; } pace_rescue;   // aside until, the next wait; the window's start, frames, late ones
// Which late frames count (12-25): the GPU busy for over 6 tenths of the interval, or the frame kept waiting as long inside our own present (for a picture of the
//   window or an older frame's fence). S26+ Arceus at the idle 30 fps: 151 of 151 frames late and 66.6 ms apart for nine minutes, each present waiting 62 ms, the
//   GPU at 17 of 33 ms, so by the GPU alone nothing counted. A load's late frames (the game's own work, 2-6 ms of GPU, a short present) still do not.
static inline int pr_gpu(double gpu_ms, double iv_ms) { return gpu_ms > iv_ms * 0.6; }
static inline int pr_counts(int late, double gpu_ms, double present_ms, double iv_ms) { return late && (pr_gpu(gpu_ms, iv_ms) || present_ms > iv_ms * 0.6); }
// The grid's step a refresh later (nr_api.c pace_phase_note) came right before that stall: a stall within 5 s of one means no more steps at this screen rate
static inline int pr_step_blamed(uint64_t now, uint64_t stepped) { return stepped && now - stepped < 5 * PR_S; }
static inline void pr_reset(pace_rescue *p) { p->until = 0; p->len = 10 * PR_S; p->t0 = 0; p->n = p->late = p->tries = 0; }
// 1: aside now. *again: the wait has just ended
static inline int pr_aside(pace_rescue *p, uint64_t now, int *again) {
    *again = 0; if (!p->until) return 0;
    if (now < p->until) return 1;
    p->until = 0; p->n = p->late = 0; p->t0 = 0; *again = 1; return 0;
}
// one frame through the gate; late: it missed its place with the GPU busy. 1: aside from now on, for p->len
static inline int pr_frame(pace_rescue *p, uint64_t now, int late) {
    if (!p->len) p->len = 10 * PR_S;
    if (!p->t0) p->t0 = now;
    p->n++; p->late += late != 0;
    if (p->n < 30 || now - p->t0 < 2 * PR_S) return 0;
    int n = p->n, l = p->late; p->n = p->late = 0; p->t0 = now;
    if (l * 2 >= n) { if (p->tries++) p->len = p->len * 2 > 160 * PR_S ? 160 * PR_S : p->len * 2; p->until = now + p->len; return 1; }
    if (l == 0 && p->tries) { p->tries = 0; p->len = 10 * PR_S; }
    return 0;
}
