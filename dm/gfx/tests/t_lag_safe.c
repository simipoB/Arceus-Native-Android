// The fence lag and the game's two copies (nvn_frame.c lag_step, cut out by t_lag_safe.sh). The submitter as main+0x2ac2460 has it: wait for frame n - 1, submit frame n,
//   then let frame n + 1 be written into copy (n + 1) & 1. A made-up GPU draws one frame after another. Checked: no copy is written while a frame that reads it is
//   queued or drawn, and what each rule costs. Times in microseconds
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include CUT
static uint32_t rs = 1; static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
typedef struct { int over; double fps, idle; } res;
static res run(int lag, int safe, int at30, int gpu, int cpu, int replay, int jit) {   // gpu: a frame's drawing; cpu: building it; replay: from its submission to the queue
    enum { N = 6000 }; static int64_t done[N + 2]; int64_t now = 0, gfree = 0, idle = 0; int over = 0; rs = 7; done[0] = 0;
    for (int n = 1; n <= N; n++) {
        now += cpu + (jit ? (int)(rnd() % (uint32_t)jit) : 0);   // frame n written into copy n & 1 and recorded
        uint64_t owed = 0; int how = n > 1 ? lag_step(lag, at30, safe, 1, (uint64_t)(n - 1), &owed) : 0; int f = how == 0 ? n - 1 : how == 1 ? n - 2 : 0;
        if (f > 0 && done[f] > now) now = done[f];
        int64_t s = now + replay; if (s < gfree) s = gfree; else if (n > 1) idle += s - gfree;
        done[n] = gfree = s + gpu + (jit ? (int)(rnd() % (uint32_t)jit) : 0);
        if (owed && done[owed] > now) now = done[owed];
        if (n > 1 && done[n - 1] > now) over++;   // frame n + 1 goes into frame n - 1's copy from here on
    }
    return (res){ over, 1e6 * N / (double)done[N], (double)idle / N / 1000 };
}
static int bad, cnt; static void ok(int c, const char *w) { cnt++; if (!c) bad++; printf("%s %s\n", c ? "ok  " : "FAIL", w); }
int main(void) {
    uint64_t o = 0; ok(lag_step(0, 0, 1, 1, 9, &o) == 0 && lag_step(1, 1, 1, 1, 9, &o) == 0 && !o, "no lag, or 30 fps: a full wait");
    ok(lag_step(1, 0, 1, 0, 9, &o) == 0 && !o, "another wait of the game: full"); ok(lag_step(1, 0, 0, 1, 9, &o) == 1 && !o, "DM_NVN_LAG_SAFE=0: the plain lag");
    ok(lag_step(1, 0, 1, 1, 9, &o) == 2 && o == 9 && lag_step(1, 0, 1, 1, 7, &o) == 2 && o == 9, "the submitter's two waits: put off, the newest kept");
    static const int g[] = { 11700, 15000, 25000 };
    for (int i = 0; i < 3; i++) for (int j = 0; j < 2; j++) { int jit = j * 6000; res a = run(0, 1, 0, g[i], 5000, 3500, jit), b = run(1, 0, 0, g[i], 5000, 3500, jit), c = run(1, 1, 0, g[i], 5000, 3500, jit);
        printf("     GPU %.1f ms%s: full wait %.0f a second (GPU idle %.1f ms a frame, %d overwritten); plain lag %.0f (%.1f, %d); put off %.0f (%.1f, %d)\n", g[i] / 1000.0, jit ? ", uneven" : "", a.fps, a.idle, a.over, b.fps, b.idle, b.over, c.fps, c.idle, c.over);
        ok(a.over == 0 && c.over == 0, "full wait and put off: nothing written over"); ok(b.over > 0, "the plain lag: written over while drawn"); ok(c.fps > a.fps * 1.05 && c.fps > b.fps * 0.97, "put off: faster than the full wait, near the plain lag"); }
    printf("%d of %d\n", cnt - bad, cnt); return bad != 0;
}
