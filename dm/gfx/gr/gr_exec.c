// The game renderer, stage 2: a submitted gr list (gr_cl.h) run in Vulkan through the native renderer (gr_vk.h).
//
// - State is kept as the lists set it (gr_draw_state / gr_bindings), the way the NVN backend left it on the GPU: a nested list inherits its caller's state and
//   leaves its own behind.
// - Passes are all-secondary. A pass begins lazily at its first draw (or clear) after the targets are set; draws made directly in a list go into a one-time
//   secondary for that stretch of the pass.
// - A nested list (CallCommandBuffer) that only draws and sets state (the model renderer's static mesh lists) becomes a secondary of its own, kept in a cache keyed
//   by (list, recording serial, the pass's targets, a hash of the state it was entered with), and reused while all of those match: most of the frame is then
//   vkCmdExecuteCommands of secondaries made frames ago. On a hit the list is still walked for its state effects only (no Vulkan work), so what follows sees the
//   state the list left. A nested list that sets targets, clears, copies or dispatches is walked inline.
#include "gr_api.h"
#include "gr_cl.h"
#include "gr_vk.h"
#include "../../host/dm.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

// ---------- State ----------
static gr_draw_state S;
static gr_bindings B;
static void state_reset(void) {
    memset(&S, 0, sizeof S); memset(&B, 0, sizeof B);
    for (int i = 0; i < 8; i++) S.blend[i] = (blend_st){ (uint64_t)i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD };
    S.color = (color_st){ 0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS }; S.chmask.mask = 0xffffffffu;
    S.poly = (poly_st){ NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0 };
    S.ds = (ds_st){ 0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1 };
    S.st_vmask[0] = S.st_vmask[1] = S.st_wmask[0] = S.st_wmask[1] = 0xff; S.line_width = 1;
    for (int i = 0; i < 16; i++) S.dr[i][1] = 1;   // (depth range 0..1 until the game sets one, as NVN and nr_exec.c: left 0..0 it flattened every draw made before the first depth range)
}

// ---------- Passes ----------
static struct {
    p_set_rt rt; int rt_set;          // the targets the lists set (pending until the pass begins)
    int open; gr_vk_cb *sec;          // a pass is open; the one-time secondary taking direct draws, if one is open
    int sec_draws;                    // draws in it (a clear alone does not make nested lists walk into it: cached_call)
    uint64_t rt_key;                  // the open pass's targets (part of the cache key)
} P;
static gr_vk_cb *g_transient[4096]; static int g_ntransient;   // this frame's one-time secondaries, freed at frame end
static void sec_flush(void) { if (!P.sec) return; gr_vk_secondary_end(P.sec); gr_vk_execute(P.sec); if (g_ntransient < 4096) g_transient[g_ntransient++] = P.sec; else gr_vk_secondary_free(P.sec); P.sec = NULL; P.sec_draws = 0; }
static uint64_t g_sdraws;   // (draws of the scene: with a depth buffer bound; gr_scene_draws_total)
static uint64_t g_draws, g_pdraws0;   // (g_draws: declared again below with the other counters; g_pdraws0: g_draws when the open pass began, DM_NR_LOGPASS)
// (DM_GR_STATS: a pass begun on the same targets as the pass that ended last, counted by the line that ended that one: the splits a merge could remove)
static struct { int valid, line; p_set_rt rt; } g_lastend; static struct { int line; uint64_t n; } g_again[24];

