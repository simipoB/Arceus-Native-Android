// The game renderer for Scarlet / Violet 4.0.0 (one program: every address is the same in both mains; each function's words checked equal in both): the rest of Game
//   Freak's engine renderer (main+0xb4f000..0xb66000, with +0x260b0c4, +0x260be44 and +0x2652b60 outside it). gr_api_pal.c has its draw executor, binds, pass begin and
//   clears; this file has the material bake (the per-material command buffer), the state binds, the transform-feedback draw, the render targets, copies, counters,
//   the pass's frame begin and the command buffers' life (creation, memory, finalize). Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000:
//   every number here is a MAIN offset), not the decompile.
//
// One host function per game function for both stages. Every NVN operation is either gr's typed command (when the command buffer records into a gr list, DM_GR=2:
//   gr_nvn_put) where it means exactly what NVN's call means, or NVNCALL (DM_GR=2: the host's own implementation, called directly, which records into the same list;
//   else the SDK's direct table slot main+0x475cxxx, as the game called it through its GOT main+0x46e0bd0..0x46e1fxx). Calls of other game functions stay calls (GR_FN):
//   the hooked ones reach their host versions.
//
// The record context ctx (on the game's stack, 0x5e8 bytes, 8 mod 16): +0x00 the engine G (the object with the pools: +0x6100 the command buffer manager, +0x6120 the
//   program table, +0x61c0 / +0x61e0 / +0x6200 / +0x6240 / +0x6260 the polygon / multisample / depth-stencil / channel-mask / blend state tables, +0x6140 / +0x6160 the
//   texture / sampler pools, +0x62b8.. the shader scratch memory), +0x08 the command buffer object, +0x10 a flag, +0x18 / +0x20 the frame begin's output slot, +0x28 the
//   NVNcommandBuffer (the same object: a command buffer object starts with its NVNcommandBuffer, +0xa0 its last handle), +0x30 / +0x70 the 8 colour textures / views,
//   +0xb0 / +0xb8 the depth texture / view, +0xc0 a flag, +0xc4 the 8 viewports, +0x144 the 8 scissors, +0x1c4.. the depth bounds, +0x1d0 depth clamp, +0x300.. the
//   transform feedback control buffer, +0x318.. its 4 buffers, +0x378 the primitive, +0x380.. the state caches, +0x3b0.. the stencil values, +0x3c8 the colour state,
//   +0x3e8 the 8 blend states, +0x468 blend colour, +0x478 alpha ref, +0x47c polygon offset, +0x488 conservative raster; +0x490 the defaults D (0x150 bytes: references
//   {u8 valid; key} at +0x00 polygon, +0x10 depth-stencil, +0x20 colour, +0x30 channel mask, +0x40.. the 8 blends, +0x148 multisample; +0xc0 a flag with 8 scissors at +0xc4)
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);

#define PG_CB(ctx) (*(void **)((uint8_t *)(ctx) + 0x28))
#define U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define F32(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
// a C++ virtual call: the function at vtable + off
#define PG_V(obj, off, T) ((T)((*(void *const *const *)(void *)(obj))[(off) / 8]))

// The SDK's direct table slots (main+0x475ca10..; the GOT entries main+0x46e0bd0.. point at them), from the instructions' GOT loads
enum {
    PG_BEGIN_REC = 0x475d580, PG_END_REC = 0x475d588, PG_CALL_CMDS = 0x475d590, PG_BIND_PROGRAM = 0x475d5e0, PG_BIND_UBO = 0x475d5f8, PG_BIND_TEX = 0x475d638,
    PG_ST_VMASK = 0x475d7a8, PG_ST_WMASK = 0x475d7b0, PG_ST_REF = 0x475d7b8, PG_CONSERVATIVE = 0x475d800, PG_CONSERVATIVE_DILATE = 0x475d808,
    PG_POLY_OFFSET = 0x475d7d8, PG_DEPTH_CLAMP = 0x475d7f8, PG_DEPTH_BOUNDS = 0x475d758, PG_BIND_COLOR = 0x475d5b0, PG_SCISSORS = 0x475d748,
    PG_BLEND_COLOR = 0x475d7c0, PG_ALPHA_REF = 0x475d7e0, PG_BIND_BLEND = 0x475d5a0, PG_BIND_POLY = 0x475d5c0, PG_BIND_DS = 0x475d5c8, PG_BIND_CHMASK = 0x475d5a8,
    PG_BIND_MS = 0x475d5b8, PG_TF_BIND = 0x475d610, PG_RAST_DISCARD = 0x475d7f0, PG_TF_BEGIN = 0x475d688, PG_TF_END = 0x475d690, PG_DRAW_TF = 0x475d6a8,
    PG_SET_RT = 0x475d888, PG_COPY_T2T = 0x475d828, PG_COPY_B2T = 0x475d818, PG_COPY_T2B = 0x475d820, PG_COPY_B2B = 0x475d830, PG_REPORT_COUNTER = 0x475d860,
    PG_RESET_COUNTER = 0x475d868, PG_CLEAR_DS = 0x475d710, PG_MULTI_ARRAYS_IND_COUNT = 0x475d6e8, PG_MULTI_ELEM_IND_COUNT = 0x475d6f0, PG_DRAW_ARRAYS_IND = 0x475d6d8,
    PG_DOWNSAMPLE = 0x475d8a0, PG_BARRIER = 0x475d8c0, PG_TEX_POOL = 0x475d8d8, PG_SMP_POOL = 0x475d8e0, PG_SCRATCH = 0x475d8e8, PG_ADD_CMD_MEM = 0x475d540,
    PG_ADD_CTL_MEM = 0x475d548, PG_INITIALIZE = 0x475d510, PG_FINALIZE = 0x475d518, PG_MEM_CALLBACK = 0x475d528, PG_MEM_CALLBACK_DATA = 0x475d530,
    PG_DEV_GET_INTEGER = 0x475ca48, PG_BUF_ADDRESS = 0x475ce50, PG_BUF_SIZE = 0x475ce78,
};
#define PGN(slot, name, T) NVNCALL(slot, nvnCommandBuffer##name, T)

// ---------- small helpers (gr_api_pal.c's are static there: these are copies) ----------
// a resource reference r (+0x70 its owner, +0x30 its key) to its entry {u8 valid; obj}: main+0xbcbbb0(*(owner + 0x110), r + 0x30)
static const uint8_t *paleg_res(const uint8_t *r) {
    return GR_FN(0xbcbbb0, const uint8_t *(*)(void *, const uint8_t *))(*(void *const *)(*(const uint8_t *const *)(r + 0x70) + 0x110), r + 0x30);
}
static uint64_t paleg_buf_address(void *nb) { return NVNCALL(PG_BUF_ADDRESS, nvnBufferGetAddress, uint64_t (*)(void *))(nb); }   // (a query)
static uint64_t paleg_buf_size(void *nb) { return NVNCALL(PG_BUF_SIZE, nvnBufferGetSize, uint64_t (*)(void *))(nb); }            // (a query)
// a stage bit to NVN's stage as the game's code does (1 vertex 0, 4 geometry 2, 8 tess control 3, 0x10 tess evaluation 4, 0x20 compute 5, any other 1: its table
//   main+0x3bbf080 by ror(bit - 4, 2))
static uint32_t paleg_stage(uint32_t bit) {
    switch (bit) { case 1: return 0; case 4: return 2; case 8: return 3; case 0x10: return 4; case 0x20: return 5; default: return 1; }
}
static void paleg_put_ubo(uint8_t *ctx, uint32_t st, int32_t slot, uint64_t a, uint64_t n) {
    void *cb = PG_CB(ctx); grc_buf *g = gr_nvn_put(cb, GRC_CONSTANT_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, n };
    else PGN(PG_BIND_UBO, BindUniformBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, n);
}
static void paleg_put_texture(uint8_t *ctx, uint32_t st, int32_t slot, uint64_t h) {
    void *cb = PG_CB(ctx); grc_tex *g = gr_nvn_put(cb, GRC_TEXTURE, sizeof *g);
    if (g) *g = (grc_tex){ slot, (int32_t)st, h };
    else PGN(PG_BIND_TEX, BindTexture, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);
}
static void paleg_put_program(uint8_t *ctx, const void *prog, int32_t stages) {
    void *cb = PG_CB(ctx); grc_program *g = gr_nvn_put(cb, GRC_PROGRAM, sizeof *g);
    if (g) { g->prog = prog; g->stages = stages; }
    else PGN(PG_BIND_PROGRAM, BindProgram, void (*)(void *, const void *, int32_t))(cb, prog, stages);
}
static void paleg_put_scissors(void *cb, int32_t first, int32_t n, const int32_t *r) {   // GRC_SCISSOR is NVN's scissor 0 alone: exactly SetScissors(0, 1, r)
    grc_scissor *g = first == 0 && n == 1 ? gr_nvn_put(cb, GRC_SCISSOR, sizeof *g) : NULL;
    if (g) { memcpy(g, r, 16); return; }
    PGN(PG_SCISSORS, SetScissors, void (*)(void *, int32_t, int32_t, const int32_t *))(cb, first, n, r);
}
static void paleg_begin_recording(void *cbo) { PGN(PG_BEGIN_REC, BeginRecording, void (*)(void *))(cbo); }
static uint64_t paleg_end_recording(void *cb) { return PGN(PG_END_REC, EndRecording, uint64_t (*)(void *))(cb); }
// the uniform buffer of an owner (+0x118 stage bits, +0x11c slot, +0x120 a reference) for each stage bit (the frame begin's and the material call's, inlined there)
static void paleg_owner_ubo(uint8_t *ctx, const uint8_t *own) {
    const uint8_t *u = PTR(own, 0x120); if (!u) return;
    uint32_t bits = U32(own, 0x118); int32_t slot = I32(own, 0x11c);
    const uint8_t *r = paleg_res(u);
    if (!r[0] || !bits) return;
    void *nb = PTR(PTR(r, 8), 0x20);
    for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1)   // (the game's loop goes on while bit <= bits: with bit 31 set it would never end; bit 0 ends it here)
        if (bits & bit) { uint32_t st = paleg_stage(bit); uint64_t a = paleg_buf_address(nb); paleg_put_ubo(ctx, st, slot, a, paleg_buf_size(nb)); }
}

// the game's OS calls (PLT stubs): GetCurrentThread, WaitLightEvent, SignalLightEvent, GetTlsValue, abort, AbortImpl, __throw_length_error, __next_prime,
//   __cxa_guard_acquire / _release; main+0x190 registers a static's destructor (__cxa_atexit), main+0xf538c0 allocates a TLS slot
#define PG_THREAD()   GR_FN(0x343c290, uint64_t (*)(void))()
#define PG_WAIT(e)    GR_FN(0x343e5d0, void (*)(void *))(e)
#define PG_SIGNAL(e)  GR_FN(0x343e5e0, void (*)(void *))(e)
#define PG_ABORT()    GR_FN(0x343c640, void (*)(void))()
typedef unsigned __int128 pg_u128;

