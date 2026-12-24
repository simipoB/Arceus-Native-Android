// Wraps: the game's own functions with ours around them (dt.h). Off unless a setting asks for one; every place's words are checked before anything is written
//   Shield 1.3.2, DM_CUBE_HOLD=1: the reflection cubes. Every frame the game blends two cubes into a third, 6 faces x the mips x 2 probes = 108 passes, also when nothing has changed. With
//     equal inputs the pass count is 0 for the call (the game's loop then ends at once) and the cube keeps its content. DM_AB=<frames>:cube compares
//   Legends: Arceus 1.1.1, DM_AB=<frames>:ssr: the screen-space reflections on and off in one run, to measure what they cost (loader.c arc_quality has the fixed switch)
#if defined(__ANDROID__) && defined(__aarch64__)
#include "dm.h"
#include "dt.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
extern int dm_ab(const char *key) __attribute__((weak));
extern uint64_t dm_nvn_frame_count(void) __attribute__((weak));

// ---------- the reflection cubes. BlendCubemapPath: +0x60 context, +0xb0 the target, +0xc0 a second one, +0x1f0 first face, first mip, faces, mips, +0x270 material (it holds the two sources),
//   +0x280 the blend's weight, +0x290 the colour matrix; all its draw (main+0x647090) reads, besides a table that never changes
enum { CUBE_VT = 0x250cac0, CUBE_MIPS = 0x1fc, WARM = 5, HOLD = 35 };   // (drawn WARM times with the same inputs first: a target can have a copy a frame. Then left out up to HOLD, for a source filled later behind the same handle)
typedef struct { uint64_t target, second, material, src[2]; uint32_t range[4], weight, pad; uint8_t matrix[64]; } cube_key;
typedef struct { _Atomic uint64_t path; uint64_t src[2], last; cube_key key; uint32_t same; } cube_ent;
static cube_ent g_cube[32]; static uint8_t *g_main; static _Atomic uint32_t g_held, g_drawn;
static uint64_t (*g_exec)(uint64_t, uint64_t, uint64_t, uint64_t), (*g_src)(uint64_t, uint64_t, uint64_t, uint64_t);
static cube_ent *cube_of(uint64_t path, int make) {
    for (int i = 0; i < 32; i++) { uint64_t p = atomic_load_explicit(&g_cube[i].path, memory_order_acquire);
        if (p == path) return &g_cube[i];
        if (!p) { if (!make) return NULL; uint64_t z = 0; if (atomic_compare_exchange_strong(&g_cube[i].path, &z, path) || z == path) return &g_cube[i]; } }
    return NULL;   // (full: drawn as always)
}
static int is_cube(uint64_t path) { return *(uint64_t *)path == (uint64_t)(g_main + CUBE_VT); }
static uint64_t cube_sources(uint64_t path, uint64_t a, uint64_t b, uint64_t x3) {
    if (is_cube(path)) { cube_ent *e = cube_of(path, 1); if (e) { e->src[0] = a; e->src[1] = b; } }
    return g_src(path, a, b, x3);
}
// 1: this call's draws can be left out
int dm_cube_same(void *ent, uint64_t path, uint64_t frame) {
    cube_ent *e = ent; const uint8_t *p = (const uint8_t *)path; cube_key k; memset(&k, 0, sizeof k);
    memcpy(&k.target, p + 0xb0, 8); memcpy(&k.second, p + 0xc0, 8); memcpy(&k.material, p + 0x270, 8); k.src[0] = e->src[0]; k.src[1] = e->src[1];
    memcpy(k.range, p + 0x1f0, 16); memcpy(&k.weight, p + 0x280, 4); memcpy(k.matrix, p + 0x290, 64);
    int gap = frame - e->last > 1; e->last = frame;      // (not drawn for a frame, or twice in one: start again)
    if (gap || !k.src[0] || memcmp(&k, &e->key, sizeof k)) { e->key = k; e->same = 1; return 0; }
    if (++e->same <= WARM) return 0;
    if (e->same > WARM + HOLD) { e->same = 1; return 0; }
    return 1;
}
static uint64_t cube_exec(uint64_t path, uint64_t x1, uint64_t x2, uint64_t x3) {
    if (!is_cube(path)) return g_exec(path, x1, x2, x3);
    cube_ent *e = cube_of(path, 0); uint32_t *mips = (uint32_t *)(path + CUBE_MIPS), n = *mips;
    int hold = e && n && dm_nvn_frame_count && dm_cube_same(e, path, dm_nvn_frame_count());
    if (hold && dm_ab && dm_ab("cube") == 0) hold = 0;
    uint32_t t = atomic_fetch_add_explicit(hold ? &g_held : &g_drawn, 1, memory_order_relaxed) + 1;
    if (hold ? t == 1 : t % 20000 == 0) LOG("DM_CUBE_HOLD: reflection cube updates: %u left out, %u drawn", atomic_load(&g_held), atomic_load(&g_drawn));
    if (!hold) return g_exec(path, x1, x2, x3);
    *mips = 0; uint64_t r = g_exec(path, x1, x2, x3); *mips = n; return r;
}
// ---------- Arceus: the setting's value just after the game has read it, in the pass list and in the lighting's constants
static int ssr_off(void) { return dm_ab && dm_ab("ssr") == 0; }
static void ssr_pass(dt_ctx *c, void *u) { (void)u; if (ssr_off()) c->x[8] = 0; }
static void ssr_light(dt_ctx *c, void *u) { (void)u; if (ssr_off()) c->q[0] = 0; }

