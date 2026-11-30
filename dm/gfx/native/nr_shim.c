// The backend API's own names (nvn_mtl.h mtl_*, golden_rec.h golden_be_*) mapped onto the native renderer, for builds that link it alone (the PC golden player,
// dm/pc: golden_play_native). The app links both renderers and picks one through its selector (dm/gfx/rsel), which calls the nr_* names directly: not this file.
#include "nr.h"
#include "golden_fmt.h"

int nr_golden_shot(const tex_t *t, const int crop[4], const char *path);
int nr_golden_tex_fill(const golden_texi *h, const uint8_t *data, size_t n);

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
void mtl_sub_begin(void) { nr_sub_begin(); }
uint64_t mtl_sub_commit(void) { return nr_sub_commit(); }
void mtl_sub_index(const uint64_t *h, int n) { nr_sub_index(h, n); }
void mtl_exec(const uint8_t *handle) { nr_exec(handle); }
void mtl_exec_rest(const uint64_t *h, int n) { nr_exec_rest(h, n); }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) { return nr_wait(fence, timeout_ns); }
void mtl_finish(void) { nr_finish(); }
uint64_t mtl_last_fence(void) { return nr_last_fence(); }
uint64_t mtl_present(const tex_t *t, double period_s, const int crop[4]) { return nr_present(t, period_s, crop); }
int golden_be_shot(const tex_t *t, const int crop[4], const char *path) { return nr_golden_shot(t, crop, path); }
int golden_be_tex_fill(const golden_texi *h, const uint8_t *data, size_t n) { return nr_golden_tex_fill(h, data, n); }
