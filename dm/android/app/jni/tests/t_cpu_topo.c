// CPU roles unit test (host/cpu_topo.h): phones' core layouts against the cores each role gets. Capacities are rounded from what these chips' kernels report
//   (cpu_capacity, 1024 for the strongest); only their order and rough ratios matter to the plan. Expected masks are hand-written.
// Linux / WSL / macOS: cc -o /tmp/t_cpu_topo t_cpu_topo.c && /tmp/t_cpu_topo
#include "../../../../host/cpu_topo.h"
#include <stdio.h>

static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)
#define B(...) bits((int[]){ __VA_ARGS__, -1 })
static uint32_t bits(const int *c) { uint32_t m = 0; for (; *c >= 0; c++) m |= 1u << *c; return m; }

int main(void) {
    // Galaxy S25+ (Snapdragon 8 Elite): cpu0-5 performance cores 3.53 GHz, cpu6-7 prime 4.47 GHz
    { long cap[] = { 800, 800, 800, 800, 800, 800, 1024, 1024 }, f[] = { 3532800, 3532800, 3532800, 3532800, 3532800, 3532800, 4473600, 4473600 };
      topo_plan_t p = topo_plan(cap, f, 8);
      CHECK(!p.uniform && p.top == B(6, 7) && !p.little, "S25+: the 2 prime cores on top, no little cores");
      CHECK(p.worker == 0xff, "S25+: workers on all 8");
      CHECK(topo_bg(&p, 0) == B(0, 1, 2, 3, 4, 5), "S25+: background off the prime cores");
      CHECK(topo_assist(&p, B(6, 7)) == B(0, 1, 2, 3, 4, 5), "S25+: assist off the frame's cores");
      // hot: the primes capped below the others, pin_update moves the frame's threads to cpu0-5 (12-08: 1.69 GHz)
      CHECK(topo_bg(&p, B(0, 1, 2, 3, 4, 5)) == B(6, 7), "S25+ hot: background follows the frame's threads off their cores"); }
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
      CHECK(topo_assist(&p, B(4, 5, 6, 7, 8)) == B(0, 1, 2, 3), "Tensor G3: frame on 5 cores: assist falls back to the cores left"); }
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
      CHECK(topo_assist(&p, B(4, 5, 6, 7)) == B(0, 1, 2, 3), "SD 680: assist: no big core free, the little ones"); }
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
    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
