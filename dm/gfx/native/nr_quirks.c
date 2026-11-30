// Native renderer: the per-GPU defaults that code outside dm/gfx/native asks for through nvn_vk_quirk_default (rsel_select.c sends it to nr_quirk_default when
// DM_RENDERER=native). Owner: session 5d (game renderer, gr); e4 owns the rest of dm/gfx/native.
//
// Without this function rsel_select.c answered 0 for every rule, so the replay thread's Auto (hle_nvn.c rq_on, Q_NVN_ASYNC) came out "off for this GPU" on the S25+
// under the native renderer, the game renderer (DM_GR=2) included: the replay then ran on the game thread, 104 long frames in 300 (11-30, gr40). Only Q_NVN_ASYNC is
// answered from the GPU here, by the same rule as the NVN->Vulkan engine's table (vk_quirks.h quirk_default); every other rule keeps the 0 it had, until a phone
// shows the native renderer needs it. -1 before the device exists (rq_on decides at a later call then).
#include "nr.h"
#include <string.h>
#if __has_include("game_profile.h")
#include "game_profile.h"
#endif
#include "vk_quirks.h"
#ifndef DM_GAME_ENG_NVN_ASYNC_NEVER
#define DM_GAME_ENG_NVN_ASYNC_NEVER 0
#endif

int nr_quirk_default(int q) {
    if (q != Q_NVN_ASYNC) return 0;
    if (!N.dev) return -1;
    gpu_id g; memset(&g, 0, sizeof g);
    g.vendor = N.props.vendorID; g.driver_version = N.props.driverVersion; g.api = N.props.apiVersion; g.driver_id = -1;   // (Arm's own driver told by its vendor ID)
    g.eng = DM_GAME_ENG_NVN_ASYNC_NEVER ? ENG_NVN_ASYNC_NEVER : 0u;
    strncpy(g.name, N.props.deviceName, sizeof g.name - 1);
    return quirk_default(q, &g);
}
