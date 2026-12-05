// The game renderer's own NVN-shaped functions: what its ported code (gr_api_*.c, NVNCALL / NVNCALL_GOT) calls under DM_GR=2, so that the game renderer stops
//   depending on the NVN layer (dm/gfx/nvn/hle_nvn.c) family by family (the user's call, 2026-12-05: "remove hle_nvn now").
// gr_impl(name) is what GR_HLE resolves through: the game renderer's own implementation when it has one, else hle_nvn.c's (hle_nvn_impl), and each name
//   served by hle_nvn.c is logged once ("[gr] still from the NVN layer: ...") with a running count, so a run's log lists exactly what is left to move.
// Moved so far:
//   - the functions that only read or write the object they are given: state objects, builders, views, getters (gr_nvn_pure.inc, generated verbatim
//     from hle_nvn.c by gr_nvn_gen.py: the same code, so nothing to compare)
#include "../../host/hle.h"
#include "../nvn/nvn_protos.h"
#include "../nvn/nvn_obj.h"
#include "../../host/dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// The definitions' shape, as hle_nvn.c's NVN(): checked against the NVN prototypes at compile time, listed in a section of their own
typedef struct { const char *name; void *fn; } gr_own_fn;
#define GRN(name, ret, ...)                                                                       \
    static ret g_##name(__VA_ARGS__);                                                             \
    static const NVNT_##name gchk_##name __attribute__((unused)) = g_##name;                      \
    __attribute__((used, section(DM_SECT("grnvn")))) static const gr_own_fn ge_##name = {#name, (void *)g_##name}; \
    static ret g_##name(__VA_ARGS__)
#define GRN_NOPROTO(name, ret, ...)                                                               \
    static ret g_##name(__VA_ARGS__);                                                             \
    __attribute__((used, section(DM_SECT("grnvn")))) static const gr_own_fn ge_##name = {#name, (void *)g_##name}; \
    static ret g_##name(__VA_ARGS__)

// What the copies use, as hle_nvn.c defines it
#define B(x) ((x) & 0xff)
#define ST(T, x) ((T *)(x))
#define TB(b) ((tex_builder_t *)(b))
#define SB(b) (&((samp_builder_t *)(b))->p)
#define VW(v) ((view_t *)(v))
#define TX(t) ((tex_t *)(t))
#define CTX(t) ((const tex_t *)(t))
#define BF(b) ((const buf_t *)(b))
#define BB(b) ((buf_builder_t *)(b))
#define SP(s) (&((const samp_t *)(s))->p)
#define ONCE_LOG(...) do { static int once_; if (!once_++) LOG("[gr] " __VA_ARGS__); } while (0)
#define OLOG(...) do { } while (0)

#include "gr_nvn_pure.inc"

// ---------- by name ----------
extern const gr_own_fn __start_grnvn[] __attribute__((weak)), __stop_grnvn[] __attribute__((weak));
void *hle_nvn_impl(const char *name);
static _Atomic int g_left;   // names served by hle_nvn.c so far
void *gr_impl(const char *name);
void *gr_impl(const char *name) {
    for (const gr_own_fn *e = __start_grnvn; e && e < __stop_grnvn; e++) if (!strcmp(e->name, name)) return e->fn;
    int n = atomic_fetch_add(&g_left, 1) + 1;
    LOG("[gr] still from the NVN layer: %s (%d names so far)", name, n);
    return hle_nvn_impl(name);
}
// how many of its own (the log's measure of progress)
int gr_own_count(void);
int gr_own_count(void) { int n = 0; for (const gr_own_fn *e = __start_grnvn; e && e < __stop_grnvn; e++) n++; return n; }