// DM_GR_SUBSET=1 (opt-in): the game sets a subset of the open pass's targets (each of its colour targets in the same slot, the same depth): the pass stays open
//   with all of them, and draws have their colour writes to the slots the game did not set masked off (a pipeline of its own). Arceus's G-buffer: 4 targets,
//   then 2 of them (decals), then the 4 again: three passes, the targets stored and loaded twice between (Mali cost model ~4 ms at 2560x1440, G615 class); one now.
//   P.rt keeps the open pass's (the superset); the game's own set waits in g_sub.rt and becomes P.rt when the pass ends for any reason (a clear in between ends it)
static struct { int on; uint16_t mask; p_set_rt rt; uint64_t merged, draws; } g_sub;
static void sub_end(void) { if (g_sub.on) { P.rt = g_sub.rt; g_sub.on = 0; } }
static void pass_end_at(int line) { if (!P.open) return; { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGPASS") != NULL; if (lg) LOG("[gr] pass ends (gr_exec.c:%d), %llu draws", line, (unsigned long long)(g_draws - g_pdraws0)); } sec_flush(); gr_vk_pass_end(); P.open = 0;
    sub_end(); g_lastend.valid = 1; g_lastend.line = line; g_lastend.rt = P.rt; }   // (DM_NR_LOGPASS: the line that ended it; DM_GR_SUBSET: the game's own targets again)
#define pass_end() pass_end_at(__LINE__)
static uint64_t hash(const void *p, size_t n, uint64_t h) {   // (8 bytes a step: the state hash runs at every nested call whose entry state changed)
    const uint8_t *b = p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x9e3779b97f4a7c15ull; h ^= h >> 29; }
    for (; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
// the NVN barrier bits an nn::gfx flush / invalidate stands for (as its NVN backend: +0x189def0 / +0x189df20)
static uint32_t barrier_bits(int op, uint32_t f) { return op == GRC_FLUSH ? ((f & 0x49c0) ? 1u : 0u) : (((f >> 6) & 0x48) | ((f & 0x4020) ? 0x10u : 0) | ((f & 0x2050) ? 0x20u : 0)); }
static int g_dirty = 1;   // the state changed since the state hash was last taken
static uint64_t g_sk;
static uint64_t g_passes;   // (passes begun: the timing log's count)
// ---------- Clears as the pass's load (nr_exec.c's pend / carry; DM_NR_NOPEND=1 / DM_NR_CARRY_CLEAR=0: off). A whole-target clear before the pass's first
// draw was the pass's load of the target from memory followed by vkCmdClearAttachments, and a clear that no draw followed (the game sets a target, clears it,
// then sets the targets it draws with) was a pass of its own: on a tiler, the target loaded, written back whole, then loaded again by the next pass. Now such a
// clear waits (PD) and the pass that begins on that target clears it as it begins (LOAD_OP_CLEAR, no load); when the targets change first it is carried (CR) to
// the next pass that draws into the same view, and anything else (a copy, a dispatch, a barrier, the submission's end) gets the waiting clears done first ----------
static struct { p_clear_color c[8]; int cn; p_clear_ds ds; int dson; } PD;
typedef struct { p_set_rt rt; int ds; p_clear_color c; p_clear_ds d; } carry_t;
static carry_t CR[9]; static int g_ncr; static uint64_t g_pend_folded, g_carried, g_carry_flushed;
static int pend_on(void) { static int v = -1; if (v < 0) v = !getenv("DM_NR_NOPEND"); return v; }
static int carry_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_CARRY_CLEAR"); v = !(e && !strcmp(e, "0")); } return v; }
static int tex_same(const tex_t *a, const tex_t *b) { if (!a || !b) return a == b; return a->mem == b->mem && a->d.format == b->d.format && a->d.width == b->d.width && a->d.height == b->d.height && a->d.target == b->d.target; }
static int view_same(const view_t *a, int ha, const view_t *b, int hb) { return ha == hb && (!ha || !memcmp(a, b, sizeof *a)); }
static void rt_size(const p_set_rt *rt, uint32_t *w, uint32_t *h) {   // (the pass's size: its smallest target, as gr_vk_pass_begin takes it)
    *w = *h = 0xffffffffu; int n = rt->n < 8 ? rt->n : 8;
    for (int i = 0; i <= n; i++) { const tex_t *t = i < n ? rt->color[i] : rt->depth; const view_t *v = i < n ? &rt->cview[i] : &rt->dview; int hv = i < n ? rt->has_cview[i] : rt->has_dview;
        if (!t) continue; unsigned lv = hv && v->set_levels ? (unsigned)v->base_level : 0;
        uint32_t tw = t->d.width >> lv ? t->d.width >> lv : 1, th = t->d.height >> lv ? t->d.height >> lv : 1; if (tw < *w) *w = tw; if (th < *h) *h = th; }
}
static int clear_whole(void) {   // the scissor covers the whole pass (a clear obeys it)
    if (S.nsc < 1) return 1; uint32_t w, h; rt_size(&P.rt, &w, &h); if (w == 0xffffffffu) return 0;
    return S.sc[0][0] <= 0 && S.sc[0][1] <= 0 && (long)S.sc[0][0] + S.sc[0][2] >= (long)w && (long)S.sc[0][1] + S.sc[0][3] >= (long)h;
}
static int pend_any(void) { return PD.cn || PD.dson; }
static void pend_add(const p_clear_color *cc, const p_clear_ds *cds) {
    if (cc) { int j; for (j = 0; j < PD.cn && PD.c[j].index != cc->index; j++); PD.c[j] = *cc; if (j == PD.cn) PD.cn++; }
    if (cds) { if (!PD.dson) memset(&PD.ds, 0, sizeof PD.ds);   // (a new waiting depth / stencil clear starts with clean masks: stale ones made a stencil-only clear also clear depth to far; Z-A lit nothing past a depth NOT_EQUAL far test, 12-11)
               if (cds->depth_mask) { PD.ds.depth = cds->depth; PD.ds.depth_mask = 1; } if (cds->stencil_mask) { PD.ds.stencil = cds->stencil; PD.ds.stencil_mask = cds->stencil_mask; } PD.dson = 1; }
}
static void carry_flush_(int line);
#define carry_flush() carry_flush_(__LINE__)
static int pass_begin_raw(const p_clear_ds *cds); static int pass_begin(const p_clear_ds *cds); static int rt_same(const p_set_rt *a, const p_set_rt *b);
static void pend_to_carry(void) {   // the targets change with clears waiting and no draw: carried, each target on its own
    if (!pend_any()) return;
    if (!carry_on()) { if (pass_begin(NULL)) pass_end(); return; }   // (DM_NR_CARRY_CLEAR=0: a pass of their own on the old targets, as before)
    for (int i = 0; i < PD.cn; i++) { int k = PD.c[i].index; if (k < 0 || k >= P.rt.n || k >= 8 || !P.rt.color[k]) continue;
        carry_t c; memset(&c, 0, sizeof c); c.rt.n = 1; c.rt.color[0] = P.rt.color[k]; c.rt.cview[0] = P.rt.cview[k]; c.rt.has_cview[0] = P.rt.has_cview[k]; c.c = PD.c[i]; c.c.index = 0;
        int j; for (j = 0; j < g_ncr; j++) if (!CR[j].ds && tex_same(CR[j].rt.color[0], c.rt.color[0]) && view_same(&CR[j].rt.cview[0], CR[j].rt.has_cview[0], &c.rt.cview[0], c.rt.has_cview[0])) break;
        if (j == g_ncr) { if (g_ncr == 9) carry_flush(), j = 0; g_ncr = j + 1; } CR[j] = c; g_carried++; }
    if (PD.dson && P.rt.depth) { carry_t c; memset(&c, 0, sizeof c); c.ds = 1; c.rt.depth = P.rt.depth; c.rt.dview = P.rt.dview; c.rt.has_dview = P.rt.has_dview; c.d = PD.ds;
        int j; for (j = 0; j < g_ncr; j++) if (CR[j].ds && tex_same(CR[j].rt.depth, c.rt.depth) && view_same(&CR[j].rt.dview, CR[j].rt.has_dview, &c.rt.dview, c.rt.has_dview)) break;
        if (j < g_ncr) { if (c.d.depth_mask) { CR[j].d.depth = c.d.depth; CR[j].d.depth_mask = 1; } if (c.d.stencil_mask) { CR[j].d.stencil = c.d.stencil; CR[j].d.stencil_mask = c.d.stencil_mask; } }
        else { if (g_ncr == 9) carry_flush(); CR[g_ncr++] = c; } g_carried++; }
    PD.cn = 0; PD.dson = 0;
}
static void carry_flush_(int line) {   // the carried clears no pass took: each done as a pass of its own on its target (as before)
    { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGPASS") != NULL; if (lg && g_ncr) LOG("[gr] %d carried clears done as passes (gr_exec.c:%d)", g_ncr, line); }
    for (int i = 0; i < g_ncr; i++) { carry_t *c = &CR[i];
        if (gr_vk_pass_begin(&c->rt, c->ds ? NULL : &c->c, c->ds ? 0 : 1, c->ds ? &c->d : NULL)) { g_passes++; gr_vk_pass_end(); } g_carry_flushed++; }
    g_ncr = 0;
}
static int pass_begin(const p_clear_ds *cds);
static void clears_out(void) {   // before work outside passes: the waiting clears done
    if (!P.open && pend_any()) { if (pass_begin(NULL)) pass_end(); }
    if (g_ncr) carry_flush();
}
static int pass_begin(const p_clear_ds *cds) {
    if (P.open) return 1;
    return pass_begin_raw(cds);
}
static int pass_begin_raw(const p_clear_ds *cds) {
    p_clear_color cc[8]; int nc = 0; p_clear_ds dm; const p_clear_ds *d = cds;
    for (int i = 0; i < PD.cn && nc < 8; i++) cc[nc++] = PD.c[i];
    if (PD.dson) { dm = PD.ds; if (cds) { if (cds->depth_mask) { dm.depth = cds->depth; dm.depth_mask = 1; } if (cds->stencil_mask) { dm.stencil = cds->stencil; dm.stencil_mask = cds->stencil_mask; } } d = &dm; }
    if (pend_any()) g_pend_folded++;
    PD.cn = 0; PD.dson = 0;
    if (g_ncr) {   // (clears carried from before: taken by this pass where it draws into the same view, the rest done first)
        int n = P.rt.n < 8 ? P.rt.n : 8;
        for (int j = 0; j < g_ncr; ) { carry_t *c = &CR[j]; int took = 0;
            if (!c->ds) { for (int i = 0; i < n; i++) if (P.rt.color[i] && tex_same(P.rt.color[i], c->rt.color[0]) && view_same(&P.rt.cview[i], P.rt.has_cview[i], &c->rt.cview[0], c->rt.has_cview[0])) {
                    int k; for (k = 0; k < nc && cc[k].index != i; k++); if (k == nc) { cc[nc] = c->c; cc[nc].index = i; nc++; } took = 1; break; } }   // (a clear of this pass's own wins over the carried one)
            else if (P.rt.depth && tex_same(P.rt.depth, c->rt.depth) && view_same(&P.rt.dview, P.rt.has_dview, &c->rt.dview, c->rt.has_dview)) {
                if (d != &dm) { if (d) dm = *d; else memset(&dm, 0, sizeof dm); d = &dm; }
                if (c->d.depth_mask && !dm.depth_mask) { dm.depth = c->d.depth; dm.depth_mask = 1; } if (c->d.stencil_mask && !dm.stencil_mask) { dm.stencil = c->d.stencil; dm.stencil_mask = c->d.stencil_mask; } took = 1; }
            if (took) { CR[j] = CR[--g_ncr]; } else j++; }
        if (g_ncr) carry_flush(); }
    if (!gr_vk_pass_begin(&P.rt, nc ? cc : NULL, nc, d)) return 0;
    g_passes++;
    if (g_lastend.valid && !nc && !d && rt_same(&P.rt, &g_lastend.rt)) { int k; for (k = 0; k < 24 && g_again[k].line && g_again[k].line != g_lastend.line; k++); if (k < 24) { g_again[k].line = g_lastend.line; g_again[k].n++; } }
    g_lastend.valid = 0;
    P.open = 1; P.rt_key = hash(&P.rt, sizeof P.rt, 0xcbf29ce484222325ull); g_pdraws0 = g_draws;
    return 1;
}
// ---------- Shadow maps every other frame (nr_tex.c nr_shadow_half: the automatic scale's first step down, while the GPU is over the frame's budget). A shadow map
// here: a square 2D (or 2D array: the cascades as its layers) depth-only target (16, 24 or 32-bit float, no stencil) of 512 or more, any colour targets of its size. On a skipped frame every clear and draw into it is left out and the lighting samples
// what it held from the frame before; only a map drawn in the frame just before is skipped, so it is never two frames old and a new map (a scene change) is
// drawn at once. Its clears waiting or carried are dropped with it (done later, they would empty the old map) ----------
static int g_rt_skip; static uint64_t g_shadow_skipped, g_shadow_drawn;
static struct { const void *mem; uint64_t drawn, decided; int skip; } g_sm[16];
static int shadow_target(const p_set_rt *rt) {   // (a depth-only format, as shadow maps use: the scene's depth targets carry stencil (D24S8); colour targets only of the map's size)
    const tex_t *d = rt->depth; if (!d || (d->d.target != NVN_TEXTURE_TARGET_2D && d->d.target != NVN_TEXTURE_TARGET_2D_ARRAY) || d->d.width != d->d.height || d->d.width < 512) return 0;
    if (d->d.format != NVN_FORMAT_DEPTH16 && d->d.format != NVN_FORMAT_DEPTH24 && d->d.format != NVN_FORMAT_DEPTH32F) return 0;
    for (int i = 0; i < rt->n && i < 8; i++) if (rt->color[i] && (rt->color[i]->d.width != d->d.width || rt->color[i]->d.height != d->d.height)) return 0;   // (Scarlet sets one beside its map)
    return !(rt->has_dview && rt->dview.set_levels && rt->dview.base_level);   // (its top level)
}
// A reflection cube (Sword / Shield: two 128 x 128 cubes, each face's 8 levels filtered in a pass each, and two small ones, 108 of route 4's 185 target sets a
//   frame; Legends: Arceus a 64 x 64 one, its six faces at once with 46 draws): every colour target the same square 2D array or cube texture of six layers (a
//   multiple), 256 or under, any depth of its size. Skipped with the shadow maps only with DM_GR_PROBE_HALF=1; its key is its texture
// Legends: Arceus off unless DM_GR_PROBE_HALF=1: its cube is not drawn whole each frame, and one held back a frame left sky-coloured (cyan) streaks on rock
//   edges in the fields (S25+, 12-09)
static int probe_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("DM_GR_PROBE_HALF"); m = e && !strcmp(e, "1"); } return m; }
static const void *probe_target(const p_set_rt *rt) {
    const tex_t *t = NULL; if (!probe_mode() || rt->n <= 0) return NULL;
    for (int i = 0; i < rt->n && i < 8; i++) { const tex_t *c = rt->color[i]; if (!c) continue;
        if (t ? c->mem != t->mem : (c->d.target != NVN_TEXTURE_TARGET_2D_ARRAY && c->d.target != NVN_TEXTURE_TARGET_CUBEMAP && c->d.target != NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) ||
            c->d.width != c->d.height || c->d.width > 256 || c->d.depth < 6 || c->d.depth % 6) return NULL;
        t = c; }
    if (!t || (rt->depth && (rt->depth->d.width != t->d.width || rt->depth->d.height != t->d.height))) return NULL;
    return t->mem;
}
int gr_rt_is_shadow(const p_set_rt *rt) { return rt && (shadow_target(rt) || probe_target(rt)); }   // (gr_vk.c: a shadow map's passes take no place in the stores-left-out table, drawn or skipped, so the others keep theirs)
static int shadow_skip(const p_set_rt *rt) {
    extern int nr_shadow_half(void) __attribute__((weak)); extern uint64_t nr_present_count(void) __attribute__((weak));
    if (!nr_shadow_half || !nr_present_count) return 0;
    const void *mem = shadow_target(rt) ? rt->depth->mem : probe_target(rt); if (!mem) return 0;
    int probe = mem != (rt->depth ? rt->depth->mem : NULL);
    uint64_t f = nr_present_count() + 1; int i, old = 0;
    for (i = 0; i < 16 && g_sm[i].mem != mem; i++) if (g_sm[i].decided < g_sm[old].decided) old = i;
    if (i == 16) { i = old; g_sm[i].mem = mem; g_sm[i].drawn = 0; g_sm[i].decided = (uint64_t)-1; }
    if (g_sm[i].decided != f) { g_sm[i].decided = f; g_sm[i].skip = nr_shadow_half() && g_sm[i].drawn && g_sm[i].drawn + 1 == f;   // (drawn 0: never drawn yet)
        if (!g_sm[i].skip) g_sm[i].drawn = f;
        if (g_sm[i].skip) g_shadow_skipped++; else g_shadow_drawn++;
        if (g_sm[i].skip) { static int said[2]; if (!said[probe]++) LOG("[gr] %s drawn every other frame (the GPU over its budget: nr_shadow_half)", probe ? "reflection cubes" : "shadow maps"); } }
    if (g_sm[i].skip) for (int j = 0; j < g_ncr; ) { if (CR[j].ds ? CR[j].rt.depth && CR[j].rt.depth->mem == mem : CR[j].rt.color[0] && CR[j].rt.color[0]->mem == mem) CR[j] = CR[--g_ncr]; else j++; }   // (its carried clears go too)
    return g_sm[i].skip;
}
static uint64_t g_rt_merged, g_noout_skipped;
// No window (the background, or the screen off: android_main.c keeps the game playing with its sound, bg_play): nobody sees its pictures, yet each frame still
//   cost the GPU ~13 ms and gr ~2.6 ms (Shield, S26+ 12-19, hot, 24 fps with the screen off). Once the window has been gone 2 s, draws are left out: the pass work,
//   descriptors and the GPU's. Kept: a transform feedback capture and a draw whose shaders write storage (what the game may read back), copies, clears, compute,
//   counters. Left-out draws still count in g_draws (gr_draws_total: hle_nvn.c's loading detector must not take a hidden frame for a loading screen). The first frame
//   with a window again is drawn whole. DM_GR_HIDDEN=0: drawn as before; DM_GR_HIDDEN_TEST=1 (PC replay): as if hidden from the start
static _Atomic uint64_t g_hid_since;   // (CLOCK_MONOTONIC ns when the window went; 0 while there is one)
static int g_hid_now; static uint64_t g_hid_skipped, g_hid_frames, g_hid_from;
extern int gr_vk_writes_storage(const gr_draw_state *S) __attribute__((weak));
void gr_window_gone(int gone);
void gr_window_gone(int gone) {
    if (!gone) { atomic_store(&g_hid_since, 0); return; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t z = 0; atomic_compare_exchange_strong(&g_hid_since, &z, now ? now : 1);
}
static void hidden_frame(void) {   // (each submission's start: whether this one's draws are left out)
    static int on = -1, test; if (on < 0) { const char *e = getenv("DM_GR_HIDDEN"); on = !(e && !strcmp(e, "0")); e = getenv("DM_GR_HIDDEN_TEST"); test = e && !strcmp(e, "1"); }
    int h = 0;
    if (on && test) h = 1;
    else if (on) { uint64_t s = atomic_load(&g_hid_since);
        if (s) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; h = now - s >= 2000000000ull; } }
    if (h && !g_hid_now) { g_hid_from = g_hid_skipped; g_hid_frames = 0; LOG("[gr] no window for 2 s: draws left out until it comes back (DM_GR_HIDDEN=0: drawn as before)"); }
    if (!h && g_hid_now) LOG("[gr] window back: %llu draws left out over %llu frames while hidden", (unsigned long long)(g_hid_skipped - g_hid_from), (unsigned long long)g_hid_frames);
    g_hid_now = h; if (h) g_hid_frames++;
}
// A pass begun for a draw or clear (tile levers, gr_vk.c): the begin sees that op, so what it chose holds for it, and the op is then counted as the pass's. If the op
//   still breaks the begin's choices (DM_GR_TILE_TEST=2 makes it so: the begin leaves its first op out), the pass ends at once and begins again at its place
static int begin_for(const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds) {
    for (int k = 0; k < 2; k++) {
        if (gr_vk_next_op) gr_vk_next_op(&S, dw, di, cc, cds);
        if (!pass_begin(NULL)) return 0;
        if (!gr_vk_guard || !gr_vk_guard(&S, dw, di, cc, cds)) return 1;
        if (k) { static int once; if (!once++) LOG("[RED] gr: a pass begun again for an op still breaks what it began with (gr_vk_guard): drawn as it is"); return 1; }
        pass_end(); }
    return 1;
}
// The same targets: the same memory, format, size and views, whatever texture objects name them (12-08: Scarlet hands a new object for the same memory on
//   almost every bind, so a byte compare of the set split passes that draw into one target set: its sky / fog / clouds, water, terrain blend, transparents).
//   DM_GR_RT_BYMEM=0: the byte compare as before
static int rt_same(const p_set_rt *a, const p_set_rt *b) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_GR_RT_BYMEM"); on = !(e && !strcmp(e, "0")); }
    if (!on) return !memcmp(a, b, sizeof *a);
    // (12-09, DM_GR_MERGE_N=0: off: a slot past a set's count is an empty one, so the same targets given with a count of 8 and of 1 are the same: Scarlet's tonemap
    //   pass and the UI after it on the 1080p target were two passes, a load and a store of 8 MB between them; the pass's colour count is its last real target either way)
    static int any_n = -1; if (any_n < 0) { const char *e = getenv("DM_GR_MERGE_N"); any_n = !(e && !strcmp(e, "0")); }
    if (a->n != b->n && !any_n) return 0;
    int n = a->n > b->n ? a->n : b->n; if (n > 8) n = 8;
    for (int i = 0; i < n; i++) { int ha = i < a->n, hb = i < b->n; const tex_t *ca = ha ? a->color[i] : NULL, *cb = hb ? b->color[i] : NULL;
        if (!tex_same(ca, cb)) return 0;
        if ((ca || !any_n) && !view_same(&a->cview[i], a->has_cview[i], &b->cview[i], b->has_cview[i])) return 0; }   // (off: as before, the views of empty slots compared too)
    return tex_same(a->depth, b->depth) && view_same(&a->dview, a->has_dview, &b->dview, b->has_dview);
}
static int subset_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GR_SUBSET"); v = e && atoi(e) > 0; if (v) LOG("[gr] DM_GR_SUBSET: a subset of the open pass's targets keeps it open (writes to the others masked)"); } return v; }
static int rt_subset(const p_set_rt *s, const p_set_rt *o, uint16_t *mask) {   // (s's colour targets each in o's same slot, the same depth (both none or the same); at least one)
    if (!s->depth != !o->depth || (s->depth && !(tex_same(s->depth, o->depth) && view_same(&s->dview, s->has_dview, &o->dview, o->has_dview)))) return 0;
    uint16_t m = 0;
    for (int i = 0; i < s->n && i < 8; i++) { if (!s->color[i]) continue;
        if (i >= o->n || !o->color[i] || !tex_same(s->color[i], o->color[i]) || !view_same(&s->cview[i], s->has_cview[i], &o->cview[i], o->has_cview[i])) return 0;
        m |= (uint16_t)(1u << i); }
    *mask = m; return m || s->depth;
}
static void set_rt(const p_set_rt *rt) {   // (the same targets again: the pass stays open, as nr_exec.c's, no store, barrier and load in between)
    if (P.open && P.rt_set && rt_same(rt, &P.rt)) { g_rt_merged++; g_sub.on = 0; return; }   // (DM_GR_SUBSET: the whole set again, every slot written as the game asks)
    if (P.open && P.rt_set && !pend_any() && gr_vk_layer_next && gr_vk_layer_next(rt)) { g_sub.on = 0; P.rt = *rt; g_rt_skip = shadow_skip(rt); return; }   // (DM_GR_LAYERED: another layer of the open layered pass's image)
    { uint16_t m; if (P.open && P.rt_set && subset_on() && !g_rt_skip && rt_subset(rt, &P.rt, &m)) { if (!g_sub.on) g_sub.merged++; g_sub.on = 1; g_sub.mask = m; g_sub.rt = *rt; return; } }
    pass_end();
    if (g_rt_skip) { PD.cn = 0; PD.dson = 0; }   // (a skipped shadow map's waiting clears: dropped)
    if (pend_any() && memcmp(rt, &P.rt, sizeof *rt)) pend_to_carry();
    P.rt = *rt; P.rt_set = 1;
    g_rt_skip = shadow_skip(rt);
}
static void set_rt_views(int n, const void *const *color, const void *depth) {
    p_set_rt nrt; memset(&nrt, 0, sizeof nrt);
#define P_rt nrt
    P_rt.n = n;
    // nn::gfx ColorTargetViewImpl / DepthStencilViewImpl: +8 the NVNtexture (the host's tex_t), +0x10 the NVNtextureView (the host's view_t)
    for (int i = 0; i < n && i < 8; i++) { const uint8_t *v = color[i]; if (!v) continue;
        P_rt.color[i] = *(const tex_t *const *)(v + 8); const view_t *tv = *(const view_t *const *)(v + 0x10); if (tv) { P_rt.cview[i] = *tv; P_rt.has_cview[i] = 1; } }
    if (depth) { const uint8_t *v = depth; P_rt.depth = *(const tex_t *const *)(v + 8); const view_t *tv = *(const view_t *const *)(v + 0x10); if (tv) { P_rt.dview = *tv; P_rt.has_dview = 1; } }
#undef P_rt
    set_rt(&nrt);
}
// GRC_RT: the targets as recorded (gr_cl.h grc_rt: each view's texture and view bytes, read from the view objects when the game set them; read here, on the replay
//   thread, a view object the game had finalized by then held 0xb4000000 at +0x10 and set_rt_views faulted on it: Paldea #37, Adreno 750, 1.1.6)
_Static_assert(sizeof(view_t) == sizeof(((grc_rt *)0)->dview), "grc_rt keeps view_t's bytes");
static void set_rt_rec(const grc_rt *r) {
    p_set_rt nrt; memset(&nrt, 0, sizeof nrt);
    nrt.n = r->n;
    for (int i = 0; i < r->n && i < 8; i++) { nrt.color[i] = r->color[i]; if (r->has_cview[i]) { memcpy(&nrt.cview[i], r->cview[i], sizeof(view_t)); nrt.has_cview[i] = 1; } }
    nrt.depth = r->depth; if (r->has_dview) { memcpy(&nrt.dview, r->dview, sizeof(view_t)); nrt.has_dview = 1; }
    set_rt(&nrt);
}

