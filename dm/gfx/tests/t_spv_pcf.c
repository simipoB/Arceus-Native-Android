// t_spv_pcf <in.spv> [out.spv]: nr_spv_pcf.h on one shader: prints how many samples it left out; writes the result when asked. Without arguments: the
//   built-in checks (a shader that is not a filter is left alone; a broken header is refused)
#include "../native/nr_spv_pcf.h"
#include <stdio.h>
static int fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fail = 1; } } while (0)
int main(int argc, char **argv) {
    if (argc >= 2) {
        FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
        static uint32_t w[1 << 22]; size_t n = fread(w, 4, sizeof w / 4, f); fclose(f);
        int left = spv_pcf_apply(w, n); printf("%d\n", left);
        if (argc >= 3) { FILE *o = fopen(argv[2], "wb"); if (!o) return 2; fwrite(w, 4, n, o); fclose(o); }
        return 0;
    }
    uint32_t bad[8] = { 0x12345678u, 0, 0, 10, 0, 0, 0, 0 }; CHECK(spv_pcf_apply(bad, 8) == 0);
    // header + OpCapability Shader + OpFunction-less module: nothing to pair
    uint32_t m[7] = { 0x07230203u, 0x00010000u, 0, 8, 0, (2u << 16) | 17u, 1 }; uint32_t c[7]; memcpy(c, m, sizeof m);
    CHECK(spv_pcf_apply(m, 7) == 0 && !memcmp(c, m, sizeof m));
    if (!fail) printf("t_spv_pcf: ok\n");
    return fail;
}
