// The game renderer, stage 2 (DM_GR=2): nn::gfx command lists of our own. The game's nn::gfx command functions (hooked) record typed commands here instead of
//   calling NVN; gr_exec turns a submitted list into Vulkan (on the native renderer's device, images, pipelines and shaders). A list nested with CallCommandBuffer
//   (the model renderer's static mesh lists, recorded once at area load and called ~840 times a frame) becomes a Vulkan secondary command buffer, kept per
//   (list, recording serial, target formats) and reused while the list is unchanged.
//
// State objects (blend / rasterizer / depth-stencil / vertex state, shaders, views) are kept by pointer: nn::gfx objects stay alive while a list that uses them can
//   run, and their NVN state structs are the host's own layout (dm/gfx/nvn/nvn_obj.h: hle_nvn filled them).
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    GRC_END,
    GRC_CALL,            // a nested list (another command buffer object's last recording)
    GRC_RT,              // render targets: n colour views + depth view (nn::gfx ColorTargetViewImpl / DepthStencilViewImpl pointers)
    GRC_VIEWPORT_SCISSOR,// a ViewportScissorStateImpl
    GRC_VIEWPORTS, GRC_SCISSORS,
    GRC_RASTER, GRC_BLEND, GRC_DEPTH_STENCIL, GRC_VERTEX_STATE, GRC_SHADER,
    GRC_VERTEX_BUFFER, GRC_CONSTANT_BUFFER, GRC_STORAGE_BUFFER, GRC_TEXTURE, GRC_IMAGE, GRC_POOL,
    GRC_DRAW, GRC_DRAW_INDEXED, GRC_DRAW_INDEXED_INDIRECT, GRC_DISPATCH,
    GRC_CLEAR_COLOR, GRC_CLEAR_DS, GRC_COPY_BUFFER, GRC_COPY_IMAGE, GRC_BUFFER_TO_IMAGE, GRC_IMAGE_TO_BUFFER, GRC_BLIT, GRC_RESOLVE,
    GRC_FLUSH, GRC_INVALIDATE, GRC_TIMESTAMP, GRC_LINE_WIDTH,
    GRC_NEXT,            // the list goes on in another chunk (payload: its address)
    GRC_NVN,             // an NVN command record (dm/gfx/nvn/nvn_obj.h: op_hdr + payload) that SiGfx recorded through the host NVN into this list (gr_nvn_alloc), until SiGfx is rewritten
    GRC_CLEAR_BOUND, GRC_CLEAR_BOUND_DS,   // a clear of the targets set (one colour target by index / depth and stencil), as NVN's ClearColor / ClearDepthStencil (Legends: Arceus)
    GRC_PROGRAM, GRC_TF_BIND, GRC_TF_STATE, GRC_RAST_DISCARD,
    GRC_VERTEX_ATTRIBS, GRC_VERTEX_STREAMS,
    GRC_VIEWPORTS_XYWH, GRC_SCISSOR, GRC_DEPTH_RANGE,   // NVN's SetViewports (x, y, w, h only: the depth range stays), SetScissor (index 0) and SetDepthRange (index 0) (Scarlet / Violet; nvn_obj.h's layouts)   // NVN vertex attribute / stream states, n of them from first (Legends: Arceus; the layouts of nvn_obj.h's p_bind_vattr / p_bind_vstream, put with n entries only)   // a program for a stage mask; transform feedback's buffers and begin / end; rasterizer discard (Legends: Arceus)
    GRC_COUNT_
};

typedef struct { uint16_t op, _pad; uint32_t size; } grc_hdr;   // size: bytes including the header, a multiple of 8 (8-byte header: payloads stay 8-aligned)

// One recorded list: chunks of host memory, filled while the game records; frozen at end. The command buffer object's handle word (+0xc0) points at it
#define GR_LIST_MAGIC 0x314c5247u   // "GRL1": a handle word that holds something else is an NVN command list's handle (SiGfx records its own lists through
                                     //   the host NVN, and the game calls or submits them through nn::gfx objects whose handle word holds that handle)
typedef struct gr_list {
    uint32_t magic;
    uint64_t serial;          // a new value at every recording: a cached secondary is valid while the serial it was made from is the list's
    uint8_t *first, *cur, *end;   // the first chunk; the one being written; its end
    uint32_t bytes, ncmd, ndraw;
    uint8_t recording;
    int8_t cacheable;         // gr_exec: -1 not yet known for this recording, 0 / 1 (reset at every begin)
    uint64_t seen_serial;     // gr_exec: the recording last called (a secondary is kept only for one called again: most lists are recorded anew every frame)
    int8_t vol_hint;          // gr_exec: its secondary read the game's memory once (one frame only): from then on recorded into the pass's own (kept across recordings)
} gr_list;