// ---------- State from nn::gfx objects (layouts: galar-re/ghidra-out/gfl-gfx-api.md, the NVN backend's binds) ----------
static void apply_raster(const uint8_t *rs) {   // +0 NVNpolygonState, +4 NVNmultisampleState, +0x20 units, +0x24 clamp, +0x28 factor, +0x2d flags
    memcpy(&S.poly, rs, sizeof S.poly); memcpy(&S.ms, rs + 4, sizeof S.ms);
    S.po.factor = *(const float *)(rs + 0x28); S.po.units = *(const float *)(rs + 0x20); S.po.clamp = *(const float *)(rs + 0x24);
    uint8_t f = rs[0x2d]; S.depth_clamp = !(f & 2); S.rast_discard = !(f & 4);
}
static void apply_blend(const uint8_t *bs) {    // +0 NVNblendState array (8 bytes each, its own target index), +0x25 count, +8 colour, +0xc channel mask, +0x10 blend colour
    const blend_st *b = *(const blend_st *const *)bs; int n = bs[0x25];
    for (int i = 0; i < n && b; i++) { int t = (int)b[i].target; if (t < 8) S.blend[t] = b[i]; }
    memcpy(&S.chmask, bs + 0xc, sizeof S.chmask); memcpy(&S.color, bs + 8, sizeof S.color); memcpy(S.blend_color, bs + 0x10, 16);
}
static void apply_ds(const uint8_t *ds) {       // +0 NVNdepthStencilState, +8 value mask, +0xc write mask, +0x10 back reference, +0x14 front reference
    memcpy(&S.ds, ds, sizeof S.ds);
    S.st_vmask[0] = S.st_vmask[1] = *(const uint32_t *)(ds + 8); S.st_wmask[0] = S.st_wmask[1] = *(const uint32_t *)(ds + 0xc);
    S.st_ref[1] = *(const uint32_t *)(ds + 0x10); S.st_ref[0] = *(const uint32_t *)(ds + 0x14);
}
static void apply_vertex(const uint8_t *vs) {   // +4 stream count, +8 attribute count, +0x10 the stream states, +0x18 the attribute states
    int ns = *(const int32_t *)(vs + 4), na = *(const int32_t *)(vs + 8); if (ns > 16) ns = 16; if (na > 16) na = 16;
    const void *st = *(void *const *)(vs + 0x10), *at = *(void *const *)(vs + 0x18);
    S.nstream = ns; if (st && ns) memcpy(S.stream, st, 8 * (size_t)ns);
    S.nattr = na; if (at && na) memcpy(S.attr, at, 4 * (size_t)na);
}
static void apply_vps(const uint8_t *v) {       // +0x10 viewport 0 (float x4), +0x20 / +0x28 its depth range (doubles), +0x30 scissor 0 (int x4); +8 count; +0 the rest
    memcpy(S.vp[0], v + 0x10, 16); S.dr[0][0] = (float)*(const double *)(v + 0x20); S.dr[0][1] = (float)*(const double *)(v + 0x28); memcpy(S.sc[0], v + 0x30, 16);
    int n = *(const int32_t *)(v + 8); if (n > 16) n = 16; S.nvp = S.nsc = n < 1 ? 1 : n;
    if (n > 1) { const uint8_t *b = *(const uint8_t *const *)v; int m = n - 1;
        for (int i = 0; i < m; i++) { memcpy(S.vp[1 + i], b + 16 * i, 16); memcpy(S.dr[1 + i], b + 16 * m + 8 * i, 8); memcpy(S.sc[1 + i], b + 24 * m + 16 * i, 16); } }
}