// the per-thread allocator scope (a TLS slot main+0x4765a30, made once under the guard main+0x4765a38): 16 allocators and a count at +0x80. The containers push their
//   allocator around an element's construction
static uint8_t *paleg_tls_scope(void) {
    uint8_t *guard = g_gr_main + 0x4765a38;
    if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int (*)(void *))(guard)) {
        GR_FN(0xf538c0, void (*)(void *, void *))(g_gr_main + 0x4765a30, g_gr_main + 0x27bf190);
        GR_FN(0x190, int (*)(void *, void *, void *))(*(void **)(g_gr_main + 0x46d3900), g_gr_main + 0x4765a30, g_gr_main + 0x4383000);
        GR_FN(0x343cf20, void (*)(void *))(guard);
    }
    return GR_FN(0x343da20, uint8_t *(*)(uint32_t))(U32(g_gr_main, 0x4765a30));
}
static void paleg_scope_push(uint8_t *t, void *a) { uint64_t n = U64(t, 0x80); if (n >= 16) PG_ABORT(); ((void **)t)[n] = a; U64(t, 0x80) = U64(t, 0x80) + 1; }
static void paleg_scope_pop(uint8_t *t) { U64(t, 0x80) = U64(t, 0x80) - 1; }

// a libc++ split buffer {first, begin, end, cap, allocator reference} (its destructors main+0xb54884 / +0xb546f8 free the old storage)
typedef struct { uint64_t first, begin, end, cap; void *alloc; } pg_split;
typedef struct { uint64_t q[4]; } pg_r32;   // a 32-byte value returned through x8
typedef struct { uint64_t ok; void *c; } pg_pair;   // a 16-byte value returned in x0 / x1

// ---------- the record context ----------
enum { PG_CTX = 0x5e8 };
// the game's initialisation (the bake, the frame begin and +0xb64f10 do the same, the bake and +0xb64f10 with the defaults at +0x490 zeroed too): every other byte
//   the game zeroes is zero here, and the bytes it leaves unset are zero too
static uint8_t *paleg_ctx_init(uint8_t *buf, uint8_t *G) {   // buf: PG_CTX + 24 bytes, 16-aligned
    uint8_t *ctx = buf + 8; memset(ctx, 0, PG_CTX);
    *(uint8_t **)ctx = G;
    U32(ctx, 0x2d8) = 2; U32(ctx, 0x2f0) = 1; U32(ctx, 0x378) = 4;
    U64(ctx, 0x3b0) = U64(ctx, 0x3b8) = U64(ctx, 0x3c0) = ~0ull;
    F32(ctx, 0x468) = -1.0f; F32(ctx, 0x478) = -1.0f; F32(ctx, 0x47c) = 1.0f; F32(ctx, 0x480) = 1.0f;
    return ctx;
}

