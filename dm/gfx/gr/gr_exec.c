// The game renderer, stage 2: gr's lists (gr_cl.h) run in Vulkan on the native renderer (dm/gfx/native/nr_gr.h, e4's). Until that interface lands this only says
//   so: DM_GR=2 draws nothing yet and is not for running
#include "gr_api.h"
#include "gr_cl.h"
#include "../../host/dm.h"

void gr_exec_submit(const gr_list *l) {
    static int once; if (!once++) LOG("[RED] DM_GR=2: gr_exec is not written yet (waits for nr_gr.h): the frame's list of %u commands, %u draws, is dropped", l->ncmd, l->ndraw);
}