// ---------- Clears and copies outside passes (as nn::gfx's NVN backend did them: galar-re/ghidra-out/nvn-wrappers-dec.c) ----------
// +0x189dba0 clear colour: the view's whole level (its layers, or the range given). Done as a pass of its own on that view whose load clears it; the targets the
//   lists set stay as they were (nn::gfx's clear does not touch them)
static void clear_color(const grc_clear_color *c) {
    if (carry_on() && c->layers <= 0) {   // (the whole view: carried to the next pass that draws into it, as the pass's load)
        const uint8_t *v = c->view; carry_t n; memset(&n, 0, sizeof n); n.rt.n = 1; n.rt.color[0] = *(const tex_t *const *)(v + 8);
        const view_t *tv = *(const view_t *const *)(v + 0x10); if (tv) { n.rt.cview[0] = *tv; n.rt.has_cview[0] = 1; }
        n.c = (p_clear_color){ 0, 0xf, { c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3] } };
        if (n.rt.color[0]) {
            pass_end();   // (the open pass ends first, as before: later draws see the cleared view)
            for (int i = 0; i < PD.cn; ) { int k = PD.c[i].index; if (k >= 0 && k < 8 && tex_same(P.rt.color[k], n.rt.color[0]) && view_same(&P.rt.cview[k], P.rt.has_cview[k], &n.rt.cview[0], n.rt.has_cview[0])) PD.c[i] = PD.c[--PD.cn]; else i++; }   // (an older waiting clear of it: superseded)
            int j; for (j = 0; j < g_ncr; j++) if (!CR[j].ds && tex_same(CR[j].rt.color[0], n.rt.color[0]) && view_same(&CR[j].rt.cview[0], CR[j].rt.has_cview[0], &n.rt.cview[0], n.rt.has_cview[0])) break;
            if (j == g_ncr && g_ncr == 9) { carry_flush(); j = 0; }
            CR[j] = n; if (j == g_ncr) g_ncr++; g_carried++; return; } }
    pass_end(); clears_out();
    p_set_rt keep = P.rt; int keep_set = P.rt_set;
    const void *v = c->view; set_rt_views(1, &v, NULL);
    if (c->layers > 0) { P.rt.cview[0].set_layers = 1; P.rt.cview[0].min_layer = (uint16_t)c->base_layer; P.rt.cview[0].nlayers = (uint16_t)c->layers; P.rt.has_cview[0] = 1; }
    p_clear_color cc = { 0, 0xf, { c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3] } };
    if (gr_vk_pass_begin(&P.rt, &cc, 1, NULL)) { g_passes++; gr_vk_pass_end(); }
    P.rt = keep; P.rt_set = keep_set;
}
// +0x189d600 / +0x189d7e0 buffer <-> image. The region: [0] buffer offset, [1] row length (texels, 0 = the width), [2] image height (rows, 0 = tight), [3..8]
//   x y z w h d, [9] level, [10] [11] first layer and count (z / depth for 2D-array and multisample-array targets, y / height for 1D arrays). Row stride = row length x
//   bytes per element (over the block area for compressed formats), from the game's own format tables
static void copy_buffer_image(const grc_copy *c, int to_buffer) {
    const uint8_t *texobj = to_buffer ? c->src : c->dst, *bufobj = to_buffer ? c->dst : c->src;
    const tex_t *t = *(const tex_t *const *)(texobj + 8); const int32_t *r = c->r0;
    NVNcopyRegion rg = { r[3], r[4], r[5], r[6], r[7], r[8] };
    int tg = t->d.target;
    if (tg == 6 || tg == 4) { rg.zoffset = r[10]; rg.depth = r[11] < 2 ? 1 : r[11]; }
    else if (tg == 3) { rg.yoffset = r[10]; rg.height = r[11] < 2 ? 1 : r[11]; }
    int64_t row = 0, img = 0;
    if (r[1] || r[2]) {
        int fmt = (int)(GR_FN(0x18a26c0, uint32_t (*)(uint32_t))((uint32_t)t->d.format) >> 8);
        int len = r[1] ? r[1] : r[6], bpe = (int)GR_FN(0x189c440, uint32_t (*)(int))(fmt);
        row = (int64_t)len * bpe;
        if (GR_FN(0x189c430, uint32_t (*)(int))(fmt) & 1) { int bw = (int)GR_FN(0x189c3d0, uint32_t (*)(int))(fmt), bh = (int)GR_FN(0x189c400, uint32_t (*)(int))(fmt); row = bw * bh ? row / (bw * bh) : 0; }
    }
    if (r[2]) img = (int64_t)r[2] * row;
    uint64_t addr = NVNCALL_GOT(0x2614668, nvnBufferGetAddress, uint64_t (*)(void *))(*(void *const *)(bufobj + 8)) + (uint64_t)(int64_t)r[0];   // (nvnBufferGetAddress: a host query)
    p_copy_b2t o; memset(&o, 0, sizeof o); o.src = addr; o.tex = t; o.has_view = 1; o.view.set_levels = 1; o.view.base_level = (uint8_t)r[9]; o.view.nlevels = 1; o.r = rg;
    p_copy_stride rs = { row, 0 }, is = { img, 1 };
    gr_vk_copy_b2t(&o, &rs, &is, to_buffer);
}
// A TextureCopyRegion ([0..5] x y z w h d, [6] level, [7] [8] first layer and count) as NVN's region for a texture of this target (layers go in z / depth for
//   2D-array and multisample-array targets, in y / height for 1D arrays), and its level as a view
static NVNcopyRegion tex_region(const int32_t *r, int tg, view_t *v) {
    NVNcopyRegion rg = { r[0], r[1], r[2], r[3], r[4], r[5] };
    if (tg == 6 || tg == 4) { rg.zoffset = r[7]; rg.depth = r[8] < 2 ? 1 : r[8]; }
    else if (tg == 3) { rg.yoffset = r[7]; rg.height = r[8] < 2 ? 1 : r[8]; }
    memset(v, 0, sizeof *v); v->set_levels = 1; v->base_level = (uint8_t)r[6]; v->nlevels = 1;
    return rg;
}
// +0x189d470 copy image: (dst texture, dst subresource {u16 level; u32 layer at +4}, dst x y z, src texture, src region). The destination's extent is the source's
static void copy_image(const grc_copy *c) {
    const tex_t *dt = *(const tex_t *const *)((const uint8_t *)c->dst + 8), *st = *(const tex_t *const *)((const uint8_t *)c->src + 8); if (!dt || !st) return;
    p_copy_t2t o; memset(&o, 0, sizeof o); o.src = st; o.dst = dt;
    o.sr = tex_region(c->r1, st->d.target, &o.sv); o.has_sv = 1;
    const uint8_t *sub = (const uint8_t *)c->r0; uint16_t lvl; int32_t layer; memcpy(&lvl, sub, 2); memcpy(&layer, sub + 4, 4);
    int tg = dt->d.target;
    o.dr = (NVNcopyRegion){ c->x, tg == 3 ? layer : c->y, (tg | 2) == 6 ? layer : c->z, o.sr.width, o.sr.height, o.sr.depth };
    o.dv.set_levels = 1; o.dv.base_level = (uint8_t)lvl; o.dv.nlevels = 1; o.has_dv = 1;
    gr_vk_copy_t2t(&o);
}
// +0x189d9c0 blit: both regions whole, a linear filter when flags bit0 (NVN's copy flag 1)
static void blit(const grc_copy *c) {
    const tex_t *dt = *(const tex_t *const *)((const uint8_t *)c->dst + 8), *st = *(const tex_t *const *)((const uint8_t *)c->src + 8); if (!dt || !st) return;
    p_copy_t2t o; memset(&o, 0, sizeof o); o.src = st; o.dst = dt;
    o.dr = tex_region(c->r0, dt->d.target, &o.dv); o.sr = tex_region(c->r1, st->d.target, &o.sv); o.has_dv = o.has_sv = 1; o.flags = (int32_t)(c->flags & 1);
    gr_vk_copy_t2t(&o);
}
// +0x189ded0 resolve: a multisample colour view into a texture, whole (the NVN backend's Downsample: the copy carries DM_COPY_RESOLVE)
static void resolve(const grc_copy *c) {
    const uint8_t *dst = c->dst, *sv = c->src;
    p_copy_t2t o; memset(&o, 0, sizeof o);
    o.src = *(const tex_t *const *)(sv + 8); o.dst = *(const tex_t *const *)(dst + 8);
    const view_t *v = *(const view_t *const *)(sv + 0x10); if (v) { o.sv = *v; o.has_sv = 1; }
    if (!o.src || !o.dst) return;
    o.sr = (NVNcopyRegion){ 0, 0, 0, (int)o.src->d.width, (int)o.src->d.height, 1 }; o.dr = (NVNcopyRegion){ 0, 0, 0, (int)o.dst->d.width, (int)o.dst->d.height, 1 };
    o.flags = DM_COPY_RESOLVE;
    gr_vk_copy_t2t(&o);
}

// ---------- The walk ----------
typedef struct cache_ent { const gr_list *l; uint64_t serial, rt_key, state_key; gr_vk_cb *cb; struct cache_ent *next; uint64_t last; } cache_ent;
enum { CH = 4096 };
static cache_ent *g_cache[CH];
// Kept secondaries go when unused for a while, and the oldest when there are too many: each holds the driver's own memory (on Adreno four mappings, 16 to
//   128 KB: S25+ 11-30, about 6.8k kept in a field load took the process to its mapping limit). Lists called once (a load's) or under many states piled up
static uint64_t g_sub_no; static int g_ncache;
static int g_built_sub; enum { SUB_BUDGET = 1024, SPLIT_AT = 1200 };   // (new kept secondaries in this submission)
enum { CACHE_AGE = 240, CACHE_MAX = 1536 };
static void cache_evict(void) {
    uint64_t age = CACHE_AGE;
    for (;;) {
        for (int i = 0; i < CH; i++) { cache_ent **pp = &g_cache[i];
            while (*pp) { cache_ent *d = *pp; if (g_sub_no - d->last > age) { *pp = d->next; gr_vk_secondary_free(d->cb); free(d); g_ncache--; } else pp = &d->next; } }
        if (g_ncache <= CACHE_MAX || !age) break;
        age /= 2;   // (still too many: younger ones go too, down to all not used in this submission: a load's submissions each used thousands, S25+ 11-30)
    }
}
static uint64_t g_hits, g_misses, g_draws, g_inline_calls, g_cache_drops;
static int cacheable(const gr_list *l);
static void walk(const gr_list *l, int depth, gr_vk_cb *into, int state_only);