// ---------- the state binds, read from the instructions ----------
// a state reference e {u8 valid; key} against its cache c: when they differ (both valid and another key, or only one valid) the cache takes it; 1 when it is to be bound
static int paleg_ref_update(uint8_t *c, const uint8_t *e) {
    if (c[0] && e[0]) { if (U64(c, 8) == U64(e, 8)) return 0; }
    else if (!(c[0] | e[0])) return 0;
    memcpy(c, e, 16);
    return e[0] != 0;
}
// a state from one of G's tables (tab: begin +0, end +8, 32-byte entries whose first word is the NVN state; +0x40 {owner thread; readers} taken shared, +0x50 its
//   LightEvent): readers + 1 (waiting while another thread owns it), the entry by the reference's key (NULL when invalid or past the end), readers - 1, signal
static void *paleg_state_get(uint8_t *tab, const uint8_t *ref) {
    pg_u128 *lk = (pg_u128 *)(void *)(tab + 0x40); void *ev = tab + 0x50;
    uint64_t me = PG_THREAD();
    pg_u128 cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) {
        uint64_t owner = (uint64_t)cur;
        if (owner && owner != me) { PG_WAIT(ev); cur = __atomic_load_n(lk, __ATOMIC_RELAXED); continue; }
        pg_u128 want = ((pg_u128)((uint64_t)(cur >> 64) + 1) << 64) | owner;
        if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    void *st = NULL;
    if (ref[0]) {
        const uint8_t *b = PTR(tab, 0), *e = PTR(tab, 8); uint64_t i = U64(ref, 8);
        if (i < (uint64_t)((int64_t)(e - b) >> 5)) st = *(void *const *)(b + 32 * i);
    }
    cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) {
        pg_u128 want = ((pg_u128)((uint64_t)(cur >> 64) - 1) << 64) | (uint64_t)cur;
        if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    PG_SIGNAL(ev);
    return st;
}
#define PG_G(ctx) (*(uint8_t **)(ctx))
// main+0xb52430 BindPolygonState: cache ctx+0x380, table G+0x61c0
void paleg_bind_polygon(uint8_t *ctx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x380, ref)) return;
    void *s = paleg_state_get(PTR(PG_G(ctx), 0x61c0), ref);
    PGN(PG_BIND_POLY, BindPolygonState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// main+0xb52644 BindDepthStencilState: cache ctx+0x3a0, table G+0x6200
void paleg_bind_depth_stencil(uint8_t *ctx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x3a0, ref)) return;
    void *s = paleg_state_get(PTR(PG_G(ctx), 0x6200), ref);
    PGN(PG_BIND_DS, BindDepthStencilState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// main+0xb52858 BindChannelMaskState: cache ctx+0x3d8, table G+0x6240
void paleg_bind_channel_mask(uint8_t *ctx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x3d8, ref)) return;
    void *s = paleg_state_get(PTR(PG_G(ctx), 0x6240), ref);
    PGN(PG_BIND_CHMASK, BindChannelMaskState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// main+0xb52a6c BindMultisampleState: cache ctx+0x390, table G+0x61e0
void paleg_bind_multisample(uint8_t *ctx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x390, ref)) return;
    void *s = paleg_state_get(PTR(PG_G(ctx), 0x61e0), ref);
    PGN(PG_BIND_MS, BindMultisampleState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// main+0xb51cd4 BindBlendState(ctx, index, reference): cache ctx+0x3e8 + 16 x index, table G+0x6260
void paleg_bind_blend(uint8_t *ctx, uint32_t idx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x3e8 + 16 * (uint64_t)idx, ref)) return;
    void *s = paleg_state_get(PTR(PG_G(ctx), 0x6260), ref);
    PGN(PG_BIND_BLEND, BindBlendState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// the colour state (inlined in +0xb51134 and +0xb56860): cache ctx+0x3c8, the state main+0xb52c80(G, reference)
static void paleg_color_state(uint8_t *ctx, const uint8_t *ref) {
    if (!paleg_ref_update(ctx + 0x3c8, ref)) return;
    void *s = GR_FN(0xb52c80, void *(*)(void *, const uint8_t *))(PG_G(ctx), ref);
    PGN(PG_BIND_COLOR, BindColorState, void (*)(void *, const void *))(PG_CB(ctx), s);
}
// main+0xb51b1c (st, ctx, def): blend colour st+0x190..+0x19c (cached ctx+0x468; set when any differs), alpha ref st+0xd0 (cached ctx+0x478), then the 8 blend states
//   st+0x110 + 16 x k (the default def + 16 x k when its byte is 0)
void paleg_blend_color(const uint8_t *st, uint8_t *ctx, const uint8_t *def) {
    float c0 = F32(st, 0x190), c1 = F32(st, 0x194), c2 = F32(st, 0x198), c3 = F32(st, 0x19c);
    if (F32(ctx, 0x468) != c0 || F32(ctx, 0x46c) != c1 || F32(ctx, 0x470) != c2 || F32(ctx, 0x474) != c3) {
        F32(ctx, 0x468) = c0; F32(ctx, 0x46c) = c1; F32(ctx, 0x470) = c2; F32(ctx, 0x474) = c3;
        PGN(PG_BLEND_COLOR, SetBlendColor, void (*)(void *, const float *))(PG_CB(ctx), (const float *)(ctx + 0x468));
    }
    float ar = F32(st, 0xd0);
    if (F32(ctx, 0x478) != ar) { F32(ctx, 0x478) = ar; PGN(PG_ALPHA_REF, SetAlphaRef, void (*)(void *, float))(PG_CB(ctx), ar); }
    for (uint32_t k = 0; k < 8; k++)
        GR_FN(0xb51cd4, void (*)(uint8_t *, uint32_t, const uint8_t *))(ctx, k, st[0x110 + 0x10 * k] ? st + 0x110 + 0x10 * k : def + 0x10 * k);
}
// main+0xb51134 (st, ctx, def): the material's whole state, each part from st when its valid byte is set, else from the defaults def. Polygon (st+0 / def+0); polygon
//   offset clamp st+0x30..+0x38 when *(st+0x10)+0xc (cached ctx+0x47c); depth clamp st+0x44 (cached ctx+0x1d0); depth-stencil (st+0x48 / def+0x10); depth bounds st+0x80
//   with st+0x78 / +0x7c (cached ctx+0x1c4..); stencil value masks, masks and refs st+0x84..+0x98 front / back (cached ctx+0x3b0..+0x3c4); conservative raster st+0x3d
//   (always set; ctx+0x488) with its dilate st+0x40; colour (st+0xa0 / def+0x20); channel mask (st+0xd8 / def+0x30); +0xb51b1c (def+0x40); scissors st+0x1a0..+0x1a8
//   (20 bytes {index; x, y, w, h}, each into ctx+0x144 + 16 x index) or, with none, def's 8 when def+0xc0 and they differ from ctx's; multisample (st+0x1d8 / def+0x148)
void paleg_state(const uint8_t *st, uint8_t *ctx, const uint8_t *def) {
    GR_FN(0xb52430, void (*)(uint8_t *, const uint8_t *))(ctx, st[0] ? st : def);
    const uint8_t *po = PTR(st, 0x10);
    if (po && U32(po, 0xc)) {
        float f = F32(st, 0x30), u = F32(st, 0x34), cl = F32(st, 0x38);
        if (F32(ctx, 0x47c) != f || F32(ctx, 0x480) != u || F32(ctx, 0x484) != cl) {
            F32(ctx, 0x47c) = f; F32(ctx, 0x480) = u; F32(ctx, 0x484) = cl;
            PGN(PG_POLY_OFFSET, SetPolygonOffsetClamp, void (*)(void *, float, float, float))(PG_CB(ctx), f, u, cl);
        }
    }
    uint8_t dc = st[0x44];
    if (ctx[0x1d0] != dc) { ctx[0x1d0] = dc; PGN(PG_DEPTH_CLAMP, SetDepthClamp, void (*)(void *, uint32_t))(PG_CB(ctx), dc); }
    GR_FN(0xb52644, void (*)(uint8_t *, const uint8_t *))(ctx, st[0x48] ? st + 0x48 : def + 0x10);
    uint8_t db = st[0x80]; float b0 = F32(st, 0x78), b1 = F32(st, 0x7c);
    if (ctx[0x1c4] != db || (db && (F32(ctx, 0x1c8) != b0 || F32(ctx, 0x1cc) != b1))) {
        ctx[0x1c4] = db; F32(ctx, 0x1c8) = b0; F32(ctx, 0x1cc) = b1;
        PGN(PG_DEPTH_BOUNDS, SetDepthBounds, void (*)(void *, uint32_t, float, float))(PG_CB(ctx), db, b0, b1);
    }
    static const struct { uint16_t src, cache; } k_st[3] = { { 0x84, 0x3b0 }, { 0x8c, 0x3b4 }, { 0x94, 0x3b8 } };
    for (int k = 0; k < 3; k++) for (int face = 0; face < 2; face++) {   // (face 1 front, 2 back; the back's cache 0xc further)
        uint32_t v = U32(st, k_st[k].src + 4 * face); uint32_t *c = &U32(ctx, k_st[k].cache + 0xc * face);
        if (*c == v) continue;
        void *cb = PG_CB(ctx);
        if (k == 0) PGN(PG_ST_VMASK, SetStencilValueMask, void (*)(void *, uint32_t, uint32_t))(cb, 1 + face, v);
        else if (k == 1) PGN(PG_ST_WMASK, SetStencilMask, void (*)(void *, uint32_t, uint32_t))(cb, 1 + face, v);
        else PGN(PG_ST_REF, SetStencilRef, void (*)(void *, uint32_t, uint32_t))(cb, 1 + face, v);
        *c = v;
    }
    uint8_t cr = st[0x3d];
    PGN(PG_CONSERVATIVE, SetConservativeRasterEnable, void (*)(void *, uint32_t))(PG_CB(ctx), cr);
    ctx[0x488] = cr;
    if (cr) PGN(PG_CONSERVATIVE_DILATE, SetConservativeRasterDilate, void (*)(void *, float))(PG_CB(ctx), F32(st, 0x40));
    paleg_color_state(ctx, st[0xa0] ? st + 0xa0 : def + 0x20);
    GR_FN(0xb52858, void (*)(uint8_t *, const uint8_t *))(ctx, st[0xd8] ? st + 0xd8 : def + 0x30);
    GR_FN(0xb51b1c, void (*)(const uint8_t *, uint8_t *, const uint8_t *))(st, ctx, def + 0x40);
    const uint8_t *e = PTR(st, 0x1a0), *end = PTR(st, 0x1a8);
    if (e != end) {
        for (; e != end; e += 0x14) {
            uint32_t idx = U32(e, 0); uint8_t *s = ctx + 0x144 + 16 * (uint64_t)idx;
            memcpy(s, e + 4, 8); U32(s, 8) = U32(e, 0xc); U32(s, 0xc) = U32(e, 0x10);
            paleg_put_scissors(PG_CB(ctx), (int32_t)idx, 1, (const int32_t *)s);
        }
    } else if (def[0xc0] && memcmp(ctx + 0x144, def + 0xc4, 0x80)) {
        memcpy(ctx + 0x144, def + 0xc4, 0x80);
        paleg_put_scissors(PG_CB(ctx), 0, 8, (const int32_t *)(ctx + 0x144));
    }
    GR_FN(0xb52a6c, void (*)(uint8_t *, const uint8_t *))(ctx, st[0x1d8] ? st + 0x1d8 : def + 0x148);
}
// main+0xb56860 (unused, ctx, def): the defaults alone: polygon, depth-stencil, colour, channel mask, the 8 blends (def+0x40 + 16 x k), multisample
void paleg_state_defaults(void *unused, uint8_t *ctx, const uint8_t *def) {
    (void)unused;
    GR_FN(0xb52430, void (*)(uint8_t *, const uint8_t *))(ctx, def);
    GR_FN(0xb52644, void (*)(uint8_t *, const uint8_t *))(ctx, def + 0x10);
    paleg_color_state(ctx, def + 0x20);
    GR_FN(0xb52858, void (*)(uint8_t *, const uint8_t *))(ctx, def + 0x30);
    for (uint32_t k = 0; k < 8; k++) GR_FN(0xb51cd4, void (*)(uint8_t *, uint32_t, const uint8_t *))(ctx, k, def + 0x40 + 0x10 * k);
    GR_FN(0xb52a6c, void (*)(uint8_t *, const uint8_t *))(ctx, def + 0x148);
}

// ---------- the material bake (main+0xb4fa44), read from the instructions ----------
// (mat, G, frame). mat+0x248 takes the frame (an atomic exchange): the same frame again does nothing. Then main+0xb50264(*(e + 8), 0) for each 16-byte entry of
//   mat+0x68..+0x70 and mat+0xa0..+0xa8; main+0xb59b80 for each of mat+0x2e8 + 0x20 x k (k < 10, set) when mat+0x428 >= 1; mat+0x251 marks every buffer entry dirty.
//   The buffer entries mat+0x208..+0x210 (24 bytes {valid; command buffer object; dirty}): this frame's (frame & 1 for two, else frame % n) into mat+0x240, made by
//   main+0xb53d38(G+0x6100, {G+8, G+0x6098, G+0x10}) when not valid (mat+0x200 = G). Not dirty with no callback mat+0x260: nothing more. Else main+0xb504ec, the context
//   (above), the object's memory (+0x140 = 0, +0xb50980, +0xb50d00), BeginRecording; +0xb5030c; the state (mat+0x180: +0xb51134, else mat+0x1c0: +0xb56860); the pass
//   begin (mat+0x48: +0xb515a4); textures (+0xb50644); images (mat+0x148..+0x150, 16 bytes {bits; slot; reference}: +0xb578d0); buffers (+0xb507dc); vertex input
//   (mat+0x1a0: +0xb51920); the draw (mat+0x1c0: its programs, 48 bytes {stages; ..; +8 a program reference}: BindProgram(the program main+0xb516a0(G+0x6120, ref)
//   gives {program; ..; +0x10 its stages}, the entry's stages or else its own), or (NULL, stages or 0x3f) when not valid; then +0xb52e20 with a capture d+0x38, else
//   +0xb51ef8); mat+0x1e0: +0xb53b6c; the callback mat+0x260(mat+0x280, the entry) into mat+0x2e0; +0xb503fc; EndRecording into the object's +0xa0; not dirty
void paleg_bake(uint8_t *mat, uint8_t *G, uint64_t frame) {
    if (__atomic_exchange_n((uint64_t *)(mat + 0x248), frame, __ATOMIC_ACQ_REL) == frame) return;
    for (const uint8_t *e = PTR(mat, 0x68), *end = PTR(mat, 0x70); e != end; e += 0x10) GR_FN(0xb50264, void (*)(void *, uint32_t))(PTR(e, 8), 0);
    for (const uint8_t *e = PTR(mat, 0xa0), *end = PTR(mat, 0xa8); e != end; e += 0x10) GR_FN(0xb50264, void (*)(void *, uint32_t))(PTR(e, 8), 0);
    if (I32(mat, 0x428) >= 1)
        for (int k = 0; k < 10; k++) { void *p = PTR(mat, 0x2e8 + 0x20 * k); if (p) GR_FN(0xb59b80, void (*)(void *))(p); }
    if (mat[0x251]) { for (uint8_t *e = PTR(mat, 0x208), *end = PTR(mat, 0x210); e != end; e += 0x18) e[0x10] = 1; mat[0x251] = 0; }
    uint8_t *b = PTR(mat, 0x208); int64_t d = PTR(mat, 0x210) - b; uint32_t i;
    if (d == 0x30) i = (uint32_t)(frame & 1);
    else { uint64_t n = (uint64_t)(d >> 3) * 0xaaaaaaaaaaaaaaabull; i = n ? (uint32_t)(frame % n) : (uint32_t)frame; }   // (a udiv by 0 gives 0 on the CPU)
    U32(mat, 0x240) = i;
    if (!b[(uint64_t)i * 0x18]) {
        PTR(mat, 0x200) = G;
        uint64_t args[3] = { U64(G, 8), U64(G, 0x6098), (uint64_t)(uintptr_t)(G + 0x10) };
        pg_pair r = GR_FN(0xb53d38, pg_pair (*)(void *, uint64_t *))(PTR(G, 0x6100), args);
        uint8_t *e = PTR(mat, 0x208) + (uint64_t)U32(mat, 0x240) * 0x18; U64(e, 0) = r.ok; PTR(e, 8) = r.c;
        i = U32(mat, 0x240); b = PTR(mat, 0x208);
    }
    if (!b[(uint64_t)i * 0x18 + 0x10] && !PTR(mat, 0x260)) return;
    GR_FN(0xb504ec, void (*)(uint8_t *, uint8_t *))(mat, G);
    _Alignas(16) uint8_t buf[PG_CTX + 24]; uint8_t *ctx = paleg_ctx_init(buf, G), *def = ctx + 0x490;
    uint8_t *e = PTR(mat, 0x208) + (uint64_t)U32(mat, 0x240) * 0x18; uint8_t *cbo = PTR(e, 8);
    if (!e[0]) return;
    U64(cbo, 0x140) = 0;
    GR_FN(0xb50980, void (*)(void *))(cbo); GR_FN(0xb50d00, void (*)(void *))(cbo);
    PTR(ctx, 8) = cbo;
    if (!cbo) return;
    PTR(ctx, 0x28) = cbo;
    paleg_begin_recording(cbo);
    GR_FN(0xb5030c, void (*)(uint8_t *, uint8_t *))(mat, ctx);
    if (PTR(mat, 0x180)) GR_FN(0xb51134, void (*)(const uint8_t *, uint8_t *, const uint8_t *))(PTR(mat, 0x180), ctx, def);
    else if (PTR(mat, 0x1c0)) GR_FN(0xb56860, void (*)(void *, uint8_t *, const uint8_t *))(NULL, ctx, def);
    if (PTR(mat, 0x48)) GR_FN(0xb515a4, void (*)(const uint8_t *, uint8_t *, uint8_t *))(PTR(mat, 0x48), G, ctx);
    GR_FN(0xb50644, void (*)(const uint8_t *, uint8_t *))(mat, ctx);
    for (const uint8_t *im = PTR(mat, 0x148), *end = PTR(mat, 0x150); im != end; im += 0x10) {
        const uint8_t *ref = PTR(im, 8); if (!ref) continue;
        const uint8_t *r = paleg_res(ref);
        GR_FN(0xb578d0, void (*)(uint8_t *, uint32_t, int32_t, const uint8_t *))(ctx, U32(im, 0), I32(im, 4), r);
    }
    GR_FN(0xb507dc, void (*)(const uint8_t *, uint8_t *))(mat, ctx);
    if (PTR(mat, 0x1a0)) GR_FN(0xb51920, void (*)(const uint8_t *, uint8_t *))(mat, ctx);
    const uint8_t *dr = PTR(mat, 0x1c0);
    if (dr) {
        for (const uint8_t *p = PTR(dr, 0), *end = PTR(dr, 8); p != end; p += 0x30) {
            int32_t st = I32(p, 0);
            if (!p[8]) { paleg_put_program(ctx, NULL, st ? st : 0x3f); continue; }
            const uint8_t *r = GR_FN(0xb516a0, const uint8_t *(*)(void *, const uint8_t *))(PTR(PG_G(ctx), 0x6120), p + 8);
            paleg_put_program(ctx, *(void *const *)r, st ? st : I32(r, 0x10));
        }
        if (PTR(dr, 0x38)) GR_FN(0xb52e20, void (*)(const uint8_t *, uint8_t *))(dr, ctx);
        else GR_FN(0xb51ef8, void (*)(const uint8_t *, uint8_t *))(dr, ctx);
    }
    if (PTR(mat, 0x1e0)) GR_FN(0xb53b6c, void (*)(void *, uint8_t *))(PTR(mat, 0x1e0), ctx);
    uint32_t (*cbk)(void *, void *) = (uint32_t (*)(void *, void *))(void *)PTR(mat, 0x260);
    if (cbk) {
        uint8_t *en = PTR(mat, 0x208) + (uint64_t)U32(mat, 0x240) * 0x18; uint64_t copy[2]; memcpy(copy, en, 16);
        U32(mat, 0x2e0) = cbk(mat + 0x280, copy);
    }
    GR_FN(0xb503fc, void (*)(uint8_t *, uint8_t *))(mat, ctx);
    uint64_t h = paleg_end_recording(PTR(ctx, 0x28));
    U64(PTR(ctx, 8), 0xa0) = h;
    (PTR(mat, 0x208) + (uint64_t)U32(mat, 0x240) * 0x18)[0x10] = 0;
}

// ---------- the transform-feedback draw (main+0xb52e20) and DrawTransformFeedback (main+0xb59d54) ----------
// tfo = d+0x38. Its control buffer (reference tfo+0x20; cached in ctx+0x300 {valid; obj}, its address ctx+0x310) taken anew when its entry is valid and not the cached
//   one. tfo+0x28 set: +0xb59d54 and nothing more. Else the buffers tfo+0x00..+0x18 (cached in ctx+0x318 + 16 x k): when the entry differs from the cache, BindTransform
//   FeedbackBuffer(k, its address, its size) if valid, and the cache takes it; then rasterizer discard tfo+0x29, begin, the draw (main+0xb51ef8), end, discard off
static void paleg_put_rast_discard(uint8_t *ctx, uint8_t on) {
    void *cb = PG_CB(ctx); grc_rast_discard *g = gr_nvn_put(cb, GRC_RAST_DISCARD, sizeof *g);
    if (g) g->on = on != 0;
    else PGN(PG_RAST_DISCARD, SetRasterizerDiscard, void (*)(void *, uint32_t))(cb, on);
}
static void paleg_put_tf_state(uint8_t *ctx, int32_t what, uint64_t ctl) {
    void *cb = PG_CB(ctx); grc_tf_state *g = gr_nvn_put(cb, GRC_TF_STATE, sizeof *g);
    if (g) { *g = (grc_tf_state){ what, 0, ctl }; return; }
    if (what) PGN(PG_TF_END, EndTransformFeedback, void (*)(void *, uint64_t))(cb, ctl);
    else PGN(PG_TF_BEGIN, BeginTransformFeedback, void (*)(void *, uint64_t))(cb, ctl);
}
void paleg_tf_draw(const uint8_t *d, uint8_t *ctx) {
    const uint8_t *r = paleg_res(PTR(PTR(d, 0x38), 0x20));
    if (r[0] && !(ctx[0x300] && U64(ctx, 0x308) == U64(r, 8))) { U64(ctx, 0x310) = paleg_buf_address(PTR(PTR(r, 8), 0x20)); memcpy(ctx + 0x300, r, 16); }
    if (PTR(d, 0x38)[0x28]) { GR_FN(0xb59d54, void (*)(uint8_t *))(ctx); return; }
    for (int k = 0; k < 4; k++) {
        const uint8_t *buf = PTR(PTR(d, 0x38), 8 * k); if (!buf) continue;
        const uint8_t *e = paleg_res(buf);
        if (!paleg_ref_update(ctx + 0x318 + 16 * k, e)) continue;   // (not bound: equal keys, both invalid, or the cache took an invalid entry)
        void *nb = PTR(PTR(e, 8), 0x20); uint64_t a = paleg_buf_address(nb), n = paleg_buf_size(nb);
        void *cb = PG_CB(ctx); grc_tf_bind *g = gr_nvn_put(cb, GRC_TF_BIND, sizeof *g);
        if (g) *g = (grc_tf_bind){ k, 0, a, n };
        else PGN(PG_TF_BIND, BindTransformFeedbackBuffer, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, k, a, n);
    }
    paleg_put_rast_discard(ctx, PTR(d, 0x38)[0x29]);
    paleg_put_tf_state(ctx, 0, U64(ctx, 0x310));
    GR_FN(0xb51ef8, void (*)(const uint8_t *, uint8_t *))(d, ctx);
    paleg_put_tf_state(ctx, 1, U64(ctx, 0x310));
    paleg_put_rast_discard(ctx, 0);
}
void paleg_draw_tf(uint8_t *ctx) {   // main+0xb59d54: DrawTransformFeedback(the primitive ctx+0x378, the control buffer ctx+0x310)
    PGN(PG_DRAW_TF, DrawTransformFeedback, void (*)(void *, uint32_t, uint64_t))(PG_CB(ctx), U32(ctx, 0x378), U64(ctx, 0x310));
}

// ---------- the render targets (main+0xb53978) ----------
// ps+0..+8: 40-byte colour entries {index; reference; +0x10 a level (>= 0: the entry main+0xbcc070(reference, level), else the resource's); +0x18 a view reference}:
//   the view (main+0xb56adc(G, +0x18) when its byte is set) into ctx+0x70 + 8 x index, the texture (obj+0x40, 0 when the entry is not valid or there is no reference)
//   into ctx+0x30 + 8 x index, with a full-size viewport (ctx+0xc4 + 16 x index: 0, 0, w, h as floats) and scissor (ctx+0x144 + ...: 0, 0, w, h) from obj+0x68 / +0x70;
//   ctx+0xc0 = 1. Then the depth (reference ps+0x38, view ps+0x40) into ctx+0xb0 / +0xb8, its size into viewport / scissor 0 when there is no colour 0; SetRenderTargets
//   (8, ctx+0x30, ctx+0x70, depth, depth view) between ctx+0xc0 = 1 and 0
static void paleg_full_view(uint8_t *ctx, uint64_t idx, const uint8_t *obj) {
    uint8_t *v = ctx + 0xc4 + 16 * idx, *s = ctx + 0x144 + 16 * idx;
    U64(v, 0) = 0; F32(v, 8) = (float)U64(obj, 0x68); F32(v, 0xc) = (float)U64(obj, 0x70);
    U64(s, 0) = 0; U32(s, 8) = (uint32_t)U64(obj, 0x68); U32(s, 0xc) = (uint32_t)U64(obj, 0x70);
}
void paleg_set_render_targets(const uint8_t *ps, uint8_t *ctx) {
    for (const uint8_t *e = PTR(ps, 0), *end = PTR(ps, 8); e != end; e += 0x28) {
        uint64_t idx = U32(e, 0); const uint8_t *ref = PTR(e, 8);
        if (!ref) {
            void *v = e[0x18] ? GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), e + 0x18) : NULL;
            PTR(ctx, 0x70 + 8 * idx) = v; U64(ctx, 0x30 + 8 * idx) = 0;
        } else {
            int32_t lv = I32(e, 0x10);
            const uint8_t *r = lv < 0 ? paleg_res(ref) : GR_FN(0xbcc070, const uint8_t *(*)(const uint8_t *, int32_t))(ref, lv);
            void *v = e[0x18] ? GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), e + 0x18) : NULL;
            PTR(ctx, 0x70 + 8 * idx) = v;
            if (r[0]) { const uint8_t *obj = PTR(r, 8); U64(ctx, 0x30 + 8 * idx) = U64(obj, 0x40); paleg_full_view(ctx, (uint32_t)(idx * 4) / 4, obj); }
            else U64(ctx, 0x30 + 8 * idx) = 0;
        }
        ctx[0xc0] = 1;
    }
    int dvalid = 0; const uint8_t *dobj = NULL;
    if (PTR(ps, 0x38)) { const uint8_t *r = paleg_res(PTR(ps, 0x38)); dvalid = r[0]; dobj = PTR(r, 8); }
    void *dv = ps[0x40] ? GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), ps + 0x40) : NULL;
    PTR(ctx, 0xb8) = dv;
    void *dt = NULL;
    if (dvalid) { dt = PTR(dobj, 0x40); PTR(ctx, 0xb0) = dt; if (!U64(ctx, 0x30)) paleg_full_view(ctx, 0, dobj); }
    else U64(ctx, 0xb0) = 0;
    ctx[0xc0] = 1;
    PGN(PG_SET_RT, SetRenderTargets, void (*)(void *, int32_t, const void *, const void *, const void *, const void *))(PG_CB(ctx), 8, ctx + 0x30, ctx + 0x70, dt, dv);
    ctx[0xc0] = 0;
}

