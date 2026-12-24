// The game renderer's Vulkan side: what gr_exec needs from the native renderer (dm/gfx/native). An adapter: gr_vk.c implements it on nr_gr.h (e4's interface) once
//   that lands; until then the functions are weak and absent, and gr_exec says so. Everything handed over is the host's own NVN-shaped state (dm/gfx/nvn/nvn_obj.h),
//   so the native renderer keys its pipelines exactly as for its own draws (one cache for both paths).
#pragma once
#include <stdint.h>
#include "../nvn/nvn_obj.h"

// The state a draw is made with (gr_exec keeps it as the lists set it)
typedef struct {
    const prog_t *bst[6];                                 // the program bound per stage (NVN stage bits: 1 vertex, 2 fragment, 4 geometry, 8 tess control, 0x10 tess eval, 0x20 compute)
    blend_st blend[8]; color_st color; chmask_st chmask; ms_st ms; poly_st poly; ds_st ds;
    uint32_t st_vmask[2], st_wmask[2], st_ref[2];        // stencil value mask / write mask / reference, front and back
    uint32_t attr[16]; int32_t nattr; vs_st stream[16]; int32_t nstream;
    float blend_color[4]; p_poly_offset po; int32_t depth_clamp, rast_discard;
    float vp[16][4], dr[16][2]; int32_t nvp; int32_t sc[16][4]; int32_t nsc;
    float line_width;
    float alpha_ref;                                      // the alpha test's reference (OP_ALPHA_REF; its function is color.alpha_func)
    p_tf_bind tf[4]; uint64_t tf_off[4]; int32_t tf_on;   // transform feedback: the capture buffers, how far each is written, capturing (OP_TF_BIND / OP_TF_STATE)
} gr_draw_state;

// The resources bound per stage (0-4 graphics, 5 compute), as the shaders read them
typedef struct { uint64_t addr, size; } gr_buf;
enum { GR_NTEX = 256 };
typedef struct {
    gr_buf ubo[6][16], ssbo[6][16];
    uint64_t tex[6][GR_NTEX], img[6][32], samp[6][128];   // (GR_NTEX: 256 texture slots, as nr_exec.c NTEX; 128 before, and slots past it were dropped) texture handles (texture | sampler << 20), image handles, separate sampler handles
    uint64_t vbuf[16], vbuf_size[16];
    const void *tex_pool, *samp_pool;   // NVNtexturePool / NVNsamplerPool (dpool_t) last set
} gr_bindings;

typedef struct gr_vk_cb gr_vk_cb;   // a command buffer the native renderer hands out (a pass's secondary, or the frame's primary)

