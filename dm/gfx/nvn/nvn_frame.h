// The frame driver's interface (nvn_frame.c) for the rest of the NVN layer (hle_nvn.c) and the game renderer (dm/gfx/gr/gr_nvn.c)
#pragma once
#include <stdint.h>
#include "nvn_obj.h"
uint64_t nvn_new_serial(void);                                           // object serials (textures, samplers, pools): one count for both renderers
void rq_drain(void);                                                     // wait until what is queued for the replay has been replayed
int nvn_async_on(void);                                                  // whether the replay runs on a thread of its own (DM_NVN_ASYNC)
void nvn_rq_reg_tex(int id, const tex_t *t, const view_t *v);            // a descriptor registration, in order with the queued submissions
void nvn_rq_reg_samp(int id, const samp_par *s);
void dm_gfx_enter(void);                                                 // the suspend gate around GPU work (dm_gfx_suspend)
void dm_gfx_leave(void);
uint64_t dm_nvn_frame_count(void);                                       // presents so far
void nvn_rq_before_remap(void);                                         // what is queued replayed before a sparse pool changes