// ---------- copies: entries {u8 valid; obj} (a texture's NVNtexture at obj+0x40, a buffer's NVNbuffer at obj+0x20), views by main+0xb56adc(G, view reference). A
//   region {x, y, z, w, h, d} becomes NVN's copy region {max(w, 0), max(h, 0), max(d, 0), x, y, z} as the game builds it (read from the instructions) ----------
static const void *paleg_obj(const uint8_t *e) { return e[0] ? PTR(e, 8) : NULL; }
static void paleg_region(int32_t *o, const int32_t *r) {
    o[0] = r[3] < 0 ? 0 : r[3]; o[1] = r[4] < 0 ? 0 : r[4]; o[2] = r[5] < 0 ? 0 : r[5]; o[3] = r[0]; o[4] = r[1]; o[5] = r[2];
}
// main+0xb56998 (ctx, src, src view, src region, dst, dst view, dst region, flags): CopyTextureToTexture
void paleg_copy_tex_tex(uint8_t *ctx, const uint8_t *src, const uint8_t *sview, const int32_t *sreg, const uint8_t *dst, const uint8_t *dview, const int32_t *dreg, int32_t flags) {
    const uint8_t *s = paleg_obj(src), *d = paleg_obj(dst); if (!s || !d) return;
    void *st = PTR(s, 0x40), *dt = PTR(d, 0x40); if (!st || !dt) return;
    void *sv = GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), sview);
    int32_t sr[6], dr[6]; paleg_region(sr, sreg);
    void *dv = GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), dview);
    paleg_region(dr, dreg);
    PGN(PG_COPY_T2T, CopyTextureToTexture, void (*)(void *, const void *, const void *, const int32_t *, const void *, const void *, const int32_t *, int32_t))
        (PG_CB(ctx), st, sv, sr, dt, dv, dr, flags);
}
// main+0xb59578 (ctx, src buffer, &offset, dst, dst view, region, flags): CopyBufferToTexture(the buffer's address + offset, ...)
void paleg_copy_buf_tex(uint8_t *ctx, const uint8_t *src, const uint64_t *off, const uint8_t *dst, const uint8_t *dview, const int32_t *reg, int32_t flags) {
    const uint8_t *s = paleg_obj(src), *d = paleg_obj(dst); if (!s || !d) return;
    void *sb = PTR(s, 0x20), *dt = PTR(d, 0x40); if (!sb || !dt) return;
    void *dv = GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), dview);
    int32_t r[6]; paleg_region(r, reg);
    void *cb = PG_CB(ctx); uint64_t a = paleg_buf_address(sb);
    PGN(PG_COPY_B2T, CopyBufferToTexture, void (*)(void *, uint64_t, const void *, const void *, const int32_t *, int32_t))(cb, *off + a, dt, dv, r, flags);
}
// main+0xb59da4 (ctx, src, src view, region, dst buffer, flags): CopyTextureToBuffer(..., the buffer's address)
void paleg_copy_tex_buf(uint8_t *ctx, const uint8_t *src, const uint8_t *sview, const int32_t *reg, const uint8_t *dst, int32_t flags) {
    const uint8_t *s = paleg_obj(src), *d = paleg_obj(dst); if (!s || !d) return;
    void *st = PTR(s, 0x40), *db = PTR(d, 0x20); if (!st || !db) return;
    void *sv = GR_FN(0xb56adc, void *(*)(void *, const uint8_t *))(PG_G(ctx), sview);
    int32_t r[6]; paleg_region(r, reg);
    void *cb = PG_CB(ctx); uint64_t a = paleg_buf_address(db);
    PGN(PG_COPY_T2B, CopyTextureToBuffer, void (*)(void *, const void *, const void *, const int32_t *, uint64_t, int32_t))(cb, st, sv, r, a, flags);
}
// main+0xb5a30c (ctx, src buffer, dst buffer, size, flags): CopyBufferToBuffer (the host ignores the flags: gr's GRC_COPY_BUFFER is the same)
void paleg_copy_buf_buf(uint8_t *ctx, const uint8_t *src, const uint8_t *dst, uint64_t size, int32_t flags) {
    const uint8_t *s = paleg_obj(src), *d = paleg_obj(dst); if (!s || !d) return;
    void *sb = PTR(s, 0x20), *db = PTR(d, 0x20); if (!sb || !db) return;
    void *cb = PG_CB(ctx); uint64_t a = paleg_buf_address(sb), b = paleg_buf_address(db);
    grc_copy_buffer *g = gr_nvn_put(cb, GRC_COPY_BUFFER, sizeof *g);
    if (g) *g = (grc_copy_buffer){ b, a, size };
    else PGN(PG_COPY_B2B, CopyBufferToBuffer, void (*)(void *, uint64_t, uint64_t, uint64_t, int32_t))(cb, a, b, size, flags);
}

