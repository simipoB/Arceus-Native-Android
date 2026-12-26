// A screen that takes pictures slower than the game makes them (nr_api.c present_body). Pure, tests/t_slow_screen.c.
// 12-26, S26+ Shield 274: Samsung's touch protection comes over the game after 3 minutes without a touch, and Android then gave the window's images back about
//   15 times a second. The picture's submission waits for its image on the GPU, everything after it in the queue waits behind it, so the whole game ran at 15 fps
//   (66 ms a frame, the GPU at 20) until the next touch: 5 of 5 times, 12 minutes in all. The gate's rescue (pace_rescue.h) saw it and let go of the gate, which
//   could not help: the wait is for the image, not for the gate.
// While on: no submission waits for an image. One is asked for with a fence, a frame that finds none ready is not shown, and the game keeps its own speed.
#pragma once
#include <stdint.h>
#define SS_S 1000000000ull
typedef struct { int on, n, slow; uint64_t t0, last, clean, need, left; } slow_screen;   // the window's frames, slow ones; no frame left out since; how long that must last
static inline void ss_reset(slow_screen *s) { slow_screen z = { 0 }; *s = z; }   // (the screen's rate changed, a new swapchain: judged anew)
// A slow frame: it came over a quarter of an interval late, most of an interval went into our own present, and the GPU was idle for a third of it or more
static inline int ss_slow(double gap_ms, double present_ms, double gpu_ms, double iv_ms) { return gap_ms > iv_ms * 1.25 && present_ms > iv_ms * 0.6 && gpu_ms * 1.5 < gap_ms; }
// one frame while off. 1: on from now. Half or more slow over a second, 10 frames at least (a load's hitches, a menu opening: not)
static inline int ss_frame(slow_screen *s, uint64_t now, double present_ms, double gpu_ms, double iv_ms) {
    double gap = s->last && now > s->last ? (now - s->last) / 1e6 : 0; s->last = now; if (gap > 1000) { s->t0 = 0; s->n = s->slow = 0; return 0; }   // (away: the app in the background)
    if (!s->t0) { s->t0 = now; s->n = s->slow = 0; return 0; }
    s->n++; s->slow += ss_slow(gap, present_ms, gpu_ms, iv_ms);
    if (s->n < 10 || now - s->t0 < SS_S) return 0;
    int in = s->slow * 2 >= s->n; s->t0 = now; s->n = s->slow = 0; if (!in) return 0;
    // back right after leaving: the screen keeps up with the frames alone but not with what play adds (frame generation's pictures), so it stays longer each time
    s->need = s->need && s->left && now - s->left < 5 * SS_S ? (s->need * 2 > 16 * SS_S ? 16 * SS_S : s->need * 2) : SS_S / 2;
    s->on = 1; s->clean = now; return 1;
}
// one frame while on, shown or left out. 1: off again (only on a shown one: its image is used up)
static inline int ss_shown(slow_screen *s, uint64_t now, int shown) {
    s->last = now; if (!shown) { s->clean = now; return 0; }
    if (now - s->clean < s->need) return 0;
    s->on = 0; s->left = now; s->t0 = 0; s->n = s->slow = 0; return 1;
}
