// Every shader of a folder through nvn_spv.c's rewrites, the way the native renderer loads them: the chain every shader takes (strip, image caps, float controls,
// NaN min / max and selects, clamp zero, locals and outputs initialised, query LOD), each written to <out>/<name>; and on every SAMPLE-th shader the rewrites only
// some GPUs or settings ask for, each on its own copy of the chain's result, written to <out>/<name>.<rewrite>.spv when it changed something. t_spv_chain.sh then runs
// spirv-val over all of them and, with a reference nvn_spv.c, compares the chain's output byte for byte. Also prints what each step costs.
//   t_spv_chain <in dir> <out dir> [sample]
#include "nvn_spv.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
typedef uint32_t *(*rw_fn)(const uint32_t *, size_t, size_t *);
static struct { const char *name; rw_fn f; int vertex_only; double t; long changed; } chain[] = {
    { "image_caps", spv_image_caps }, { "float_controls", spv_float_controls }, { "nan_minmax", spv_nan_minmax }, { "clamp_zero", spv_clamp_zero },
    { "nan_select", spv_nan_select }, { "init_locals", spv_init_locals }, { "query_lod", spv_query_lod }, { "init_outputs", spv_init_outputs, 1 } };

static uint32_t *relaxed1(const uint32_t *c, size_t w, size_t *o) { unsigned n; return spv_relaxed(c, w, 1, o, &n); }
static uint32_t *relaxed2(const uint32_t *c, size_t w, size_t *o) { unsigned n; return spv_relaxed(c, w, 2, o, &n); }
static uint32_t *exact_all(const uint32_t *c, size_t w, size_t *o) { return spv_exact_math(c, w, o, ~0u); }
static uint32_t *no_drawparams(const uint32_t *c, size_t w, size_t *o) { int m; return spv_no_drawparams(c, w, o, &m); }
static uint32_t *b10_out(const uint32_t *c, size_t w, size_t *o) { return spv_b10_outputs(c, w, 0xff, o); }
static uint32_t *b10_img(const uint32_t *c, size_t w, size_t *o) { int left; return spv_b10_image_writes(c, w, o, &left); }
static struct { const char *name; rw_fn f; int stage; long changed; } variant[] = {   // stage: -1 any, else only that one (0 vertex, 1 fragment)
    { "relaxed1", relaxed1, -1 }, { "relaxed2", relaxed2, -1 }, { "fmz", spv_fmz, -1 }, { "exact", exact_all, -1 }, { "gather_bias", spv_gather_bias, -1 },
    { "to_10", spv_to_10, -1 }, { "flip_y", spv_flip_y, 0 }, { "no_drawparams", no_drawparams, 0 }, { "swap_out01", spv_swap_out01, 1 },
    { "b10_outputs", b10_out, 1 }, { "b10_image_writes", b10_img, -1 } };
#define COUNT(a) (sizeof (a) / sizeof *(a))

static void put(const char *dir, const char *name, const char *suffix, const uint32_t *code, size_t words) {
    char p[2048]; snprintf(p, sizeof p, "%s/%s%s", dir, name, suffix); FILE *g = fopen(p, "wb");
    if (!g || fwrite(code, 4, words, g) != words) { fprintf(stderr, "can't write %s\n", p); exit(1); }
    fclose(g);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "t_spv_chain <in dir> <out dir> [sample]\n"); return 2; }
    int sample = argc > 3 ? atoi(argv[3]) : 16; DIR *d = opendir(argv[1]); struct dirent *e;
    if (!d) { fprintf(stderr, "no folder %s\n", argv[1]); return 2; }
    long n = 0, unread = 0; double t_refl = 0, t_strip = 0, t_io = 0;
    while ((e = readdir(d))) {
        size_t len = strlen(e->d_name); if (len < 5 || strcmp(e->d_name + len - 4, ".spv")) continue;
        char p[2048]; snprintf(p, sizeof p, "%s/%s", argv[1], e->d_name); FILE *f = fopen(p, "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f); uint32_t *code = malloc(sz > 0 ? sz : 4);
        size_t words = sz > 0 && fread(code, 1, sz, f) == (size_t)sz ? (size_t)sz / 4 : 0; fclose(f);
        if (!words) { free(code); unread++; continue; }
        n++; double t0 = now();
        spv_res res[128]; int nres, st = -1; spv_input in[32]; int nin; uint32_t ls[3];
        if (spv_reflect(code, words, res, 128, &nres, in, 32, &nin, &st, ls)) { free(code); unread++; continue; }
        t_refl += now() - t0;
        t0 = now(); words = spv_strip_unused(code, words); words = spv_strip_clipcull(code, words); t_strip += now() - t0;
        for (unsigned k = 0; k < COUNT(chain); k++) {
            if (chain[k].vertex_only && st != 0) continue;
            size_t nw; t0 = now(); uint32_t *c2 = chain[k].f(code, words, &nw); chain[k].t += now() - t0;
            if (c2) { chain[k].changed++; free(code); code = c2; words = nw; }
        }
        t0 = now(); uint64_t im, om; spv_io_masks(code, words, &im, &om); t_io += now() - t0;
        put(argv[2], e->d_name, "", code, words);
        if (sample > 0 && n % sample == 0)
            for (unsigned k = 0; k < COUNT(variant); k++) {
                if (variant[k].stage >= 0 && variant[k].stage != st) continue;
                size_t nw; uint32_t *c2 = variant[k].f(code, words, &nw); if (!c2) continue;
                char sfx[64]; snprintf(sfx, sizeof sfx, ".%s.spv", variant[k].name); put(argv[2], e->d_name, sfx, c2, nw); variant[k].changed++; free(c2);
            }
        free(code);
    }
    closedir(d);
    double tot = t_refl + t_strip + t_io;
    printf("%ld shaders (%ld not read)\n  %-18s %7.0f ms\n  %-18s %7.0f ms\n  %-18s %7.0f ms\n", n, unread, "reflect", t_refl * 1e3, "strip x2", t_strip * 1e3, "io_masks", t_io * 1e3);
    for (unsigned k = 0; k < COUNT(chain); k++) { printf("  %-18s %7.0f ms  (changed %ld)\n", chain[k].name, chain[k].t * 1e3, chain[k].changed); tot += chain[k].t; }
    printf("  chain total %.0f ms, %.3f ms a shader\n", tot * 1e3, n ? tot * 1e3 / n : 0);
    if (sample > 0) { printf("  variants on every %dth shader:", sample); for (unsigned k = 0; k < COUNT(variant); k++) printf(" %s %ld", variant[k].name, variant[k].changed); printf("\n"); }
    return 0;
}
