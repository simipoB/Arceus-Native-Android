// The display's refresh period from its vsyncs (nr_vsync.c), and when the game's next frame is due on them. Pure, tests/t_vsync_period.c.
// The period: the mean of the last 32 gaps that are not a skipped vsync (within 1.5x of the smallest). 12-24: three gaps in a row that agree and are longer are a
//   new rate, taken at once. Phones move an app between 120 and 60 Hz by themselves (a touch, a menu); going down took 32 vsyncs to notice, and the game then
//   waited for 2 refreshes of 16.7 ms: half a second at 30 fps at every such change, which also tripped the present gate's rescue (S26+ Arceus and Shield).
#pragma once
#include <stdint.h>
typedef struct { uint64_t d[32], period; int n; } vsync_period;
static inline void vp_note(vsync_period *v, uint64_t gap) {
    v->d[v->n++ % 32] = gap;
    if (v->period && v->n >= 3) { uint64_t a = v->d[(v->n - 1) % 32], b = v->d[(v->n - 2) % 32], c = v->d[(v->n - 3) % 32], mx = a > b ? a : b, mn = a < b ? a : b;
        if (c > mx) mx = c; if (c < mn) mn = c;
        if (mn > v->period + v->period / 4 && mx - mn < mn / 8) { v->d[0] = a; v->d[1] = b; v->d[2] = c; v->n = 3; } }
    if (v->n > 1 << 30) v->n = 32 + v->n % 32;
    uint64_t mn = UINT64_MAX, s = 0; int n = v->n < 32 ? v->n : 32, c = 0;
    for (int i = 0; i < n; i++) if (v->d[i] < mn) mn = v->d[i];
    for (int i = 0; i < n; i++) if (v->d[i] < mn + mn / 2) { s += v->d[i]; c++; }
    if (c) v->period = s / (uint64_t)c;
}
// 1: the vsync at vs is an interval (iv) or more after the one the last frame started on; by time, so it is right at any rate, just changed or not.
//   Under half a refresh early (7/16): 40 fps at 60 Hz lies between one refresh and two, and jitter must not pick (two, as nr_api.c's gate)
static inline int vp_due(uint64_t vs, uint64_t started, uint64_t iv, uint64_t period) { return !started || vs + period / 16 * 7 >= started + iv; }
// The interval the game's frame start waits for on the vsync link (nr_api.c nr_link_wait_tick): `hold`, the period the last present asked for (0: none yet, or
//   DM_NR_PACE_PERIOD=0). Without it `vsyncs` 60 Hz refreshes, at least `want`. 12-24: `vsyncs` counts 120 Hz slots in Sword / Shield, and taken as 60 Hz refreshes
//   40 fps (3 slots) waited 50 ms a frame and 30 fps (4) 66.7, until the present gate's rescue turned the link off; a load's 16.7 ms waited as long as play
static inline uint64_t vp_link_iv(int vsyncs, uint64_t hold, uint64_t want) { uint64_t iv = (uint64_t)vsyncs * 16666667ull; return hold ? hold : want > iv ? want : iv; }
// The rate of the present tick (nvn_frame.c present_period): the frame step's slots while the host feeds the game's step (slots; 0: it does not), and 60 again when it
//   stops: with the 60 fps patch out (a stadium crowd) the game's own interval 2 is two sixtieths, not two 120 Hz slots. A tick the step never set stays as it is.
//   fed is never cleared: the acquire's and the present's thread both ask, and one that saw the step just before it stopped may put 120 back; the next call mends it
static inline int vp_tick_hz(int hz, int slots, int *fed) { if (slots > 0) { *fed = 1; return slots; } return *fed ? 60 : hz; }
