// golden_play_gr: the golden player drawing through the game renderer's executor (dm/gfx/gr gr_exec.c, gr_vk.c) on the native renderer's device. Everything but
//   submissions goes to the native renderer as in its own shim (dm/gfx/native/nr_shim.c); a submission's NVN command lists run through gr (passes from
//   secondaries, gr's descriptor writes and draws). DM_GR_NVN_CACHE=1 also keeps the lists a recording calls as secondaries, as the game's static lists are kept.
//   golden_check.py native --players <this player's folder> compares its pictures with the old engine's, as for the native renderer.
#include "nr.h"
#include "golden_fmt.h"
#include <stdlib.h>

int nr_golden_shot(const tex_t *t, const int crop[4], const char *path);
int nr_golden_tex_fill(const golden_texi *h, const uint8_t *data, size_t n);
void gr_exec_nvn_begin(void); void gr_exec_nvn(const uint8_t *handle); void gr_exec_nvn_end(void);
// (the game renderer's view of the game's main: no game here; only the nn::gfx command paths use it, and recordings hold NVN lists)
uint8_t *g_gr_main; int g_gr_game;
int gr_stage2(void); void *hle_nvn_impl(const char *name);
int gr_stage2(void) { return 0; }                              // (the PC player has no game: gr_exec's NVNCALL_GOT goes the GR_NVN way, as before)
void *hle_nvn_impl(const char *name) { (void)name; return NULL; }
void *gr_impl(const char *name); int gr_nvn_mode(void);
void *gr_impl(const char *name) { (void)name; return NULL; }  // (gr_nvn.c is not in the PC player: no game, GR_HLE finds nothing, as hle_nvn_impl)
int gr_nvn_mode(void) { return 0; }

void mtl_init(void) { nr_init(); }
void mtl_set_origin_lower_left(int on) { nr_set_origin_lower_left(on); }
void mtl_set_depth_zero(int on) { nr_set_depth_zero(on); }
void mtl_set_tex_pool_n(int n) { nr_set_tex_pool_n(n); }
void mtl_pool_add(const void *mem, uint64_t size) { nr_pool_add(mem, size); }
void mtl_pool_del(const void *mem) { nr_pool_del(mem); }
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { nr_reg_tex(id, t, v); }
void mtl_reg_samp(int id, const samp_par *p) { nr_reg_samp(id, p); }
void mtl_tex_init(const tex_t *t) { nr_tex_init(t); }
void mtl_tex_release(tex_t *t) { nr_tex_release(t); }
void mtl_tex_cpu_written(const tex_t *t) { nr_tex_cpu_written(t); }
void mtl_shader_seen(const uint8_t key[8], const void *control, const void *code, uint32_t ncode) { nr_shader_seen(key, control, code, ncode); }
void mtl_sub_begin(void) { gr_exec_nvn_begin(); }
uint64_t mtl_sub_commit(void) { gr_exec_nvn_end(); return nr_last_fence(); }
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec(const uint8_t *handle) { gr_exec_nvn(handle); }
void mtl_exec_rest(const uint64_t *h, int n) { (void)h; (void)n; }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) { return nr_wait(fence, timeout_ns); }
void mtl_finish(void) { nr_finish(); }
uint64_t mtl_last_fence(void) { return nr_last_fence(); }
uint64_t mtl_present(const tex_t *t, double period_s, const int crop[4]) { return nr_present(t, period_s, crop); }
int golden_be_shot(const tex_t *t, const int crop[4], const char *path) {   // (DM_SHOT_TID=<texture ID>: that registered texture instead, a local diagnosis)
    const char *e = getenv("DM_SHOT_TID"); if (e) { static tex_t tt; view_t vv; int hv = 0; if (nr_treg(atoi(e), &tt, &vv, &hv)) return nr_golden_shot(&tt, NULL, path); }
    return nr_golden_shot(t, crop, path); }
int golden_be_tex_fill(const golden_texi *h, const uint8_t *data, size_t n) { return nr_golden_tex_fill(h, data, n); }
