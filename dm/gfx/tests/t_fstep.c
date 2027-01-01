// Frame step controller unit tests (nvn_fstep.h): frames are simulated in vsyncs. A frame whose work w fits its hold k stays on screen k vsyncs; a longer one takes w
// (the next frame starts at once, as the display-link wait does when behind). Game time is the sum of the steps, real time the sum of the frame times.
#include "../nvn/nvn_fstep.h"
#include <stdio.h>
#include <string.h>

static int fail, checks;
static void check(int ok, const char *what) { checks++; fail += !ok; printf("%-78s %s\n", what, ok ? "✓" : "✗"); }

typedef struct { nvn_fstep s; double real, game; int next; } sim;
// n frames of work w (vsyncs) each; GPU-or-CPU cost = w
static void run(sim *m, int n, double w, int kmin, int kmax, int fixed) {
    for (int i = 0; i < n; i++) {
        int k = m->s.k ? m->s.k : kmin, step = m->next ? m->next : kmin;
        double shown = w > k ? w : k;
        m->real += shown; m->game += step;
        m->next = nvn_fstep_next(&m->s, shown, w, kmin, kmax, fixed);
    }
}

int main(void) {
    char b[160];
    {   sim m = {0}; run(&m, 600, 0.5, 1, 3, 0);
        check(m.s.k == 1 && m.s.ups == 0 && m.s.paid == 0 && m.game == m.real, "steady 60: hold 1, step 1, game time = real time");
    }
    {   sim m = {0}; run(&m, 120, 0.5, 1, 3, 0); run(&m, 600, 1.32, 1, 3, 0);   // 22 ms frames
        snprintf(b, sizeof b, "steady 22 ms frames: 30 fps after three late frames, no flapping (k %d, ups %llu, downs %llu)", m.s.k, (unsigned long long)m.s.ups, (unsigned long long)m.s.downs);
        check(m.s.k == 2 && m.s.ups == 1 && m.s.downs == 0, b);
        snprintf(b, sizeof b, "  game time %.0f against real time %.2f (debt %.2f)", m.game, m.real, m.s.debt);
        check(m.real - m.game - m.s.debt > -1.01 && m.real - m.game - m.s.debt < 1.01 && m.s.debt < 1, b);
    }
    {   sim m = {0}; run(&m, 120, 0.5, 1, 3, 0); run(&m, 300, 1.12, 1, 3, 0);   // 18.7 ms frames: 53 fps
        check(m.s.k == 2 && m.s.ups == 1, "steady 18.7 ms frames (53 fps): 30 fps, not 53 with a payback every 8 frames");
    }
    {   sim m = {0}; run(&m, 60, 0.5, 1, 3, 0);
        m.real += 6; m.game += m.next; m.next = nvn_fstep_next(&m.s, 6, 6, 1, 3, 0);   // one 100 ms hitch
        check(m.next == 2 && m.s.k == 1, "100 ms hitch: the next step pays back one vsync, hold stays 1");
        int two = 0; for (int i = 0; i < 20; i++) { int st = m.next; run(&m, 1, 0.5, 1, 3, 0); two += st == 2; }
        snprintf(b, sizeof b, "  five steps of 2, then 1 (%d steps of 2); game time %.0f = real time %.0f", two, m.game, m.real);
        check(two == 5 && m.game == m.real && m.s.k == 1, b);
    }
    {   sim m = {0}; run(&m, 60, 0.5, 1, 3, 0);
        m.real += 30; m.game += m.next; m.next = nvn_fstep_next(&m.s, 30, 30, 1, 3, 0);   // a 0.5 s stall
        run(&m, 60, 0.5, 1, 3, 0);
        snprintf(b, sizeof b, "0.5 s stall: 15 vsyncs paid back, %.0f dropped, not replayed (paid %llu)", m.s.dropped, (unsigned long long)m.s.paid);
        check(m.s.dropped == 14 && m.s.paid == 15 && m.real - m.game == 14 && m.s.k == 1, b);
    }
    {   sim m = {0}; run(&m, 60, 0.5, 1, 3, 0); run(&m, 300, 1.3, 1, 3, 0);   // a heavy scene: 30 fps
        check(m.s.k == 2, "heavy scene: hold 2"); m.s.noonce = 1;
        run(&m, 29, 0.6, 1, 3, 0);
        check(m.s.k == 2, "  cost drops, as it was (noonce): 29 frames that fit 1 are not enough");
        run(&m, 1, 0.6, 1, 3, 0);
        check(m.s.k == 1 && m.s.trial == FSTEP_RUN, "  the 30th starts a trial at hold 1");
        run(&m, FSTEP_RUN + 10, 0.6, 1, 3, 0);
        check(m.s.k == 1 && m.s.trial == 0 && m.s.hold == FSTEP_HOLD0 && m.s.failed == 0, "  the trial holds: 60 fps again");
    }
    {   // the cost says 0.6, but frames at hold 1 take 1.5 (the cost misses something): each trial fails, and the trials spread out 1 → 2 → 4 → 8 s
        sim m = {0}; run(&m, 60, 0.5, 1, 3, 0); run(&m, 30, 1.5, 1, 3, 0);
        check(m.s.k == 2, "frames at hold 1 take 1.5 vsyncs: hold 2");
        double last = m.real, gaps[4]; int ng = 0; uint64_t downs = m.s.downs;
        for (int i = 0; i < 4000 && ng < 4; i++) {
            double w = m.s.k == 1 ? 1.5 : 0.6;
            run(&m, 1, w, 1, 3, 0);
            if (m.s.downs != downs) { downs = m.s.downs; gaps[ng++] = m.real - last; last = m.real; }
        }
        snprintf(b, sizeof b, "  trials %.0f, %.0f, %.0f, %.0f vsyncs apart; %llu failed", gaps[0], gaps[1], gaps[2], gaps[3], (unsigned long long)m.s.failed);
        check(ng == 4 && m.s.ups == m.s.failed + 1 && gaps[1] >= 120 && gaps[2] >= 240 && gaps[3] >= 480 && gaps[3] < 560 && m.s.failed >= 3, b);
    }
    {   sim m = {0}; run(&m, 300, 0.5, 2, 2, 0);
        check(m.s.k == 2 && m.next == 2 && m.game == m.real, "30 fps cap: hold 2, step 2");
        m.real += 6; m.game += m.next; m.next = nvn_fstep_next(&m.s, 6, 6, 2, 2, 0);
        int three = 0; for (int i = 0; i < 10; i++) { int st = m.next; run(&m, 1, 0.5, 2, 2, 0); three += st == 3; }
        snprintf(b, sizeof b, "  a hitch at the 30 cap is paid back with steps of 3 (%d), hold stays 2", three);
        check(three == 4 && m.s.k == 2 && m.game == m.real, b);
        run(&m, 300, 3.5, 2, 2, 0);
        check(m.s.k == 2, "  frames longer than the hold at the 30 cap: hold stays 2 (the 30 Hz link holds only even counts)");
    }
    {   sim m = {0}; run(&m, 60, 0.5, 1, 3, 0); run(&m, 1, 0.5, 2, 3, 0);
        check(m.s.k == 2, "movie flag (kmin 2): hold 2 at once");
        run(&m, 120, 0.5, 2, 3, 0); run(&m, 1, 0.5, 1, 3, 0);
        check(m.s.k == 1 && m.s.ups == 0 && m.s.late == 0, "  movie ends (kmin 1): hold 1 at once");
    }
    {   sim m = {0}; run(&m, 60, 0.5, 1, 3, 0); run(&m, 120, 0.5, 1, 3, 2);
        check(m.s.k == 2 && m.next == 2 && m.s.debt == 0, "the game fixes its step at 2 (BotW's VFR override): hold 2, step 2");
        run(&m, 2, 0.5, 1, 3, 0);
        check(m.s.k == 1 && m.next == 1 && m.s.late == 0, "  the override ends: hold 1, step 1, no late frame counted");
    }
    {   // the clocks of a phone: they go down until a frame takes three quarters of its hold, and come up again within a few frames (work w at the highest clock)
        static const struct { double w; int want; } T[] = { { 0.3, 1 }, { 0.5, 1 }, { 0.72, 1 }, { 1.4, 2 }, { 1.9, 2 } };
        for (unsigned c = 0; c < 5; c++) for (int off = 0; off < 2; off++) {
            sim m = {0}; m.s.noonce = off; double clk = 1, w = 0.5, t = 0; int k2 = 0, back = -1;
            for (int i = 0; i < 2600; i++) {
                int k = m.s.k ? m.s.k : 1; if (i == 900) w = T[c].w;
                double to = w / (0.75 * k); to = to > 1 ? 1 : to < 0.12 ? 0.12 : to; clk += (to - clk) * (to > clk ? 0.3 : 0.08); t = w / clk;
                double cost = i >= 900 && i < 904 ? 3 : t, shown = cost > k ? ceil(cost - 0.02) : k;   // (four frames of 50 ms at 900: a hitch)
                m.real += shown; m.next = nvn_fstep_next(&m.s, shown, cost, 1, 2, 0); k2 += i > 904 && m.s.k == 2; if (i > 904 && m.s.k == 1 && back < 0) back = i - 904; if (m.s.k == 2) back = -1; }
            snprintf(b, sizeof b, "%s a hitch, work %.2f at the highest clock: %d fps at the end (%d frames at 30, %llu tries, %llu failed)", off ? "as it was:" : "now:", T[c].w, 60 / m.s.k, k2, (unsigned long long)m.s.tries, (unsigned long long)m.s.failed);
            check(off ? m.s.k == 2 && !m.s.tries : m.s.k == T[c].want && m.s.tries <= (T[c].want == 2 ? 3 : 1) && (T[c].want == 2 || k2 < 50), b);
        }
    }
    {   // tried twice and no more: ten good seconds are needed before the next time
        sim m = {0}; run(&m, 700, 0.5, 1, 2, 0); run(&m, 3000, 1.3, 1, 2, 0);
        snprintf(b, sizeof b, "too much for 60 for 100 s: two tries, one after 30 s, one a minute later (%llu tries, %llu failed, hold %d)", (unsigned long long)m.s.tries, (unsigned long long)m.s.failed, m.s.k);
        check(m.s.tries == 2 + 2 && m.s.failed == 4 && m.s.k == 2, b);   // (and after 30 s and one minute more, in 100 s)
        uint64_t n = m.s.tries; run(&m, 108000 / 2, 1.3, 1, 2, 0); snprintf(b, sizeof b, "  and in half an hour more %llu", (unsigned long long)(m.s.tries - n)); check(m.s.tries - n <= 5 && m.s.k == 2, b);
        run(&m, 3, 0.6, 1, 2, 0); check(m.s.k == 1, "  three light frames: 60 at once"); run(&m, 60, 0.6, 1, 2, 0); check(m.s.k == 1 && !m.s.trial, "  and it holds");
        sim q = {0}; run(&q, 500, 0.5, 1, 2, 0); run(&q, 300, 1.3, 1, 2, 0);
        check(q.s.tries == 0 && q.s.k == 2, "  and none when the rate had held for less than ten seconds");
    }
    printf("== %d checks, %d failed ==\n", checks, fail);
    return fail != 0;
}