// A submission that has made too many secondaries is sent in parts: each holds a command buffer of the driver's (Adreno: four mappings, ~240 KB), none can go
//   before the GPU has run them, and a load's submission (thousands of short passes, one 7 s frame) made enough to run the process out of mappings (S25+ 11-30).
//   The part so far is submitted and waited for, its one-frame secondaries go, and the walk goes on in a new one (the pass begun again on the same targets, loaded)
static uint64_t g_splits;
void gr_vk_drain(void) __attribute__((weak));
static void split_check(void) {
    if (g_ntransient + g_built_sub < SPLIT_AT || !gr_vk_drain) return;
    pass_end(); clears_out(); gr_vk_frame_end();
    for (int i = 0; i < g_ntransient; i++) gr_vk_secondary_free(g_transient[i]);
    g_ntransient = 0; g_built_sub = 0;
    gr_vk_drain(); gr_vk_frame_begin(); g_splits++;
    if (g_ncache > CACHE_MAX) cache_evict();
    if (g_splits == 1 || !(g_splits & 63)) LOG("[gr] a submission sent in parts (%llu parts so far): too many secondaries in one", (unsigned long long)g_splits);
}
static int carried_into(const p_set_rt *rt) {   // (a clear carried for one of these targets' images)
    for (int j = 0; j < g_ncr; j++) { const tex_t *c = CR[j].ds ? CR[j].rt.depth : CR[j].rt.color[0]; for (int i = 0; c && i < rt->n && i < 8; i++) if (rt->color[i] && rt->color[i]->mem == c->mem) return 1; }
    return 0;
}
static void draw_in(gr_vk_cb *into, const p_draw *dw, const p_draw_idx *di) {
    if (P.rt_set && P.rt.depth) g_sdraws++;   // (left-out ones too: the loading detector's count)
    if (g_rt_skip && !into) return;   // (a shadow map skipped this frame: shadow_skip)
    if (S.rast_discard) {   // a transform feedback capture: on the primary, in an empty pass of its own (the open pass ends); without capturing, nothing to do
        if (!S.tf_on) return;
        if (into) { static int once; if (!once++) LOG("[RED] DM_GR=2: a transform feedback capture inside a kept secondary: left out"); return; }
        pass_end(); if (gr_vk_tf_draw) gr_vk_tf_draw(&S, &B, dw); g_draws++; return; }
    if (into) { gr_vk_draw(into, &S, &B, dw, di); g_draws++; return; }
    // A draw that writes nothing is left out (12-08): no colour channel on a bound target, no depth or stencil write, no shader stage that writes storage (its
    //   reflection). Scarlet's occlusion-test boxes (503 of ~1340 draws a field frame) are such draws; their counters read visible here (OP_REPORT_COUNTER),
    //   so drawing them only cost the GPU and the recording thread. DM_GR_SKIP_NOOUT=0: drawn as before
    { extern int gr_vk_writes_storage(const gr_draw_state *S) __attribute__((weak));
      static int on = -1; if (on < 0) { const char *e = getenv("DM_GR_SKIP_NOOUT"); on = !(e && !strcmp(e, "0")); }
      if (on && P.rt_set) { int w = 0;
        for (int i = 0; i < P.rt.n && i < 8 && !w; i++) if (P.rt.color[i] && ((S.chmask.mask >> (4 * i)) & 0xf)) w = 1;
        if (!w && P.rt.depth && S.ds.dt && S.ds.dw) w = 1;
        if (!w && P.rt.depth && S.ds.st && (S.st_wmask[0] || S.st_wmask[1])) w = 1;
        if (!w && (S.tf_on || !gr_vk_writes_storage || gr_vk_writes_storage(&S))) w = 1;   // (a shader stage that writes storage, by its reflection: bindings stay
                                                                                           //   bound from earlier draws, so what is bound says nothing)
        if (!w) { g_noout_skipped++; return; } } }
    if (g_hid_now && !S.tf_on && gr_vk_writes_storage && !gr_vk_writes_storage(&S)) { g_hid_skipped++; g_draws++; return; }   // (no window: hidden_frame)
    int mm = !P.open && P.rt_set && !pend_any() && !carried_into(&P.rt) && gr_vk_memo && gr_vk_memo_drawn; if (mm && gr_vk_memo(&P.rt, &S, &B, dw, di)) { g_draws++; return; }   // (the draw memo, gr_vk.c: its target holds what it would write)
    if (gr_vk_sgsr && gr_vk_sgsr(&P.rt, &S, &B, 1)) { pass_end(); gr_vk_sgsr(&P.rt, &S, &B, 0); }   // (DM_NR_SGSR: the scaled images this draw samples upscaled first, outside the pass)
    if (P.open && gr_vk_hazard && gr_vk_hazard(&S, &B)) pass_end();
    if (gr_vk_narrow_check && gr_vk_narrow_check(&S, &B)) { pass_end(); gr_vk_want_full(); }   // (narrow barriers: its vertex side reads what a pass just drew)
    int nb = gr_vk_bounce_prepare ? gr_vk_bounce_prepare(&S, &B, 1) : 0; if (nb) { pass_end(); gr_vk_bounce_prepare(&S, &B, 0); }   // (misaligned writable storage: copied to aligned slots outside the pass first, nr_exec.c)   // (the draw samples a target of the open pass: it ends first and the next one loads what it stored, as nr_exec.c)
    if (P.open && gr_vk_guard && gr_vk_guard(&S, dw, di, NULL, NULL)) pass_end();   // (tile levers: the draw breaks what the pass began with: it begins again, gr_vk.c)
    if (!P.sec) split_check();
    if (!P.open && !begin_for(dw, di, NULL, NULL)) { if (mm) gr_vk_memo_drawn(0); return; }
    if (!P.sec && !(P.sec = gr_vk_secondary_begin())) { if (mm) gr_vk_memo_drawn(0); return; }
    if (mm) gr_vk_memo_drawn(gr_vk_draw(P.sec, &S, &B, dw, di));
    else if (g_sub.on) { uint32_t keep = S.chmask.mask; for (int i = 0; i < 8; i++) if (!(g_sub.mask >> i & 1)) S.chmask.mask &= ~(0xfu << (4 * i));   // (DM_GR_SUBSET: the slots the game did not set)
        gr_vk_draw(P.sec, &S, &B, dw, di); S.chmask.mask = keep; g_sub.draws++; }
    else gr_vk_draw(P.sec, &S, &B, dw, di);
    g_draws++; P.sec_draws++;
    if (nb && gr_vk_bounce_finish) { pass_end(); gr_vk_bounce_finish(); }   // (and copied back after the draw)
}
// A nested list run from a kept secondary when (list, serial, targets, entry state) match one; else recorded into a new one (kept unless it read the game's memory).
//   key: the list (a gr_list, or an NVN command list's handle); walker: how to walk it
typedef void (*walker_fn)(const void *key, int depth, gr_vk_cb *into, int state_only);
static void walk(const gr_list *l, int depth, gr_vk_cb *into, int state_only);
static void walk_gr_w(const void *key, int depth, gr_vk_cb *into, int state_only) { walk(key, depth, into, state_only); }
static void cached_call(const void *key, uint64_t serial, int depth, walker_fn w) {
    if (gr_vk_memo_touch) gr_vk_memo_touch();
    if (!P.sec) split_check();
    // (the pass is begun below only for a kept secondary: a list walked in begins it at its first draw (draw_in), so a nested list of state alone begins none.
    //   S25+ 11-30: Adreno's vkCmdBeginRendering maps a large block each time, 11 % of the render thread)
    // a list whose secondary was one-frame before is walked into the pass's own secondary: one more one-frame command buffer per call each frame was what
    //   a load made thousands of (Adreno: four mappings and ~240 KB each; S25+ 11-30 the driver's own allocations failed)
    gr_list *gl = w == walk_gr_w ? (gr_list *)key : NULL;
    // and past a budget of new secondaries in one submission, nested lists are walked into the pass's own too: a load's submission (one 5 s frame) made tens of
    //   thousands, each a command buffer of the driver's, none freed before the submission ends (S25+ 11-30: the process's mappings ran out inside it)
    // and while the pass already has its own secondary open (direct draws before this call): a kept one run here would end it, and the next direct draw would
    //   begin another, a command buffer for about every draw where the two alternate (S25+ 11-30: 7.4k alive, one draw each, in a load frame)
    // and a recording seen for the first time: most of the game's lists are recorded anew every frame, and a secondary made for each was ~0.5 ms of Adreno's
    //   (S25+ 11-30 field: 929 made a submission, 418 ms); one is kept only for a recording called again (static meshes, lists kept across frames)
    //   ... and more: a list is called under a new state each time (the per-object constants rotate through buffers every frame), so the whole key, recording,
    //   targets and state, has to have been seen before (a table of recent key hashes): 827 made a submission even so, ~380 ms
    int first = gl && gl->seen_serial != serial; if (gl) gl->seen_serial = serial;
    // (by default every nested list is walked in, none kept: on the S25+ field the kept secondaries cost more than they saved, 42 ms a submission against 28
    //   walked in (11-30). DM_GR_CACHE=1 keeps them as above, for a GPU where making secondaries is cheap)
    static int nocache = -1; if (nocache < 0) { const char *e = getenv("DM_GR_CACHE"); nocache = !(e && *e == '1'); }
    int inl = nocache || (gl && gl->vol_hint) || g_built_sub >= SUB_BUDGET || (P.sec && P.sec_draws) || first;
    // (the entry state's hash, ~17 KB of bindings, only for a call that may run a kept secondary: most are walked in and never need it)
    uint64_t sk = 0;
    if (!inl) { if (g_dirty) { g_sk = hash(&S, sizeof S, hash(&B, sizeof B, 0xcbf29ce484222325ull)); g_dirty = 0; } sk = g_sk; }
    if (!inl) { static uint64_t seen[1 << 14];
        uint64_t fk = hash(&sk, 8, hash(&P.rt_key, 8, hash(&serial, 8, (uint64_t)(uintptr_t)key * 0x9e3779b97f4a7c15ull))) | 1;
        uint64_t *slot = &seen[fk >> 50]; if (*slot != fk) { *slot = fk; inl = 1; } }
    if (inl) { g_inline_calls++; w(key, depth + 1, NULL, 0); return; }   // (direct: a cacheable list holds only state, binds and draws, so it walks as the caller would)
    if (!P.open && !pass_begin(NULL)) return;
    uint32_t hb = (uint32_t)(((uintptr_t)key >> 4) * 0x9e3779b97f4a7c15ull >> 52) & (CH - 1);
    cache_ent *e = g_cache[hb];
    while (e && !(e->l == key && e->serial == serial && e->rt_key == P.rt_key && e->state_key == sk)) e = e->next;
    sec_flush();
    if (e) { g_hits++; e->last = g_sub_no; gr_vk_execute(e->cb); w(key, depth + 1, NULL, 1); return; }
    g_misses++; g_built_sub++;
    gr_vk_cb *cb = gr_vk_secondary_begin(); if (!cb) return;
    w(key, depth + 1, cb, 0);
    gr_vk_secondary_end(cb); gr_vk_execute(cb);
    if (gr_vk_cb_volatile && gr_vk_cb_volatile(cb)) { if (gl) gl->vol_hint = 1; if (g_ntransient < 4096) g_transient[g_ntransient++] = cb; else gr_vk_secondary_free(cb); return; }   // (it read the game's memory: this frame only)
    // (stale entries for this list, from an older recording, go now; their secondaries are freed once the GPU is done with them: gr_vk_secondary_free)
    cache_ent **pp = &g_cache[hb];
    while (*pp) { if ((*pp)->l == key && (*pp)->serial != serial) { cache_ent *d = *pp; *pp = d->next; gr_vk_secondary_free(d->cb); free(d); g_ncache--; } else pp = &(*pp)->next; }
    e = malloc(sizeof *e); if (!e) return;
    *e = (cache_ent){ key, serial, P.rt_key, sk, cb, g_cache[hb], g_sub_no }; g_cache[hb] = e; g_ncache++;
}
static void call(const gr_list *n, int depth, gr_vk_cb *into, int state_only) {
    if (!n || depth >= 8) return;
    if (state_only || into || !cacheable(n)) { g_inline_calls++; walk(n, depth + 1, into, state_only); return; }
    cached_call(n, n->serial, depth, walk_gr_w);
}
// A list that only sets state, binds and draws (and calls lists that do the same) can be a secondary of its own (worked out once per recording, kept on the list)
static int cacheable_walk(const gr_list *l);
static int nvn_list_cacheable(const uint8_t *p, int depth);
static int nvn_op_cacheable(uint32_t op);
static int cacheable(const gr_list *l) {
    if (l->cacheable < 0) ((gr_list *)l)->cacheable = (int8_t)cacheable_walk(l);
    return l->cacheable;
}
static int cacheable_walk(const gr_list *l) {
    const uint8_t *p = l->first;
    for (int guard = 0; guard < 1 << 20; guard++) {
        const grc_hdr *h = (const grc_hdr *)p;
        switch (h->op) {
        case GRC_END: return 1;
        case GRC_NEXT: { const uint8_t *nx; memcpy(&nx, h + 1, 8); p = nx; continue; }
        case GRC_RT: case GRC_CLEAR_COLOR: case GRC_CLEAR_DS: case GRC_COPY_BUFFER: case GRC_COPY_IMAGE: case GRC_BUFFER_TO_IMAGE: case GRC_IMAGE_TO_BUFFER:
        case GRC_BLIT: case GRC_RESOLVE: case GRC_DISPATCH: case GRC_TIMESTAMP: case GRC_CLEAR_BOUND: case GRC_CLEAR_BOUND_DS: return 0;
        case GRC_FLUSH: case GRC_INVALIDATE: if (barrier_bits(h->op, ((const grc_bits *)(h + 1))->bits)) return 0; break;   // (a barrier ends the pass: not inside a secondary)
        case GRC_CALL: { const grc_call *c = (const void *)(h + 1); if (c->list && !cacheable(c->list)) return 0; break; }
        case GRC_NVN: { op_hdr oh; memcpy(&oh, h + 1, sizeof oh);
            if (oh.op == OP_CALL) { uint64_t n; memcpy(&n, (const uint8_t *)(h + 1) + sizeof oh, 8); if (n && !nvn_list_cacheable((const uint8_t *)(uintptr_t)n, 0)) return 0; }
            else if (!nvn_op_cacheable(oh.op)) return 0;
            break; }
        default: break;
        }
        p += h->size;
    }
    return 0;
}
static void outside_at(int line) { pass_end_at(line); clears_out(); }
// A barrier with a pass open (DM_GR_BARKEEP=0: ends it, as before): the pass stays open where nothing in it needs the barrier (gr_vk_barrier_keeps: no draw of it
//   wrote storage; a later draw that samples the pass's own targets ends it anyway, gr_vk_hazard), and the barrier is done at its end. On the 12-06 test this changed
//   nothing because set_rt compared the target objects' bytes; with the compare by memory (DM_GR_RT_BYMEM) the same targets after a barrier stay one pass
static uint64_t g_bar_kept;
static int hoist(void) { return P.open && gr_vk_hoist_ok && gr_vk_hoist_ok(&S, &B, g_ncr || pend_any()); }   // (a dispatch with the pass open: recorded before it where nothing changes, gr_vk.c DM_GR_HOIST)
static int bar_keep(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_GR_BARKEEP"); on = !(e && !strcmp(e, "0")); }
    if (!on || !gr_vk_barrier_keeps || !gr_vk_barrier_keeps()) return 0;
    g_bar_kept++; return 1;
}
#define outside() outside_at(__LINE__)

