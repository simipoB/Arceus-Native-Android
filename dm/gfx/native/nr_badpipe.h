// Pipelines that crashed the driver's shader compiler (nr_shader.c nr_crash_pipeline_note writes "<vertex or compute> <fragment or ->", one line a crash, into
//   nr_bad_pipelines.txt). They were left out from the next start on, and what they draw was missing for good (Paldea #48, an Adreno 735: every face and hand, and the
//   trees a culling compute shader decides on). Now each crash moves that pipeline one form on, and it is only left out when no form is left:
//     0 crashes  as every pipeline
//     1          BP_PLAIN    its shaders without the Switch's float rules (nr_shader.c spv_norm): what the translator wrote, half the odd instructions
//     2          BP_NOOPT    the same, the driver's optimizer off for it and the pipeline cache left out
//     3 or more  BP_SKIP     left out
//   Arm's own GPUs leave it out at the first crash as before: their drivers need the float rules. On a Mali, PowerVR or Xclipse with the phone's own driver nr_fallback.h
//   also counts these crashes towards the older engine, which draws from the second one on (Mali) or the third (PowerVR and Xclipse: both plainer forms come first), unless 10 minutes
//   were played between them or env.txt keeps the native renderer.
//   Pure C on memory: dm/gfx/tests/t_badpipe.c checks it on the PC
#ifndef NR_BADPIPE_H
#define NR_BADPIPE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
enum { BP_FULL, BP_PLAIN, BP_NOOPT, BP_SKIP };
enum { BP_MAX = 4096 };
typedef struct { char k[36]; int n; } bp_ent;
typedef struct { bp_ent *e; int n, cap, lines; } bp_list;
// a line of the file (its end cut off here): 1 a new name, 0 counted again, -1 not a name or no room
static int bp_add(bp_list *L, char *ln) {
    ln[strcspn(ln, "\r\n")] = 0; if (!*ln || strlen(ln) >= sizeof L->e[0].k) return -1;
    L->lines++;
    for (int i = 0; i < L->n; i++) if (!strcmp(L->e[i].k, ln)) { L->e[i].n++; return 0; }
    if (L->n == L->cap) { int nc = L->cap ? L->cap * 2 : 64; bp_ent *ne = nc <= BP_MAX ? (bp_ent *)realloc(L->e, (size_t)nc * sizeof *ne) : NULL; if (!ne) return -1; L->e = ne; L->cap = nc; }
    strcpy(L->e[L->n].k, ln); L->e[L->n++].n = 1; return 1;
}
static int bp_form_n(int crashes, int arm) { return crashes <= 0 ? BP_FULL : arm || crashes > 2 ? BP_SKIP : crashes == 1 ? BP_PLAIN : BP_NOOPT; }
static int bp_crashes(const bp_list *L, const char *v, const char *f) {
    size_t nv; if (!f) f = "-";
    nv = strlen(v);
    for (int i = 0; i < L->n; i++) { const char *k = L->e[i].k; if (!strncmp(k, v, nv) && k[nv] == ' ' && !strcmp(k + nv + 1, f)) return L->e[i].n; }
    return 0;
}
#endif