// ---------- counters: q {+8 the counter type; +0x10 a buffer reference} ----------
// main+0xb59a3c (q, ctx): ReportCounter(type, 0x10 as 0, the buffer's address + 0x10) when its entry is valid with an object
void paleg_counter_end(const uint8_t *q, uint8_t *ctx) {
    uint32_t t = U32(q, 8); const uint8_t *r = paleg_res(PTR(q, 0x10));
    if (!r[0] || !PTR(r, 8)) return;
    void *nb = PTR(PTR(r, 8), 0x20); if (t == 0x10) t = 0;
    void *cb = PG_CB(ctx); uint64_t a = paleg_buf_address(nb);
    PGN(PG_REPORT_COUNTER, ReportCounter, void (*)(void *, uint32_t, uint64_t))(cb, t, a + 0x10);
}
// main+0xb59ac8 (q, ctx): ResetCounter(type) (+0xb59b6c) unless the type is 0 or 0x10, then ReportCounter(type, the buffer's address)
void paleg_counter_begin(const uint8_t *q, uint8_t *ctx) {
    uint32_t t = U32(q, 8);
    if (t != 0x10 && t != 0) GR_FN(0xb59b6c, void (*)(uint8_t *, uint32_t))(ctx, t);
    const uint8_t *r = paleg_res(PTR(q, 0x10));
    if (!r[0] || !PTR(r, 8)) return;
    void *nb = PTR(PTR(r, 8), 0x20); t = U32(q, 8);
    void *cb = PG_CB(ctx); uint64_t a = paleg_buf_address(nb);
    PGN(PG_REPORT_COUNTER, ReportCounter, void (*)(void *, uint32_t, uint64_t))(cb, t, a);
}
// main+0xb59b6c (ctx, type): ResetCounter
void paleg_reset_counter(uint8_t *ctx, uint32_t type) { PGN(PG_RESET_COUNTER, ResetCounter, void (*)(void *, uint32_t))(PG_CB(ctx), type); }

// main+0xb59d74 (ctx, value, mask): the stencil-only clear, ClearDepthStencil(0, depth mask off, value, mask) when a depth target is set (ctx+0xb0). (NOT in the hook
//   table: its first instruction is no prologue / ADRP. Its one caller is main+0xb53564, hooked as pale_pass_clear, which could call this instead of GR_FN(0xb59d74))
void paleg_stencil_clear(uint8_t *ctx, int32_t value, int32_t mask) {
    if (!PTR(ctx, 0xb0)) return;
    void *cb = PG_CB(ctx); grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) *g = (grc_clear_bound_ds){ 0.0f, 0, value, mask };
    else PGN(PG_CLEAR_DS, ClearDepthStencil, void (*)(void *, float, uint32_t, int32_t, int32_t))(cb, 0.0f, 0, value, mask);
}

// ---------- the indirect draws (main+0xb51ef8's helpers): entries {u8 valid; obj}, obj+0x20 the NVNbuffer ----------
// main+0xb5a258 (ctx, indirect, offset, count buffer, its offset, max draws, stride): MultiDrawArraysIndirectCount(ctx+0x378, ...)
void paleg_multi_arrays_ind_count(uint8_t *ctx, const uint8_t *ind, uint64_t off, const uint8_t *cnt, uint64_t coff, uint32_t maxn, uint32_t stride) {
    void *cb = PG_CB(ctx); uint32_t prim = U32(ctx, 0x378);
    uint64_t a = paleg_buf_address(PTR(paleg_obj(ind), 0x20)) + off;
    uint64_t c = paleg_buf_address(PTR(paleg_obj(cnt), 0x20)) + coff;
    PGN(PG_MULTI_ARRAYS_IND_COUNT, MultiDrawArraysIndirectCount, void (*)(void *, uint32_t, uint64_t, uint64_t, uint32_t, uint64_t))(cb, prim, a, c, maxn, stride);
}
// main+0xb5a3d8: the same with the index buffer (type ctx+0x2f0, address ctx+0x2f8): MultiDrawElementsIndirectCount
void paleg_multi_elements_ind_count(uint8_t *ctx, const uint8_t *ind, uint64_t off, const uint8_t *cnt, uint64_t coff, uint32_t maxn, uint32_t stride) {
    void *cb = PG_CB(ctx); uint32_t prim = U32(ctx, 0x378), it = U32(ctx, 0x2f0); uint64_t ib = U64(ctx, 0x2f8);
    uint64_t a = paleg_buf_address(PTR(paleg_obj(ind), 0x20)) + off;
    uint64_t c = paleg_buf_address(PTR(paleg_obj(cnt), 0x20)) + coff;
    PGN(PG_MULTI_ELEM_IND_COUNT, MultiDrawElementsIndirectCount, void (*)(void *, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint32_t, uint64_t))
        (cb, prim, it, ib, a, c, maxn, stride);
}
// main+0x260b0c4 (ctx, indirect, offset): DrawArraysIndirect(ctx+0x378, the buffer's address + offset)
void paleg_draw_arrays_ind(uint8_t *ctx, const uint8_t *ind, uint64_t off) {
    void *cb = PG_CB(ctx); uint32_t prim = U32(ctx, 0x378);
    uint64_t a = paleg_buf_address(PTR(paleg_obj(ind), 0x20));
    PGN(PG_DRAW_ARRAYS_IND, DrawArraysIndirect, void (*)(void *, uint32_t, uint64_t))(cb, prim, a + off);
}
// main+0x260be44 (ctx, src, dst): Downsample(the textures obj+0x40) when both are set. (NOT in the hook table: its first instruction is no prologue / ADRP; its callers
//   main+0xb610cc / +0xb61140 are in a function not ported here)
void paleg_downsample(uint8_t *ctx, const uint8_t *src, const uint8_t *dst) {
    const uint8_t *s = paleg_obj(src), *d = paleg_obj(dst); if (!s || !d) return;
    void *st = PTR(s, 0x40), *dt = PTR(d, 0x40); if (!st || !dt) return;
    PGN(PG_DOWNSAMPLE, Downsample, void (*)(void *, const void *, const void *))(PG_CB(ctx), st, dt);
}

