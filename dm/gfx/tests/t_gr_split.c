// The game renderer's frame sent to the GPU in parts (gr_vk.c DM_GR_SPLIT), on live frames on the PC: gr_frames.c itself, and beside its hashes how many submissions with
//   commands in them a frame took (the fewest and the most of all frames but the first two), on stderr. The GPU it poses as: SIMDEV_VENDOR and so on (golden_play.c's
//   nr_test_gpu_ident, taken from there by t_gr_split.sh)
#define main gr_frames_main
#define mtl_finish frame_done
void frame_done(void);
#include "../golden/gr_frames.c"
#undef main
#undef mtl_finish
void mtl_finish(void);
static PFN_vkQueueSubmit R_qs; static int g_n, g_lo = 1 << 30, g_hi, g_f;
static VKAPI_ATTR VkResult VKAPI_CALL w_qs(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) { for (uint32_t i = 0; i < n; i++) g_n += si[i].commandBufferCount > 0; return R_qs(q, n, si, f); }
void frame_done(void) {
    mtl_finish(); if (g_f++ > 1) { if (g_n < g_lo) g_lo = g_n; if (g_n > g_hi) g_hi = g_n; } g_n = 0;
    if (!R_qs && nrv.vkQueueSubmit) { R_qs = nrv.vkQueueSubmit; nrv.vkQueueSubmit = w_qs; }
}
int main(int argc, char **argv) { int r = gr_frames_main(argc, argv); fprintf(stderr, "submissions a frame: %d to %d\n", g_lo, g_hi); return r; }