// ---------- NVN records inside gr lists (GRC_NVN: what SiGfx recorded through the host NVN, until it is rewritten), and NVN command lists they call ----------
// The same state as the nn::gfx commands set, from the host's own record format (dm/gfx/nvn/nvn_obj.h, written by hle_nvn.c)
static p_copy_stride g_row_stride, g_img_stride = { 0, 1 };
static void walk_nvn(const uint8_t *p, int depth, gr_vk_cb *into, int state_only);
static void walk_nvn_w(const void *key, int depth, gr_vk_cb *into, int state_only) { walk_nvn(key, depth, into, state_only); }
static int nvn_op_cacheable(uint32_t op) {   // (an NVN record a cached secondary may hold: state, binds, draws)
    switch (op) {
    case OP_BEGIN: case OP_END: case OP_VIEWPORTS: case OP_SCISSOR: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR: case OP_BIND_VSTREAM:
    case OP_BIND_VBUF: case OP_BIND_UBO: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG: case OP_STENCIL: case OP_POLY_OFFSET: case OP_DRAW: case OP_DRAW_IDX:
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_BLEND_COLOR: case OP_DEPTH_CLAMP: case OP_RAST_DISCARD: case OP_COPY_STRIDE: case OP_ALPHA_REF: return 1;
    default: return 0;
    }
}
static int nvn_op_state(uint32_t op) { return op != OP_DRAW && op != OP_DRAW_IDX && op != OP_DISPATCH && nvn_op_cacheable(op) && op != OP_BEGIN && op != OP_END; }
static void handles_in(uint64_t *dst, int max, const p_bind_handles *b) {
    for (int i = 0; i < b->n && b->first + i < max; i++) {
        uint64_t v = b->h[i];
        if (b->defer && b->src) memcpy(&v, (const void *)(uintptr_t)(b->src + 8 * (uint64_t)i), 8);   // (BindTexturesDeferred: the handles are read where the game keeps them, now)
        dst[b->first + i] = v;
    }
}
// a clear of the targets set (NVN's ClearColor / ClearDepthStencil: an NVN record, or GRC_CLEAR_BOUND / _DS): inside the pass of those targets, begun now if it is not open
_Static_assert(sizeof(grc_clear_bound) == sizeof(p_clear_color) && sizeof(grc_clear_bound_ds) == sizeof(p_clear_ds), "gr clears: NVN's layouts");
_Static_assert(sizeof(grc_program) == sizeof(p_bind_program) && sizeof(grc_tf_bind) == sizeof(p_tf_bind) && sizeof(grc_tf_state) == sizeof(p_tf_state) &&
    sizeof(grc_rast_discard) == sizeof(p_rast_discard) && sizeof(grc_vertex_attribs) == sizeof(p_bind_vattr) && sizeof(grc_vertex_streams) == sizeof(p_bind_vstream) &&
    sizeof(grc_viewports_xywh) == sizeof(p_viewports) && sizeof(grc_scissor) == sizeof(p_scissor) && sizeof(grc_depth_range) == sizeof(p_depth_range),
    "gr state: NVN's layouts");
static void clear_bound(const p_clear_color *cc, const p_clear_ds *cds) {
    if (g_sub.on && P.open) pass_end();   // (DM_GR_SUBSET: a clear clears by slot: on the game's own set, in a pass of its own)
    if (g_rt_skip) return;   // (a shadow map skipped this frame: its old content kept)
    if (P.open && gr_vk_guard && gr_vk_guard(&S, NULL, NULL, cc, cds)) pass_end();   // (tile levers, as for a draw)
    if (!P.open && pend_on() && clear_whole() && (!cc || (cc->mask & 0xf) == 0xf) && (!cds || !cds->stencil_mask || (cds->stencil_mask & 0xff) == 0xff)) { pend_add(cc, cds); return; }   // (waits: the pass's load)
    if (cds && P.open && gr_vk_ds_sampled && gr_vk_ds_sampled()) pass_end();   // (the pass samples its depth / stencil: a clear of them ends it first, gr_vk_hazard)
    if (!P.open && !begin_for(NULL, NULL, cc, cds)) return;
    if (!P.sec && !(P.sec = gr_vk_secondary_begin())) return;
    gr_vk_clear(P.sec, &S, cc, cds);
}
static long gr_stopat(void) { static long v = -2; if (v == -2) { const char *e = getenv("DM_GR_STOPAT"); v = e ? atol(e) : -1; } return v; }   // (diagnosis: after that many draws nothing more is done, state only: the images as they were then)
static void nvn_op(const op_hdr *h, const void *a, int depth, gr_vk_cb *into, int state_only) {
    if (gr_stopat() >= 0 && (long)g_draws >= gr_stopat()) state_only = 1;
    if (nvn_op_state(h->op)) g_dirty = 1;
    switch (h->op) {
    case OP_BEGIN: case OP_END: case OP_JUMP: break;
    case OP_CALL: { uint64_t n; memcpy(&n, a, 8); if (!n || depth >= 8) break;
        // (an NVN list kept as a secondary too, with DM_GR_NVN_CACHE: NVN lists carry no recording serial, so only where the caller knows they do not change, as in a
        //   golden recording's one frame; the live game's NVN lists are SiGfx's, recorded every frame)
        static int nc = -1; if (nc < 0) nc = getenv("DM_GR_NVN_CACHE") != NULL;
        if (nc && !state_only && !into && nvn_list_cacheable((const uint8_t *)(uintptr_t)n, 0)) cached_call((const void *)(uintptr_t)n, 0, depth, walk_nvn_w);
        else { g_inline_calls++; walk_nvn((const uint8_t *)(uintptr_t)n, depth + 1, into, state_only); }
        break; }
    case OP_SET_RT: if (!state_only && !into) { p_set_rt nrt; memcpy(&nrt, a, sizeof nrt); set_rt(&nrt); } break;
    case OP_VIEWPORTS: { const p_viewports *v = a; for (int i = 0; i < v->n && v->first + i < 16; i++) memcpy(S.vp[v->first + i], v->v[i], 16);
        if (v->first + v->n > S.nvp) S.nvp = v->first + v->n; break; }
    case OP_SCISSOR: { const p_scissor *s = a; S.sc[0][0] = s->x; S.sc[0][1] = s->y; S.sc[0][2] = s->w; S.sc[0][3] = s->h; if (S.nsc < 1) S.nsc = 1; break; }
    case OP_DEPTH_RANGE: { const p_depth_range *d = a; S.dr[0][0] = d->n; S.dr[0][1] = d->f; break; }
    case OP_BIND_PROGRAM: { const p_bind_program *b = a; for (int st = 0; st < 6; st++) if (b->stages >> st & 1) S.bst[st] = b->prog; break; }
    case OP_BIND_STATE: { const p_bind_state *b = a;
        switch (b->kind) { case 0: { blend_st bs; memcpy(&bs, b->bytes, sizeof bs); if (bs.target < 8) S.blend[bs.target] = bs; break; }
            case 1: memcpy(&S.color, b->bytes, sizeof S.color); break; case 2: memcpy(&S.chmask, b->bytes, sizeof S.chmask); break;
            case 3: memcpy(&S.ms, b->bytes, sizeof S.ms); break; case 4: memcpy(&S.poly, b->bytes, sizeof S.poly); break; case 5: memcpy(&S.ds, b->bytes, sizeof S.ds); break; }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *v = a; for (int i = 0; i < v->n && v->first + i < 16; i++) S.attr[v->first + i] = v->st[i]; S.nattr = v->first + v->n; break; }
    case OP_BIND_VSTREAM: { const p_bind_vstream *v = a; for (int i = 0; i < v->n && v->first + i < 16; i++) S.stream[v->first + i] = v->st[i]; S.nstream = v->first + v->n; break; }
    case OP_BIND_VBUF: { const p_bind_vbuf *v = a; for (int i = 0; i < v->n && v->first + i < 16; i++) { B.vbuf[v->first + i] = v->r[i].address; B.vbuf_size[v->first + i] = v->r[i].size; } break; }
    case OP_BIND_UBO: case OP_BIND_SSBO: { const p_bind_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16) {
        if (h->op == OP_BIND_UBO) B.ubo[b->stage][b->index] = (gr_buf){ b->addr, b->size }; else B.ssbo[b->stage][b->index] = (gr_buf){ b->addr, b->size }; } break; }
    case OP_BIND_TEX: { const p_bind_handles *b = a; if (b->stage >= 0 && b->stage < 6) handles_in(B.tex[b->stage], GR_NTEX, b); break; }
    case OP_BIND_SAMP: { const p_bind_handles *b = a; if (b->stage >= 0 && b->stage < 6) handles_in(B.samp[b->stage], 128, b); break; }
    case OP_BIND_IMG: { const p_bind_handles *b = a; if (b->stage >= 0 && b->stage < 6) handles_in(B.img[b->stage], 32, b); break; }
    case OP_STENCIL: { const p_stencil *s = a; for (int f = 0; f < 2; f++) { if (!(s->face >> f & 1)) continue;   // (face: 1 front, 2 back, 3 both)
        if (s->which == 0) S.st_vmask[f] = (uint32_t)s->value_mask; else if (s->which == 1) S.st_wmask[f] = (uint32_t)s->mask; else S.st_ref[f] = (uint32_t)s->ref; } break; }
    case OP_POLY_OFFSET: S.po = *(const p_poly_offset *)a; break;
    case OP_BLEND_COLOR: memcpy(S.blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_DEPTH_CLAMP: S.depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_ALPHA_REF: S.alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_RAST_DISCARD: S.rast_discard = ((const p_rast_discard *)a)->on; break;
    case OP_TF_BIND: { const p_tf_bind *b = a; if (b->index >= 0 && b->index < 4) S.tf[b->index] = *b; break; }
    case OP_TF_STATE: { const p_tf_state *b = a;   // begin writes from each buffer's start; pause / resume keep the positions (as nr_exec.c: the game's control buffer is not used)
        if (b->what == 0) { S.tf_on = 1; memset(S.tf_off, 0, sizeof S.tf_off); } else S.tf_on = b->what == 3; break; }
    case OP_SET_TEX_POOL: B.tex_pool = ((const p_set_pool *)a)->pool; break;
    case OP_SET_SAMP_POOL: B.samp_pool = ((const p_set_pool *)a)->pool; break;
    case OP_COPY_STRIDE: { const p_copy_stride *c = a; if (c->image) g_img_stride = *c; else g_row_stride = *c; break; }
    case OP_DRAW: if (!state_only) draw_in(into, a, NULL); break;
    case OP_DRAW_IDX: if (!state_only) draw_in(into, NULL, a); break;
    case OP_DISPATCH: if (!state_only && !into) { if (!hoist()) outside(); gr_vk_dispatch(&S, &B, a); } break;
    case OP_CLEAR_COLOR: case OP_CLEAR_DS: if (!state_only && !into) clear_bound(h->op == OP_CLEAR_COLOR ? a : NULL, h->op == OP_CLEAR_DS ? a : NULL); break;
    case OP_RESET_COUNTER: break;   // (nothing to do, as nr_exec.c: counts read as visible; ending the pass for it split Scarlet's depth prepass by draw)
    case OP_REPORT_COUNTER: if (!state_only && !into) { if (gr_vk_report_counter) gr_vk_report_counter(a); else { outside(); gr_vk_nvn_op(h, a); } } break;   // (inside the open pass, as nr_exec.c: Scarlet reports a counter between every depth-prepass draw, and ending the pass for each split one pass into 503)
    case OP_BARRIER: if (!state_only && !into) { uint32_t bits = (uint32_t)*(const int32_t *)a; if (bits) { if (P.open) { if (!bar_keep()) pass_end(); } else { clears_out(); gr_vk_barrier(bits); } } } break;
    case OP_COPY_B2B: if (!state_only && !into) { uint64_t s, d, n; memcpy(&s, a, 8); memcpy(&d, (const uint8_t *)a + 8, 8); memcpy(&n, (const uint8_t *)a + 16, 8);
        if (P.open && !g_ncr && !pend_any() && gr_vk_copy_fwd && gr_vk_copy_fwd(d, s, n)) break;   // (DM_GR_CBFWD: taken inside the pass, made at its end, gr_vk.c)
        outside(); gr_vk_copy_buffer(d, s, n); } break;
    case OP_UPDATE_UB: if (!state_only && !into) { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, (const uint8_t *)a + 8, 8); outside(); gr_vk_update_buffer(d, n, (const uint8_t *)a + 16); } break;
    case OP_COPY_B2T: case OP_COPY_T2B: if (!state_only && !into) { outside(); gr_vk_copy_b2t(a, &g_row_stride, &g_img_stride, h->op == OP_COPY_T2B); } break;
    case OP_COPY_T2T: if (!state_only && !into) { if (!(P.open && gr_vk_hoist_copy_ok && gr_vk_hoist_copy_ok(a, g_ncr || pend_any()))) outside(); gr_vk_copy_t2t(a); } break;   // (DM_GR_HOIST: before the pass, gr_vk.c)
    case OP_CLEAR_TEX: if (!state_only && !into) { outside(); gr_vk_clear_tex(a); } break;
    default: if (!state_only && !into) { { static int lg = -1; if (lg < 0) lg = getenv("DM_NR_LOGPASS") != NULL; if (lg && P.open) LOG("[gr] NVN op %u ends the pass", (unsigned)h->op); } outside(); gr_vk_nvn_op(h, a); } break;   // (CPU-visible effects)
    }
}
static void walk_nvn(const uint8_t *p, int depth, gr_vk_cb *into, int state_only) {
    for (int guard = 0; guard < 1 << 22; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const uint8_t *a = p + sizeof h;
        if (h.op == OP_END) return;
        if (h.op == OP_JUMP) { uint64_t n; memcpy(&n, a, 8); p = (const uint8_t *)(uintptr_t)n; continue; }
        nvn_op(&h, a, depth, into, state_only);
        if (!h.size) return;
        p += h.size;
    }
}
static int nvn_list_cacheable(const uint8_t *p, int depth) {
    for (int guard = 0; guard < 1 << 22; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (h.op == OP_END) return 1;
        if (h.op == OP_JUMP) { uint64_t n; memcpy(&n, p + sizeof h, 8); p = (const uint8_t *)(uintptr_t)n; continue; }
        if (h.op == OP_CALL) { uint64_t n; memcpy(&n, p + sizeof h, 8); if (depth >= 8 || (n && !nvn_list_cacheable((const uint8_t *)(uintptr_t)n, depth + 1))) return 0; }
        else if (!nvn_op_cacheable(h.op)) return 0;
        if (!h.size) return 0;
        p += h.size;
    }
    return 0;
}
static void walk(const gr_list *l, int depth, gr_vk_cb *into, int state_only) {
    const uint8_t *p = l->first;
    for (;;) {
        const grc_hdr *h = (const grc_hdr *)p; const void *a = h + 1;
        if ((h->op >= GRC_VIEWPORT_SCISSOR && h->op <= GRC_POOL) || h->op == GRC_LINE_WIDTH || h->op == GRC_CLEAR_DS) g_dirty = 1;
        if (gr_stopat() >= 0 && (long)g_draws >= gr_stopat()) state_only = 1;
        switch (h->op) {
        case GRC_END: return;
        case GRC_NEXT: { const uint8_t *nx; memcpy(&nx, a, 8); p = nx; continue; }
        case GRC_CALL: call(((const grc_call *)a)->list, depth, into, state_only); break;
        case GRC_RT: { const grc_rt *r = a; if (!state_only) set_rt_rec(r); break; }
        case GRC_VIEWPORT_SCISSOR: apply_vps(((const grc_obj *)a)->obj); break;
        case GRC_VIEWPORTS: { const grc_viewports *v = a; for (int i = 0; i < v->n && v->first + i < 16; i++) { memcpy(S.vp[v->first + i], v->v[i], 16); memcpy(S.dr[v->first + i], v->v[i] + 4, 8); }
            if (v->first + v->n > S.nvp) S.nvp = v->first + v->n; break; }
        case GRC_SCISSORS: { const grc_scissors *s = a; for (int i = 0; i < s->n && s->first + i < 16; i++) memcpy(S.sc[s->first + i], s->r[i], 16);
            if (s->first + s->n > S.nsc) S.nsc = s->first + s->n; break; }
        case GRC_RASTER: apply_raster(((const grc_obj *)a)->obj); break;
        case GRC_BLEND: apply_blend(((const grc_obj *)a)->obj); break;
        case GRC_DEPTH_STENCIL: apply_ds(((const grc_obj *)a)->obj); break;
        case GRC_VERTEX_STATE: apply_vertex(((const grc_obj *)a)->obj); break;
        case GRC_SHADER: { const grc_shader *s = a; for (int st = 0; st < 6; st++) if (s->stages >> st & 1) S.bst[st] = s->shader; break; }
        case GRC_VERTEX_BUFFER: { const grc_vbuf *v = a; if (v->slot >= 0 && v->slot < 16) { B.vbuf[v->slot] = v->addr; B.vbuf_size[v->slot] = v->size; } break; }
        case GRC_CONSTANT_BUFFER: { const grc_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->slot >= 0 && b->slot < 16) B.ubo[b->stage][b->slot] = (gr_buf){ b->addr, b->size }; break; }
        case GRC_STORAGE_BUFFER: { const grc_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->slot >= 0 && b->slot < 16) B.ssbo[b->stage][b->slot] = (gr_buf){ b->addr, b->size }; break; }
        case GRC_TEXTURE: { const grc_tex *t = a; if (t->stage >= 0 && t->stage < 6 && t->slot >= 0 && t->slot < GR_NTEX) B.tex[t->stage][t->slot] = t->handle; break; }
        case GRC_IMAGE: { const grc_tex *t = a; if (t->stage >= 0 && t->stage < 6 && t->slot >= 0 && t->slot < 32) B.img[t->stage][t->slot] = t->handle; break; }
        case GRC_POOL: { const uint8_t *pl = ((const grc_pool *)a)->pool; const void *np = *(void *const *)(pl + 0x10);   // (+1 kind: 1 texture, 2 sampler)
            if (pl[1] == 1) B.tex_pool = np; else if (pl[1] == 2) B.samp_pool = np; break; }
        case GRC_LINE_WIDTH: S.line_width = ((const grc_line_width *)a)->w; break;
        case GRC_DRAW: if (!state_only) { const grc_draw *d = a; p_draw dw = { d->prim, d->first, d->count, d->instances, d->base_instance, 0, 0, 0, 0 }; draw_in(into, &dw, NULL); } break;
        case GRC_DRAW_INDEXED: if (!state_only) { const grc_draw_indexed *d = a;
            p_draw_idx di = { d->prim, d->itype, d->count, d->base_vertex, d->base_instance, d->instances, d->ib, 0, 0, 0, 0 }; draw_in(into, NULL, &di); } break;
        case GRC_DISPATCH: if (!state_only && !into) { const grc_dispatch *d = a; if (!hoist()) outside(); p_dispatch pd = { d->x, d->y, d->z, 0, 0 }; gr_vk_dispatch(&S, &B, &pd); } break;
        case GRC_FLUSH: case GRC_INVALIDATE: if (!state_only && !into) {   // (a barrier ends the open pass, so what follows sees its writes, as the native renderer does; outside a pass, a barrier)
            uint32_t bits = barrier_bits(h->op, ((const grc_bits *)a)->bits);
            if (bits) { if (P.open) { if (!bar_keep()) pass_end(); } else { clears_out(); gr_vk_barrier(bits); } } } break;
        case GRC_CLEAR_DS: if (!state_only && !into) { const grc_clear_ds *c = a;   // as the NVN backend: depth-only targets, a full scissor, then the clear (as the pass's load)
            set_rt_views(0, NULL, c->view); S.sc[0][0] = S.sc[0][1] = 0; S.sc[0][2] = S.sc[0][3] = 0x7fffffff; S.nsc = S.nsc < 1 ? 1 : S.nsc;
            p_clear_ds cd = { c->depth, (c->mode & 1) != 0, c->stencil, (c->mode & 2) ? 0xff : 0 }; if (g_rt_skip) break; if (pend_on() && !P.open) pend_add(NULL, &cd); else pass_begin(&cd); } break;   // (waits for the pass's first draw: its load)
        case GRC_COPY_BUFFER: if (!state_only && !into) { const grc_copy_buffer *c = a; outside(); gr_vk_copy_buffer(c->dst, c->src, c->size); } break;
        case GRC_TIMESTAMP: if (!state_only && !into) { outside(); gr_vk_timestamp(((const grc_timestamp *)a)->addr); } break;
        case GRC_CLEAR_COLOR: if (!state_only && !into) clear_color(a); break;
        case GRC_CLEAR_BOUND: case GRC_CLEAR_BOUND_DS: if (!state_only && !into) clear_bound(h->op == GRC_CLEAR_BOUND ? a : NULL, h->op == GRC_CLEAR_BOUND_DS ? a : NULL); break;
        case GRC_PROGRAM: case GRC_TF_BIND: case GRC_TF_STATE: case GRC_RAST_DISCARD: case GRC_VERTEX_ATTRIBS: case GRC_VERTEX_STREAMS:
        case GRC_VIEWPORTS_XYWH: case GRC_SCISSOR: case GRC_DEPTH_RANGE: {   // (NVN's records of the same layouts: the same state)
            op_hdr oh = { h->op == GRC_PROGRAM ? OP_BIND_PROGRAM : h->op == GRC_TF_BIND ? OP_TF_BIND : h->op == GRC_TF_STATE ? OP_TF_STATE : h->op == GRC_RAST_DISCARD ? OP_RAST_DISCARD :
                          h->op == GRC_VERTEX_ATTRIBS ? OP_BIND_VATTR : h->op == GRC_VERTEX_STREAMS ? OP_BIND_VSTREAM : h->op == GRC_VIEWPORTS_XYWH ? OP_VIEWPORTS :
                          h->op == GRC_SCISSOR ? OP_SCISSOR : OP_DEPTH_RANGE, (uint32_t)(sizeof(op_hdr) + h->size - sizeof *h) };
            nvn_op(&oh, a, depth, into, state_only); break; }
        case GRC_BUFFER_TO_IMAGE: case GRC_IMAGE_TO_BUFFER: if (!state_only && !into) { outside(); copy_buffer_image(a, h->op == GRC_IMAGE_TO_BUFFER); } break;
        case GRC_RESOLVE: if (!state_only && !into) { outside(); resolve(a); } break;
        case GRC_NVN: { op_hdr oh; memcpy(&oh, a, sizeof oh); nvn_op(&oh, (const uint8_t *)a + sizeof oh, depth, into, state_only); break; }
        case GRC_COPY_IMAGE: if (!state_only && !into) { outside(); copy_image(a); } break;
        case GRC_BLIT: if (!state_only && !into) { outside(); blit(a); } break;
        default: break;
        }
        p += h->size;
    }
}

