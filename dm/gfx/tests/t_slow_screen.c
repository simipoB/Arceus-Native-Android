// A screen slower than the game (native/slow_screen.h), with a small model of the phone: a GPU queue that runs in order, a window of 12 images the screen gives back
// at its own rate, and the game's CPU at most 2 frames ahead of the GPU. cc -O1 -I dm/gfx/native dm/gfx/tests/t_slow_screen.c
#include "slow_screen.h"
#include <stdio.h>
static int bad, all; static void check(int c, const char *s) { all++; if (!c) bad++; printf("%s %s\n", c ? "ok  " : "FAIL", s); }
enum { NI = 12 };
typedef struct { slow_screen s; double t, gpu, done[4], scr, ret[NI], pw, cpu, iv; int fix, f, shown, left, ons, offs, qn; double q[NI + 4]; } sim;   // (ms)
static double mx(double a, double b) { return a > b ? a : b; }
// the screen: takes one queued picture each `per` ms and gives back the image of the one before
static double image_free(sim *m, double per) { double b = 1e18; for (int i = 0; i < NI; i++) if (m->ret[i] < b) b = m->ret[i]; (void)per; return b; }
static void queue_pic(sim *m, double ready, double per) { int k = 0; for (int i = 1; i < NI; i++) if (m->ret[i] < m->ret[k]) k = i;
    m->scr = mx(m->scr + per, ready); m->ret[k] = m->scr + per; }
static void frame(sim *m, double gpu_ms, double per, int pics) {
    static double start; if (!m->f) start = m->t; start = mx(m->t, start + m->iv); if (start - m->t > m->iv) start = m->t; m->t = start + m->cpu;   // (the game's own clock)
    double b0 = m->t, w = m->done[(m->f + 2) % 4]; m->t = mx(m->t, w);   // (two frames ahead of the GPU at most)
    m->gpu = mx(m->gpu, m->t) + gpu_ms;
    uint64_t now = (uint64_t)(m->t * 1e6);
    if (m->fix && !m->s.on && ss_frame(&m->s, now, m->pw, gpu_ms, m->iv)) m->ons++;
    int show = 1;
    if (m->s.on) { show = image_free(m, per) <= m->t; if (ss_shown(&m->s, now, show)) m->offs++; pics = 1; }
    if (show) for (int k = 0; k < pics; k++) { double fr = image_free(m, per); m->gpu = mx(m->gpu, fr) + 0.5; queue_pic(m, m->gpu, per); }   // (the submission waits for its image on the GPU)
    m->shown += show; m->left += !show; m->done[m->f % 4] = m->gpu; m->pw = m->t - b0; m->f++;
}
static double run(sim *m, double secs, double gpu, double per, int pics) { double t0 = m->t; int f0 = m->f; m->shown = m->left = 0; while (m->t < t0 + secs * 1000) frame(m, gpu, per, pics); return (m->f - f0) / ((m->t - t0) / 1000); }
static sim fresh(int fix, double iv) { sim m = { 0 }; m.fix = fix; m.iv = iv; m.cpu = 3; m.t = 1000; return m; }
int main(void) {
    char b[160]; double a, c;
    sim m = fresh(0, 33.333); a = run(&m, 20, 20, 8.333, 2); c = run(&m, 60, 20, 66.667, 1); snprintf(b, sizeof b, "the recorded stall, as before the fix: %.1f fps, then %.1f under touch protection", a, c); check(a > 29.5 && c > 13 && c < 17, b);
    m = fresh(1, 33.333); a = run(&m, 20, 20, 8.333, 2); check(a > 29.5 && !m.ons, "play at 30 with frame generation: never on");
    run(&m, 4, 20, 66.667, 2); check(m.ons == 1, "touch protection comes: on within 4 s"); c = run(&m, 60, 20, 66.667, 2);
    snprintf(b, sizeof b, "the game keeps its speed under it (%.1f fps, %d shown, %d left out)", c, m.shown, m.left); check(c > 29.5 && m.shown > 700 && m.ons == 1 && !m.offs, b);
    run(&m, 2, 20, 8.333, 2); check(m.offs == 1 && !m.s.on, "a touch: off within 2 s"); c = run(&m, 20, 20, 8.333, 2); check(c > 29.5 && !m.left && m.ons == 1, "and play as before, every frame shown");
    m = fresh(1, 16.667); run(&m, 10, 11, 8.333, 1); check(!m.ons, "60 fps play: never on"); run(&m, 4, 11, 66.667, 1); c = run(&m, 30, 11, 66.667, 1); snprintf(b, sizeof b, "60 fps under it: %.1f fps", c); check(m.ons == 1 && c > 58, b);
    m.iv = 33.333; c = run(&m, 20, 14, 66.667, 1); check(c > 29.5 && m.s.on, "then 30 fps because of heat or idling, still under it: 30"); run(&m, 2, 14, 8.333, 1); m.iv = 16.667; c = run(&m, 20, 11, 8.333, 1); check(c > 58 && !m.left && !m.s.on, "a touch and 60 again: every frame shown");
    m = fresh(1, 16.667); for (int i = 0; i < 20; i++) { m.iv = i & 1 ? 33.333 : 16.667; run(&m, 3, 12, 8.333, 1); } check(!m.ons, "60 and 30 in turn on a normal screen: never on");
    m = fresh(1, 33.333); c = run(&m, 30, 48, 8.333, 1); check(!m.ons && c < 22, "a GPU that can not fit the frame: not this");
    m = fresh(1, 33.333); for (int i = 0; i < 30; i++) { run(&m, 2, 20, 8.333, 1); m.t += 400; } check(!m.ons, "a 0.4 s hitch every 2 s: not this");
    m = fresh(1, 33.333); run(&m, 5, 20, 8.333, 1); m.t += 60000; run(&m, 20, 20, 8.333, 1); check(!m.ons, "a minute in the background: not this");
    // a screen that takes the frames but not frame generation's second pictures: no flapping
    m = fresh(1, 33.333); run(&m, 120, 20, 30, 2); snprintf(b, sizeof b, "a 33 Hz screen with frame generation: %d changes in 2 minutes", m.ons); check(m.ons <= 14, b);
    ss_reset(&m.s); check(!m.s.on && !m.s.need, "the screen's rate changed: judged anew");
    printf("%d of %d passed\n", all - bad, all); return bad != 0;
}
