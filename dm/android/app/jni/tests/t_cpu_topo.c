// CPU roles unit test (host/cpu_topo.h): phones' core layouts against the cores each role gets. Capacities are rounded from what these chips' kernels report
//   (cpu_capacity, 1024 for the strongest); only their order and rough ratios matter to the plan. Expected masks are hand-written.
// Linux / WSL / macOS: cc -o /tmp/t_cpu_topo t_cpu_topo.c && /tmp/t_cpu_topo
#include "../../../../host/cpu_topo.h"
#include <stdio.h>

static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)
#define B(...) bits((int[]){ __VA_ARGS__, -1 })
static uint32_t bits(const int *c) { uint32_t m = 0; for (; *c >= 0; c++) m |= 1u << *c; return m; }

// Where a phone's frame threads sit and what that leaves the helpers, chip by chip. frame_of is android_main.c pin_update's rule: the fastest cores, the next fastest with them until the two threads
//   have a core each; eco (DM_CPU_ECO, on: a frame of little work): the next cluster instead, when it has a core for each and is not the slowest
static uint32_t frame_of(const long *f, int n, int eco) {
    long top = 0, low = 0, next = 0; uint32_t m = 0; int k = 0;
    for (int c = 0; c < n; c++) { if (f[c] > top) top = f[c]; if (!low || f[c] < low) low = f[c]; }
    for (int c = 0; c < n; c++) if (f[c] < top && f[c] > next) next = f[c];
    for (int c = 0; c < n; c++) k += f[c] == next;
    if (eco && next > low && k >= 2) top = next;
    for (int c = 0; c < n; c++) if (f[c] == top) m |= 1u << c;
    for (long fl = top; topo_count(m) < 2; fl = next) { next = 0; for (int c = 0; c < n; c++) if (f[c] < fl && f[c] > next) next = f[c]; if (!next) break; for (int c = 0; c < n; c++) if (f[c] == next) m |= 1u << c; }
    return m;
}
typedef struct { const char *chip; struct { int n; long cap, khz; } cl[4]; uint32_t frame, before, now, eco_frame, eco; } chip;
static const chip CHIPS[] = {   // clusters from core 0 up {cores, capacity, top clock}; the frame's cores, the helpers' before 12-31 (DM_CPU_ASSIST_BIG=0) and now, the frame's and the helpers' with eco
    // untouched: the frame leaves fast cores free, or there are no more than its two
    { "Snapdragon 8 Elite Gen 5", { { 6, 780, 3628800 }, { 2, 1024, 4742400 } },                                             0x0c0, 0x03f, 0x03f, 0x0c0, 0x03f },
    { "Snapdragon 8 Elite",       { { 6, 800, 3532800 }, { 2, 1024, 4473600 } },                                             0x0c0, 0x03f, 0x03f, 0x0c0, 0x03f },
    { "Snapdragon 8 Gen 3",       { { 2, 280, 2265600 }, { 3, 830, 3148800 }, { 2, 780, 2956800 }, { 1, 1024, 3302400 } },   0x09c, 0x060, 0x060, 0x01c, 0x0e0 },
    { "Exynos 2400",              { { 4, 300, 1959000 }, { 3, 700, 2592000 }, { 2, 780, 2899000 }, { 1, 1024, 3207000 } },   0x380, 0x070, 0x070, 0x180, 0x270 },
    { "Dimensity 9300",           { { 4, 560, 2000000 }, { 3, 900, 2850000 }, { 1, 1024, 3250000 } },                        0x0f0, 0x00f, 0x00f, 0x070, 0x08f },
    { "Helio G99",                { { 6, 380, 2000000 }, { 2, 1024, 2200000 } },                                             0x0c0, 0x03f, 0x03f, 0x0c0, 0x03f },
    // 1 + 3 (or 4) + little: every fast core the frame's; with eco the strongest is free, as before
    { "Snapdragon 8 Gen 2",       { { 3, 350, 2016000 }, { 4, 852, 2803200 }, { 1, 1024, 3187200 } },                        0x0f8, 0x007, 0x078, 0x078, 0x087 },
    { "Snapdragon 8 Gen 1",       { { 4, 330, 1785600 }, { 3, 807, 2496000 }, { 1, 1024, 2995200 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Snapdragon 888",           { { 4, 260, 1804800 }, { 3, 780, 2419200 }, { 1, 1024, 2841600 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Snapdragon 870",           { { 4, 254, 1804800 }, { 3, 777, 2419200 }, { 1, 1024, 3187200 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Snapdragon 778G",          { { 4, 405, 1804800 }, { 3, 947, 2227200 }, { 1, 1024, 2400000 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Snapdragon 7 Gen 3",       { { 4, 401, 1804800 }, { 3, 934, 2400000 }, { 1, 1024, 2630400 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Dimensity 8300",           { { 4, 380, 2200000 }, { 3, 978, 3200000 }, { 1, 1024, 3350000 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Dimensity 9200",           { { 4, 327, 1800000 }, { 3, 905, 2850000 }, { 1, 1024, 3050000 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Tensor G3",                { { 4, 324, 1704000 }, { 4, 787, 2367000 }, { 1, 1024, 2914000 } },                        0x1f0, 0x00f, 0x0f0, 0x0f0, 0x10f },
    { "Tensor G4",                { { 4, 300, 1920000 }, { 3, 800, 2600000 }, { 1, 1024, 3105000 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    { "Exynos 2200",              { { 4, 360, 1824000 }, { 3, 872, 2515000 }, { 1, 1024, 2800000 } },                        0x0f0, 0x00f, 0x070, 0x070, 0x08f },
    // 4 + 4: the same, and eco has no middle cluster to go to
    { "Snapdragon 6 Gen 1",       { { 4, 440, 1804800 }, { 4, 1024, 2208000 } },                                             0x0f0, 0x00f, 0x070, 0x0f0, 0x070 },
    { "Snapdragon 680",           { { 4, 400, 1900800 }, { 4, 1024, 2400000 } },                                             0x0f0, 0x00f, 0x070, 0x0f0, 0x070 },
    { "Exynos 1480",              { { 4, 402, 2050000 }, { 4, 1024, 2750000 } },                                             0x0f0, 0x00f, 0x070, 0x0f0, 0x070 },
};
static void chips(void) {
    for (size_t i = 0; i < sizeof CHIPS / sizeof *CHIPS; i++) { const chip *k = &CHIPS[i]; long cap[TOPO_MAX], fm[TOPO_MAX], f[TOPO_MAX]; int n = 0; char s[200];
        for (int c = 0; c < 4; c++) for (int j = 0; j < k->cl[c].n; j++) { cap[n] = k->cl[c].cap; fm[n++] = k->cl[c].khz; }
        topo_plan_t p = topo_plan(cap, fm, n), q = p; q.apart = 1; topo_speed(cap, fm, fm, f, n); uint32_t fr = frame_of(f, n, 0), ec = frame_of(f, n, 1), a = topo_assist(&p, fr);
        snprintf(s, sizeof s, "%s: the frame on %#x, with eco on %#x", k->chip, fr, ec); CHECK(fr == k->frame && ec == k->eco_frame, s);
        snprintf(s, sizeof s, "%s: pipeline builds on %#x, before on %#x; with eco on %#x", k->chip, a, topo_assist(&q, fr), topo_assist(&p, ec)); CHECK(a == k->now && topo_assist(&q, fr) == k->before && topo_assist(&p, ec) == k->eco, s);
        if (k->now != k->before) { snprintf(s, sizeof s, "%s: no little core among them, one of the strongest left to the frame, the background still on the little ones", k->chip);
            CHECK(!(a & p.little) && (p.top & ~a) && topo_count(a) >= 2 && topo_bg(&p, fr) == p.little && topo_beside(&p, fr) && !topo_beside(&q, fr), s); }
        else CHECK(topo_assist(&p, 0) == topo_assist(&q, 0) && !topo_beside(&p, fr) && !topo_beside(&p, ec), "  nothing changed there"); }
}
int main(void) {
    chips();
    // Galaxy S25+ (Snapdragon 8 Elite): cpu0-5 performance cores 3.53 GHz, cpu6-7 prime 4.47 GHz
    { long cap[] = { 800, 800, 800, 800, 800, 800, 1024, 1024 }, f[] = { 3532800, 3532800, 3532800, 3532800, 3532800, 3532800, 4473600, 4473600 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(!p.uniform && p.top == B(6, 7) && !p.little, "S25+: the 2 prime cores on top, no little cores");
      CHECK(p.worker == 0xff, "S25+: workers on all 8");
      CHECK(topo_bg(&p, 0) == B(0, 1, 2, 3, 4, 5), "S25+: background off the prime cores");
      CHECK(topo_assist(&p, B(6, 7)) == B(0, 1, 2, 3, 4, 5), "S25+: assist off the frame's cores");
      // hot: the primes capped below the others, pin_update moves the frame's threads to cpu0-5 (12-08: 1.69 GHz)
      CHECK(topo_bg(&p, B(0, 1, 2, 3, 4, 5)) == B(6, 7), "S25+ hot: background follows the frame's threads off their cores");
      CHECK(topo_assist(&p, B(0, 1, 2, 3, 4, 5)) == B(6, 7) && topo_assist(&p, 0xff) == 0xff, "S25+ hot: assist too; the frame on every core: assist on every core"); }
    // Snapdragon 8 Gen 3: cpu0-1 A520 2.27, cpu2-4 A720 3.15, cpu5-6 A720 2.96, cpu7 X4 3.3
    { long cap[] = { 280, 280, 830, 830, 830, 780, 780, 1024 }, f[] = { 2265600, 2265600, 3148800, 3148800, 3148800, 2956800, 2956800, 3302400 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.top == B(7) && p.little == B(0, 1), "8 Gen 3: X4 on top, the A520s little");
      CHECK(p.worker == B(2, 3, 4, 5, 6, 7), "8 Gen 3: workers off the little cores");
      // pin_update: the X4 alone is fewer cores than 2 threads, so cpu2-4 join
      CHECK(topo_assist(&p, B(2, 3, 4, 7)) == B(5, 6), "8 Gen 3: assist on the two A720s the frame is not on");
      CHECK(topo_bg(&p, B(2, 3, 4, 7)) == B(0, 1, 5, 6), "8 Gen 3: background on the rest, little ones included"); }
    // Tensor G3: cpu0-3 A510, cpu4-7 A715, cpu8 X3
    { long cap[] = { 250, 250, 250, 250, 620, 620, 620, 620, 1024 }, f[] = { 1704000, 1704000, 1704000, 1704000, 2367000, 2367000, 2367000, 2367000, 2914000 };
      topo_plan_t p = topo_plan(cap, f, 9);
      CHECK(p.top == B(8) && p.little == B(0, 1, 2, 3) && p.worker == B(4, 5, 6, 7, 8), "Tensor G3: X3 top, A510s little, workers on A715 + X3");
      CHECK(topo_assist(&p, B(4, 5, 6, 7, 8)) == B(4, 5, 6, 7), "Tensor G3: frame on every fast core: assist beside it on the A715s, not on the A510s left"); }
    // Helio G99: cpu0-5 A55 2.0, cpu6-7 A76 2.2
    { long cap[] = { 380, 380, 380, 380, 380, 380, 1024, 1024 }, f[] = { 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2200000, 2200000 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.top == B(6, 7) && p.little == B(0, 1, 2, 3, 4, 5), "Helio G99: 2 big, 6 little");
      CHECK(p.worker == 0xff, "Helio G99: only 2 big cores: workers keep all 8 (not crowded onto the frame's two)");
      CHECK(topo_bg(&p, B(6, 7)) == B(0, 1, 2, 3, 4, 5), "Helio G99: background on the little cores"); }
    // the same phone on a kernel without cpu_capacity: the clock alone (2.0 vs 2.2 GHz) cannot tell A55 from A76
    { long cap[] = { 0, 0, 0, 0, 0, 0, 0, 0 }, f[] = { 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2200000, 2200000 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.by_clock && p.top == B(6, 7) && !p.little && p.worker == 0xff, "no capacities: by clock, nothing counted little at 91 %"); }
    // Snapdragon 680: cpu0-3 A53 1.9, cpu4-7 A73 2.4
    { long cap[] = { 400, 400, 400, 400, 1024, 1024, 1024, 1024 }, f[] = { 1900800, 1900800, 1900800, 1900800, 2400000, 2400000, 2400000, 2400000 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.top == B(4, 5, 6, 7) && p.worker == B(4, 5, 6, 7), "SD 680: 4 big: workers on them");
      CHECK(topo_bg(&p, B(4, 5, 6, 7)) == B(0, 1, 2, 3), "SD 680: background on the A53s");
      CHECK(topo_assist(&p, B(4, 5, 6, 7)) == B(4, 5, 6), "SD 680: assist: no big core free: beside the frame on three of them"); }
    // Dimensity 9300 (all big): cpu0-3 A720 2.0, cpu4-6 X4 2.85, cpu7 X4 3.25
    { long cap[] = { 560, 560, 560, 560, 900, 900, 900, 1024 }, f[] = { 2000000, 2000000, 2000000, 2000000, 2850000, 2850000, 2850000, 3250000 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.top == B(7) && !p.little && p.worker == 0xff, "Dimensity 9300: one top core, none little");
      CHECK(topo_assist(&p, B(4, 5, 6, 7)) == B(0, 1, 2, 3), "Dimensity 9300: assist on the A720s"); }
    // eight alike (an all-A55 budget chip): nothing placed
    { long cap[] = { 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024 }, f[] = { 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(p.uniform, "8 alike: uniform (nothing placed)"); }
    // a quad core with the frame on 3 cores: one left, so background keeps all
    { long cap[] = { 1024, 1024, 1024, 600 }, f[] = { 2400000, 2400000, 2400000, 1800000 };
      topo_plan_t p = topo_plan(cap, f, 4);
      CHECK(topo_bg(&p, B(0, 1, 2)) == 0xf, "quad core: one core left: background keeps all four"); }
    // no readings at all: nothing
    { long cap[4] = { 0 }, f[4] = { 0 }; topo_plan_t p = topo_plan(cap, f, 4); CHECK(p.uniform && !p.all, "nothing readable: uniform, no cores"); }
    // the speed now (topo_speed), Galar #442: a Dimensity 8300 with its three A715s capped at 2.0 GHz under the A510s' 2.2 (capacities illustrative)
    { long cap[] = { 280, 280, 280, 280, 960, 960, 960, 1024 }, fmax[] = { 2200000, 2200000, 2200000, 2200000, 3200000, 3200000, 3200000, 3350000 },
           cur[] = { 2200000, 2200000, 2200000, 2200000, 2000000, 2000000, 2000000, 2700000 }, s[8];
      topo_speed(cap, cur, fmax, s, 8);
      CHECK(s[0] == 280000 && s[4] == 600000 && s[7] == 825313, "Dimensity 8300 capped: speeds 280000 / 600000 / 825313");
      CHECK(s[4] > s[0] && s[7] > s[4], "the capped A715s still rank over the A510s");
      long cur2[] = { 2200000, 2200000, 2200000, 2200000, 500000, 500000, 500000, 2700000 }; topo_speed(cap, cur2, fmax, s, 8);
      CHECK(s[4] == 150000 && s[4] < s[0], "A715s held at 0.5 GHz: the A510s rank over them");
      long cur3[] = { 2200000, 2200000, 2200000, 2200000, 4000000, 0, 2000000, 2700000 }; topo_speed(cap, cur3, fmax, s, 8);
      CHECK(s[4] == 960000 && s[5] == 0, "a clock over the top one counts as the top; an offline core 0");
      long cap2[] = { 280, 280, 280, 280, 0, 960, 960, 1024 }; topo_speed(cap2, cur, fmax, s, 8);
      CHECK(s[0] == 2200000 && s[4] == 2000000, "a capacity missing: the clocks alone, as before"); }
    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
