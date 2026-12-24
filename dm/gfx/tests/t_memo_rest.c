// The draw memo's rest (gr_vk.c mm_resting, taken from the source by t_memo_rest.sh): an image whose draws changed for a while and then stand still must be left out again.
//   One image of 48 draws, still, its light changing in frames 100-110, still again. During a rest nothing is remembered, so the first frame back misses.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { int d; } nr_img; typedef struct { int d; } mm_ent;
static uint64_t g_f; static uint64_t nr_present_count(void) { return g_f; }
#include "mm_rest.inc"
int main(void) {
    nr_img x; long out = 0, rest = 0, tail_out = 0; int have = 0, val = -1, cost = 0;
    for (g_f = 1; g_f < 700; g_f++) { int v = g_f >= 100 && g_f <= 110 ? (int)g_f : 0;
        mm_img *m; if (mm_resting(&x, &m)) { rest += 48; have = 0; continue; }
        if (have && val == v) { m->hit += 48; out += 48; if (g_f >= 600) tail_out += 48; } else m->miss += 48;
        have = 1; val = v; }
    // an image that changes in every frame: how many frames it is still looked at
    memset(g_mi, 0, sizeof g_mi); nr_img y; for (g_f = 1; g_f < 2000; g_f++) { mm_img *m; if (!mm_resting(&y, &m)) { m->miss++; cost++; } }
    int ok = tail_out == 48 * 100 && cost < 2000 / 10;
    printf("memo rest: left out %ld, resting %ld, in the last 100 frames %ld of 4800; always changing: looked at in %d of 2000 frames: %s\n", out, rest, tail_out, cost, ok ? "ok" : "FAILED"); return !ok;
}
