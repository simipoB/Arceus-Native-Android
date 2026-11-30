// Stand-in for the native renderer's backend API (dm/gfx/native/nr_api.c) while it does not exist yet: lets golden_play_native build and run, drawing nothing.
// The Makefile uses this file only when dm/gfx/native/nr_api.c is missing. These 17 functions are everything golden_play needs from a backend.
#include "nvn_mtl.h"
#include "golden_rec.h"
#include <stdio.h>

void mtl_init(void) { fprintf(stderr, "[nr_stub] no native renderer in this build (dm/gfx/native/nr_api.c missing): nothing is drawn\n"); }
void mtl_set_depth_zero(int on) { (void)on; }
void mtl_set_origin_lower_left(int on) { (void)on; }
void mtl_set_tex_pool_n(int n) { (void)n; }
void mtl_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; }
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { (void)id; (void)t; (void)v; }
void mtl_reg_samp(int id, const samp_par *p) { (void)id; (void)p; }
void mtl_tex_init(const tex_t *t) { (void)t; }
void mtl_tex_cpu_written(const tex_t *t) { (void)t; }
void mtl_sub_begin(void) {}
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *handles, int n) { (void)handles; (void)n; }
void mtl_exec(const uint8_t *handle) { (void)handle; }
uint64_t mtl_sub_commit(void) { return 0; }
void mtl_finish(void) {}
int golden_be_tex_fill(const golden_texi *h, const uint8_t *data, size_t n) { (void)h; (void)data; (void)n; return 0; }
int golden_be_shot(const tex_t *t, const int crop[4], const char *path) { (void)t; (void)crop; (void)path; return 0; }