// Submissions come from more than one game thread (the renderer's, and others: a load submits from its own), and the executor's state, passes, cache and the
//   native renderer's submission are one each: one submission at a time, as hle_nvn.c's sub_run (g_sub_mu)
static pthread_mutex_t g_submit_mu = PTHREAD_MUTEX_INITIALIZER;
// A game memory pool going (hle_nvn.c nvnMemoryPoolFinalize): its Vulkan buffer is destroyed (nr_pool_del), so not while gr records on another thread, and every kept
//   secondary may hold it (a load frees pools, and makes new ones at the same addresses): the cache empties at the next submission (S25+ 11-30: crashes in the
//   driver's vkCmdExecuteCommands and vkCmdDrawIndexed during the first field load)
static uint64_t g_pool_gen;
// Descriptor IDs whose content changed (hle_nvn.c reg_note), the last 1024: a kept secondary that bound one of them goes at the next submission, the others stay.
//   Emptying the whole cache at every change re-recorded everything ~70 times in 300 field frames while textures streamed (S25+ 11-30: 430 ms frames)
static struct { int kind, id; } g_chg[1024]; static _Atomic uint64_t g_nchg; static pthread_mutex_t g_chg_mu = PTHREAD_MUTEX_INITIALIZER;
void gr_note_reg_change(int kind, int id);
void gr_note_reg_change(int kind, int id) { pthread_mutex_lock(&g_chg_mu); uint64_t n = atomic_load(&g_nchg); g_chg[n & 1023].kind = kind; g_chg[n & 1023].id = id; atomic_store(&g_nchg, n + 1); pthread_mutex_unlock(&g_chg_mu); }
static uint64_t g_chg_dropped;
static void cache_drop_changed(void) {   // (under g_submit_mu)
    static uint64_t seen; uint64_t n = atomic_load(&g_nchg); if (n == seen) return;
    pthread_mutex_lock(&g_chg_mu);
    int all = n - seen > 1024 || !gr_vk_cb_uses;
    for (int i = 0; i < CH; i++) { cache_ent **pp = &g_cache[i];
        while (*pp) { cache_ent *d = *pp; int hit = all;
            for (uint64_t k = seen; !hit && k < n; k++) hit = gr_vk_cb_uses(d->cb, g_chg[k & 1023].kind, g_chg[k & 1023].id);
            if (hit) { *pp = d->next; gr_vk_secondary_free(d->cb); free(d); g_ncache--; g_chg_dropped++; } else pp = &d->next; } }
    pthread_mutex_unlock(&g_chg_mu);
    if (all) g_cache_drops++;
    seen = n;
}
void gr_pool_del_begin(void);
void gr_pool_del_begin(void) { pthread_mutex_lock(&g_submit_mu); g_pool_gen++; }
static _Atomic uint64_t g_pipe_gen;   // (nr_shader.c nr_pso_evict, DM_VK_PIPE_KEEP: pipelines destroyed, the kept secondaries that bind them go)
void gr_pipes_gone(void);
void gr_pipes_gone(void) { atomic_fetch_add(&g_pipe_gen, 1); }
int gr_pool_del_try(void);   // (nr_memory.c: the same without waiting; 0: recording now)
int gr_pool_del_try(void) { if (pthread_mutex_trylock(&g_submit_mu)) return 0; g_pool_gen++; return 1; }
void gr_pool_del_end(void);
void gr_pool_del_end(void) { pthread_mutex_unlock(&g_submit_mu); }
static void submit_locked(const gr_list *l, const uint8_t *nvn);
void gr_exec_submit(const gr_list *l) {
    if (!gr_vk_frame_begin || !gr_vk_draw) { static int once; if (!once++) LOG("[RED] DM_GR=2: no Vulkan side yet (gr_vk.c / nr_gr.h): the frame's list of %u commands, %u draws, is dropped", l->ncmd, l->ndraw); return; }
    { extern int nr_dev_ready(void) __attribute__((weak)); if (nr_dev_ready && !nr_dev_ready()) { static int once; if (!once++) LOG("[RED] DM_GR=2: the native renderer has no device: the frame's lists are dropped (nr_core.c init_once)"); return; } }
    { static int nx = -1; if (nx < 0) nx = getenv("DM_GR_NOEXEC") != NULL; if (nx) return; }   // (diagnosis: recorded through gr, never run: does a problem come from the recording or the execution?)
    struct timespec t0, t1, t2; clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_mutex_lock(&g_submit_mu);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    { static int tids[8], nt; int me = (int)gettid(), seen = 0; for (int i = 0; i < nt; i++) seen |= tids[i] == me;   // (each thread that submits, once: is the frame's work submitted from more than one?)
      if (!seen && nt < 8) { tids[nt++] = me; LOG("[gr] submissions from thread %d (%d so far)", me, nt); } }
    uint64_t d0 = g_draws, b0 = g_misses, p0 = g_passes;
    extern void nr_pso_stats(uint64_t *, uint64_t *) __attribute__((weak)); uint64_t pm0 = 0, pn0 = 0, pm1 = 0, pn1 = 0;
    if (nr_pso_stats) nr_pso_stats(&pm0, &pn0);
    submit_locked(l, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t2);
    if (nr_pso_stats) {   // (a long submission: how much of it was new pipelines; the frame-pacing work's measure)
        nr_pso_stats(&pm1, &pn1);
        double ms = ((t2.tv_sec - t1.tv_sec) * 1e9 + (t2.tv_nsec - t1.tv_nsec)) / 1e6;
        if (ms > 20) LOG("[gr] long submission: %.1f ms, of which %.1f ms making %llu new pipelines (%llu draws)", ms, (pn1 - pn0) / 1e6, (unsigned long long)(pm1 - pm0), (unsigned long long)(g_draws - d0));
    }
    {   // (where a frame's time goes in gr: recording and running the lists, and waiting for another thread's submission; each 300 submissions)
        static uint64_t ns_run, ns_wait, nd, nb, np, ns_max; static int n;
        uint64_t run = (uint64_t)(t2.tv_sec - t1.tv_sec) * 1000000000ull + (uint64_t)(t2.tv_nsec - t1.tv_nsec), wait = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
        ns_run += run; ns_wait += wait; nd += g_draws - d0; nb += g_misses - b0; np += g_passes - p0; if (run > ns_max) ns_max = run;
        if (++n == 60) { LOG("[gr] last 60 submissions: %.2f ms each in gr (longest %.1f), %.2f ms waiting for another's, %llu draws, %llu passes and %llu secondaries made each",
                              ns_run / 60e6, ns_max / 1e6, ns_wait / 60e6, (unsigned long long)(nd / 60), (unsigned long long)(np / 60), (unsigned long long)(nb / 60));
            n = 0; ns_run = ns_wait = nd = nb = np = ns_max = 0; }
    }
    pthread_mutex_unlock(&g_submit_mu);
}
static void submit_locked(const gr_list *l, const uint8_t *nvn) {   // (a gr list, or an NVN command list: SiGfx's own, submitted through an nn::gfx object)
    static int init; if (!init++) state_reset();
    gr_vk_frame_begin(); hidden_frame();
    {   // a descriptor ID now holds something else (hle_nvn.c reg_note): the kept secondaries that bound it go (cache_drop_changed); a pool gone: all go
      static uint64_t pseen; int pool_went = g_pool_gen != pseen; pseen = g_pool_gen;
      { static uint64_t gseen; uint64_t g = atomic_load(&g_pipe_gen); if (g != gseen) { gseen = g; pool_went = 1; } }   // (a pool went: as a descriptor change)
      cache_drop_changed();
      if (pool_went) { for (int i = 0; i < CH; i++) { cache_ent *e = g_cache[i]; while (e) { cache_ent *nx = e->next; gr_vk_secondary_free(e->cb); free(e); e = nx; } g_cache[i] = NULL; } g_ncache = 0; g_cache_drops++; } }
    if (!(++g_sub_no & 31) || g_ncache > CACHE_MAX) cache_evict();
    g_built_sub = 0;
    P.open = 0; P.sec = NULL; P.sec_draws = 0; PD.cn = PD.dson = 0; g_ncr = 0; g_lastend.valid = 0;
    if (l) walk(l, 0, NULL, 0); else walk_nvn(nvn, 0, NULL, 0);
    pass_end(); clears_out();
    gr_vk_frame_end();
    for (int i = 0; i < g_ntransient; i++) gr_vk_secondary_free(g_transient[i]);
    g_ntransient = 0;
    static uint64_t frames; if (++frames % 300 == 0) LOG("[gr] frame %llu: %llu draws, nested lists: %llu cached hits, %llu built, %llu walked inline; cache emptied %llu times, %llu dropped for a changed descriptor ID (totals); %d kept now",
        (unsigned long long)frames, (unsigned long long)g_draws, (unsigned long long)g_hits, (unsigned long long)g_misses, (unsigned long long)g_inline_calls, (unsigned long long)g_cache_drops, (unsigned long long)g_chg_dropped, g_ncache);
}