// Payloads (immediately after the header)
typedef struct { const struct gr_list *list; } grc_call;
typedef struct { int32_t n; const void *color[8]; const void *depth; } grc_rt;
typedef struct { const void *obj; } grc_obj;                                   // a state object / shader / viewport-scissor state, by pointer
typedef struct { int32_t first, n; float v[16][6]; } grc_viewports;            // x, y, w, h, min depth, max depth
typedef struct { int32_t first, n; int32_t r[16][4]; } grc_scissors;
typedef struct { const void *shader; int32_t stages; } grc_shader;
typedef struct { int32_t slot, pad; uint64_t addr, size; } grc_vbuf;
typedef struct { int32_t slot, stage; uint64_t addr, size; } grc_buf;          // constant / storage buffer
typedef struct { int32_t slot, stage; uint64_t handle; } grc_tex;             // texture handle as the host's NVN gives it: texture index | sampler index << 20 (texel fetch / image: sampler 0)
typedef struct { const void *pool; } grc_pool;
typedef struct { int32_t prim, count, first, instances, base_instance; } grc_draw;
typedef struct { int32_t prim, itype, count, base_vertex, instances, base_instance; uint64_t ib; } grc_draw_indexed;
typedef struct { int32_t prim, itype; uint64_t ib, args; } grc_draw_indirect;
typedef struct { int32_t x, y, z; } grc_dispatch;
typedef struct { const void *view; float rgba[4]; int32_t base_layer, layers; } grc_clear_color;
typedef struct { const void *view; float depth; int32_t stencil, mode; } grc_clear_ds;
typedef struct { int32_t index, mask; float rgba[4]; } grc_clear_bound;          // (the layouts of nvn_obj.h's p_clear_color / p_clear_ds: gr_exec runs them as those)
typedef struct { float depth; int32_t depth_mask, stencil, stencil_mask; } grc_clear_bound_ds;
typedef struct { const void *prog; int32_t stages; } grc_program;              // (the layouts of nvn_obj.h's p_bind_program / p_tf_bind / p_tf_state / p_rast_discard, run as those;
typedef struct { int32_t index, pad; uint64_t addr, size; } grc_tf_bind;        //  prog: the program object the game's NVN gave it; what: 0 begin, 1 end, 2 pause, 3 resume)
typedef struct { int32_t what, pad; uint64_t ctl; } grc_tf_state;
typedef struct { int32_t on; } grc_rast_discard;
typedef struct { int32_t first, n; uint32_t st[16]; } grc_vertex_attribs;
typedef struct { int32_t first, n; uint64_t st[16]; } grc_vertex_streams;
typedef struct { int32_t first, n; float v[16][6]; } grc_viewports_xywh;   // (v[i][4..5] unused, as NVN's record)
typedef struct { int32_t x, y, w, h; } grc_scissor;
typedef struct { float n, f; } grc_depth_range;
typedef struct { uint32_t bits; } grc_bits;                                    // flush / invalidate: nn::gfx GPU access flags
typedef struct { uint64_t addr; } grc_timestamp;
typedef struct { float w; } grc_line_width;
// copies keep the game's region structs whole (their layouts: galar-re/ghidra-out/gfl-gfx-api.md); gr_exec reads them
// (the game's regions: int arrays, TextureCopyRegion read to [8] (36 bytes kept), BufferTextureCopyRegion to [11] (48 bytes: offset, row length, image height, x, y, z, w, h, d, mip, array base, array count): decompiles of +0x189d470 / +0x189d600;
//   dst / src: the nn::gfx texture and buffer objects; copy-image's destination offset (TextureSubresource + x, y, z) goes in r0 / x, y, z)
typedef struct { const void *dst, *src; int32_t r0[12], r1[12]; int32_t x, y, z; uint32_t flags; } grc_copy;
typedef struct { uint64_t dst, src, size; } grc_copy_buffer;

// Stages and enums in the records are NVN's (the game's own translation helpers turn nn::gfx's into them at record time), as the native renderer takes them.
// A command buffer object's gr_list is kept in gr_rec.c's own table (+0xd0 / +0xd8 hold the game's memory callbacks: no word of the object is free),
//   and its handle word +0xc0 holds the list while recorded (0 while recording), as NVN's handle did
gr_list *gr_list_of(const void *cmd_obj);   // the gr list in an object's handle word, or NULL (none, or an NVN handle: gr_nvn_handle_of)
const uint8_t *gr_nvn_handle_of(const void *cmd_obj);   // the NVN command list handle in an object's handle word, or NULL
void gr_exec_submit_nvn(const uint8_t *handle);       // gr_exec.c: run an NVN command list as a submission
void gr_exec_submit(const gr_list *l);             // gr_exec.c: run a frame's list (queue ExecuteCommand)
