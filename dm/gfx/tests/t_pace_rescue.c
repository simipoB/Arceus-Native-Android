// The present gate's rescue (native/pace_rescue.h). cc -O1 -I dm/gfx/native dm/gfx/tests/t_pace_rescue.c
#include "pace_rescue.h"
#include <stdio.h>
#include <string.h>
static int bad, all; static void check(int c, const char *s) { all++; if (!c) bad++; printf("%s %s\n", c ? "ok  " : "FAIL", s); }
static uint64_t t; static int trips, again;
static void run(pace_rescue *p, double secs, double ms, int late) { uint64_t e = t + (uint64_t)(secs * 1e9);
    while (t < e) { t += (uint64_t)(ms * 1e6); int a; if (pr_aside(p, t, &a)) continue; again += a; trips += pr_frame(p, t, late); } }
static void fresh(pace_rescue *p) { memset(p, 0, sizeof *p); t = 5 * PR_S; trips = again = 0; }
int main(void) {
    pace_rescue p;
    fresh(&p); run(&p, 10, 16.7, 0); run(&p, 0.6, 32, 1); run(&p, 20, 16.7, 0); check(!trips, "60 fps, the menu opens (0.6 s of slow frames): nothing changes");
    fresh(&p); run(&p, 10, 33.3, 0); run(&p, 0.8, 50, 1); run(&p, 20, 33.3, 0); check(!trips, "30 fps, a 0.8 s hitch: nothing changes");
    fresh(&p); run(&p, 2.5, 66.7, 1); check(trips == 1 && p.until, "a GPU that can not fit it: aside within 2.5 s");
    run(&p, 9, 33.3, 1); check(trips == 1 && !again, "aside for 10 s"); run(&p, 30, 33.3, 0); check(again == 1 && trips == 1 && !p.tries, "it fits again: the gate tried again and kept");
    fresh(&p); run(&p, 600, 66.7, 1); check(trips <= 7 && p.len == 160 * PR_S, "never fits: at most 7 tries in 10 minutes");
    pr_reset(&p); check(!p.until && p.len == 10 * PR_S, "the screen's rate changed: the gate at once");
    printf("%d of %d passed\n", all - bad, all); return bad != 0;
}
