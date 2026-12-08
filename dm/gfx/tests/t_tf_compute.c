// spv_tf_variant then spv_tf_compute on a vertex shader: t_tf_compute <in.spv> <out-tf.spv> <out-compute.spv> <tf> <attrs>
//   tf: "loc,comps;loc,comps" per capture buffer (b0;b1..), attrs: "loc:fmt:off:stride:slot[:zero|inst]" separated by ','. Exit 0 and both modules written; 2 when
//   the capture variant could not be made, 3 when the compute variant could not
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "nvn_spv.h"
int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "usage: t_tf_compute in.spv tf.spv comp.spv tf attrs\n"); return 1; }
    FILE *f = fopen(argv[1], "rb"); if (!f) return 1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *code = malloc(n); if (fread(code, 1, n, f) != (size_t)n) return 1; fclose(f);
    int tf[4][2] = { { 0 } }; { char *s = strdup(argv[4]), *sv = NULL; int b = 0; for (char *t = strtok_r(s, ";", &sv); t && b < 4; t = strtok_r(NULL, ";", &sv), b++) sscanf(t, "%d,%d", &tf[b][0], &tf[b][1]); }
    spv_vfetch vf[32]; int nvf = 0; memset(vf, 0, sizeof vf);
    { char *s = strdup(argv[5]), *sv = NULL; for (char *t = strtok_r(s, ",", &sv); t && nvf < 32; t = strtok_r(NULL, ",", &sv)) {
        unsigned l, fm, o, st, sl; char ex[16] = ""; if (sscanf(t, "%u:%u:%u:%u:%u:%15s", &l, &fm, &o, &st, &sl, ex) < 5) continue;
        vf[nvf] = (spv_vfetch){ l, fm, o, st, (uint8_t)sl, !strcmp(ex, "inst"), !strcmp(ex, "zero"), 0 }; nvf++; } }
    size_t tw, cw; uint32_t *tc = spv_tf_variant(code, (size_t)n / 4, (const int (*)[2])tf, 320, &tw); if (!tc) return 2;
    f = fopen(argv[2], "wb"); fwrite(tc, 4, tw, f); fclose(f);
    uint32_t *cc = spv_tf_compute(tc, tw, vf, nvf, 320, 324, 64, &cw); if (!cc) return 3;
    f = fopen(argv[3], "wb"); fwrite(cc, 4, cw, f); fclose(f);
    return 0;
}