int dm_wraps(uint8_t *base, uint64_t text_end, dt_area *a, int game, int (*ok)(uint64_t off, uint32_t bytes)) {
    const char *h = getenv("DM_CUBE_HOLD"), *ab = getenv("DM_AB"), *key = ab ? strchr(ab, ':') : NULL; key = key ? key + 1 : "";
    enum { SHIELD = 1, ARCEUS = 3 }; g_main = base;
    static const struct { int game; uint32_t off, w[4]; } S[4] = {
        { SHIELD, 0x5fef60, { 0xf81d0ff5u, 0xa9014ff4u, 0xa9027bfdu, 0x910083fdu } }, { SHIELD, 0x6472f0, { 0xd10103ffu, 0xa9024ff4u, 0xa9037bfdu, 0x9100c3fdu } },
        { ARCEUS, 0x29faf28, { 0xb85503a8u, 0xd2979e96u, 0xf2ba87f6u, 0xf2d780b6u } }, { ARCEUS, 0x29bcd60, { 0xbd403fe0u, 0xd28fb688u, 0xf2afc388u, 0x5e21d800u } } };
    int want = game == SHIELD ? (h && atoi(h) > 0) || !strcmp(key, "cube") : game == ARCEUS && !strcmp(key, "ssr"); if (!want) return 0;
    for (int i = 0; i < 4; i++) if (S[i].game == game && (S[i].off + 16 > text_end || memcmp(base + S[i].off, S[i].w, 16) || !ok(S[i].off, 16))) {
        LOG("[RED] wraps: main+%#x differs: nothing wrapped", S[i].off); return 0; }
    if (!a->p && !dt_open(a, base, text_end)) { LOG("[RED] wraps: no room near the game's code"); return 0; }
    // (the first of each pair goes in last: a failure leaves the game's code as it was)
    if (game == SHIELD) {
        if (dt_replace(a, base + S[1].off, (void *)cube_sources, (void **)&g_src)) { LOG("[RED] wraps: reflection cubes: not wrapped"); return 0; }
        if (dt_replace(a, base + S[0].off, (void *)cube_exec, (void **)&g_exec)) { LOG("[RED] wraps: reflection cubes: sources only, nothing is left out"); return 1; }
        LOG("DM_CUBE_HOLD: a reflection cube whose inputs have not changed is not blended again"); return 2; }
    if (dt_probe(a, base + S[2].off + 4, ssr_pass, NULL)) return 0;
    if (dt_probe(a, base + S[3].off + 4, ssr_light, NULL)) { LOG("[RED] wraps: the comparison of the reflections is only half in: do not use it"); return 1; }
    LOG("DM_AB: Arceus's screen-space reflections go on and off for the comparison"); return 2;
}
#endif