// ---------- NVN command lists as a submission (the PC golden player, golden_play_gr: a recording's NVN lists run through gr's executor and gr_vk, to check
//   both against the native renderer's own pictures on the same frames) ----------
void gr_exec_nvn_begin(void);
static struct timespec g_nvn_t0;   // (the PC player's submissions: gr's own time for each, begin to the end of recording, logged every 60 as the phone's)
void gr_exec_nvn_begin(void) {
    static int init; if (!init++) state_reset();
    gr_vk_frame_begin(); hidden_frame(); P.open = 0; P.sec = NULL; P.sec_draws = 0; g_dirty = 1; PD.cn = PD.dson = 0; g_ncr = 0; g_lastend.valid = 0;
    clock_gettime(CLOCK_MONOTONIC, &g_nvn_t0);
}
void gr_exec_nvn(const uint8_t *handle);
void gr_exec_nvn(const uint8_t *handle) { if (handle) walk_nvn(handle, 0, NULL, 0); }
void gr_exec_nvn_end(void);
void gr_exec_nvn_end(void) {
    pass_end(); clears_out();
    { struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1); static double acc, mx; static uint64_t d0; static int k; double ms = (t1.tv_sec - g_nvn_t0.tv_sec) * 1e3 + (t1.tv_nsec - g_nvn_t0.tv_nsec) / 1e6; acc += ms; if (ms > mx) mx = ms;
      if (++k == 60) { LOG("[gr] last 60 submissions: %.2f ms each in gr (longest %.1f), %llu draws each", acc / 60, mx, (unsigned long long)((g_draws - d0) / 60)); k = 0; acc = mx = 0; d0 = g_draws; } }
    gr_vk_frame_end();
    for (int i = 0; i < g_ntransient; i++) gr_vk_secondary_free(g_transient[i]);
    g_ntransient = 0;
    if (getenv("DM_GR_STATS")) LOG("[gr] submission: %llu draws, nested lists: %llu kept secondaries run, %llu made, %llu walked inline",
        (unsigned long long)g_draws, (unsigned long long)g_hits, (unsigned long long)g_misses, (unsigned long long)g_inline_calls);
    if (getenv("DM_GR_STATS")) { extern uint64_t gr_vk_dedup_skipped(void), gr_vk_dedup_sent(void); { extern void nr_mt_stats(void); nr_mt_stats(); } LOG("[gr] draw state: %llu driver calls made, %llu left out as the same as the draw before (DM_GR_DEDUP=0: none)", (unsigned long long)gr_vk_dedup_sent(), (unsigned long long)gr_vk_dedup_skipped());
      extern uint64_t gr_vk_desc_skipped(void), gr_vk_desc_sent(void), gr_vk_desc_rebound(void), gr_vk_desc_cached(void);
      LOG("[gr] descriptors: %llu draws pushed or bound a set (%llu of them a set the pass had made already), %llu bound the draw before's set with other offsets, %llu kept the draw before's as it was",
          (unsigned long long)gr_vk_desc_sent(), (unsigned long long)gr_vk_desc_cached(), (unsigned long long)gr_vk_desc_rebound(), (unsigned long long)gr_vk_desc_skipped());
      extern uint64_t g_gr_dsread_kept; LOG("[gr] depth / stencil sampled by its own pass, kept open: %llu draws (DM_GR_DSREAD=0: none)", (unsigned long long)g_gr_dsread_kept); }
    { static uint64_t last, m0, k0, p0, d0; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;   // (every 10 s: the 12-08 pass and draw savings)
      if (!last) { last = now; m0 = g_rt_merged; k0 = g_noout_skipped; p0 = g_passes; d0 = g_draws; }
      else if (now - last >= 10000000000ull) { LOG("[gr] 10 s: %llu passes, %llu draws; kept open for the same targets %llu times, %llu draws writing nothing left out",
          (unsigned long long)(g_passes - p0), (unsigned long long)(g_draws - d0), (unsigned long long)(g_rt_merged - m0), (unsigned long long)(g_noout_skipped - k0));
          last = now; m0 = g_rt_merged; k0 = g_noout_skipped; p0 = g_passes; d0 = g_draws; } }
    if (getenv("DM_GR_STATS")) { char b[512]; int o = 0; for (int k = 0; k < 24 && g_again[k].line && o < 400; k++) o += snprintf(b + o, sizeof b - (size_t)o, " gr_exec.c:%d %llu,", g_again[k].line, (unsigned long long)g_again[k].n);
      if (o) LOG("[gr] passes begun again on the same targets, loading them, by what ended the pass before (totals):%s", b);
      LOG("[gr] barriers inside a pass kept it open: %llu (DM_GR_BARKEEP=0: none)", (unsigned long long)g_bar_kept);
      if (subset_on()) LOG("[gr] DM_GR_SUBSET: %llu times a subset of the targets kept the pass open, %llu draws with slots masked (totals)", (unsigned long long)g_sub.merged, (unsigned long long)g_sub.draws); }
    if (getenv("DM_GR_STATS")) LOG("[gr] clears: %llu passes began with waiting clears as their load, %llu carried, %llu done as passes of their own; %llu passes", (unsigned long long)g_pend_folded, (unsigned long long)g_carried, (unsigned long long)g_carry_flushed, (unsigned long long)g_passes);
}
void gr_exec_submit_nvn(const uint8_t *handle) {
    if (!gr_vk_frame_begin || !gr_vk_draw || !handle) return;
    pthread_mutex_lock(&g_submit_mu); submit_locked(NULL, handle); pthread_mutex_unlock(&g_submit_mu);
}
// the draws gr made so far (hle_nvn.c's load detector counts them with the renderer's: a frame of the game renderer is not a loading screen)
uint64_t gr_draws_total(void);
uint64_t gr_draws_total(void) { return g_draws; }
uint64_t gr_scene_draws_total(void);
uint64_t gr_scene_draws_total(void) { return g_sdraws; }
