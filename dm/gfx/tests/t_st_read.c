// Stores left out (nr_exec.c): the bookkeeping alone, on frames whose passes come and go. An image "holds" the number of the pass that last stored it; a read of
//   an image whose last pass was not stored is a wrong picture. t_st_read.sh cuts the functions out of nr_exec.c
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef struct { const uint8_t *mem; uint64_t st_fr; int st_lastp; uint8_t st_n, st_kcur, wr_k; uint32_t st_id; uint8_t st_read, st_w1, st_w; int wr_p; uint8_t wr_s, wr_skipped, sgsr_ok; uint32_t w, h, layers; int fmt; int made, held; } nr_img;
#define NLOG(...) ((void)0)
#define NRED_ONCE(...) ((void)0)
uint64_t nr_pso_absent(void); uint64_t nr_pso_absent(void) { return 0; }
void nr_img_read(nr_img *x);
#include CUT
static nr_img I[6]; static int serial, wrong, stores, skipped; static uint8_t mem[6][64];
static void frame_end(void) { g_st_fr++; g_st_calm++; g_pidx = 0; }
static void rd(int i) { if (I[i].held != I[i].made) wrong++; nr_img_read(&I[i]); }
static void pass(int i, int slot, int load) { nr_img *x = &I[i]; int p = nr_st_pass_next(); if (load) rd(i); int sk = nr_st_skip_at(p, slot, x, x->fmt); x->made = ++serial; if (sk) skipped++; else { x->held = serial; stores++; } nr_st_wrote(p, slot, x, x->fmt, sk); }
int main(void) {   // DM_NR_ST_PLACE=1: by the place alone (before)
    int bad = 0; const char *e = getenv("DM_NR_ST_PLACE"); int mode = e && !strcmp(e, "1");
    {
        memset(I, 0, sizeof I); memset(g_sth, 0, sizeof g_sth); g_st_fr = 1; g_st_calm = 0; serial = wrong = stores = skipped = 0; for (int i = 0; i < 6; i++) { I[i].mem = mem[i]; I[i].fmt = i ? 97 : 129; }
        srand(7); int splits = 2, rain = 0, scratch = 0;
        for (int f = 0; f < 4000; f++) {
            if (rand() % 40 == 0) splits = rand() % 9; if (rand() % 90 == 0) rain = !rain;   // (the camera and the weather change the frame's passes)
            pass(0, 8, 0); rd(0);                                   // the scene's depth, read by the lighting
            pass(1, 0, 0);                                          // the scene
            for (int s = 0; s < splits; s++) { pass(1, 0, 1); pass(0, 8, 1); }   // effects, split by dispatches: colour and depth loaded again
            if (rain) rd(0);                                        // rain fog reads the depth after all of them
            pass(2, 0, 0); if (rain) rd(2); rd(1);
            pass(3, 1, 0); scratch++;                               // a target nothing reads at all: must still be left out
            frame_end(); }
        printf("%s: %d wrong pictures, %d stores, %d left out\n", mode ? "by place (before)" : "now", wrong, stores, skipped);
        printf("  could be left out: %llu, read after all: %llu\n", (unsigned long long)g_stw_n, (unsigned long long)g_stw_bad); if (mode ? g_stw_n != 0 : (!g_stw_n || !g_stw_bad)) bad = 1;
        if (mode ? wrong < 2 : (wrong > 1 || skipped < 3900)) bad = 1;   // (now: at most each image's very first read)
    }
    puts(bad ? "FAILED" : "ok"); return bad;
}
