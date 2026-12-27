// nr_spv_rim.h on real shaders: t_spv_rim <in.spv> <key> [<out.spv>]; with no file, that it leaves other modules alone
#include <stdio.h>
#include "../native/nr_spv_rim.h"
int main(int argc, char **argv) {
    size_t nw = 0; uint32_t bad[8] = { 0x07230203, 0x10300, 0, 5, 0, 0, 0, 0 };
    if (spv_rim(bad, 8, &nw) || spv_rim(bad, 5, &nw) || spv_rim(bad, 3, &nw) || spv_rim_is("0000000000000000")) { puts("FAIL: an empty module was changed"); return 1; }
    if (argc < 3) { puts("t_spv_rim: ok (no shader given)"); return 0; }
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2; fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f); uint32_t *c = malloc((size_t)n); if (fread(c, 1, (size_t)n, f) != (size_t)n) return 2; fclose(f);
    uint32_t *o = spv_rim(c, (size_t)n / 4, &nw); if (!o) { printf("%s: not patched\n", argv[2]); return 3; }
    size_t nw2; uint32_t *o2 = spv_rim(o, nw, &nw2);   // (a second time finds no reads left)
    printf("%s: %ld -> %zu words, listed %d, again %s\n", argv[2], n / 4, nw, spv_rim_is(argv[2]), o2 ? "CHANGED" : "left alone");
    if (argc > 3) { f = fopen(argv[3], "wb"); fwrite(o, 4, nw, f); fclose(f); }
    for (size_t k = 5; k < (size_t)n / 4; k += 97) { size_t q; free(spv_rim(c, k, &q)); }   // (cut short: no crash)
    free(o); free(c); return o2 != NULL;
}
