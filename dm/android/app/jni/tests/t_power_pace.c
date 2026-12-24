// Clock target unit test (power_pace.h) against a made-up phone: its CPU and GPU clocks follow the target as a performance hint session's do (lower while the work ends
//   before the target, higher at once when it does not), between a lowest and a highest clock; power goes with clock x voltage^2 for the time it works.
// Linux / WSL / macOS: cc -o /tmp/t_power_pace t_power_pace.c -lm && /tmp/t_power_pace
#include "../power_pace.h"
#include <stdio.h>
#include <math.h>
static int checks, fails;
#define CHECK(c, ...) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); puts(""); } while (0)
typedef struct { double cpu, gpu, jitter; } scene;   // ms at the highest clock; every 97th frame takes jitter times as long
typedef struct { double energy, late, pct; int maxpct, n; double res; } result;
static double step(double clk, double ms, double target) { double want = ms / target; clk *= want > 1 ? fmin(want * 1.05, 1.5) : want < 0.9 ? 0.97 : 1; return clk < 0.25 ? 0.25 : clk > 1 ? 1 : clk; }
static double watts(double clk) { double v = 0.55 + 0.45 * clk; return clk * v * v; }
static result run(scene s, double period, int adaptive, int limited, int frames) {
    power_pace p; pp_init(&p); double cc = 1, gc = 1, over = 0; result r = { 0 };
    for (int i = 0; i < frames; i++) {
        double k = s.jitter && i % 97 == 96 ? s.jitter : 1, c = s.cpu * k / cc, g = s.gpu * k / gc, need = (c > g ? c : g) + over;   // (CPU and GPU overlap)
        double took = need > period ? period + 8.33 * ceil((need - period) / 8.33) : period; over = 0;
        r.late += took > 1.2 * period; r.energy += watts(cc) * c * 0.5 + watts(gc) * g;
        double t = period * (adaptive ? p.pct : PP_LOW) / 100; cc = step(cc, c, t); gc = step(gc, g, t);
        pp_frame(&p, took, period, c, g, limited); r.pct += p.pct; if (p.pct > r.maxpct) r.maxpct = p.pct; r.n++; r.res = fmax(r.res, i > 300 ? g / period : 0);
    }
    r.pct /= frames; r.energy /= frames; return r;
}
int main(void) {
    { result a = run((scene){ 8, 12, 0 }, 25, 0, 0, 9000), b = run((scene){ 8, 12, 0 }, 25, 1, 0, 9000);
      CHECK(b.maxpct >= 85 && b.late == 0, "40 fps with room: the target grows to %d %%, %g late frames", b.maxpct, b.late);
      CHECK(b.energy < a.energy, "   ... and the model's energy a frame falls: %.2f -> %.2f (the model's, not a phone's)", a.energy, b.energy);
      CHECK(b.res < 0.9, "   ... the GPU's share stays under the automatic resolution's 90 %%: %.0f %%", b.res * 100); }
    { result b = run((scene){ 8, 21, 0 }, 25, 1, 0, 9000); CHECK(b.maxpct <= 80, "a GPU that needs 21 of 25 ms at its highest clock: the target stays low (%d %%)", b.maxpct); }
    { result a = run((scene){ 9, 13, 1.5 }, 25, 0, 0, 20000), b = run((scene){ 9, 13, 1.5 }, 25, 1, 0, 20000);
      CHECK(b.late <= a.late + 40, "a hitch every 97 frames: %g late frames against %g with the fixed target (of 20000)", b.late, a.late); }
    { result b = run((scene){ 8, 12, 0 }, 25, 1, 1, 3000); CHECK(b.maxpct == PP_LOW, "picture or frame rate given up already: 75 %% all along"); }
    { power_pace p; pp_init(&p); for (int i = 0; i < 2000; i++) pp_frame(&p, 25, 25, 8, -1, 0); CHECK(p.pct == PP_LOW, "no GPU time known: never raised"); }
    { power_pace p; pp_init(&p); for (int i = 0; i < 2000; i++) pp_frame(&p, 25, 25, 8, 14, 0); int up = p.pct, ef = p.efficient; pp_frame(&p, 33.3, 25, 8, 14, 0); int one = p.pct; pp_frame(&p, 33.3, 25, 8, 14, 0);
      CHECK(up == PP_TOP && ef && one == PP_TOP && p.pct == PP_LOW && !p.efficient, "one late frame is let go, the second brings 75 %% back at once");
      int w = 0; while (p.pct == PP_LOW && w < 10000) { pp_frame(&p, 25, 25, 8, 14, 0); w++; } CHECK(w > 8 * PP_WIN && w <= 10 * PP_WIN, "   ... and the next try waits twice as long (%d frames)", w);
      pp_frame(&p, 3000, 25, 8, 14, 0); CHECK(p.pct > PP_LOW, "a loading screen changes nothing"); }
    { power_pace p; pp_init(&p); for (int i = 0; i < 2000; i++) pp_frame(&p, 25, 25, 17, 14, 0); CHECK(p.pct == PP_TOP && !p.efficient, "CPU at 68 %% of the frame: no efficiency placement"); }
    { double T = 1000 / 60.0; power_pace p; pp_init(&p); int hi = 0; for (int i = 0; i < 20000; i++) { pp_frame(&p, T, T, 4, 8, 0); if (p.pct > hi) hi = p.pct; hi += p.efficient * 100; }
      CHECK(hi == PP_LOW, "60 fps with room: 75 %% all along, no efficiency placement");
      int n = 0; while (p.pct > PP_FAST_LOW && n < 20000) { n++; pp_frame(&p, n % 60 ? T : 2 * T, T, 9, 13, 0); } CHECK(n <= 600, "   ... a late frame a second: down to 60 %% in %d frames", n);
      for (int i = 0; i < 3000; i++) pp_frame(&p, i % 60 ? T : 2 * T, T, 9, 13, 0); CHECK(p.pct == PP_FAST_LOW, "   ... and no lower");
      n = 0; while (p.pct == PP_FAST_LOW && n < 50000) { n++; pp_frame(&p, T, T, 6, 10, 0); } CHECK(n > 3300 && n <= 4200 && p.pct == PP_FAST_LOW + 5, "   ... a minute without one: one step back (%d frames)", n);
      for (int i = 0; i < 300; i++) pp_frame(&p, i % 60 ? T : 2 * T, T, 9, 13, 0); int d = p.pct; n = 0; while (p.pct == PP_FAST_LOW && n < 50000) { n++; pp_frame(&p, T, T, 6, 10, 0); }
      CHECK(d == PP_FAST_LOW && n > 6900 && n <= 7800, "   ... late again: down again, and the next try waits twice as long (%d frames)", n);
      power_pace q; pp_init(&q); for (int i = 0; i < 30000; i++) pp_frame(&q, i % 1000 ? T : 2 * T, T, 6, 10, 0); CHECK(q.pct == PP_LOW, "   ... one late frame in 1000 changes nothing");
      for (int i = 0; i < 300; i++) pp_frame(&q, i % 60 ? T : 2 * T, T, 9, 13, 0); pp_frame(&q, 25, 25, 8, 12, 0); CHECK(q.pct == PP_LOW, "   ... 40 fps chosen: the slower rates' rules from 75 %% again"); }
    { double T = 1000 / 30.0; power_pace p; pp_init(&p); for (int i = 0; i < 4000; i++) pp_frame(&p, T, T, 8, i % 10 ? 0.74 * T : 0.88 * T, 0);
      CHECK(p.pct == PP_LOW, "30 fps, the GPU at 74 %% but one frame in ten at 88 %%: never raised");
      pp_init(&p); for (int i = 0; i < 4000; i++) pp_frame(&p, T, T, 8, 0.5 * T, 0); int up = p.pct; for (int i = 0; i < 40 + PP_WIN; i++) pp_frame(&p, T, T, 8, i % 8 ? 0.74 * T : 0.9 * T, 0);
      CHECK(up == PP_TOP && p.pct < up, "   ... already raised: a step back (%d %%) before a frame is late", p.pct); }
    { power_idle i = { 0 }; int live = 40, r; double t = 1; for (; t < 100; t += .025) if ((r = pp_idle(&i, t, fmod(t, 10) < .1, live))) live = r; CHECK(live == 40, "playing: 40 stays");
      for (; t < 230; t += .025) if ((r = pp_idle(&i, t, 0, live))) live = r; CHECK(live == 30, "nobody for 2 minutes: 30");
      if ((r = pp_idle(&i, t, 1, live))) live = r; CHECK(live == 40, "the first input: 40 again at once");
      for (; t < 500; t += .025) if ((r = pp_idle(&i, t, 0, live))) live = r; live = 60; r = pp_idle(&i, t, 1, live); CHECK(!r && live == 60, "the rate changed meanwhile: left alone");
      power_idle j = { 0 }; for (t = 1; t < 400; t += .5) if (pp_idle(&j, t, 0, 30)) live = -1; CHECK(live == 60, "30 already: nothing to do"); }
    printf("%d checks, %d failed\n", checks, fails); return fails != 0;
}