// Frame: begin before a submitted list runs, end after (the native renderer submits)
__attribute__((weak)) void gr_vk_frame_begin(void);
__attribute__((weak)) void gr_vk_frame_end(void);
// Passes (all-secondary on every GPU: Adreno needs a pass's contents to be either inline or secondary, and gr's are secondary)
__attribute__((weak)) int  gr_vk_pass_begin(const p_set_rt *rt, const p_clear_color *clears, int nclear, const p_clear_ds *clear_ds);
__attribute__((weak)) void gr_vk_pass_end(void);
__attribute__((weak)) gr_vk_cb *gr_vk_secondary_begin(void);            // inherits the open pass's formats
__attribute__((weak)) void gr_vk_secondary_end(gr_vk_cb *cb);
__attribute__((weak)) void gr_vk_execute(gr_vk_cb *cb);                // into the open pass
__attribute__((weak)) int  gr_vk_cb_uses(const gr_vk_cb *cb, int kind, int id);   // it bound descriptor ID id (kind 0 texture, 1 sampler), or may have (a filter)
__attribute__((weak)) int  gr_vk_cb_volatile(const gr_vk_cb *cb);      // it read the game's memory while recorded: good for this frame only
__attribute__((weak)) void gr_vk_secondary_free(gr_vk_cb *cb);        // the native renderer frees it once the GPU has finished every submission that used it
// Work inside a secondary
__attribute__((weak)) int  gr_vk_narrow_check(const gr_draw_state *st, const gr_bindings *b);   // narrow barriers (DM_NR_NARROW_BARRIER): 1 = end the pass, then gr_vk_want_full
__attribute__((weak)) void gr_vk_want_full(void);
__attribute__((weak)) int  gr_vk_draw(gr_vk_cb *cb, const gr_draw_state *st, const gr_bindings *b, const p_draw *dw, const p_draw_idx *di);
// Work outside passes (the open pass, if any, is ended first by gr_exec)
__attribute__((weak)) void gr_vk_tf_draw(gr_draw_state *st, const gr_bindings *b, const p_draw *dw);   // a capture (rasterizer discard while capturing): moves st->tf_off on
__attribute__((weak)) int  gr_vk_sgsr(const p_set_rt *rt, const gr_draw_state *st, const gr_bindings *b, int dry);   // DM_NR_SGSR: scaled images a draw into full-size targets samples, upscaled outside the pass (dry: counted)
__attribute__((weak)) void gr_vk_report_counter(const void *rec);   // an NVN counter report record (OP_REPORT_COUNTER), inside or outside the open pass (nr_report_counter)
__attribute__((weak)) int  gr_vk_bounce_prepare(const gr_draw_state *st, const gr_bindings *b, int dry);   // misaligned writable storage buffers: count (dry), or copied to aligned slots outside the pass
__attribute__((weak)) void gr_vk_bounce_finish(void);   // after such a draw, the pass ended: the slots copied back
__attribute__((weak)) int  gr_vk_ds_sampled(void);   // 1: a draw of the open pass sampled its depth / stencil target (gr_vk_hazard kept it open)
__attribute__((weak)) int  gr_vk_guard(const gr_draw_state *st, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds);   // tile levers: 1 = the draw / clear breaks what the open pass began with: end it first (it begins again at its place)
__attribute__((weak)) void gr_vk_next_op(const gr_draw_state *st, const p_draw *dw, const p_draw_idx *di, const p_clear_color *cc, const p_clear_ds *cds);   // the draw / clear about to begin a pass (read by that begin only)
__attribute__((weak)) int  gr_vk_memo(const p_set_rt *rt, const gr_draw_state *st, const gr_bindings *b, const p_draw *dw, const p_draw_idx *di);   // the draw memo: 1 = the draw would write what its target holds: left out, no pass
__attribute__((weak)) void gr_vk_memo_drawn(int ok);   // that draw recorded (its pass open)
__attribute__((weak)) void gr_vk_memo_touch(void);     // something else recorded into the open pass
__attribute__((weak)) int  gr_vk_barrier_keeps(void);
__attribute__((weak)) int  gr_vk_copy_fwd(uint64_t dst, uint64_t src, uint64_t n);   // DM_GR_CBFWD: 1 = a small buffer copy while the pass is open is taken (later draws read its source; done at the pass's end)
__attribute__((weak)) int  gr_vk_layer_next(const p_set_rt *rt);   // DM_GR_LAYERED: 1 = the open layered pass takes these targets (another layer of its image, same level): it stays open
__attribute__((weak)) int  gr_vk_hoist_copy_ok(const p_copy_t2t *c, int carried);   // DM_GR_HOIST: 1 = a texture copy while the pass is open is recorded before it
__attribute__((weak)) int  gr_vk_hoist_ok(const gr_draw_state *st, const gr_bindings *b, int carried);   // DM_GR_HOIST: 1 = a dispatch while the pass is open is recorded before it (the pass stays open)   // DM_GR_BARKEEP: 1 = the open pass may stay open over a barrier (no draw in it wrote storage)
__attribute__((weak)) int  gr_vk_hazard(const gr_draw_state *st, const gr_bindings *b);   // 1: the draw samples an image the open pass draws into (DM_NR_HAZARD): the pass ends first
__attribute__((weak)) void gr_vk_dispatch(const gr_draw_state *st, const gr_bindings *b, const p_dispatch *d);
__attribute__((weak)) void gr_vk_copy_buffer(uint64_t dst, uint64_t src, uint64_t size);
__attribute__((weak)) void gr_vk_copy_t2t(const p_copy_t2t *c);
__attribute__((weak)) void gr_vk_copy_b2t(const p_copy_b2t *c, const p_copy_stride *row, const p_copy_stride *image, int to_buffer);
__attribute__((weak)) void gr_vk_clear_tex(const p_clear_tex *c);
__attribute__((weak)) void gr_vk_barrier(uint32_t nvn_bits);
__attribute__((weak)) void gr_vk_timestamp(uint64_t addr);
__attribute__((weak)) void gr_vk_update_buffer(uint64_t dst, uint64_t size, const void *data);   // in order with the GPU's work
// Inside a secondary: clear attachments of the open pass (a colour target by index, or depth / stencil), within the scissor (gr_draw_state)
__attribute__((weak)) void gr_vk_clear(gr_vk_cb *cb, const gr_draw_state *st, const p_clear_color *c, const p_clear_ds *ds);
// NVN records with effects the CPU sees (OP_SIGNAL_EVENT, OP_FENCE_SYNC, OP_REPORT_COUNTER, OP_RESET_COUNTER, OP_RENDER_COND) and the transform feedback ones
//   (OP_TF_BIND / OP_TF_STATE): the native renderer handles them as its own replay does, at this point of the submission
__attribute__((weak)) void gr_vk_nvn_op(const op_hdr *h, const void *payload);
