// Native renderer: the rest of the backend API (see nr.h): window state set by the game's NVN device, present
#include "nr.h"

void nr_set_origin_lower_left(int on) { if (N.origin_ll != on) NLOG("window origin: %s", on ? "lower left (GL)" : "upper left"); N.origin_ll = on; }
void nr_set_depth_zero(int on) { if (N.depth_zero != on) NLOG("depth mode: %s", on ? "near = 0" : "near = -w (GL)"); N.depth_zero = on; }
void nr_set_tex_pool_n(int n) { N.tex_pool_n = n; }
// present: not on a screen yet (the PC player takes its picture with nr_golden_shot); the ticket is the submissions' fence
uint64_t nr_present(const tex_t *t, double period_s, const int crop[4]) { (void)t; (void)period_s; (void)crop; NRED_ONCE(110, "present: no window yet"); return nr_last_fence(); }