// ---------- the pass's frame (main+0xb6035c), its material call (main+0xb60930) and texture list (main+0xb60b48), the material pass (main+0xb64f10) ----------
// main+0xb60b48 (m, ctx, t): m+0x110..+0x118, 32 bytes {bits; slot; reference; +0x10 the sampler}: a reference: main+0xb60ca8(ctx, bits, slot, its entry, +0x10, &t (a
//   fresh copy each time)); none: BindTexture(handle 0) for each stage bit
void paleg_bind_tex_list(const uint8_t *m, uint8_t *ctx, void *t) {
    for (const uint8_t *e = PTR(m, 0x110), *end = PTR(m, 0x118); e != end; e += 0x20) {
        uint32_t bits = U32(e, 0); int32_t slot = I32(e, 4); const uint8_t *ref = PTR(e, 8);
        if (ref) {
            const uint8_t *r = paleg_res(ref); void *tt = t;
            GR_FN(0xb60ca8, void (*)(uint8_t *, uint64_t, int32_t, const uint8_t *, const uint8_t *, void **))(ctx, bits, slot, r, e + 0x10, &tt);
            continue;
        }
        for (uint32_t bit = 1; bit && bit <= bits; bit <<= 1) if (bits & bit) paleg_put_texture(ctx, paleg_stage(bit), slot, 0);
    }
}
// main+0xb60930 (obj, ctx): obj+0x220 t: its n = +0x504 entries from +0x500 cleared (byte 16 x i and 0x280 + 16 x i), then +0xb60b48(obj+0x58, ctx, t); the material
//   obj+0x58's command buffer for its frame entry (CallCommands(1, its handle +0xa0, 0 for no object)) when valid; CallCommands(obj+0xd8..+0xe0); obj+0x28a: the owner's
//   uniform buffer
void paleg_call_material(uint8_t *obj, uint8_t *ctx) {
    uint8_t *t = PTR(obj, 0x220);
    if (t) {
        uint32_t n = U32(t, 0x504);
        for (uint32_t k = 0; k < n; k++) { t[16 * (uint64_t)(uint32_t)(k + U32(t, 0x500))] = 0; t[0x280 + 16 * (uint64_t)(uint32_t)(k + U32(t, 0x500))] = 0; }
        GR_FN(0xb60b48, void (*)(void *, uint8_t *, void *))(PTR(obj, 0x58), ctx, t);
    }
    uint8_t *m = PTR(obj, 0x58); uint8_t *e = PTR(m, 0x208) + (uint64_t)U32(m, 0x240) * 0x18;
    if (e[0]) {
        uint8_t *o = PTR(e, 8); uint64_t h = o ? U64(o, 0xa0) : 0;
        PGN(PG_CALL_CMDS, CallCommands, void (*)(void *, int32_t, const uint64_t *))(PG_CB(ctx), 1, &h);
    }
    const uint64_t *l = (const uint64_t *)PTR(obj, 0xd8);
    PGN(PG_CALL_CMDS, CallCommands, void (*)(void *, int32_t, const uint64_t *))(PG_CB(ctx), (int32_t)((uint64_t)(PTR(obj, 0xe0) - (uint8_t *)l) >> 3), l);
    if (obj[0x28a]) paleg_owner_ubo(ctx, PTR(obj, 0x30));
}
// main+0xb6035c (obj, out, slot, flags): obj+0x30 the owner (+0x30 G, +0x110 the frame, +0x90 a counter q); obj+0x158..+0x160 the frame entries (24 bytes, the index
//   into obj+0x190; made by main+0xb53d38 when not valid, obj+0x150 = G). The context with +0x18 / +0x20 the output and +0x10 flags[0]; the object's memory, BeginRecording;
//   flags[0]: the texture / sampler pools (*(G+0x6140) / *(G+0x6160) + 0xb0), the shader scratch memory (G+0x62c0 >= 0: the pool G+0x62b8's vt+0x80, offset G+0x62c0,
//   size G+0x62c8), then the counter's begin (as +0xb59ac8) and the owner's uniform buffer (after +0xb50264(its reference, 0)); barrier obj+0x244 when obj+0x240;
//   +0xb60930; barrier obj+0x24c when obj+0x248; +0xb60fc4 when obj+0x250 != +0x258; flags[1]: the counter's end (as +0xb59a3c); EndRecording into the object's +0xa0
//   and out+8's array [slot]; obj+0x98 = 0, obj+0xa8 = obj+0xa0, obj+0x28c = 0
void paleg_frame_begin(uint8_t *obj, uint8_t *out, uint32_t slot, const uint8_t *flags) {
    uint8_t *own = PTR(obj, 0x30); uint8_t *G = PTR(own, 0x30); uint64_t fc = U64(own, 0x110);
    uint8_t *b = PTR(obj, 0x158); int64_t d = PTR(obj, 0x160) - b; uint32_t i;
    if (d == 0x30) i = (uint32_t)(fc & 1);
    else { uint64_t n = (uint64_t)(d >> 3) * 0xaaaaaaaaaaaaaaabull; i = n ? (uint32_t)(fc % n) : (uint32_t)fc; }
    U32(obj, 0x190) = i;
    if (!b[(uint64_t)i * 0x18]) {
        PTR(obj, 0x150) = G;
        uint64_t args[3] = { U64(G, 8), U64(G, 0x6098), (uint64_t)(uintptr_t)(G + 0x10) };
        pg_pair r = GR_FN(0xb53d38, pg_pair (*)(void *, uint64_t *))(PTR(G, 0x6100), args);
        uint8_t *e = PTR(obj, 0x158) + (uint64_t)U32(obj, 0x190) * 0x18; U64(e, 0) = r.ok; PTR(e, 8) = r.c;
        G = PTR(PTR(obj, 0x30), 0x30);
    }
    _Alignas(16) uint8_t buf[PG_CTX + 24]; uint8_t *ctx = paleg_ctx_init(buf, G);
    uint8_t *e = PTR(obj, 0x158) + (uint64_t)U32(obj, 0x190) * 0x18; uint8_t *cbo = PTR(e, 8); uint8_t f0 = flags[0];
    PTR(ctx, 0x18) = out; U32(ctx, 0x20) = slot; ctx[0x10] = f0;
    if (!e[0]) return;
    U64(cbo, 0x140) = 0;
    GR_FN(0xb50980, void (*)(void *))(cbo); GR_FN(0xb50d00, void (*)(void *))(cbo);
    PTR(ctx, 8) = cbo;
    if (!cbo) return;
    PTR(ctx, 0x28) = cbo;
    paleg_begin_recording(cbo);
    if (f0) {
        uint8_t *g = PG_G(ctx);
        PGN(PG_TEX_POOL, SetTexturePool, void (*)(void *, const void *))(PG_CB(ctx), PTR(g, 0x6140) + 0xb0);
        PGN(PG_SMP_POOL, SetSamplerPool, void (*)(void *, const void *))(PG_CB(ctx), PTR(g, 0x6160) + 0xb0);
        if ((int64_t)U64(g, 0x62c0) >= 0) {
            void *po = PTR(g, 0x62b8); void *pool = po ? PG_V(po, 0x80, void *(*)(void *))(po) : NULL;
            PGN(PG_SCRATCH, SetShaderScratchMemory, void (*)(void *, const void *, uint64_t, uint64_t))(PG_CB(ctx), pool, U64(g, 0x62c0), U64(g, 0x62c8));
        }
    }
    if (flags[0]) {
        paleg_counter_begin(PTR(PTR(obj, 0x30), 0x90), ctx);   // (+0xb59ac8 inlined there)
        uint8_t *o2 = PTR(obj, 0x30);
        if (PTR(o2, 0x120)) { GR_FN(0xb50264, void (*)(void *, uint32_t))(PTR(o2, 0x120), 0); paleg_owner_ubo(ctx, o2); }
    }
    if (obj[0x240]) PGN(PG_BARRIER, Barrier, void (*)(void *, uint32_t))(PG_CB(ctx), U32(obj, 0x244));
    GR_FN(0xb60930, void (*)(uint8_t *, uint8_t *))(obj, ctx);
    if (obj[0x248]) PGN(PG_BARRIER, Barrier, void (*)(void *, uint32_t))(PG_CB(ctx), U32(obj, 0x24c));
    if (PTR(obj, 0x250) != PTR(obj, 0x258)) GR_FN(0xb60fc4, void (*)(uint8_t *, uint8_t *))(obj, ctx);
    if (flags[1]) paleg_counter_end(PTR(PTR(obj, 0x30), 0x90), ctx);   // (+0xb59a3c inlined there)
    uint8_t *o18 = PTR(ctx, 0x18); uint32_t sl = U32(ctx, 0x20);
    uint64_t h = paleg_end_recording(PTR(ctx, 0x28));
    U64(PTR(ctx, 8), 0xa0) = h;
    ((uint64_t *)PTR(o18, 8))[sl] = h;
    U64(obj, 0x98) = 0; U64(obj, 0xa8) = U64(obj, 0xa0); obj[0x28c] = 0;
}
// main+0xb64f10 (P): P+0x208 three 4x4 matrices given to P+0x210+0x30's vt+0x10 (in v0..v7 and on the stack) when both are set; the bake (main+0xb4fa44(P+0x58, G,
//   the owner's frame)); the defaults D filled along P, P+0x148, ...: each one's material +0x180 state fills every D reference still not valid; under P+0x2e8's lock
//   (owner thread; LightEvent P+0x2f0) D's scissors from P+0x2b0..+0x2b8 (D+0xc0 = not empty); the context; P's frame entry (P+0x1a0 + 24 x P+0x1d8): the object's
//   memory, BeginRecording, the state (+0xb51134 / +0xb56860), EndRecording into its +0xa0; that handle into every even entry of P+0xd8..+0xe0
typedef float pg_v4 __attribute__((vector_size(16)));
typedef struct { pg_v4 c[4]; } pg_m4;
void paleg_material_pass(uint8_t *P) {
    const uint8_t *mx = PTR(P, 0x208);
    if (mx && PTR(P, 0x210)) {
        uint8_t *o = PTR(P, 0x210) + 0x30; pg_m4 a, b, c; memcpy(&a, mx, 64); memcpy(&b, mx + 0x40, 64); memcpy(&c, mx + 0x80, 64);
        PG_V(o, 0x10, void (*)(void *, pg_m4, pg_m4, pg_m4))(o, a, b, c);
    }
    uint8_t *own = PTR(P, 0x30); uint8_t *G = PTR(own, 0x30);
    GR_FN(0xb4fa44, void (*)(void *, uint8_t *, uint64_t))(PTR(P, 0x58), G, U64(own, 0x110));
    _Alignas(16) uint8_t buf[PG_CTX + 24]; uint8_t *ctx = paleg_ctx_init(buf, G), *D = ctx + 0x490;
    static const uint16_t k_fill[13][2] = { { 0, 0 }, { 0x10, 0x48 }, { 0x20, 0xa0 }, { 0x30, 0xd8 }, { 0x40, 0x110 }, { 0x50, 0x120 }, { 0x60, 0x130 }, { 0x70, 0x140 },
                                            { 0x80, 0x150 }, { 0x90, 0x160 }, { 0xa0, 0x170 }, { 0xb0, 0x180 }, { 0x148, 0x1d8 } };
    for (uint8_t *x = P; x; x = PTR(x, 0x148)) {
        const uint8_t *st = PTR(PTR(x, 0x58), 0x180); if (!st) continue;
        for (int k = 0; k < 13; k++) if (!D[k_fill[k][0]]) memcpy(D + k_fill[k][0], st + k_fill[k][1], 16);
    }
    uint64_t *lk = (uint64_t *)(P + 0x2e8); uint64_t me = PG_THREAD();
    for (;;) { uint64_t z = 0; if (__atomic_compare_exchange_n(lk, &z, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) break; PG_WAIT(P + 0x2f0); }
    const uint8_t *s = PTR(P, 0x2b0), *se = PTR(P, 0x2b8);
    D[0xc0] = se != s;
    for (; s != se; s += 0x14) for (uint32_t k = 0; k < 4; k++) U32(D + 0xc4, 4 * (uint64_t)((U32(s, 0) << 2) | k)) = U32(s, 4 + 4 * k);
    __atomic_store_n(lk, 0, __ATOMIC_RELEASE);
    PG_SIGNAL(P + 0x2f0);
    uint8_t *e = PTR(P, 0x1a0) + (uint64_t)U32(P, 0x1d8) * 0x18; uint8_t *cbo = PTR(e, 8);
    if (!e[0]) return;
    U64(cbo, 0x140) = 0;
    GR_FN(0xb50980, void (*)(void *))(cbo); GR_FN(0xb50d00, void (*)(void *))(cbo);
    PTR(ctx, 8) = cbo;
    if (!cbo) return;
    PTR(ctx, 0x28) = cbo;
    paleg_begin_recording(cbo);
    uint8_t *m = PTR(P, 0x58);
    if (PTR(m, 0x180)) GR_FN(0xb51134, void (*)(const uint8_t *, uint8_t *, const uint8_t *))(PTR(m, 0x180), ctx, D);
    else if (PTR(m, 0x1c0)) GR_FN(0xb56860, void (*)(void *, uint8_t *, const uint8_t *))(NULL, ctx, D);
    uint64_t h = paleg_end_recording(PTR(ctx, 0x28));
    U64(PTR(ctx, 8), 0xa0) = h;
    e = PTR(P, 0x1a0) + (uint64_t)U32(P, 0x1d8) * 0x18;
    uint64_t h2 = e[0] && PTR(e, 8) ? U64(PTR(e, 8), 0xa0) : 0;
    for (uint64_t k = 0; ; k += 2) {
        uint64_t *l = (uint64_t *)PTR(P, 0xd8); uint64_t n = (uint64_t)((int64_t)(PTR(P, 0xe0) - (uint8_t *)l) >> 3);
        if (n <= k) break;
        l[k] = h2;
    }
}

// ---------- the command buffer objects' memory (main+0xb50980 / +0xb50d00): each recording takes its next block (the counts +0x140 / +0x144, reset by the recorders);
//   past the blocks it has, a new one is allocated and kept (libc++ vectors of 32-byte elements, inlined there) ----------
// main+0xb50980 (o): command memory. Blocks o+0xa8..+0xb0 (32 bytes {..; +8 a memory object (its pool: vt+0x80); +0x10 the offset}), size o+0x118. A new block:
//   the alignment nvnDeviceGetInteger(o+0x138, 0x13), the allocator o+0x130[o+0x148 ^ 1]'s vt+0x28 (a 32-byte value), AddCommandMemory, pushed (main+0xb53694 copies
//   an element; the allocator reference o+0xc0, max o+0xc8), then released (vt+0x38; its reference count +0x28)
void paleg_add_command_memory(uint8_t *o) {
    uint32_t n = U32(o, 0x140); U32(o, 0x140) = n + 1;
    if ((uint64_t)(uint32_t)(n + 1) <= (uint64_t)((int64_t)(PTR(o, 0xb0) - PTR(o, 0xa8)) >> 5)) {
        uint8_t *e = PTR(o, 0xa8) + 32 * (uint64_t)n; void *mem = PTR(e, 8);
        void *pool = mem ? PG_V(mem, 0x80, void *(*)(void *))(mem) : NULL;
        PGN(PG_ADD_CMD_MEM, AddCommandMemory, void (*)(void *, const void *, uint64_t, uint64_t))(o, pool, U64(e, 0x10), U64(o, 0x118));
        return;
    }
    int32_t al = 0;
    NVNCALL(PG_DEV_GET_INTEGER, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(PTR(o, 0x138), 0x13, &al);
    void *a = ((void **)PTR(o, 0x130))[o[0x148] ^ 1];
    pg_r32 res = PG_V(a, 0x28, pg_r32 (*)(void *, uint64_t, int64_t))(a, U64(o, 0x118), (int64_t)al);
    void *mem = (void *)(uintptr_t)res.q[1];
    void *pool = mem ? PG_V(mem, 0x80, void *(*)(void *))(mem) : NULL;
    PGN(PG_ADD_CMD_MEM, AddCommandMemory, void (*)(void *, const void *, uint64_t, uint64_t))(o, pool, res.q[2], U64(o, 0x118));
    void (*copy)(void *, void *, const void *) = GR_FN(0xb53694, void (*)(void *, void *, const void *));
    uint8_t *end = PTR(o, 0xb0);
    if (end < PTR(o, 0xb8)) { copy(o + 0xc0, end, &res); PTR(o, 0xb0) = end + 0x20; }
    else {
        uint8_t *beg = PTR(o, 0xa8); uint64_t sz = (uint64_t)((int64_t)(end - beg) >> 5), need = sz + 1;
        uint64_t ms = U64(o, 0xc8) < 0x7fffffffffffffffull ? U64(o, 0xc8) : 0x7fffffffffffffffull;
        if (ms < need) GR_FN(0x343ce90, void (*)(void *))(o + 0xa8);
        int64_t cb_ = PTR(o, 0xb8) - beg; uint64_t capn = (uint64_t)(cb_ >> 5), dbl = (uint64_t)(cb_ >> 4);
        uint64_t nc = capn < (ms >> 1) ? (dbl < need ? need : dbl) : ms;
        pg_split sb; sb.cap = 0; sb.alloc = o + 0xc0;
        uint8_t *nb = NULL;
        if (nc) { void *al2 = PTR(o, 0xc0); nb = PG_V(al2, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(al2, nc << 5, 8);
                  if (!nb) { void *al3 = PTR(o, 0xc0); PG_V(al3, 0xe8, void (*)(void *))(al3); } }
        uint8_t *ins = nb + sz * 32;
        sb.cap = (uint64_t)(uintptr_t)(nb + nc * 32); sb.first = (uint64_t)(uintptr_t)nb; sb.begin = (uint64_t)(uintptr_t)ins;
        copy(o + 0xc0, ins, &res);
        uint8_t *nend = ins + 0x20; sb.end = (uint64_t)(uintptr_t)nend;
        uint8_t *ob = PTR(o, 0xa8), *oe = PTR(o, 0xb0), *dst = ins;
        for (uint8_t *src = oe; src != ob; ) { src -= 0x20; dst -= 0x20; copy(o + 0xc0, dst, src); }
        ob = PTR(o, 0xa8); oe = PTR(o, 0xb0);
        PTR(o, 0xa8) = dst; PTR(o, 0xb0) = nend;
        sb.begin = (uint64_t)(uintptr_t)ob; sb.end = (uint64_t)(uintptr_t)oe;
        uint64_t oc = U64(o, 0xb8); U64(o, 0xb8) = (uint64_t)(uintptr_t)(nb + nc * 32); sb.cap = oc; sb.first = (uint64_t)(uintptr_t)ob;
        GR_FN(0xb54884, void (*)(pg_split *))(&sb);
    }
    if (!res.q[1]) return;
    void *m = (void *)(uintptr_t)res.q[1];
    PG_V(m, 0x38, void (*)(void *, pg_r32 *))(m, &res);
    uint8_t *m2 = (uint8_t *)(uintptr_t)res.q[1]; res.q[0] = res.q[1] = 0;
    if (!m2) return;
    uint32_t old = __atomic_fetch_sub((uint32_t *)(m2 + 0x28), 1, __ATOMIC_ACQ_REL);
    if (old == 1) PG_V(m2, 0x10, void (*)(void *))(m2);
    else if (old == 0) GR_FN(0x343e5c0, void (*)(const char *, const char *, const char *, int, const char *))
        ((const char *)g_gr_main + 0x3b62fd2, (const char *)g_gr_main + 0x3b4f8a8, (const char *)g_gr_main + 0x3af6f55, 0x58, (const char *)g_gr_main + 0x3b3adda);
}
// main+0xb50d00 (o): control memory. Blocks o+0xe0..+0xe8 (32 bytes {memory; allocator; size; alignment}), size o+0x120. A new block: the alignment
//   nvnDeviceGetInteger(o+0x138, 0x14), the allocator o+0x128's vt+0x10, AddControlMemory, pushed (the allocator *(o+0xf8) in the thread's scope around each element's
//   construction; moved elements leave their first word 0; max o+0x100; main+0xb546f8 frees the old storage)
static void paleg_put_ctl(void *A, uint8_t *at, const uint64_t v[4]) {
    uint8_t *t = paleg_tls_scope();
    if (t) paleg_scope_push(t, A);
    memcpy(at, v, 32);
    if (t) paleg_scope_pop(t);
}
void paleg_add_control_memory(uint8_t *o) {
    uint32_t n = U32(o, 0x144); U32(o, 0x144) = n + 1;
    if ((uint64_t)(uint32_t)(n + 1) <= (uint64_t)((int64_t)(PTR(o, 0xe8) - PTR(o, 0xe0)) >> 5)) {
        PGN(PG_ADD_CTL_MEM, AddControlMemory, void (*)(void *, void *, uint64_t))(o, PTR(PTR(o, 0xe0), 32 * (uint64_t)n), U64(o, 0x120));
        return;
    }
    int32_t al = 0;
    NVNCALL(PG_DEV_GET_INTEGER, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(PTR(o, 0x138), 0x14, &al);
    uint64_t size = U64(o, 0x120); void *a = PTR(o, 0x128); int64_t align = al;
    void *p = PG_V(a, 0x10, void *(*)(void *, uint64_t, int64_t))(a, size, align);
    PGN(PG_ADD_CTL_MEM, AddControlMemory, void (*)(void *, void *, uint64_t))(o, p, U64(o, 0x120));
    const uint64_t el[4] = { (uint64_t)(uintptr_t)p, (uint64_t)(uintptr_t)a, size, (uint64_t)align };
    uint8_t *end = PTR(o, 0xe8);
    if (end < PTR(o, 0xf0)) { paleg_put_ctl(PTR(o, 0xf8), end, el); PTR(o, 0xe8) = end + 0x20; return; }
    uint8_t *beg = PTR(o, 0xe0); uint64_t sz = (uint64_t)((int64_t)(end - beg) >> 5), need = sz + 1;
    uint64_t ms = U64(o, 0x100) < 0x7fffffffffffffffull ? U64(o, 0x100) : 0x7fffffffffffffffull;
    if (ms < need) GR_FN(0x343ce90, void (*)(void *))(o + 0xe0);
    int64_t cb_ = PTR(o, 0xf0) - beg; uint64_t capn = (uint64_t)(cb_ >> 5), dbl = (uint64_t)(cb_ >> 4);
    uint64_t nc = capn < (ms >> 1) ? (dbl < need ? need : dbl) : ms;
    pg_split sb; sb.cap = 0; sb.alloc = o + 0xf8;
    uint8_t *nb = NULL;
    if (nc) { void *A = PTR(o, 0xf8); nb = PG_V(A, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(A, nc << 5, 8);
              if (!nb) { void *A2 = PTR(o, 0xf8); PG_V(A2, 0xe8, void (*)(void *))(A2); } }
    uint8_t *ins = nb + sz * 32;
    sb.first = (uint64_t)(uintptr_t)nb; sb.begin = sb.end = (uint64_t)(uintptr_t)ins; sb.cap = (uint64_t)(uintptr_t)(nb + nc * 32);
    paleg_put_ctl(PTR(o, 0xf8), ins, el);
    sb.end += 0x20;
    uint8_t *ob = PTR(o, 0xe0), *src = PTR(o, 0xe8);
    while (src != ob) {   // (moved from the end backwards, each in the allocator's scope)
        uint8_t *t = paleg_tls_scope(); if (t) paleg_scope_push(t, PTR(o, 0xf8));
        uint8_t *dst = (uint8_t *)(uintptr_t)sb.begin - 0x20;
        uint64_t w0 = U64(src, -0x20); U64(src, -0x20) = 0; U64(dst, 0) = w0;
        U64(dst, 8) = U64(src, -0x18); U64(dst, 0x10) = U64(src, -0x10); U64(dst, 0x18) = U64(src, -8);
        src -= 0x20;
        if (t) paleg_scope_pop(t);
        sb.begin -= 0x20;
    }
    uint8_t *obeg = PTR(o, 0xe0), *oend = PTR(o, 0xe8);
    U64(o, 0xe0) = sb.begin; U64(o, 0xe8) = sb.end;
    uint64_t ncap = sb.cap; sb.begin = (uint64_t)(uintptr_t)obeg; sb.end = (uint64_t)(uintptr_t)oend;
    uint64_t oc = U64(o, 0xf0); U64(o, 0xf0) = ncap; sb.cap = oc; sb.first = (uint64_t)(uintptr_t)obeg;
    GR_FN(0xb546f8, void (*)(pg_split *))(&sb);
}

// ---------- the command buffer objects' life ----------
// the destruction of a command buffer object c held by a map node n (n+0x20 its allocator, +0x28 its size, +0x30 its alignment): a guard (main+0xb4e5a0 / +0xb4e70c), Finalize
//   when initialised (c+0x150), its containers (main+0x2652a30(c+0xa0)), freed by the allocator (vt+0xf8 & 1 with main+0xb4e600()+0x12c8 >= 1: main+0xb48fe8, else vt+0x18)
static void paleg_free(void *a, void *p, uint64_t size, uint64_t align) {
    if ((PG_V(a, 0xf8, uint32_t (*)(void *))(a) & 1) && I32(GR_FN(0xb4e600, uint8_t *(*)(void))(), 0x12c8) >= 1)
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
    else PG_V(a, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
}
static void paleg_cb_destroy(uint8_t *c, void *a, uint64_t size, uint64_t align) {
    _Alignas(16) uint8_t guard[0x30];
    GR_FN(0xb4e5a0, void (*)(void *, void *))(guard, NULL);
    if (c[0x150]) PGN(PG_FINALIZE, Finalize, void (*)(void *))(c);
    GR_FN(0x2652a30, void (*)(void *))(c + 0xa0);
    paleg_free(a, c, size, align);
    GR_FN(0xb4e70c, void (*)(void *))(guard);
}
// main+0x2652b60 (map, node): a node chain freed: each node's command buffer object (+0x18, cleared) destroyed, then the node (0x38 bytes, the allocator map+0x38)
void paleg_cb_nodes_free(uint8_t *M2, uint8_t *n) {
    while (n) {
        uint8_t *c = PTR(n, 0x18); PTR(n, 0x18) = NULL; uint8_t *next = PTR(n, 0);
        if (c) paleg_cb_destroy(c, PTR(n, 0x20), U64(n, 0x28), U64(n, 0x30));
        paleg_free(PTR(M2, 0x38), n, 0x38, 8);
        n = next;
    }
}
// main+0xb53d38 (M, A {allocator; A[1]; the NVNdevice}): a new command buffer object C (0x158 bytes from A[0]'s vt+0x10), under M's lock (M+0x70 {owner; readers}
//   taken alone; LightEvent M+0x80). C: its containers (two vectors of 32-byte blocks, each given room for 2), Initialize(C, A[2]) into C+0x150, A into C+0x128..,
//   SetMemoryCallback(main+0x2652b50: +0xb50980 / +0xb50d00 by its second argument), SetMemoryCallbackData(C), its first memory (+0xb50980, +0xb50d00); then kept in
//   M's unordered_map (M+8 buckets, +0x10 count, +0x38 first node, +0x40 the node allocator, +0x60 size, +0x68 max load factor; nodes {next; hash; key; C; allocator,
//   size, alignment}) by the key M+0 = C (an object there before is destroyed). Returns {1, C}
static uint64_t paleg_ceil_u64(float f) {   // fcvtpu: toward +infinity, saturating (NaN 0)
    if (!(f > 0.0f)) return 0;
    if (f >= 18446744073709551616.0f) return ~0ull;
    uint64_t v = (uint64_t)f; return (float)v < f ? v + 1 : v;
}
static uint64_t paleg_bucket(uint64_t h, uint64_t bc) { return !(bc & (bc - 1)) ? h & (bc - 1) : (h < bc ? h : h % bc); }
pg_pair paleg_cb_create(uint8_t *M, const uint64_t *A) {
    pg_u128 *lk = (pg_u128 *)(void *)(M + 0x70); uint64_t me = PG_THREAD();
    for (;;) { pg_u128 z = 0; if (__atomic_compare_exchange_n(lk, &z, (pg_u128)me, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) break; PG_WAIT(M + 0x80); }
    void *alc = (void *)(uintptr_t)A[0];
    uint8_t *C = PG_V(alc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alc, 0x158, 8);
    void *v_alloc = NULL; uint64_t v_size = 0, v_align = 0;
    if (C) {
        uint8_t *t = paleg_tls_scope(); paleg_scope_push(t, alc);
        void *a0 = (void *)(uintptr_t)A[0];
        PTR(C, 0xc0) = a0; U64(C, 0xa8) = 0; U64(C, 0xb0) = 0; U64(C, 0xb8) = 0; U32(C, 0xd8) = 0; U64(C, 0xc8) = 0x07ffffffffffffffull; U64(C, 0xd0) = 0;
        U64(C, 0xf0) = 0; U64(C, 0xe0) = 0; U64(C, 0xe8) = 0; PTR(C, 0xf8) = a0; U32(C, 0x110) = 0; U64(C, 0x140) = 0; C[0x148] = 0;
        U64(C, 0x100) = 0x07ffffffffffffffull; U64(C, 0x108) = 0; U64(C, 0x118) = 0x400; U64(C, 0x120) = 0x400;
        // room for 2 command blocks (the vector C+0xa8, just emptied: no element moves)
        pg_split sb; sb.cap = 0; sb.alloc = C + 0xc0;
        uint8_t *nb = PG_V(a0, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a0, 0x40, 8);
        if (!nb) { void *x = PTR(C, 0xc0); PG_V(x, 0xe8, void (*)(void *))(x); }
        uint64_t ob = U64(C, 0xa8), oe = U64(C, 0xb0);
        PTR(C, 0xa8) = nb; PTR(C, 0xb0) = nb;
        sb.begin = ob; sb.end = oe; uint64_t oc = U64(C, 0xb8); PTR(C, 0xb8) = nb + 0x40; sb.cap = oc; sb.first = ob;
        GR_FN(0xb54884, void (*)(pg_split *))(&sb);
        // room for 2 control blocks (the vector C+0xe0) when it has less
        if ((uint64_t)((int64_t)(PTR(C, 0xf0) - PTR(C, 0xe0)) >> 5) <= 1) {
            pg_split s2; s2.cap = 0; s2.alloc = C + 0xf8;
            void *x0 = PTR(C, 0xf8); uint64_t sz = (uint64_t)((int64_t)(PTR(C, 0xe8) - PTR(C, 0xe0)) >> 5);
            uint8_t *n2 = PG_V(x0, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(x0, 0x40, 8);
            if (!n2) { void *x = PTR(C, 0xf8); PG_V(x, 0xe8, void (*)(void *))(x); }
            uint8_t *ins = n2 + 32 * sz;
            uint64_t b2 = U64(C, 0xe0), e2 = U64(C, 0xe8);   // (empty: no element moves)
            PTR(C, 0xe0) = ins; PTR(C, 0xe8) = ins;
            s2.begin = b2; s2.end = e2; uint64_t oc2 = U64(C, 0xf0); PTR(C, 0xf0) = n2 + 0x40; s2.cap = oc2; s2.first = b2;
            GR_FN(0xb546f8, void (*)(pg_split *))(&s2);
        }
        uint8_t ok = PGN(PG_INITIALIZE, Initialize, uint8_t (*)(void *, void *))(C, (void *)(uintptr_t)A[2]);
        C[0x150] = ok != 0;
        paleg_scope_pop(t);
        v_alloc = alc; v_size = 0x158; v_align = 8;
    }
    U64(C, 0x128) = A[0]; U64(C, 0x130) = A[1]; U64(C, 0x138) = A[2];
    PGN(PG_MEM_CALLBACK, SetMemoryCallback, void (*)(void *, void *))(C, g_gr_main + 0x2652b50);
    PGN(PG_MEM_CALLBACK_DATA, SetMemoryCallbackData, void (*)(void *, void *))(C, C);
    GR_FN(0xb50980, void (*)(void *))(C); GR_FN(0xb50d00, void (*)(void *))(C);
    // the map: find C
    PTR(M, 0) = C;
    uint64_t key = (uint64_t)(uintptr_t)C, bc = U64(M, 0x10), bi = 0; uint8_t *N = NULL;
    if (bc) {
        bi = paleg_bucket(key, bc);
        uint8_t *nd = (*(uint8_t ***)(M + 8))[bi];
        if (nd) for (nd = PTR(nd, 0); nd; nd = PTR(nd, 0)) {
            uint64_t h = U64(nd, 8);
            if (h != key && paleg_bucket(h, bc) != bi) break;
            if (U64(nd, 0x10) == key) { N = nd; break; }
        }
    }
    if (!N) {   // a new node
        void *na = PTR(M, 0x40);
        N = PG_V(na, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(na, 0x38, 8);
        if (!N) { void *x = PTR(M, 0x40); PG_V(x, 0xe8, void (*)(void *))(x); }
        void *A2 = PTR(M, 0x40); uint8_t *t = paleg_tls_scope();
        if (t) paleg_scope_push(t, A2);
        U64(N, 0x10) = U64(M, 0); U64(N, 0x18) = 0; U64(N, 0x30) = 0; U64(N, 0x20) = 0; U64(N, 0x28) = 0;
        if (t) paleg_scope_pop(t);
        U64(N, 0) = 0; U64(N, 8) = key;
        float s1 = (float)(U64(M, 0x60) + 1), mlf = F32(M, 0x68);
        if (!bc || (float)bc * mlf < s1) {   // rehash (libc++'s policy, read from the instructions)
            uint64_t a2 = (bc << 1) | (uint64_t)(bc < 3 || (bc & (bc - 1))), b2 = paleg_ceil_u64(s1 / mlf);
            uint64_t n2 = a2 < b2 ? b2 : a2;
            if (n2 == 1) n2 = 2; else if (n2 & (n2 - 1)) n2 = GR_FN(0x343d400, uint64_t (*)(uint64_t))(n2);
            uint64_t cur = U64(M, 0x10);
            if (n2 > cur) GR_FN(0xb59230, void (*)(void *, uint64_t))(M + 8, n2);
            else if (n2 < cur) {
                uint64_t need = paleg_ceil_u64((float)U64(M, 0x60) / mlf);
                if (cur < 3 || __builtin_popcountll(cur) > 1) need = GR_FN(0x343d400, uint64_t (*)(uint64_t))(need);
                else if (need >= 2) need = 1ull << ((64 - __builtin_clzll(need - 1)) & 63);
                uint64_t n3 = n2 < need ? need : n2;
                if (n3 < cur) GR_FN(0xb59230, void (*)(void *, uint64_t))(M + 8, n3);
            }
            bc = U64(M, 0x10);
            bi = paleg_bucket(key, bc);
        }
        uint8_t **bk = *(uint8_t ***)(M + 8); uint8_t *pn = bk[bi];
        if (!pn) {
            PTR(N, 0) = PTR(M, 0x38); PTR(M, 0x38) = N; bk[bi] = M + 0x38;
            uint8_t *nx = PTR(N, 0);
            if (nx) (*(uint8_t ***)(M + 8))[paleg_bucket(U64(nx, 8), bc)] = N;
        } else { PTR(N, 0) = PTR(pn, 0); PTR(pn, 0) = N; }
        U64(M, 0x60) = U64(M, 0x60) + 1;
    }
    uint8_t *old = PTR(N, 0x18); PTR(N, 0x18) = C;
    if (old) paleg_cb_destroy(old, PTR(N, 0x20), U64(N, 0x28), U64(N, 0x30));
    PTR(N, 0x20) = v_alloc; U64(N, 0x28) = v_size; U64(N, 0x30) = v_align;
    void *ret = PTR(M, 0);
    pg_u128 cur = __atomic_load_n(lk, __ATOMIC_RELAXED);
    for (;;) { pg_u128 want = cur & ~(pg_u128)~0ull; if (__atomic_compare_exchange_n(lk, &cur, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break; }   // (owner 0, readers kept)
    PG_SIGNAL(M + 0x80);
    return (pg_pair){ 1, ret };
}
