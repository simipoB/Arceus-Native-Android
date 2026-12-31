// Legends: Arceus' render size patches (loader.c arc_res, arc_wide_render, arc_parts) on the game's real code: every size word moves together, and nothing else changes
//   cc -O1 -DLOADER='"funcs.inc"' t_arc_res.c && ./a.out main.patched.bin
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
typedef struct { uint8_t *base; uint64_t text_end; const char *name; } module_t;
#define LOG(...) (printf("  "), printf(__VA_ARGS__), puts(""))
static int overlaps_rewrite(const module_t *m, uint64_t o, size_t n, int64_t a, int64_t b) { return 0; }
static void mod_page_note(module_t *m, uint64_t o, size_t n) {}
#include LOADER
static uint8_t *o; static size_t n; static int bad;
static unsigned im(const uint8_t *b, uint64_t a) { uint32_t w; memcpy(&w, b + a, 4); return w >> 5 & 0xffff; }
#define CK(c, ...) do { if (!(c)) { bad++; printf("FAIL "); printf(__VA_ARGS__); puts(""); } } while (0)
static void one(const char *nm, unsigned W, unsigned H, int wide) {
    module_t m = { malloc(n), 0x38c0000, "main" }; memcpy(m.base, o, n);
    int k = wide ? arc_wide_render(&m, 0, 0) : arc_res(&m, 0, 0); printf("%s: %d words\n", nm, k); CK(k == (wide ? 22 : 26), "count %d", k);
    static const uint64_t HW[] = { 0x29f0864, 0x29f18f4, 0x29f2f1c, 0x29f37a8, 0x29e1a84 }, QW[] = { 0x29f0d44, 0x29f51fc, 0x29fbdb0 };
    for (int i = 0; i < 5; i++) CK(im(m.base, HW[i]) == W / 2 && im(m.base, HW[i] + 4) == H / 2, "half %#llx %ux%u", (long long)HW[i], im(m.base, HW[i]), im(m.base, HW[i] + 4));
    for (int i = 0; i < 3; i++) CK(im(m.base, QW[i]) == W / 4 && im(m.base, QW[i] + 4) == H / 4, "quarter %#llx", (long long)QW[i]);
    CK(im(m.base, 0x29f0650) == W && im(m.base, 0x29f0654) == H, "full"); CK(W % 4 == 0 && H % 4 == 0, "a size not a multiple of 4");
    int ch = 0; for (size_t i = 0; i < n; i += 4) if (memcmp(m.base + i, o + i, 4)) { ch++; uint32_t a, b; memcpy(&a, o + i, 4); memcpy(&b, m.base + i, 4); CK(!((a ^ b) & ~(0xffffu << 5)), "+%#zx: more than the size changed", i); }
    printf("  %d words changed in all\n", ch); free(m.base);
}
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); n = ftell(f) & ~3ul; rewind(f); o = malloc(n); fread(o, 1, n, f); fclose(f);
    setenv("DM_ARC_RES", "720", 1); one("720p", 1280, 720, 0);
    setenv("DM_ARC_RES", "1440", 1); one("1440p", 2560, 1440, 0);
    unsetenv("DM_ARC_RES"); { module_t m = { o, 0x38c0000, "main" }; CK(arc_res(&m, 0, 0) == 0, "1080p changes something"); }
    setenv("DM_WIDE_RENDER", "1", 1); setenv("DM_ASPECT", "wide", 1); setenv("DM_WIDE_RATIO", "2.1667", 1); one("the screen's shape 2.1667", 2340, 1080, 1);
    // code that differs in one place: nothing at all is written
    { module_t m = { malloc(n), 0x38c0000, "main" }; memcpy(m.base, o, n); m.base[0x29fbdb0] ^= 1; uint8_t *k = malloc(n); memcpy(k, m.base, n); setenv("DM_ARC_RES", "720", 1);
      CK(arc_res(&m, 0, 0) == 0 && !memcmp(k, m.base, n), "a different build was changed"); }
    puts(bad ? "FAILED" : "all passed"); return bad != 0;
}
