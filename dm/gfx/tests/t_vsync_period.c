// The refresh period and the frame's place on the vsyncs (native/vsync_period.h). cc -O1 -I dm/gfx/native dm/gfx/tests/t_vsync_period.c
#include "vsync_period.h"
#include <stdio.h>
#include <string.h>
static int bad, all; static void check(int c, const char *s) { all++; if (!c) bad++; printf("%s %s\n", c ? "ok  " : "FAIL", s); }
#define HZ(h) (1000000000ull / (h))
static vsync_period v; static uint64_t t, started, longest; static int frames; static unsigned rnd = 7;
static uint64_t jit(void) { rnd = rnd * 1103515245u + 12345u; return (rnd >> 16) % 300000u; }
static void run(double secs, int hz, uint64_t iv) {   // each vsync: noted; the game starts a frame when due
    uint64_t base = t, e = t + (uint64_t)(secs * 1e9), last = t; frames = 0; longest = 0;
    for (uint64_t i = 1; base + i * HZ(hz) <= e; i++) { uint64_t n = base + i * HZ(hz) + jit(); vp_note(&v, n - last); last = n;
        if (vp_due(n, started, iv, v.period)) { if (started && n - started > longest) longest = n - started; started = n; frames++; } }
    t = last; }
static int near(uint64_t a, uint64_t b) { return a > b ? a - b < b / 20 : b - a < b / 20; }
// The game's wait on the link as nvn_frame.c and nr_api.c build it: the hold (slots) on the present tick is the present's period, the link waits it out
static int hz, fed; static uint64_t link_iv(int slots_hz, int itv) { hz = vp_tick_hz(hz, slots_hz, &fed); return vp_link_iv(itv, (uint64_t)itv * 1000000000ull / (uint64_t)hz, HZ(60)); }
int main(void) {
    t = 1000000000ull;
    run(1, 120, HZ(60)); check(near(v.period, HZ(120)) && frames >= 59 && frames <= 61, "120 Hz: the period, 60 frames a second");
    run(0.1, 60, HZ(60)); check(near(v.period, HZ(60)), "to 60 Hz: noticed within 6 vsyncs"); check(longest < 26000000ull, "at the change at most one frame on a refresh that comes 25 ms on, none waiting two (33 ms)"); check(frames >= 5, "and no frames lost after it");
    run(1, 60, HZ(60)); check(frames >= 59 && frames <= 61, "60 Hz: 60 frames a second");
    run(0.05, 120, HZ(60)); check(near(v.period, HZ(120)), "back to 120 Hz: at once"); check(longest < 19000000ull && longest > 14000000ull, "the frames stay 16.7 ms apart");
    run(1, 120, HZ(30)); check(frames >= 29 && frames <= 31, "30 fps at 120 Hz: every 4th vsync"); run(1, 120, HZ(40)); check(frames >= 39 && frames <= 41, "40 fps at 120 Hz: every 3rd");
    run(1, 60, HZ(30)); check(frames >= 29 && frames <= 31, "30 fps at 60 Hz: every 2nd"); run(2, 60, HZ(40)); check(frames >= 59 && frames <= 61 && longest > 30000000ull, "40 fps at 60 Hz: every 2nd, evenly"); run(1, 90, HZ(45)); check(frames >= 44 && frames <= 46, "45 fps at 90 Hz");
    for (int i = 0; i < 40; i++) vp_note(&v, HZ(120)); vp_note(&v, 2 * HZ(120)); vp_note(&v, 3 * HZ(120)); vp_note(&v, 2 * HZ(120)); check(near(v.period, HZ(120)), "skipped vsyncs of different lengths: not a new rate");
    hz = 60; check(near(link_iv(0, 2), 33333333ull) && hz == 60, "the title at the game's own 30: 33.3 ms");
    check(near(link_iv(120, 3), 25000000ull), "3 slots at 120: 25 ms"); check(near(link_iv(120, 2), 16666667ull) && near(link_iv(120, 4), 33333333ull), "2 slots 16.7 ms, 4 slots 33.3");
    check(near(link_iv(0, 2), 33333333ull) && hz == 60, "the 60 fps patch out, the game's interval 2: 33.3 ms"); check(near(link_iv(120, 3), 25000000ull) && hz == 120, "in again: 25 ms");
    link_iv(0, 2); hz = 120; check(near(link_iv(0, 2), 33333333ull) && hz == 60, "a stale 120 written by the other thread after the patch went out: 60 again");
    check(vp_link_iv(3, 16666667ull, HZ(60)) == 16666667ull && vp_link_iv(2, 16666667ull, HZ(30)) == 16666667ull, "a load's hold: 16.7 ms whatever the game's interval");
    check(near(vp_link_iv(1, HZ(60), HZ(60)), HZ(60)) && near(vp_link_iv(2, HZ(30), HZ(30)), HZ(30)), "60 Hz slots (Arceus): 1 is 16.7 ms, 2 is 33.3, as before");
    check(near(vp_link_iv(2, 0, HZ(60)), HZ(30)) && near(vp_link_iv(1, 0, HZ(30)), HZ(30)), "no present yet: the interval, at least the target rate's");
    { int f = 0; check(vp_tick_hz(0, 0, &f) == 0 && vp_tick_hz(90, 0, &f) == 90, "a tick the step never set stays (uncapped, 90)"); }
    { memset(&v, 0, sizeof v); started = 0; hz = 60; fed = 0; uint64_t iv = link_iv(120, 3); run(2, 120, iv); check(frames >= 79 && frames <= 81 && longest < 27000000ull, "40 fps on the link at 120 Hz: 80 frames in 2 s, none over 27 ms"); }
    printf("%d of %d passed\n", all - bad, all); return bad != 0;
}
