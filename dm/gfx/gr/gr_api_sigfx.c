// The game renderer for Sword / Shield 1.3.2: host versions of Silicon Studio's SiGfx NX layer (SiSDK3::SiGfxNXDrawContext and the objects under it), the part of
//   the game that still records NVN itself (main+0x4f7000..0x562000; slots and fields: galar-re/ghidra-out/sigfx-nvn.txt, sigfx-dc-table.md). Each function does
//   exactly what the game's did, read from the ARM64 instructions (the flat image shield-1.3.2-main.orig.bin, main+X at file offset X; Ghidra main.elf = main +
//   0x100000 has no functions defined in this block), with every NVN call made through NVNCALL_GOT: DM_GR=2 the host's implementation of it, else the game's own
//   pointer (main+got is the GOT entry the game's ADRP / LDR reads; it holds the address of the variable holding the function).
//
// Sword: this block's code is the same words at the same offsets (only string addresses in ADD immediates differ, and BLs into nn::gfx's block main+0x189c000..,
//   which is 0x90 earlier in Sword): SG_FN for a call inside the block (no shift), GR_FN for one into the shifted block (-0x90 in Sword).
//
// The DrawContext (this): +0x18 the SiGfxDevice, +0x28 the SiGfxCommandList being recorded, +0x30 the dirty word, +0x3a60 the NVNcommandBuffer; the NVN shadow
//   block +0x538..+0x2a00 and the range trackers (sigfx-dc-table.md (a)).
#include "gr.h"
#include "gr_cl.h"
#include <stdint.h>
#include <string.h>

#define AT(T, p, o) (*(T *)((uint8_t *)(p) + (o)))
#define VT(obj, off, type) ((type)(*(void *const *)(*(uint8_t *const *)(obj) + (off))))   // a virtual function: the object's vptr + off
#define SG_FN(off, type) ((type)(void *)(g_gr_main + (off)))                              // a function of SiGfx's block (the same offset in Sword)
void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);                                // (gr_rec.c: NULL unless this command buffer records into a gr list)
// The game's memset / assert (nn's block: 0x90 earlier in Sword)
#define SIG_MEMSET(p, v, n) GR_FN(0x18fdc60, void *(*)(void *, int, uint64_t))(p, v, n)
// a string of the game's (an ADRP / ADD pair: the address differs in Sword, the text is the same)
#define SIG_STR(sh, sw) ((const char *)(g_gr_main + (g_gr_game == 2 ? (sw) : (sh))))
#define SIG_FLUSH(ctx) SG_FN(0x53c3f0, void (*)(uint8_t *))(ctx)   // the lazy state flush (hooked: sig_flush)
// a range tracker {int limit, min, max, pad; u64 mask}, reset after use as the game does it: min = limit + 1, max = -1, mask = 0
static inline void sig_range_reset(uint8_t *r) { AT(int32_t, r, 4) = AT(int32_t, r, 0) + 1; AT(int32_t, r, 8) = -1; AT(uint64_t, r, 0x10) = 0; }

// ---------- The command list (SiGfxNXCommandList, vtable main+0x2501770: vptr = table + 8): +8 its allocator, +0x18 the SiGfxDevice, +0x88 its own
//   NVNcommandBuffer, +0x90 the handle of its last recording, +0x121 externally recorded (no memory / Begin / EndRecording of its own), +0x124..+0x14b
//   statistics, +0x14c in use ----------

// main+0x53a7a0 (CommandList vt+0x88, called by DrawContext Begin before BeginRecording): under the list's lock (+0x58), +0xe8 = 0 and the list's command memory is
//   given to its command buffer again: 512 KB of the pool the memory object **(+0xc0) gives (vt+0x80), at offset +0x100, and 64 KB of control memory at +0xf0
void sig_cl_add_memory(uint8_t *cl) {
    if (cl[0x121]) return;
    SG_FN(0x5966a0, int (*)(void *))(cl + 0x58);
    AT(uint32_t, cl, 0xe8) = 0;
    void *mo = *AT(void **, cl, 0xc0); void *cb = AT(void *, cl, 0x88);
    void *pool = VT(mo, 0x80, void *(*)(void *))(mo);
    NVNCALL_GOT(0x2614720, nvnCommandBufferAddCommandMemory, void (*)(void *, void *, int64_t, uint64_t))(cb, pool, AT(int64_t, cl, 0x100), 0x80000);
    NVNCALL_GOT(0x2614728, nvnCommandBufferAddControlMemory, void (*)(void *, void *, uint64_t))(AT(void *, cl, 0x88), AT(void *, cl, 0xf0), 0x10000);
    SG_FN(0x5966c0, int (*)(void *))(cl + 0x58);
}

// main+0x53a840 (from DrawContext End, CopyResource): the list's end of recording.
//   1. Its fences (+0x1a0 an array: +0x1b0 count, +0x1b8 capacity, +0x1c8 data, 0x50-byte entries {+0 an object released (vt+0x18), +8 memory freed through the
//      allocator +8 (vt+0x48), +0x10 an NVNsync}; +0x1d0 / +0x1d8 begin / end): each one already signalled (SyncWait(0) == 0) is released and removed.
//   2. The pending memory blocks (+0x160 count, +0x178 an array of 16-byte entries): each gets an entry appended (the array grown by main+0x53adc0), its NVNsync
//      initialized on the device's NVN device (vt+0x2a8) and fenced in this command buffer (FenceSync(cb, sync, ALL_GPU_COMMANDS_COMPLETE 0, FLUSH_FOR_CPU 1));
//      then the pending array is freed (unless +0x198 bit 0) through the allocator +0x158 (vt+0x50 destroy, vt+0x48 free), and +0x160.. +0x198 cleared.
//   3. +0x90 = EndRecording(+0x88)
void sig_cl_end_recording(uint8_t *cl) {
    typedef void (*free_t)(void *, void *, const char *, int);
    uint64_t n = AT(uint64_t, cl, 0x1b0), i = 0;
    if (n) {
        for (;;) {
            uint8_t *data = AT(uint8_t *, cl, 0x1c8);
            int r = NVNCALL_GOT(0x2614488, nvnSyncWait, int (*)(void *, uint64_t))(data + i * 0x50 + 0x10, 0);
            if (r) { n = AT(uint64_t, cl, 0x1b0); i++; if (i < n) continue; break; }
            uint8_t *e = data + i * 0x50;
            void *o = AT(void *, e, 0);
            if (o) { VT(o, 0x18, void (*)(void *))(o); AT(void *, e, 0) = NULL; }
            void *al = AT(void *, cl, 8);
            VT(al, 0x48, free_t)(al, AT(void *, e, 8), SIG_STR(0x1c3001f, 0x1c2ffec), 0x16f);
            uint64_t c = AT(uint64_t, cl, 0x1b0);
            if (c <= i)   // (SiCore_Array.h RemoveByIndex: "iIndex<m_itemCount"; the game's assert does not return)
                GR_FN(0x18fe440, void (*)(const char *, const char *, int, const char *))(SIG_STR(0x1bddaab, 0x1bdda90), SIG_STR(0x1c0a131, 0x1c0a0d9), 0x3ef,
                                                                                          SIG_STR(0x1c44417, 0x1c443e6));
            for (uint64_t j = i + 1; (int64_t)j < (int64_t)c; j++) {   // (the entries after it move down one; the count is read again every step)
                uint8_t *d = AT(uint8_t *, cl, 0x1c8) + (j - 1) * 0x50; memmove(d, d + 0x50, 0x50); c = AT(uint64_t, cl, 0x1b0);
            }
            n = c - 1; AT(uint64_t, cl, 0x1b0) = n;
            if (n) { uint8_t *b = AT(uint8_t *, cl, 0x1c8); AT(uint8_t *, cl, 0x1d0) = b; AT(uint8_t *, cl, 0x1d8) = b + n * 0x50; }
            else { AT(uint64_t, cl, 0x1d0) = 0; AT(uint64_t, cl, 0x1d8) = 0; }
            if (i < n) continue;   // (the same index again: the next entry moved into it)
            break;
        }
    }
    uint64_t pending = AT(uint64_t, cl, 0x160);
    if (pending) {
        uint64_t base = n, want = pending + base, src = 0, dst = base * 0x50, k = 1, cnt = base;
        for (;;) {
            if (cnt != want) {   // (the array grown to its final size, the first time round)
                int ok = 1;
                if (AT(uint64_t, cl, 0x1b8) <= want) ok = SG_FN(0x53adc0, int (*)(void *, uint64_t, int))(cl + 0x1a0, want, 1) & 1;
                if (ok) {
                    AT(uint64_t, cl, 0x1b0) = want;
                    if (want) { uint8_t *b = AT(uint8_t *, cl, 0x1c8); AT(uint8_t *, cl, 0x1d0) = b; AT(uint8_t *, cl, 0x1d8) = b + want * 0x50; }
                    else { AT(uint64_t, cl, 0x1d0) = 0; AT(uint64_t, cl, 0x1d8) = 0; }
                } else { AT(uint64_t, cl, 0x1b0) = 0; AT(uint64_t, cl, 0x1d0) = 0; AT(uint64_t, cl, 0x1d8) = 0; }
            }
            uint8_t *s = AT(uint8_t *, cl, 0x178) + src, *e = AT(uint8_t *, cl, 0x1c8) + dst;
            memcpy(e, s, 16);
            void *dev = AT(void *, cl, 0x18);
            void *nd = VT(dev, 0x2a8, void *(*)(void *))(dev);
            NVNCALL_GOT(0x2614478, nvnSyncInitialize, uint8_t (*)(void *, void *))(e + 0x10, nd);
            NVNCALL_GOT(0x2614730, nvnCommandBufferFenceSync, void (*)(void *, void *, int32_t, int32_t))(AT(void *, cl, 0x88), e + 0x10, 0, 1);
            if (k >= AT(uint64_t, cl, 0x160)) break;
            cnt = AT(uint64_t, cl, 0x1b0); k++; src += 0x10; dst += 0x50; want = AT(uint64_t, cl, 0x160) + base;
        }
        if (!(cl[0x198] & 1)) {
            void *p = AT(void *, cl, 0x178);
            if (p) {
                void *al = AT(void *, cl, 0x158);
                if (al) { VT(al, 0x50, void (*)(void *, void *))(al, p); VT(al, 0x48, free_t)(al, p, SIG_STR(0x1c0a131, 0x1c0a0d9), 0x5f2); }
                AT(void *, cl, 0x178) = NULL;
            }
        }
        AT(uint64_t, cl, 0x160) = 0; AT(uint64_t, cl, 0x168) = 0; AT(uint64_t, cl, 0x198) = 0;
        AT(uint64_t, cl, 0x180) = 0; AT(uint64_t, cl, 0x188) = 0; AT(uint64_t, cl, 0x178) = 0;
    }
    AT(uint64_t, cl, 0x90) = NVNCALL_GOT(0x26146f0, nvnCommandBufferEndRecording, uint64_t (*)(void *))(AT(void *, cl, 0x88));
}

// ---------- SiGfxNXDrawContext (vtable main+0x25018d0, vptr = table + 8: slot n at vt + (n - 1) * 8) ----------

// [9] main+0x53bc30 Begin(cl): fails (0) while a list is open. The list is kept (AddRef vt+0x10) and marked in use (+0x14c); +0x3a60 = its NVNcommandBuffer
//   (vt+0x78). A list that records itself (vt+0x70 bit 0 clear) gets its memory again (vt+0x88: sig_cl_add_memory), BeginRecording, and the device's shader
//   scratch memory (device +0x7a0 a memory object (vt+0x80 its pool), +0x7b0 offset, +0x7a8 size, when > 0). Then the shadow state is reset (main+0x55bae0 on
//   +0x30), the device's texture / sampler pools set (main+0x4fb3d0 → +0x552140 / +0x552900), the list's statistics +0x124..+0x14b zeroed, +0x3a68 = 0, and
//   the ring index +0x3e0c advanced (mod +0x3e08) with the three rings' entries (+0x3e38 / +0x3e88 / +0x3ed8, 0x60 bytes: +8 used = 0; +0x20 set: **(+0x38)
//   +0x10 = 0) reset. Returns 1
int sig_begin(uint8_t *ctx, uint8_t *cl) {
    if (AT(void *, ctx, 0x28)) return 0;
    if (cl) {
        VT(cl, 0x10, void (*)(void *))(cl);
        void *old = AT(void *, ctx, 0x28); if (old) VT(old, 0x18, void (*)(void *))(old);
    }
    AT(uint8_t *, ctx, 0x28) = cl;
    if (!AT(int32_t, cl, 0x14c)) AT(int32_t, cl, 0x14c) = 1;
    uint32_t ext = VT(cl, 0x70, uint32_t (*)(void *))(cl);
    void *l = AT(void *, ctx, 0x28);
    if (ext & 1) AT(void *, ctx, 0x3a60) = VT(l, 0x78, void *(*)(void *))(l);
    else {
        VT(l, 0x88, void (*)(void *))(l);
        l = AT(void *, ctx, 0x28);
        void *cb = VT(l, 0x78, void *(*)(void *))(l); AT(void *, ctx, 0x3a60) = cb;
        NVNCALL_GOT(0x2614748, nvnCommandBufferBeginRecording, void (*)(void *))(cb);
        uint8_t *dev = AT(uint8_t *, ctx, 0x18);
        int64_t size = AT(int32_t, dev, 0x7a8);
        if (size >= 1) {
            void *mo = AT(void *, dev, 0x7a0); void *c = AT(void *, ctx, 0x3a60);
            void *pool = VT(mo, 0x80, void *(*)(void *))(mo);
            NVNCALL_GOT(0x2614750, nvnCommandBufferSetShaderScratchMemory, void (*)(void *, void *, int64_t, uint64_t))(c, pool, AT(int64_t, AT(uint8_t *, ctx, 0x18), 0x7b0),
                                                                                                                     (uint64_t)size);
        }
    }
    SG_FN(0x55bae0, void (*)(void *))(ctx + 0x30);
    SG_FN(0x4fb3d0, void (*)(void *, void *))(AT(void *, ctx, 0x18), AT(void *, ctx, 0x3a60));
    uint8_t *c = AT(uint8_t *, ctx, 0x28);
    AT(uint64_t, c, 0x144) = 0; AT(uint64_t, c, 0x124) = 0; AT(uint64_t, c, 0x13c) = 0; AT(uint64_t, c, 0x134) = 0; AT(uint64_t, c, 0x12c) = 0;
    int32_t ri = AT(int32_t, ctx, 0x3e0c) + 1; if (ri >= AT(int32_t, ctx, 0x3e08)) ri = 0;
    AT(int32_t, ctx, 0x3a68) = 0; AT(int32_t, ctx, 0x3e0c) = ri;
    static const uint32_t rings[3] = { 0x3e38, 0x3e88, 0x3ed8 };
    for (int r = 0; r < 3; r++) {
        uint8_t *e = AT(uint8_t *, ctx, rings[r]) + (int64_t)AT(int32_t, ctx, 0x3e0c) * 0x60;
        AT(uint32_t, e, 8) = 0;
        if (AT(void *, e, 0x20)) { uint8_t *p = *AT(uint8_t **, e, 0x38); if (p) AT(uint32_t, p, 0x10) = 0; }
    }
    return 1;
}

// [10] main+0x53be50 End(): 0 (and the list's +0x14c = 0) with no list or no command buffer; a list that records itself ends its recording (main+0x53a840:
//   sig_cl_end_recording); the list is let go (+0x14c = 0, Release vt+0x18), +0x28 = +0x3a60 = 0. Returns 1
int sig_end(uint8_t *ctx) {
    uint8_t *cl = AT(uint8_t *, ctx, 0x28);
    if (!cl || !AT(void *, ctx, 0x3a60)) { AT(uint32_t, cl, 0x14c) = 0; return 0; }   // (with no list the game writes at 0x14c too)
    if (!(VT(cl, 0x70, uint32_t (*)(void *))(cl) & 1)) SG_FN(0x53a840, void (*)(void *))(AT(void *, ctx, 0x28));
    AT(uint32_t, AT(uint8_t *, ctx, 0x28), 0x14c) = 0;
    cl = AT(uint8_t *, ctx, 0x28);
    if (cl) { VT(cl, 0x18, void (*)(void *))(cl); AT(void *, ctx, 0x28) = NULL; }
    AT(void *, ctx, 0x3a60) = NULL;
    return 1;
}

// ClearColor / ClearDepthStencil: gr's typed clears of the bound targets when the command buffer records into a gr list (their payloads are NVN's records,
//   nvn_obj.h p_clear_color / p_clear_ds), else NVN
static void sig_clear_color(void *cb, int32_t index, const float *rgba, int32_t mask) {
    grc_clear_bound *g = gr_nvn_put(cb, GRC_CLEAR_BOUND, sizeof *g);
    if (g) { g->index = index; g->mask = mask; memcpy(g->rgba, rgba, 16); return; }
    NVNCALL_GOT(0x2614758, nvnCommandBufferClearColor, void (*)(void *, int32_t, const float *, int32_t))(cb, index, rgba, mask);
}
static void sig_clear_ds(void *cb, float depth, uint32_t depth_mask, int32_t stencil, int32_t stencil_mask) {
    grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) { g->depth = depth; g->depth_mask = (int32_t)(depth_mask & 0xff); g->stencil = stencil; g->stencil_mask = stencil_mask; return; }
    NVNCALL_GOT(0x2614760, nvnCommandBufferClearDepthStencil, void (*)(void *, float, uint32_t, int32_t, int32_t))(cb, depth, depth_mask, stencil, stencil_mask);
}

// [12] main+0x53bef0 BeginRenderPass(rp, clr): nothing for NULL or the current pass (+0x68). A new render target (rp+0x28) is taken into the shadow block: the four
//   SetRenderTargets arguments (RT vt+0x120 / +0x128 / +0x130 / +0x138 → +0xa88 / +0xa90 / +0xa98 / +0xaa0), the colour count (*vt+0x118 → +0x540), one full
//   viewport (desc vt+0x88: +0 width, +4 height) with depth 0..1 and one full scissor, in the NVN block and SiGfx's mirrors (+0x78.., +0x1fc..); dirty |= 7.
//   clr (nullable): 8 colours (16 bytes each), +0x80 depth, +0x84 stencil, +0x88 flags (bit 0 depth, bit 1 stencil, 0x10 << i colour i): with any flag set the
//   state is flushed and the targets cleared (mask 0xf; depth only when the RT desc +0x18, stencil when +0x19). The colour flag mask moves on only past targets
//   not cleared, as the game's code does (after a cleared target the next one tests the same bit)
void sig_begin_pass(uint8_t *ctx, uint8_t *rp, const uint8_t *clr) {
    if (!rp || AT(uint8_t *, ctx, 0x68) == rp) return;
    AT(uint8_t *, ctx, 0x68) = rp;
    uint8_t *rt = AT(uint8_t *, rp, 0x28);
    if (!rt) return;
    if (AT(uint8_t *, ctx, 0x70) != rt) {
        AT(uint8_t *, ctx, 0x70) = rt;
        AT(void *, ctx, 0xa88) = VT(rt, 0x120, void *(*)(void *))(rt);
        AT(void *, ctx, 0xa90) = VT(rt, 0x128, void *(*)(void *))(rt);
        AT(void *, ctx, 0xa98) = VT(rt, 0x130, void *(*)(void *))(rt);
        AT(void *, ctx, 0xaa0) = VT(rt, 0x138, void *(*)(void *))(rt);
        int32_t nc = *VT(rt, 0x118, const int32_t *(*)(void *))(rt);
        AT(int32_t, ctx, 0x78) = 1; AT(int32_t, ctx, 0x538) = 1; AT(int32_t, ctx, 0x540) = nc;
        int32_t w = AT(int32_t, VT(rt, 0x88, const uint8_t *(*)(void *))(rt), 0);
        int32_t h = AT(int32_t, VT(rt, 0x88, const uint8_t *(*)(void *))(rt), 4);
        float fw = (float)w, fh = (float)h;
        AT(uint64_t, ctx, 0x7c) = 0; AT(float, ctx, 0x84) = fw; AT(float, ctx, 0x88) = fh; AT(float, ctx, 0x8c) = 0.0f; AT(float, ctx, 0x90) = 1.0f;   // (SiGfx's viewport 0)
        AT(uint64_t, ctx, 0x544) = 0; AT(float, ctx, 0x54c) = fw; AT(float, ctx, 0x550) = fh;                                                   // (NVN viewport 0)
        AT(float, ctx, 0x644) = 0.0f; AT(float, ctx, 0x648) = 1.0f;                                                                               // (its depth range)
        AT(uint64_t, ctx, 0x1fc) = 1; AT(int32_t, ctx, 0x53c) = 1;                                                                                // (scissor counts; +0x200 = 0)
        AT(int32_t, ctx, 0x208) = 0; AT(int32_t, ctx, 0x204) = w; AT(int32_t, ctx, 0x20c) = h;                                                    // (SiGfx's scissor 0)
        AT(uint64_t, ctx, 0x6c4) = 0; AT(int32_t, ctx, 0x6d0) = h; AT(int32_t, ctx, 0x6cc) = w;                                                   // (NVN scissor 0)
        AT(uint32_t, ctx, 0x30) |= 7;
    }
    if (!clr || !AT(uint32_t, clr, 0x88)) return;
    SIG_FLUSH(ctx);
    void **cbp = (void **)(ctx + 0x3a60);
    float c[4];
    memcpy(c, clr, 16);
    int64_t n = AT(int32_t, ctx, 0x540); uint32_t m;
    if (n >= 1 && (clr[0x88] & 0x10)) { sig_clear_color(*cbp, 0, c, 0xf); n = AT(int32_t, ctx, 0x540); m = 0x10; }
    else m = 0x20;
    for (int i = 1; i < 8; i++) {
        memcpy(c, clr + 16 * i, 16);
        if (n > i && (AT(uint32_t, clr, 0x88) & m)) { sig_clear_color(*cbp, i, c, 0xf); if (i < 7) n = AT(int32_t, ctx, 0x540); }
        else if (i < 7) m <<= 1;
    }
    uint32_t f = AT(uint32_t, clr, 0x88), dmask = 0, any = 0; int32_t smask;
    if (f & 1) {
        uint8_t *rt2 = AT(uint8_t *, ctx, 0x70);
        dmask = VT(rt2, 0x88, const uint8_t *(*)(void *))(rt2)[0x18]; any = dmask != 0;
        f = AT(uint32_t, clr, 0x88);
    }
    if (f & 2) {
        uint8_t *rt2 = AT(uint8_t *, ctx, 0x70);
        uint8_t st = VT(rt2, 0x88, const uint8_t *(*)(void *))(rt2)[0x19];
        smask = st ? 0xf : 0;
        if (!(any | (st != 0))) return;
    } else {
        if (!any) return;
        smask = 0;
    }
    sig_clear_ds(*cbp, AT(float, clr, 0x80), dmask, AT(int32_t, clr, 0x84), smask);
}

// main+0x53c3f0: the lazy state flush (before every draw, dispatch and clear). The override path first (main+0x53f880, while +0x3a68 != 0). With the dirty word
//   +0x30 set: render targets (bit 0), viewports + viewport 0's depth range (1), scissors (2), the vertex buffers of the range +0x2790 (when min <= max: from
//   +0x7c8 itself, not +0x7c8 + min * 16, as the game does; then reset), vertex streams (12), attributes (11), polygon (5), polygon offset (15), depth clamp
//   (16), multisample (6), depth-stencil (7), blend state + blend colour (8: one BindBlendState of +0x8f0), colour (9), channel mask (10), program (13: bound
//   when +0xa80, its stage bits, is not 0). Then for every active stage (+0x34 count, +0x38 the NVN stages), whatever the dirty word: uniform buffers (range
//   +0x27a8 + s*0x18; +0xaa8 + s*0x70 + 8i addresses, +0xd48 + s*0x38 + 4i sizes), storage buffers (+0x28c8 + s*0x18; +0xe98 / +0x1138), textures (handles made
//   by main+0x53ff20 from the stage's texture range +0x2838 + s*0x18 and the sampler range +0x29e8; bound at +0x2188 + s*0x100 + 4t's binding) and images
//   (+0x2958 + s*0x18; +0x1588 + s*0x200 + 8i handles). Bit 13 or a uniform buffer bound adds barrier 0x20 (INVALIDATE_SHADERS) and dirty bit 17; the barrier
//   bits +0x2788 go out when bit 17 is set (then +0x2788 = 0); +0x30 = 0
void sig_flush(uint8_t *ctx) {
    void *dev0 = AT(void *, ctx, 0x18);
    void *nd = VT(dev0, 0x2a8, void *(*)(void *))(dev0);   // (the NVNdevice, for the texture handles)
    if (AT(int32_t, ctx, 0x3a68)) SG_FN(0x53f880, void (*)(uint8_t *))(ctx);
#define CB0 AT(void *, ctx, 0x3a60)
    int bound = 0;
    uint32_t d = AT(uint32_t, ctx, 0x30);
    if (d) {
        if (d & 1) {
            NVNCALL_GOT(0x2614768, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, void *, void *, void *, void *))(CB0, AT(int32_t, ctx, 0x540),
                AT(void *, ctx, 0xa88), AT(void *, ctx, 0xa90), AT(void *, ctx, 0xa98), AT(void *, ctx, 0xaa0));
            d = AT(uint32_t, ctx, 0x30);
        }
        if (d & 2) {
            NVNCALL_GOT(0x2614770, nvnCommandBufferSetViewports, void (*)(void *, int32_t, int32_t, const float *))(CB0, 0, AT(int32_t, ctx, 0x538), (const float *)(ctx + 0x544));
            NVNCALL_GOT(0x2614778, nvnCommandBufferSetDepthRange, void (*)(void *, float, float))(CB0, AT(float, ctx, 0x644), AT(float, ctx, 0x648));
            d = AT(uint32_t, ctx, 0x30);
        }
        if (d & 4)
            NVNCALL_GOT(0x2614780, nvnCommandBufferSetScissors, void (*)(void *, int32_t, int32_t, const int32_t *))(CB0, 0, AT(int32_t, ctx, 0x53c), (const int32_t *)(ctx + 0x6c4));
        int32_t vmin = AT(int32_t, ctx, 0x2794), vmax = AT(int32_t, ctx, 0x2798);
        if (vmin <= vmax) {
            NVNCALL_GOT(0x2614788, nvnCommandBufferBindVertexBuffers, void (*)(void *, int32_t, int32_t, const void *))(CB0, vmin, 1 - vmin + vmax, ctx + 0x7c8);
            sig_range_reset(ctx + 0x2790);
        }
        d = AT(uint32_t, ctx, 0x30);
        if (d & 0x1000) { NVNCALL_GOT(0x2614790, nvnCommandBufferBindVertexStreamState, void (*)(void *, int32_t, const void *))(CB0, AT(int32_t, ctx, 0x9e4), ctx + 0x9e8); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x800) { NVNCALL_GOT(0x2614798, nvnCommandBufferBindVertexAttribState, void (*)(void *, int32_t, const void *))(CB0, AT(int32_t, ctx, 0x960), ctx + 0x964); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x20) { NVNCALL_GOT(0x26147a0, nvnCommandBufferBindPolygonState, void (*)(void *, const void *))(CB0, ctx + 0x930); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x8000) {   // (s0 = +0xa6c, s1 = +0xa68, s2 = +0xa70, as the instructions load them)
            NVNCALL_GOT(0x26147a8, nvnCommandBufferSetPolygonOffsetClamp, void (*)(void *, float, float, float))(CB0, AT(float, ctx, 0xa6c), AT(float, ctx, 0xa68), AT(float, ctx, 0xa70));
            d = AT(uint32_t, ctx, 0x30);
        }
        if (d & 0x10000) { NVNCALL_GOT(0x26147b0, nvnCommandBufferSetDepthClamp, void (*)(void *, uint32_t))(CB0, ctx[0xa74]); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x40) { NVNCALL_GOT(0x26147b8, nvnCommandBufferBindMultisampleState, void (*)(void *, const void *))(CB0, ctx + 0x940); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x80) { NVNCALL_GOT(0x26147c0, nvnCommandBufferBindDepthStencilState, void (*)(void *, const void *))(CB0, ctx + 0x938); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x100) {
            NVNCALL_GOT(0x26147c8, nvnCommandBufferBindBlendState, void (*)(void *, const void *))(CB0, ctx + 0x8f0);
            NVNCALL_GOT(0x26147d0, nvnCommandBufferSetBlendColor, void (*)(void *, const float *))(CB0, (const float *)(ctx + 0x8dc));
            d = AT(uint32_t, ctx, 0x30);
        }
        if (d & 0x200) { NVNCALL_GOT(0x26147d8, nvnCommandBufferBindColorState, void (*)(void *, const void *))(CB0, ctx + 0x958); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x400) { NVNCALL_GOT(0x26147e0, nvnCommandBufferBindChannelMaskState, void (*)(void *, const void *))(CB0, ctx + 0x95c); d = AT(uint32_t, ctx, 0x30); }
        if (d & 0x2000) {
            int32_t st = AT(int32_t, ctx, 0xa80);
            if (st) NVNCALL_GOT(0x26147e8, nvnCommandBufferBindProgram, void (*)(void *, void *, int32_t))(CB0, AT(void *, ctx, 0xa78), st);
            bound = 1;
        }
    }
    // the per-stage resources; the texture handles and their range live on the stack across the stages, as the game's do (the range starts limit 0x40, min 0x41,
    //   max -1, mask 0)
    uint64_t handles[64];
    uint8_t out[0x18]; AT(int32_t, out, 0) = 0x40; AT(int32_t, out, 4) = 0x41; AT(int32_t, out, 8) = -1; AT(int32_t, out, 0xc) = 0; AT(uint64_t, out, 0x10) = 0;
    if (AT(int32_t, ctx, 0x34) >= 1) {
        int64_t k = 0;
        do {
            uint32_t s = AT(uint32_t, ctx, 0x38 + 4 * k);
            uint8_t *r;
            r = ctx + (uint64_t)s * 0x18 + 0x27a8;   // uniform buffers
            if (AT(int32_t, r, 4) <= AT(int32_t, r, 8)) {
                int64_t i = AT(int32_t, r, 4); int32_t max = AT(int32_t, r, 8);
                do {
                    if (AT(uint64_t, r, 0x10) & (1ull << (i & 63))) {
                        NVNCALL_GOT(0x26147f0, nvnCommandBufferBindUniformBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, int64_t))(CB0, s, (int32_t)i,
                            AT(uint64_t, ctx, (uint64_t)s * 0x70 + 0xaa8 + 8 * i), (int64_t)AT(int32_t, ctx, (uint64_t)s * 0x38 + 0xd48 + 4 * i));
                        max = AT(int32_t, r, 8); bound = 1;
                    }
                } while (i++ < max);
                sig_range_reset(r);
            }
            r = ctx + (uint64_t)s * 0x18 + 0x28c8;   // storage buffers
            if (AT(int32_t, r, 4) <= AT(int32_t, r, 8)) {
                int64_t i = AT(int32_t, r, 4); int32_t max = AT(int32_t, r, 8);
                do {
                    if (AT(uint64_t, r, 0x10) & (1ull << (i & 63))) {
                        NVNCALL_GOT(0x26147f8, nvnCommandBufferBindStorageBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, int64_t))(CB0, s, (int32_t)i,
                            AT(uint64_t, ctx, (uint64_t)s * 0x70 + 0xe98 + 8 * i), (int64_t)AT(int32_t, ctx, (uint64_t)s * 0x38 + 0x1138 + 4 * i));
                        max = AT(int32_t, r, 8);
                    }
                } while (i++ < max);
                sig_range_reset(r);
            }
            // textures: handles for the stage's dirty slots (and the slots of dirty samplers), bound at the stage's binding remap
            SG_FN(0x53ff20, void (*)(uint8_t *, void *, uint8_t *, uint8_t *, uint64_t *, uint8_t *))(ctx, nd, ctx + (uint64_t)s * 0x18 + 0x2838, ctx + 0x29e8, handles, out);
            if (AT(int32_t, out, 4) <= AT(int32_t, out, 8)) {
                int64_t i = AT(int32_t, out, 4), max = AT(int32_t, out, 8); uint64_t mask = AT(uint64_t, out, 0x10);
                do {
                    if (mask & (1ull << (i & 63)))
                        NVNCALL_GOT(0x2614800, nvnCommandBufferBindTexture, void (*)(void *, uint32_t, int32_t, uint64_t))(CB0, s, AT(int32_t, ctx, 0x2188 + (uint64_t)s * 0x100 + 4 * i), handles[i]);
                } while (i++ < max);
                sig_range_reset(out);
            }
            r = ctx + (uint64_t)s * 0x18 + 0x2958;   // images
            if (AT(int32_t, r, 4) <= AT(int32_t, r, 8)) {
                int64_t i = AT(int32_t, r, 4); int32_t max = AT(int32_t, r, 8);
                do {
                    if (AT(uint64_t, r, 0x10) & (1ull << (i & 63))) {
                        NVNCALL_GOT(0x2614808, nvnCommandBufferBindImage, void (*)(void *, uint32_t, int32_t, uint64_t))(CB0, s, (int32_t)i, AT(uint64_t, ctx, 0x1588 + (uint64_t)s * 0x200 + 8 * i));
                        max = AT(int32_t, r, 8);
                    }
                } while (i++ < max);
                sig_range_reset(r);
            }
            k++;
        } while (k < AT(int32_t, ctx, 0x34));
    }
    uint32_t bar = AT(uint32_t, ctx, 0x2788); d = AT(uint32_t, ctx, 0x30);
    if (bound) { d |= 0x20000; bar |= 0x20; AT(uint32_t, ctx, 0x30) = d; }   // (+0x2788 itself is not changed here)
    if (bar && (d & 0x20000)) { NVNCALL_GOT(0x2614810, nvnCommandBufferBarrier, void (*)(void *, int32_t))(CB0, (int32_t)bar); AT(uint32_t, ctx, 0x2788) = 0; }
    AT(uint32_t, ctx, 0x30) = 0;
#undef CB0
}

// the draw statistics on the command list (+0x128 draws, +0x144 vertices, +0x148 indices for indexed draws, +0x140 / +0x138 primitives by SiGfx's topology +0x40c:
//   1 points, 2 lines (count / 2), 3 line strip (count + 1, as the game counts it), 4 triangles (count / 3), 5 triangle strip (count + 2); each times the
//   instance count (at least 1))
static void sig_draw_stats(uint8_t *ctx, int32_t count, int32_t inst, int indexed) {
    uint8_t *cl = AT(uint8_t *, ctx, 0x28);
    int32_t m = inst > 1 ? inst : 1, v = m * count;
    AT(int32_t, cl, 0x128) += 1; AT(int32_t, cl, 0x144) += v;
    if (indexed) AT(int32_t, cl, 0x148) += v;
    switch (AT(int32_t, ctx, 0x40c)) {
    case 1: AT(int32_t, cl, 0x140) += v; break;
    case 2: AT(int32_t, cl, 0x140) += m * (count / 2); break;
    case 3: AT(int32_t, cl, 0x140) += m * (count + 1); break;
    case 4: AT(int32_t, cl, 0x138) += m * (count / 3); break;
    case 5: AT(int32_t, cl, 0x138) += m * (count + 2); break;
    default: break;
    }
}
// [25] main+0x540130 DrawInstanced(count, first, instances, base instance): flush; DrawArrays, or DrawArraysInstanced for 2+ instances, with the primitive +0x8d8.
//   Returns 1
int sig_draw(uint8_t *ctx, int32_t count, int32_t first, int32_t inst, int32_t base_inst) {
    SIG_FLUSH(ctx);
    void *cb = AT(void *, ctx, 0x3a60); int32_t prim = AT(int32_t, ctx, 0x8d8);
    grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) { g->prim = prim; g->count = count; g->first = first; g->instances = inst > 1 ? inst : 1; g->base_instance = inst > 1 ? base_inst : 0; }
    else if (inst <= 1) NVNCALL_GOT(0x2614908, nvnCommandBufferDrawArrays, void (*)(void *, int32_t, int32_t, int32_t))(cb, prim, first, count);
    else NVNCALL_GOT(0x2614910, nvnCommandBufferDrawArraysInstanced, void (*)(void *, int32_t, int32_t, int32_t, int32_t, int32_t))(cb, prim, first, count, base_inst, inst);
    sig_draw_stats(ctx, count, inst, 0);
    return 1;
}
// [26] main+0x540270 DrawIndexedInstanced(count, first index, base vertex, instances, base instance): flush; the first index's address +0x8c8 + +0x8d4 * first;
//   DrawElementsBaseVertex, or DrawElementsInstanced for 2+ instances (primitive +0x8d8, index type +0x8d0). Returns 1
int sig_draw_indexed(uint8_t *ctx, int32_t count, int32_t first, int32_t base_vertex, int32_t inst, int32_t base_inst) {
    SIG_FLUSH(ctx);
    uint64_t a = AT(uint64_t, ctx, 0x8c8) + (uint64_t)((int64_t)AT(int32_t, ctx, 0x8d4) * (int64_t)first);
    void *cb = AT(void *, ctx, 0x3a60); int32_t prim = AT(int32_t, ctx, 0x8d8), it = AT(int32_t, ctx, 0x8d0);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) { g->prim = prim; g->itype = it; g->count = count; g->base_vertex = base_vertex; g->instances = inst > 1 ? inst : 1; g->base_instance = inst > 1 ? base_inst : 0; g->ib = a; }
    else if (inst <= 1)
        NVNCALL_GOT(0x2614918, nvnCommandBufferDrawElementsBaseVertex, void (*)(void *, int32_t, int32_t, int32_t, uint64_t, int32_t))(cb, prim, it, count, a, base_vertex);
    else
        NVNCALL_GOT(0x2614920, nvnCommandBufferDrawElementsInstanced, void (*)(void *, int32_t, int32_t, int32_t, uint64_t, int32_t, int32_t, int32_t))(cb, prim, it, count, a, base_vertex,
                                                                                                                                                    base_inst, inst);
    sig_draw_stats(ctx, count, inst, 1);
    return 1;
}
// [27] main+0x5403d0 DrawIndexedInstancedIndirect(args buffer): flush; Barrier(ORDER_INDIRECT_DATA 8); DrawElementsIndirect(primitive, index type, the index
//   buffer's address +0x8c8, the arguments' address args->vt+0xd8). Returns 0
int sig_draw_indexed_indirect(uint8_t *ctx, uint8_t *args) {
    SIG_FLUSH(ctx);
    NVNCALL_GOT(0x2614810, nvnCommandBufferBarrier, void (*)(void *, int32_t))(AT(void *, ctx, 0x3a60), 8);
    void *cb = AT(void *, ctx, 0x3a60); int32_t prim = AT(int32_t, ctx, 0x8d8), it = AT(int32_t, ctx, 0x8d0); uint64_t ib = AT(uint64_t, ctx, 0x8c8);
    uint64_t aa = VT(args, 0xd8, uint64_t (*)(void *))(args);
    grc_draw_indirect *g = gr_nvn_put(cb, GRC_DRAW_INDEXED_INDIRECT, sizeof *g);
    if (g) { g->prim = prim; g->itype = it; g->ib = ib; g->args = aa; }
    else NVNCALL_GOT(0x2614928, nvnCommandBufferDrawElementsIndirect, void (*)(void *, int32_t, int32_t, uint64_t, uint64_t))(cb, prim, it, ib, aa);
    return 0;
}
// [29] main+0x540470 Dispatch(x, y, z): flush; DispatchCompute; the list's +0x134 counts dispatches. Returns 0
int sig_dispatch(uint8_t *ctx, uint32_t x, uint32_t y, uint32_t z) {
    SIG_FLUSH(ctx);
    void *cb = AT(void *, ctx, 0x3a60);
    grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g);
    if (g) { g->x = (int32_t)x; g->y = (int32_t)y; g->z = (int32_t)z; }
    else NVNCALL_GOT(0x2614930, nvnCommandBufferDispatchCompute, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, x, y, z);
    AT(int32_t, AT(uint8_t *, ctx, 0x28), 0x134) += 1;
    return 0;
}
// [32] main+0x540670 SetMarker(name): with a command buffer, the name (a SiString) is copied to 256 bytes on the stack (main+0x4c4da0) and inserted as a debug marker
void sig_marker(uint8_t *ctx, void *name) {
    if (!AT(void *, ctx, 0x3a60)) return;
    char buf[0x100];
    SG_FN(0x4c4da0, void (*)(void *, char *, int32_t))(name, buf, 0x100);
    NVNCALL_GOT(0x2614938, nvnCommandBufferInsertDebugMarker, void (*)(void *, const char *))(AT(void *, ctx, 0x3a60), buf);
}
// [62] main+0x5408f0 BeginQuery(q): ResetCounter(SAMPLES_PASSED 1 for an occlusion query (q+0x78 == 1), else TIMESTAMP 0). Returns 1
int sig_query_begin(uint8_t *ctx, const uint8_t *q) {
    NVNCALL_GOT(0x2614940, nvnCommandBufferResetCounter, void (*)(void *, int32_t))(AT(void *, ctx, 0x3a60), AT(int32_t, q, 0x78) == 1 ? 1 : 0);
    return 1;
}
// [63] main+0x540940 EndQuery(q): ReportCounter(the same counter, q+0xb8 the report's GPU address). Returns 1
int sig_query_end(uint8_t *ctx, const uint8_t *q) {
    NVNCALL_GOT(0x2614948, nvnCommandBufferReportCounter, void (*)(void *, int32_t, uint64_t))(AT(void *, ctx, 0x3a60), AT(int32_t, q, 0x78) == 1, AT(uint64_t, q, 0xb8));
    return 1;
}
// [79] main+0x541f10 ClearShaderResources(stage mask, first, count): count clamped to 32 - first (also when negative); nothing for count 0 or first > 31. For each
//   stage bit (0x1 vertex, 0x2 fragment, 0x4 geometry, 0x10 tess control, 0x8 tess evaluation, 0x20 compute: NVN stages 0..5), in that order: BindTextures of
//   null handles (main+0x28eaeb0, zeros; the same address in Sword), the texture pool IDs +0x1288 + 4 * first zeroed (count entries), and the stage's texture
//   range (+0x2838 + s*0x18) widened to [first, first + count - 1] with the game's mask arithmetic (its shifts taken mod 64)
void sig_clear_textures(uint8_t *ctx, uint32_t stages, int32_t first, int32_t count) {
    if (!count) return;
    int32_t n = (first + count > 32 || count < 0) ? 32 - first : count;
    if ((uint32_t)first > 31) return;
    void *cb = AT(void *, ctx, 0x3a60);
    static const uint8_t bit[6] = { 0, 1, 2, 4, 3, 5 };
    for (uint32_t s = 0; s < 6; s++) {
        if (!(stages & (1u << bit[s]))) continue;
        NVNCALL_GOT(0x26149a8, nvnCommandBufferBindTextures, void (*)(void *, uint32_t, int32_t, int32_t, const uint64_t *))(cb, s, first, n, (const uint64_t *)(void *)(g_gr_main + 0x28eaeb0));
        SIG_MEMSET(ctx + 0x1288 + 4 * (int64_t)first, 0, (uint64_t)((int64_t)n << 2));
        int32_t last = first + n - 1;
        uint64_t keep = (~0ull >> ((uint32_t)-first & 63)) | (~0ull << ((uint32_t)last & 63));
        uint8_t *r = ctx + 0x2838 + 0x18 * s;
        if (AT(int32_t, r, 4) > first) AT(int32_t, r, 4) = first;
        if (AT(int32_t, r, 8) < last) AT(int32_t, r, 8) = last;
        AT(uint64_t, r, 0x10) |= ~keep;
    }
}
// [100] main+0x541eb0 SetTexturePool(pool) / [101] main+0x541ed0 SetSamplerPool(pool): on the DrawContext's command buffer
void sig_set_texture_pool(uint8_t *ctx, void *pool) { NVNCALL_GOT(0x2614998, nvnCommandBufferSetTexturePool, void (*)(void *, void *))(AT(void *, ctx, 0x3a60), pool); }
void sig_set_sampler_pool(uint8_t *ctx, void *pool) { NVNCALL_GOT(0x26149a0, nvnCommandBufferSetSamplerPool, void (*)(void *, void *))(AT(void *, ctx, 0x3a60), pool); }
// main+0x552140 / +0x552900 (the device's descriptor pools +0x748 / +0x750, from main+0x4fb3d0 at every Begin): the pool object's NVN pool (+0x50) set on a
//   command buffer
void sig_pool_set_texture(const uint8_t *po, void *cb) { NVNCALL_GOT(0x2614998, nvnCommandBufferSetTexturePool, void (*)(void *, void *))(cb, AT(void *, po, 0x50)); }
void sig_pool_set_sampler(const uint8_t *po, void *cb) { NVNCALL_GOT(0x26149a0, nvnCommandBufferSetSamplerPool, void (*)(void *, void *))(cb, AT(void *, po, 0x50)); }

// ---------- The flush's helpers (fork A) ----------
// The enum translations next to SiGfx's block (main+0x562f90..0x563300, Sword shift 0, all read only their arguments): SiGfx → NVN
#define SIG_VFMT(f)       SG_FN(0x562f90, int32_t (*)(int32_t))(f)            // vertex attribute format
#define SIG_BLENDF(f, a)  SG_FN(0x563190, int32_t (*)(int32_t, int32_t))(f, a) // blend factor (a: 0 colour, 1 alpha)
#define SIG_BLENDEQ(e)    SG_FN(0x563200, int32_t (*)(int32_t))(e)            // blend equation
#define SIG_PRIM(t)       SG_FN(0x563210, int32_t (*)(int32_t))(t)            // topology → NVN draw primitive
#define SIG_DEPTHF(f)     SG_FN(0x563240, int32_t (*)(int32_t))(f)            // depth function
#define SIG_CULL(c)       SG_FN(0x563280, int32_t (*)(int32_t))(c)            // cull mode
#define SIG_STENCILF(f)   SG_FN(0x5632a0, int32_t (*)(int32_t))(f)            // stencil function
#define SIG_STENCILOP(o)  SG_FN(0x5632d0, int32_t (*)(int32_t))(o)            // stencil op
#define SIG_POLYMODE(m)   SG_FN(0x563300, int32_t (*)(int32_t))(m)            // fill mode

// main+0x53f880: the state-override path, run by the flush while the override depth +0x3a68 is > 0 (DrawContext slot 84 pushes it). ctx: the DrawContext.
//   1. For every active stage of the override program (+0x3a70: ShaderProgram, +0x17c stage count, +0x180 stage list) and every dirty texture slot t of that
//      stage's texture range (+0x2838 + s*0x18: min +0x283c, max +0x2840, mask +0x2848; the range is not reset here): the texture's sampler slot +0x1488[t] =
//      the single dirty sampler slot when the sampler range (+0x29e8: min +0x29ec, max +0x29f0, mask +0x29f8) holds just one, else the slot k (0..63) of
//      +0x1388 (sampler pool IDs) holding the ID of the texture's default sampler (texture +0x3c00[t]: vt+0x108 → Sampler*, its vt+0x98 → pool ID); -1 if none.
//   2. The override dirty mask +0x3bf8 (0: done) rebuilds the NVN state objects of the shadow block from the override block +0x3a70.., ORing the flush's dirty
//      bits into +0x30: 0x88 polygon (+0x930) + multisample (+0x940) + depth clamp (+0xa74) → 0x18060; bit 6 colour (+0x958) / channel mask (+0x95c) / 8 blend
//      states (+0x8f0) → 0x700; bit 4 depth-stencil (+0x938) → 0x80; bit 0 program (+0xa78 / +0xa80 / +0x34 / +0x38..) → 0x2000; bit 1 vertex attribs
//      (+0x960 / +0x964..) → 0x800; bit 2 topology (+0x40c) and NVN primitive (+0x8d8) → 0x10. Then +0x3bf8 = 0 (not when bit 0 finds no program: it returns there).
//   Every nvn*State* call here works on the DrawContext's own structs (no command buffer).
void sig_flush_override(uint8_t *ctx) {
    if (AT(int32_t, ctx, 0x3a68) < 1) return;
    const uint8_t *prog = AT(uint8_t *, ctx, 0x3a70);
    int32_t ns = AT(int32_t, prog, 0x17c);
    for (int64_t i = 0; i < ns; i++) {
        uint32_t s = AT(uint32_t, prog, 0x180 + 4 * i);
        uint8_t *rg = ctx + (uint64_t)s * 0x18;                       // (the stage's texture range: +0x2838 limit, +0x283c min, +0x2840 max, +0x2848 mask)
        int64_t t = AT(int32_t, rg, 0x283c); int32_t max = AT(int32_t, rg, 0x2840);
        if (t > max) continue;
        do {
            if (AT(uint64_t, rg, 0x2848) & (1ull << (t & 63))) {
                int32_t k = AT(int32_t, ctx, 0x29ec);
                if (!(k == AT(int32_t, ctx, 0x29f0) && AT(uint64_t, ctx, 0x29f8))) {
                    void *tex = AT(void *, ctx, 0x3c00 + 8 * t);
                    void *smp = VT(tex, 0x108, void *(*)(void *))(tex);
                    k = -1;
                    if (smp) {
                        int32_t id = VT(smp, 0x98, int32_t (*)(void *))(smp);
                        for (int32_t j = 0; j < 0x40; j++) if (AT(int32_t, ctx, 0x1388 + 4 * j) == id) { k = j; break; }
                    }
                }
                AT(int32_t, ctx, 0x1488 + 4 * t) = k;
                max = AT(int32_t, rg, 0x2840);
            }
        } while (t++ < max);
        ns = AT(int32_t, prog, 0x17c);
    }
    uint32_t m = AT(uint32_t, ctx, 0x3bf8);
    if (!m) return;
    if (m & 0x88) {
        uint8_t *ps = ctx + 0x930, *ms = ctx + 0x940;
        NVNCALL_GOT(0x2614830, nvnPolygonStateSetDefaults, void (*)(void *))(ps);
        NVNCALL_GOT(0x2614838, nvnPolygonStateSetCullFace, void (*)(void *, int32_t))(ps, SIG_CULL(AT(int32_t, ctx, 0x3a80)));
        NVNCALL_GOT(0x2614840, nvnPolygonStateSetFrontFace, void (*)(void *, int32_t))(ps, AT(uint8_t, ctx, 0x3a98));
        NVNCALL_GOT(0x2614848, nvnPolygonStateSetPolygonMode, void (*)(void *, int32_t))(ps, SIG_POLYMODE(AT(int32_t, ctx, 0x3a84)));
        NVNCALL_GOT(0x2614850, nvnPolygonStateSetPolygonOffsetEnables, void (*)(void *, int32_t))(ps, 4);
        NVNCALL_GOT(0x2614858, nvnMultisampleStateSetDefaults, void (*)(void *))(ms);
        NVNCALL_GOT(0x2614860, nvnMultisampleStateSetMultisampleEnable, void (*)(void *, int32_t))(ms, AT(uint8_t, ctx, 0x3a99));
        NVNCALL_GOT(0x2614868, nvnMultisampleStateSetSamples, void (*)(void *, int32_t))(ms, AT(int32_t, ctx, 0x3a94));
        AT(uint8_t, ctx, 0xa74) = AT(uint8_t, ctx, 0x3a9c);           // depth clamp
        AT(uint32_t, ctx, 0x30) |= 0x18060u;
        m = AT(uint32_t, ctx, 0x3bf8);
    }
    if (m & 0x40) {
        // the 8 blend targets of the override block, 0x20 bytes each from +0x3ad0: +0 enable (byte), +4 / +8 colour src / dst factor, +0xc colour equation,
        //   +0x10 / +0x14 alpha src / dst factor, +0x18 alpha equation, +0x1c..+0x1f channel mask r g b a (bytes)
        void *cms = ctx + 0x95c, *cs = ctx + 0x958;
        NVNCALL_GOT(0x2614888, nvnChannelMaskStateSetDefaults, void (*)(void *))(cms);
        NVNCALL_GOT(0x2614890, nvnColorStateSetDefaults, void (*)(void *))(cs);
        for (int32_t i = 0; i < 8; i++) {
            const uint8_t *b = ctx + 0x3ad0 + 0x20 * i; uint8_t *bs = ctx + 0x8f0 + 8 * i;
            NVNCALL_GOT(0x2614898, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, int32_t))(cs, i, b[0]);
            NVNCALL_GOT(0x26148a0, nvnBlendStateSetDefaults, void (*)(void *))(bs);
            NVNCALL_GOT(0x26148a8, nvnBlendStateSetBlendTarget, void (*)(void *, int32_t))(bs, i);
            int32_t sc = SIG_BLENDF(AT(int32_t, b, 4), 0), dc = SIG_BLENDF(AT(int32_t, b, 8), 0);
            int32_t sa = SIG_BLENDF(AT(int32_t, b, 0x10), 1), da = SIG_BLENDF(AT(int32_t, b, 0x14), 1);
            NVNCALL_GOT(0x26148b0, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(bs, sc, dc, sa, da);
            int32_t ec = SIG_BLENDEQ(AT(int32_t, b, 0xc)), ea = SIG_BLENDEQ(AT(int32_t, b, 0x18));
            NVNCALL_GOT(0x26148b8, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(bs, ec, ea);
            NVNCALL_GOT(0x26148c0, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, int32_t, int32_t, int32_t, int32_t))(cms, i, b[0x1c], b[0x1d], b[0x1e], b[0x1f]);
        }
        AT(uint32_t, ctx, 0x30) |= 0x700u;
        m = AT(uint32_t, ctx, 0x3bf8);
    }
    if (m & 0x10) {
        uint8_t *ds = ctx + 0x938;
        NVNCALL_GOT(0x26148c8, nvnDepthStencilStateSetDefaults, void (*)(void *))(ds);
        NVNCALL_GOT(0x26148d0, nvnDepthStencilStateSetDepthTestEnable, void (*)(void *, int32_t))(ds, AT(uint8_t, ctx, 0x3aa4));
        NVNCALL_GOT(0x26148d8, nvnDepthStencilStateSetDepthWriteEnable, void (*)(void *, int32_t))(ds, AT(uint8_t, ctx, 0x3aa5));
        NVNCALL_GOT(0x26148e0, nvnDepthStencilStateSetDepthFunc, void (*)(void *, int32_t))(ds, SIG_DEPTHF(AT(int32_t, ctx, 0x3aa0)));
        NVNCALL_GOT(0x26148e8, nvnDepthStencilStateSetStencilTestEnable, void (*)(void *, int32_t))(ds, AT(uint8_t, ctx, 0x3aa8));
        // back face (NVN face 2): function +0x3ac8, ops +0x3abc / +0x3ac0 / +0x3ac4; front face (1): +0x3ab8, +0x3aac / +0x3ab0 / +0x3ab4
        NVNCALL_GOT(0x26148f0, nvnDepthStencilStateSetStencilFunc, void (*)(void *, int32_t, int32_t))(ds, 2, SIG_STENCILF(AT(int32_t, ctx, 0x3ac8)));
        int32_t o0 = SIG_STENCILOP(AT(int32_t, ctx, 0x3abc)), o1 = SIG_STENCILOP(AT(int32_t, ctx, 0x3ac0)), o2 = SIG_STENCILOP(AT(int32_t, ctx, 0x3ac4));
        NVNCALL_GOT(0x26148f8, nvnDepthStencilStateSetStencilOp, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(ds, 2, o0, o1, o2);
        NVNCALL_GOT(0x26148f0, nvnDepthStencilStateSetStencilFunc, void (*)(void *, int32_t, int32_t))(ds, 1, SIG_STENCILF(AT(int32_t, ctx, 0x3ab8)));
        o0 = SIG_STENCILOP(AT(int32_t, ctx, 0x3aac)); o1 = SIG_STENCILOP(AT(int32_t, ctx, 0x3ab0)); o2 = SIG_STENCILOP(AT(int32_t, ctx, 0x3ab4));
        NVNCALL_GOT(0x26148f8, nvnDepthStencilStateSetStencilOp, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(ds, 1, o0, o1, o2);
        AT(uint32_t, ctx, 0x30) |= 0x80u;
        m = AT(uint32_t, ctx, 0x3bf8);
    }
    if (m & 1) {
        uint8_t *p = AT(uint8_t *, ctx, 0x3a70);
        if (!p) return;                                                  // (as the game: +0x3bf8 stays)
        AT(void *, ctx, 0xa78) = p + 0xb8;                              // the NVNprogram inside the ShaderProgram
        AT(int32_t, ctx, 0xa80) = AT(int32_t, p, 0x178);                // its valid flag
        int64_t n = AT(int32_t, p, 0x17c);
        AT(int32_t, ctx, 0x34) = (int32_t)n;                            // active stage count, stage list at +0x38
        GR_FN(0x18fde50, void *(*)(void *, const void *, uint64_t))(ctx + 0x38, p + 0x180, (uint64_t)(n << 2));   // (an import's PLT stub: memcpy)
        AT(uint32_t, ctx, 0x30) |= 0x2000u;
        m = AT(uint32_t, ctx, 0x3bf8);
    }
    if (m & 2) {
        const uint8_t *vf = AT(uint8_t *, ctx, 0x3a78);                // the override vertex format: +0x3fc count, attributes from +0x84, 0x1c each (+0 format, +4 stream, +8 offset)
        if (vf) {
            int64_t n = AT(int32_t, vf, 0x3fc);
            if (n >= 1) {
                for (int64_t i = 0; i < n; ) {
                    const uint8_t *e = vf + 0x84 + 0x1c * i; void *st = ctx + 0x964 + 4 * i;
                    int32_t f = SIG_VFMT(AT(int32_t, e, 0));
                    NVNCALL_GOT(0x2614870, nvnVertexAttribStateSetDefaults, void (*)(void *))(st);
                    NVNCALL_GOT(0x2614878, nvnVertexAttribStateSetStreamIndex, void (*)(void *, int32_t))(st, AT(int32_t, e, 4));
                    NVNCALL_GOT(0x2614880, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t))(st, f, (int64_t)AT(int32_t, e, 8));
                    n = AT(int32_t, vf, 0x3fc); i++;
                    if (!(i < n)) break;
                }
                m = AT(uint32_t, ctx, 0x3bf8);
            }
            AT(int32_t, ctx, 0x960) = (int32_t)n;
            AT(uint32_t, ctx, 0x30) |= 0x800u;
        }
    }
    if (m & 4) {
        int32_t topo = AT(int32_t, ctx, 0x3bdc);
        AT(int32_t, ctx, 0x40c) = topo;
        int32_t prim = SIG_PRIM(topo);
        AT(int32_t, ctx, 0x8d8) = prim;
        AT(uint32_t, ctx, 0x30) |= 0x10u;
    }
    AT(uint32_t, ctx, 0x3bf8) = 0;
}

// main+0x53ff20: the texture handles of one stage. ctx: the DrawContext; dev: the NVNdevice; tr: the stage's texture range, sr: the sampler range (+0x29e8),
//   out: the stage's handle range (each {int limit, min, max, pad; u64 mask}); h: the stage's handle array [64].
//   Each dirty texture slot t: h[t] = GetTextureHandle(dev, +0x1288[t] (texture ID), +0x1388[max(+0x1488[t], 0)] (sampler ID, at least 0)); then each dirty
//   sampler k: h[j] for every slot j (0..63) whose sampler slot +0x1488[j] is k and whose texture ID is >= 1. Each handle written widens out (min, max, mask bit).
//   A range used is reset (min = limit + 1, max = -1, mask = 0). Nothing when both ranges are empty.
void sig_texture_handles(uint8_t *ctx, void *dev, uint8_t *tr, uint8_t *sr, uint64_t *h, uint8_t *out) {
    uint64_t (*gth)(void *, int32_t, int32_t) = NVNCALL_GOT(0x2614900, nvnDeviceGetTextureHandle, uint64_t (*)(void *, int32_t, int32_t));
    int32_t tmin = AT(int32_t, tr, 4), tmax = AT(int32_t, tr, 8), smin = AT(int32_t, sr, 4), smax = AT(int32_t, sr, 8);
    if (tmin > tmax && smin > smax) return;
    if (tmin <= tmax) {
        int64_t t = tmin; int32_t max = tmax;
        do {
            uint64_t bit = 1ull << (t & 63);
            if (AT(uint64_t, tr, 0x10) & bit) {
                int32_t k = AT(int32_t, ctx, 0x1488 + 4 * t); if (k < 0) k = 0;
                int32_t sid = AT(int32_t, ctx, 0x1388 + 4 * (uint64_t)(uint32_t)k); if (sid < 0) sid = 0;
                h[t] = gth(dev, AT(int32_t, ctx, 0x1288 + 4 * t), sid);
                int64_t omin = AT(int32_t, out, 4), omax = AT(int32_t, out, 8);
                AT(int32_t, out, 4) = (int32_t)(t < omin ? t : omin);
                AT(int32_t, out, 8) = (int32_t)(t > omax ? t : omax);
                AT(uint64_t, out, 0x10) |= bit;
                max = AT(int32_t, tr, 8);
            }
        } while (t++ < max);
        AT(int32_t, tr, 4) = AT(int32_t, tr, 0) + 1; AT(int32_t, tr, 8) = -1; AT(uint64_t, tr, 0x10) = 0;
    }
    if (smin > smax) return;
    int64_t k = AT(int32_t, sr, 4);
    if (k <= AT(int32_t, sr, 8)) {
        do {
            if (AT(uint64_t, sr, 0x10) & (1ull << (k & 63))) {
                for (int64_t j = 0; j < 0x40; j++) {
                    if (AT(int32_t, ctx, 0x1488 + 4 * j) != (int32_t)k) continue;
                    int32_t tid = AT(int32_t, ctx, 0x1288 + 4 * j);
                    if (tid < 1) continue;
                    h[j] = gth(dev, tid, AT(int32_t, ctx, 0x1388 + 4 * k));
                    uint64_t mk = AT(uint64_t, out, 0x10);
                    int64_t omin = AT(int32_t, out, 4), omax = AT(int32_t, out, 8);
                    AT(int32_t, out, 4) = (int32_t)(j < omin ? j : omin);
                    AT(int32_t, out, 8) = (int32_t)(j > omax ? j : omax);
                    AT(uint64_t, out, 0x10) = mk | (1ull << j);
                }
            }
        } while (k++ < AT(int32_t, sr, 8));
    }
    AT(int32_t, sr, 4) = AT(int32_t, sr, 0) + 1; AT(int32_t, sr, 8) = -1; AT(uint64_t, sr, 0x10) = 0;
}
// ---------- Part B (fork B): CopyResource, the command queue, the command list's creation / memory / finalize, the command cache ----------
// The SiGfx allocators' debug file names (string addresses differ in Sword: ADD immediates; the strings are the same). An allocator object: vt+0x38 alloc(size,
//   align, file, line), vt+0x40 array alloc(element size, count, align, file, line), vt+0x48 free(p, file, line), vt+0x50 destroy elements(p)
#define SIGB_STR(sh, sw) ((const char *)(g_gr_main + (g_gr_game == 2 ? (sw) : (sh))))
#define STR_CL  SIGB_STR(0x1c3001f, 0x1c2ffec)   // ".../SiGfx_NX_CommandList_Impl.cpp"
#define STR_ARR SIGB_STR(0x1c0a131, 0x1c0a0d9)   // "../../../../Include\SiCore/SiCore_Array.h"
#define STR_CC  SIGB_STR(0x1bda64b, 0x1bda630)   // ".../SiGfx_NX_CommandCache_Impl.cpp"
#define STR_Q   SIGB_STR(0x1c21670, 0x1c21626)   // ".../SiGfx_NX_CommandQueue_Impl.cpp"
typedef void *(*sigb_alloc_t)(void *, uint64_t, uint32_t, const char *, int);
typedef void *(*sigb_aalloc_t)(void *, uint32_t, uint64_t, uint32_t, const char *, int);
typedef void (*sigb_free_t)(void *, void *, const char *, int);
#define SIGB_FREE(a, p, file, line) VT(a, 0x48, sigb_free_t)(a, p, file, line)
// SiGfx's mutex (main+0x5966a0 lock / +0x5966c0 unlock: the object's +8; outside the block, the same offset in Sword)
#define SIGB_LOCK(m)   SG_FN(0x5966a0, int (*)(void *))(m)
#define SIGB_UNLOCK(m) SG_FN(0x5966c0, int (*)(void *))(m)
// a memory pool description as SiGfx builds it on its stack (0x58 bytes): +0 size, +0x24 4, +0x30 flags, +0x48 / +0x50 -1, the rest 0
static void sigB_pool_desc(uint8_t d[0x58], uint32_t size, uint32_t flags) {
    memset(d, 0, 0x58); AT(uint32_t, d, 0) = size; AT(uint32_t, d, 0x24) = 4; AT(uint32_t, d, 0x30) = flags; AT(int64_t, d, 0x48) = -1; AT(int64_t, d, 0x50) = -1;
}

// main+0x5389c0: a SiGfxBuffer's CPU writes flushed (its NVNbuffer at +0xd0, the size of one copy at +0xbc)
void sig_buffer_flush(uint8_t *buf) {
    NVNCALL_GOT(0x2614660, nvnBufferFlushMappedRange, void (*)(void *, int64_t, int64_t))(buf + 0xd0, 0, (int64_t)AT(int32_t, buf, 0xbc));
}

// main+0x540eb0: DrawContext [72] CopyResource(dst, src) → bool. Types (vt+0x40 → int*): 1 texture, 3 render buffer, 10 buffer; others fail. A copy region is
//   {x, y, z = 0, width, height (the texture's desc +0x14 / +0x18), depth 1}. With no command list open (+0x28 == 0) it takes the device's own (vt+0x2e0),
//   records into it, ends it, submits it on the device's queue (vt+0x2d8) and waits for it
int sig_copy_resource(uint8_t *ctx, uint8_t *dst, uint8_t *src) {
    uint32_t td = (uint32_t)*VT(dst, 0x40, const int32_t *(*)(void *))(dst);
    if (!(td <= 10 && ((1u << (td & 31)) & 0x40a))) return 0;
    uint32_t ts = (uint32_t)*VT(src, 0x40, const int32_t *(*)(void *))(src);
    if (!(ts <= 10 && ((1u << (ts & 31)) & 0x40a))) return 0;
    int32_t dreg[6] = { 0, 0, 0, 0, 0, 1 };
    void *dtex = NULL, *dview = NULL;
    if (td == 1) {
        const uint8_t *d = VT(dst, 0x98, const uint8_t *(*)(void *))(dst); dreg[3] = AT(int32_t, d, 0x14); dreg[4] = AT(int32_t, d, 0x18);
        dtex = VT(dst, 0x140, void *(*)(void *))(dst); dview = VT(dst, 0x148, void *(*)(void *))(dst);
    } else if (td == 3) {
        const uint8_t *d = VT(dst, 0x88, const uint8_t *(*)(void *))(dst); dreg[3] = AT(int32_t, d, 0x14); dreg[4] = AT(int32_t, d, 0x18);
        dtex = VT(dst, 0xc8, void *(*)(void *))(dst); dview = VT(dst, 0xd0, void *(*)(void *))(dst);
        SG_FN(0x55d460, int32_t (*)(void *))(dst);   // (a getter, its result unused, as the game)
    }
    uint8_t *cl = AT(uint8_t *, ctx, 0x28); int own = 0;
    if (!cl) { uint8_t *dev = AT(uint8_t *, ctx, 0x18); cl = VT(dev, 0x2e0, uint8_t *(*)(void *))(dev); own = 1; }
    void *cb = VT(cl, 0x78, void *(*)(void *))(cl);
    uint8_t *dev = AT(uint8_t *, ctx, 0x18);
    uint8_t *q = VT(dev, 0x2d8, uint8_t *(*)(void *))(dev);
    if (own) {
        VT(cl, 0x88, void (*)(void *))(cl);    // (the command list's begin: its command and control memory, main+0x53a7a0)
        VT(q, 0x40, int (*)(void *))(q);       // (the queue's statistics reset, main+0x54e3b0)
        NVNCALL_GOT(0x2614748, nvnCommandBufferBeginRecording, void (*)(void *))(cb);
    }
    if (td == 10 && ts == 10) {
        uint64_t s = VT(src, 0xd8, uint64_t (*)(void *))(src), d = VT(dst, 0xd8, uint64_t (*)(void *))(dst);
        const uint8_t *dd = VT(dst, 0x88, const uint8_t *(*)(void *))(dst);
        NVNCALL_GOT(0x2614980, nvnCommandBufferCopyBufferToBuffer, void (*)(void *, uint64_t, uint64_t, int64_t, int))(cb, s, d, (int64_t)AT(int32_t, dd, 4), 0);
    } else if (ts == 10) {
        SG_FN(0x5389c0, void (*)(void *))(src);   // (its CPU writes flushed: sig_buffer_flush)
        uint64_t s = VT(src, 0xd8, uint64_t (*)(void *))(src);
        NVNCALL_GOT(0x2614988, nvnCommandBufferCopyBufferToTexture, void (*)(void *, uint64_t, const void *, const void *, const void *, int))(cb, s, dtex, dview, dreg, 0);
    } else {
        int32_t sreg[6] = { 0, 0, 0, 0, 0, 1 };
        void *stex = NULL, *sview = NULL;
        if (ts == 1) {
            const uint8_t *d = VT(src, 0x98, const uint8_t *(*)(void *))(src); sreg[3] = AT(int32_t, d, 0x14); sreg[4] = AT(int32_t, d, 0x18);
            stex = VT(src, 0x140, void *(*)(void *))(src); sview = VT(src, 0x148, void *(*)(void *))(src);
        } else if (ts == 3) {
            const uint8_t *d = VT(src, 0x88, const uint8_t *(*)(void *))(src); sreg[3] = AT(int32_t, d, 0x14); sreg[4] = AT(int32_t, d, 0x18);
            stex = VT(src, 0xc8, void *(*)(void *))(src); sview = VT(src, 0xd0, void *(*)(void *))(src);
            SG_FN(0x55d460, int32_t (*)(void *))(src);
        }
        NVNCALL_GOT(0x2614990, nvnCommandBufferCopyTextureToTexture, void (*)(void *, const void *, const void *, const void *, const void *, const void *, const void *, int))(
            cb, stex, sview, sreg, dtex, dview, dreg, 0);
    }
    if (!own) return 1;
    void *one = cl;   // (the game's stack slot holding the command list: the submission's array of one)
    SG_FN(0x53a840, void (*)(void *))(cl);   // (the command list's end of recording: sig_cl_end_recording)
    VT(q, 0x50, int (*)(void *, int, void **))(q, 1, &one);                     // submit (main+0x54e3e0)
    int32_t idx = VT(q, 0x60, int32_t (*)(void *))(q);                           // fence + flush (main+0x54e550): the sync's index
    int r = VT(q, 0x68, int (*)(void *, int32_t))(q, idx);                       // wait for it (main+0x54e5d0)
    VT(q, 0x48, int (*)(void *))(q);
    return r & 1;
}

// ---------- SiGfxNXCommandQueue (vtable main+0x2502030): +0x18 the device, +0x24..+0x48 statistics (10 ints), +0x50 the NVNqueue (0x2000 bytes), +0x2058 the
//   syncs' allocator, +0x2060 / +0x2068 / +0x2078 / +0x2080 / +0x2088 the syncs' array (count, capacity, data, begin, end; 0x40-byte NVNsyncs), +0x2098 its
//   "not owned" flag, +0x20a0 the queue memory, +0x20a8 initialized, +0x20 the next sync's index ----------

// main+0x54e3e0: [11] submit n command lists (their handles: cl->vt+0x80 = cl+0x90, the last EndRecording's), in chunks of at most 128, adding each list's
//   statistics (cl+0x124..+0x148) to the queue's. (The game indexes the lists from the start again in each chunk: kept.) Always 1
int sig_queue_submit(uint8_t *q, int32_t n, uint8_t *const *cls) {
    if (n < 1) return 1;
    uint64_t h[0x80]; memset(h, 0, sizeof h);
    do {
        int32_t c = n < 0x80 ? n : 0x80;
        for (int64_t i = 0; i < c; i++) {
            uint8_t *cl = cls[i];
            h[i] = VT(cl, 0x80, uint64_t (*)(void *))(cl);
            for (int k = 0; k < 10; k++) AT(int32_t, q, 0x24 + 4 * k) += AT(int32_t, cl, 0x124 + 4 * k);
        }
        NVNCALL_GOT(0x2614a68, nvnQueueSubmitCommands, void (*)(void *, int, const uint64_t *))(q + 0x50, c, h);
        n -= c;
    } while (n > 0);
    return 1;
}
// main+0x54e550: [13] a fence on the next sync of the ring, and a flush; the ring index moves on (mod the count +0x2060). Returns the sync's index
int32_t sig_queue_fence(uint8_t *q) {
    uint32_t i = AT(uint32_t, q, 0x20);
    void *s = AT(uint8_t *, q, 0x2078) + ((uint64_t)i << 6);
    NVNCALL_GOT(0x2614a70, nvnQueueFenceSync, void (*)(void *, void *, int, int))(q + 0x50, s, 0, 1);
    NVNCALL_GOT(0x2614a78, nvnQueueFlush, void (*)(void *))(q + 0x50);
    uint32_t o = AT(uint32_t, q, 0x20);
    AT(uint32_t, q, 0x20) = (uint32_t)((uint64_t)(uint32_t)(o + 1) % AT(uint64_t, q, 0x2060));
    return (int32_t)o;
}
// main+0x54e5d0: [14] wait for the ring's sync idx (a poll; when not signalled, forever). Always 1
int sig_queue_wait(uint8_t *q, uint32_t idx) {
    int (*wait)(void *, uint64_t) = NVNCALL_GOT(0x2614488, nvnSyncWait, int (*)(void *, uint64_t));
    uint32_t r = (uint32_t)wait(AT(uint8_t *, q, 0x2078) + ((uint64_t)idx << 6), 0);
    if (r >= 2) wait(AT(uint8_t *, q, 0x2078) + ((uint64_t)idx << 6), UINT64_MAX);
    return 1;
}
// main+0x54dbe0: finalize (from the destructors +0x54db20 / +0x54de10): finish the queue, wait for and finalize every sync, free the array and the queue memory
void sig_queue_finalize(uint8_t *q) {
    if (!q[0x20a8]) return;
    NVNCALL_GOT(0x2614a18, nvnQueueFinish, void (*)(void *))(q + 0x50);
    if (AT(uint64_t, q, 0x2060)) {
        int (*wait)(void *, uint64_t) = NVNCALL_GOT(0x2614488, nvnSyncWait, int (*)(void *, uint64_t));
        void (*fin)(void *) = NVNCALL_GOT(0x26144a8, nvnSyncFinalize, void (*)(void *));
        for (uint64_t k = 0, off = 0; k < AT(uint64_t, q, 0x2060); k++, off += 0x40) { wait(AT(uint8_t *, q, 0x2078) + off, UINT64_MAX); fin(AT(uint8_t *, q, 0x2078) + off); }
    }
    if (!(q[0x2098] & 1)) {
        void *d = AT(void *, q, 0x2078);
        if (d) { void *a = AT(void *, q, 0x2058); if (a) { VT(a, 0x50, void (*)(void *, void *))(a, d); SIGB_FREE(a, d, STR_ARR, 0x5f2); } AT(void *, q, 0x2078) = NULL; }
    }
    AT(uint64_t, q, 0x2060) = 0; AT(uint64_t, q, 0x2068) = 0; AT(uint64_t, q, 0x2098) = 0;
    AT(uint64_t, q, 0x2078) = 0; AT(uint64_t, q, 0x2080) = 0; AT(uint64_t, q, 0x2088) = 0;
    NVNCALL_GOT(0x2614a20, nvnQueueFinalize, void (*)(void *))(q + 0x50);
    GR_FN(0x18fdc60, void *(*)(void *, int, size_t))(q + 0x50, 0, 0x2000);   // (memset, in nn's block: -0x90 in Sword)
    if (AT(void *, q, 0x20a0)) { void *a = AT(void *, q, 8); if (a) SIGB_FREE(a, AT(void *, q, 0x20a0), STR_Q, 0x9c); AT(void *, q, 0x20a0) = NULL; }
    q[0x20a8] = 0;
}
// main+0x54e120: the ring of 128 syncs (grown to 128 entries, the old ones copied), each initialized on the device. Always 1
int sig_queue_syncs(uint8_t *q) {
    uint64_t n = AT(uint64_t, q, 0x2060);
    if (n != 0x80) {
        uint8_t *nd;
        if (AT(uint64_t, q, 0x2068) >= 0x80) nd = AT(uint8_t *, q, 0x2078);
        else {
            void *a = AT(void *, q, 0x2058);
            nd = a ? VT(a, 0x40, sigb_aalloc_t)(a, 0x40, 0x80, 0x10, STR_ARR, 0x5d1) : NULL;
            if (!nd) { AT(uint64_t, q, 0x2060) = 0; AT(uint64_t, q, 0x2088) = 0; AT(uint64_t, q, 0x2080) = 0; goto init; }
            uint64_t c = n < 0x80 ? n : 0x80;
            for (uint64_t i = 0; i < c; i++) memcpy(nd + i * 0x40, AT(uint8_t *, q, 0x2078) + i * 0x40, 0x40);
            if (!(q[0x2098] & 1)) {
                void *old = AT(void *, q, 0x2078);
                if (old) { void *a2 = AT(void *, q, 0x2058); if (a2) { VT(a2, 0x50, void (*)(void *, void *))(a2, old); SIGB_FREE(a2, old, STR_ARR, 0x5f2); } AT(void *, q, 0x2078) = NULL; }
            }
            AT(uint64_t, q, 0x2098) = 0; AT(uint64_t, q, 0x2088) = 0; AT(uint64_t, q, 0x2080) = 0;
            AT(void *, q, 0x2078) = nd; AT(uint64_t, q, 0x2060) = c; AT(uint64_t, q, 0x2068) = 0x80;
        }
        AT(uint64_t, q, 0x2060) = 0x80; AT(void *, q, 0x2080) = nd; AT(void *, q, 0x2088) = nd + 0x2000;
    }
init:;
    void *dev = VT(AT(void *, q, 0x18), 0x2a8, void *(*)(void *))(AT(void *, q, 0x18));
    uint8_t (*sinit)(void *, void *) = NVNCALL_GOT(0x2614478, nvnSyncInitialize, uint8_t (*)(void *, void *));
    for (uint64_t off = 0; off != 0x2000; off += 0x40) sinit(AT(uint8_t *, q, 0x2078) + off, dev);
    q[0x20a8] = 1;
    return 1;
}
// main+0x54dee0: initialize: the sync ring, then the NVNqueue (+0x50) with the device's command / control memory sizes and flush threshold (GetInteger 0x51 /
//   0x5c / 0x56), overridden by the SiGfx device's +0xf8 / +0xfc / +0x100 (> 0: the value; < 0: the default × 64 / × 2 / × 128); its memory from the allocator +8
int sig_queue_init(uint8_t *q) {
    SG_FN(0x54e120, int (*)(void *))(q);
    void *dev = VT(AT(void *, q, 0x18), 0x2a8, void *(*)(void *))(AT(void *, q, 0x18));
    uint8_t b[0x40]; memset(b, 0, sizeof b);
    NVNCALL_GOT(0x2614a28, nvnQueueBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL_GOT(0x2614a30, nvnQueueBuilderSetDevice, void (*)(void *, void *))(b, dev);
    int32_t cmd = 0, ctl = 0, thr = 0;
    void (*geti)(void *, int, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int, int32_t *));
    geti(dev, 0x51, &cmd); geti(dev, 0x5c, &ctl); geti(dev, 0x56, &thr);
    const uint8_t *sd = AT(const uint8_t *, q, 0x18);
    int32_t w = AT(int32_t, sd, 0xf8); if (w >= 1) cmd = w; else if (w < 0) cmd = (int32_t)((uint32_t)cmd << 6);
    w = AT(int32_t, sd, 0xfc); if (w >= 1) ctl = w; else if (w < 0) ctl = (int32_t)((uint32_t)ctl << 1);
    w = AT(int32_t, sd, 0x100); if (w >= 1) thr = w; else if (w < 0) thr = (int32_t)((uint32_t)thr << 7);
    NVNCALL_GOT(0x2614a38, nvnQueueBuilderSetCommandMemorySize, void (*)(void *, int64_t))(b, (int64_t)cmd);
    NVNCALL_GOT(0x2614a40, nvnQueueBuilderSetControlMemorySize, void (*)(void *, int64_t))(b, (int64_t)ctl);
    NVNCALL_GOT(0x2614a48, nvnQueueBuilderSetCommandFlushThreshold, void (*)(void *, int64_t))(b, (int64_t)thr);
    uint64_t qm = NVNCALL_GOT(0x2614a50, nvnQueueBuilderGetQueueMemorySize, uint64_t (*)(const void *))(b);
    void *a = AT(void *, q, 8), *mem = NULL;
    if (a) mem = VT(a, 0x40, sigb_aalloc_t)(a, 1, qm, 0x1000, STR_Q, 0x7a);
    AT(void *, q, 0x20a0) = mem;
    NVNCALL_GOT(0x2614a58, nvnQueueBuilderSetQueueMemory, void (*)(void *, void *, uint64_t))(b, mem, qm);
    if ((NVNCALL_GOT(0x2614a60, nvnQueueInitialize, uint8_t (*)(void *, const void *))(q + 0x50, b) & 0xff) != 1) return 0;
    q[0x20a8] = 1;
    return 1;
}

// ---------- SiGfxNXCommandList (vtable main+0x2501770; made by Device [23] main+0x4f98f0, and +0x4f8710 at device start): +8 the allocator, +0x18 the
//   device, +0x58 a mutex, +0x80 its kind, +0x88 the NVNcommandBuffer (allocated, 0xa0 bytes), +0x90 the last EndRecording's handle, +0x98.. the memory pools'
//   array (+0xa0 allocator, +0xa8 count, +0xb0 capacity, +0xc0 data, +0xc8 / +0xd0 begin / end, +0xd8 growth, +0xe0 not owned), +0xe8 the current pool,
//   +0xf0 the control memory, +0xf8 the command memory's base (pool offset), +0x100 it aligned, +0x108 control size, +0x110 command size, +0x118 / +0x11c the
//   control / command alignments, +0x120 initialized, +0x121 externally recorded (no memory of its own), +0x124..+0x148 statistics, +0x150.. the retired
//   control blocks' array ({object, memory} 16 bytes: +0x160 count, +0x168 capacity, +0x178 data, +0x180 / +0x188 begin / end), +0x1a0.. the fences' array
//   (0x50 bytes {object, memory, NVNsync}: +0x1b0 count, +0x1c8 data) ----------

// main+0x539cf0: finalize (from Init and the destructors): the NVNcommandBuffer ended if recording, finalized and freed; the control memory freed; every
//   memory pool returned and released; the retired control blocks freed; every fence waited for, its object released and its memory freed
void sig_cl_finalize(uint8_t *cl) {
    if (cl[0x121]) goto done;
    if (cl[0x120]) {
        if (NVNCALL_GOT(0x26146e8, nvnCommandBufferIsRecording, uint8_t (*)(const void *))(AT(void *, cl, 0x88)) & 0xff)
            NVNCALL_GOT(0x26146f0, nvnCommandBufferEndRecording, uint64_t (*)(void *))(AT(void *, cl, 0x88));
        NVNCALL_GOT(0x26146f8, nvnCommandBufferFinalize, void (*)(void *))(AT(void *, cl, 0x88));
        void *p = AT(void *, cl, 0x88);
        if (p) { void *a = AT(void *, cl, 8); if (a) SIGB_FREE(a, p, STR_CL, 0xbb); AT(void *, cl, 0x88) = NULL; }
        AT(void *, cl, 0x88) = NULL; cl[0x120] = 0;
    }
    if (AT(void *, cl, 0xf0)) { void *a = AT(void *, cl, 8); SIGB_FREE(a, AT(void *, cl, 0xf0), STR_CL, 0xc2); AT(void *, cl, 0xf0) = NULL; }
    if (AT(int32_t, cl, 0xa8) >= 1)
        for (int64_t i = 0; i < (int64_t)AT(int32_t, cl, 0xa8); i++) {
            void *o = AT(void **, cl, 0xc0)[i];
            if (!o) continue;
            SG_FN(0x5530c0, void (*)(void *, uint64_t))(o, AT(uint64_t, cl, 0xf8));   // (the command memory returned to its pool)
            o = AT(void **, cl, 0xc0)[i];
            if (o) { VT(o, 0x18, int (*)(void *))(o); AT(void **, cl, 0xc0)[i] = NULL; }
        }
    if (AT(uint64_t, cl, 0x160))
        for (uint64_t k = 0, off = 0; k < AT(uint64_t, cl, 0x160); k++, off += 0x10) {
            void *o = *(void **)(AT(uint8_t *, cl, 0x178) + off);
            if (o) { VT(o, 0x18, int (*)(void *))(o); *(void **)(AT(uint8_t *, cl, 0x178) + off) = NULL; }
            void *a = AT(void *, cl, 8); SIGB_FREE(a, *(void **)(AT(uint8_t *, cl, 0x178) + off + 8), STR_CL, 0xd2);
        }
    if (AT(uint64_t, cl, 0x1b0)) {
        int (*wait)(void *, uint64_t) = NVNCALL_GOT(0x2614488, nvnSyncWait, int (*)(void *, uint64_t));
        for (uint64_t k = 0, off = 0; k < AT(uint64_t, cl, 0x1b0); k++, off += 0x50) {
            wait(AT(uint8_t *, cl, 0x1c8) + off + 0x10, UINT64_MAX);
            void *o = *(void **)(AT(uint8_t *, cl, 0x1c8) + off);
            if (o) { VT(o, 0x18, int (*)(void *))(o); *(void **)(AT(uint8_t *, cl, 0x1c8) + off) = NULL; }
            void *a = AT(void *, cl, 8); SIGB_FREE(a, *(void **)(AT(uint8_t *, cl, 0x1c8) + off + 8), STR_CL, 0xd8);
        }
    }
done:
    AT(uint64_t, cl, 0x90) = 0; AT(uint64_t, cl, 0xf8) = 0; AT(uint64_t, cl, 0x100) = 0;
}
// main+0x53a0b0: initialize(kind) → bool: finalize, allocate and initialize the NVNcommandBuffer, the first command memory pool (512 KB rounded to the command
//   alignment, flags 0x22), 64 KB of control memory, the command list's begin (vt+0x88: the memory added), and the memory callback (main+0x53a3c0, through the
//   GOT entry main+0x2614710) with the list as its data
int sig_cl_init(uint8_t *cl, int32_t kind) {
    SG_FN(0x539cf0, void (*)(void *))(cl);
    AT(int32_t, cl, 0x80) = kind;
    void *dev = VT(AT(void *, cl, 0x18), 0x2a8, void *(*)(void *))(AT(void *, cl, 0x18));
    void *a = AT(void *, cl, 8);
    void *cb = VT(a, 0x38, sigb_alloc_t)(a, 0xa0, 0x10, STR_CL, 0x5c);
    AT(void *, cl, 0x88) = cb;
    if (!cb) return 0;
    if ((NVNCALL_GOT(0x2614700, nvnCommandBufferInitialize, uint8_t (*)(void *, void *))(cb, dev) & 0xff) != 1) return 0;
    void (*geti)(void *, int, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int, int32_t *));
    geti(dev, 0x13, (int32_t *)(cl + 0x11c)); geti(dev, 0x14, (int32_t *)(cl + 0x118));
    // the pools' array: one entry
    int64_t n = AT(int64_t, cl, 0xa8);
    if (n != 1) {
        uint8_t *d;
        if (AT(uint64_t, cl, 0xb0)) d = AT(uint8_t *, cl, 0xc0);
        else {
            void *ar = AT(void *, cl, 0xa0);
            d = ar ? VT(ar, 0x40, sigb_aalloc_t)(ar, 8, 1, 0x10, STR_ARR, 0x5d1) : NULL;
            if (!d) { AT(uint64_t, cl, 0xa8) = 0; AT(uint64_t, cl, 0xc8) = 0; AT(uint64_t, cl, 0xd0) = 0; goto pools; }
            if (n) *(void **)d = *AT(void **, cl, 0xc0);
            if (!(cl[0xe0] & 1)) {
                void *old = AT(void *, cl, 0xc0);
                if (old) { void *ar2 = AT(void *, cl, 0xa0); if (ar2) SIGB_FREE(ar2, old, STR_ARR, 0x5f2); AT(void *, cl, 0xc0) = NULL; }
            }
            AT(uint64_t, cl, 0xc8) = 0; AT(uint64_t, cl, 0xe0) = 0; AT(uint64_t, cl, 0xd0) = 0; AT(void *, cl, 0xc0) = d;
            AT(uint64_t, cl, 0xa8) = n != 0; AT(uint64_t, cl, 0xb0) = 1;
        }
        AT(uint64_t, cl, 0xa8) = 1; AT(void *, cl, 0xc8) = d; AT(void *, cl, 0xd0) = d + 8;
    }
pools:;
    void *o = VT(cl, 0x28, void *(*)(void *))(cl);
    void *pool = VT(o, 0xf0, void *(*)(void *, int, void *))(o, 0, NULL);
    AT(void **, cl, 0xc0)[0] = pool;
    int64_t al = AT(int32_t, cl, 0x11c);
    uint32_t sz = (uint32_t)((al + 0x7ffff) & -al);
    uint8_t desc[0x58]; sigB_pool_desc(desc, sz, 0x22);
    void *p0 = AT(void **, cl, 0xc0)[0];
    if (!(VT(p0, 0x40, int (*)(void *, const void *))(p0, desc) & 1)) return 0;
    if (!(SG_FN(0x553070, int (*)(void *, int64_t, int64_t, void *))(AT(void **, cl, 0xc0)[0], (int64_t)(int32_t)sz, (int64_t)AT(int32_t, cl, 0x11c), cl + 0xf8) & 1)) return 0;
    int64_t al2 = AT(int32_t, cl, 0x11c);
    AT(uint64_t, cl, 0x100) = (AT(uint64_t, cl, 0xf8) + (uint64_t)al2 - 1) & (uint64_t)-al2;
    a = AT(void *, cl, 8);
    void *ctl = VT(a, 0x38, sigb_alloc_t)(a, 0x10000, AT(uint32_t, cl, 0x118), STR_CL, 0x8a);
    AT(void *, cl, 0xf0) = ctl;
    if (!ctl) { NVNCALL_GOT(0x26146f8, nvnCommandBufferFinalize, void (*)(void *))(AT(void *, cl, 0x88)); return 0; }
    VT(cl, 0x88, void (*)(void *))(cl);
    AT(uint64_t, cl, 0x108) = 0x10000; AT(uint64_t, cl, 0x110) = 0x80000;
    NVNCALL_GOT(0x2614708, nvnCommandBufferSetMemoryCallback, void (*)(void *, void *))(AT(void *, cl, 0x88), *(void *const *)(void *)(g_gr_main + 0x2614710));
    NVNCALL_GOT(0x2614718, nvnCommandBufferSetMemoryCallbackData, void (*)(void *, void *))(AT(void *, cl, 0x88), cl);
    AT(uint64_t, cl, 0x90) = 0; AT(uint16_t, cl, 0x120) = 1;
    return 1;
}
// main+0x53a3c0: the NVN memory callback (cb, event, size, data = the command list). Out of command memory (0): the next pool of the array (a new one made
//   when this was the last: size + the current pool's size, aligned), added from the command base, the current pool's CPU contents (+0x448) copied into it;
//   out of control memory (1): a new block of max(2 × the last size, last + size), the old block retired to +0x178. (The game returns with the mutex held when
//   a new pool fails to initialize: kept.)
void sig_cl_memory_callback(void *cb, int32_t event, uint64_t size, uint8_t *cl) {
    (void)cb;
    if (cl[0x121]) return;
    if (event == 1) {
        SIGB_LOCK(cl + 0x58);
        uint64_t cs = AT(uint64_t, cl, 0x108), dbl = cs << 1, sum = cs + size, want = dbl > sum ? dbl : sum;
        void *a = AT(void *, cl, 8);
        void *m = VT(a, 0x38, sigb_alloc_t)(a, want, AT(uint32_t, cl, 0x118), STR_CL, 0x1de);
        if (m) {
            NVNCALL_GOT(0x2614728, nvnCommandBufferAddControlMemory, void (*)(void *, void *, uint64_t))(AT(void *, cl, 0x88), m, want);
            uint64_t old = AT(uint64_t, cl, 0x160), nn = old + 1;
            int ok = 1;
            if (!(AT(uint64_t, cl, 0x168) > nn)) ok = SG_FN(0x53b010, int (*)(void *, uint64_t, int))(cl + 0x150, nn, 1) & 1;
            if (!ok) { AT(uint64_t, cl, 0x160) = 0; AT(uint64_t, cl, 0x180) = 0; AT(uint64_t, cl, 0x188) = 0; }
            else {
                AT(uint64_t, cl, 0x160) = nn;
                if (!nn) { AT(uint64_t, cl, 0x180) = 0; AT(uint64_t, cl, 0x188) = 0; }
                else { uint8_t *d = AT(uint8_t *, cl, 0x178); AT(void *, cl, 0x180) = d; AT(void *, cl, 0x188) = d + nn * 16; }
            }
            uint8_t *e = AT(uint8_t *, cl, 0x178) + old * 16;
            AT(uint64_t, e, 0) = 0; AT(void *, e, 8) = AT(void *, cl, 0xf0);
            AT(void *, cl, 0xf0) = m; AT(uint64_t, cl, 0x108) = want;
        }
        SIGB_UNLOCK(cl + 0x58);
        return;
    }
    if (event != 0) return;
    SIGB_LOCK(cl + 0x58);
    void *cur = AT(void **, cl, 0xc0)[(int64_t)AT(int32_t, cl, 0xe8)];
    uint64_t need = (uint64_t)(int64_t)*VT(cur, 0x38, const int32_t *(*)(void *))(cur) + size;
    int32_t i = AT(int32_t, cl, 0xe8);
    uint8_t *np;
    if (i >= AT(int32_t, cl, 0xa8) - 1) {
        int64_t al = AT(int32_t, cl, 0x11c);
        void *o = VT(cl, 0x28, void *(*)(void *))(cl);
        np = VT(o, 0xf0, uint8_t *(*)(void *, int, void *))(o, 0, NULL);
        uint64_t asz = ((uint64_t)al - 1 + need) & (uint64_t)-al;
        uint8_t desc[0x58]; sigB_pool_desc(desc, (uint32_t)asz, 0x22);
        if (!(VT(np, 0x40, int (*)(void *, const void *))(np, desc) & 1)) return;
        if (!(SG_FN(0x553070, int (*)(void *, int64_t, int64_t, void *))(np, (int64_t)(int32_t)asz, al, cl + 0xf8) & 1)) return;
        AT(uint64_t, cl, 0x100) = ((uint64_t)al - 1 + AT(uint64_t, cl, 0xf8)) & (uint64_t)-al;
        uint64_t cnt = AT(uint64_t, cl, 0xa8), cap = AT(uint64_t, cl, 0xb0);
        int ok = 1;
        if (cnt >= cap) {
            uint64_t g = AT(uint64_t, cl, 0xd8), nc = g ? g + cap : (cap << 1 ? cap << 1 : 1);
            ok = SG_FN(0x4fb560, int (*)(void *, uint64_t, int))(cl + 0x98, nc, 1) & 1;
            cnt = AT(uint64_t, cl, 0xa8);
        }
        if (ok) {
            AT(void **, cl, 0xc0)[cnt] = np;
            uint64_t c2 = AT(uint64_t, cl, 0xa8) + 1; AT(uint64_t, cl, 0xa8) = c2;
            uint8_t *d = AT(uint8_t *, cl, 0xc0); AT(void *, cl, 0xc8) = d; AT(void *, cl, 0xd0) = d + c2 * 8;
        } else { AT(uint64_t, cl, 0xa8) = 0; AT(uint64_t, cl, 0xc8) = 0; AT(uint64_t, cl, 0xd0) = 0; }
    } else np = AT(uint8_t **, cl, 0xc0)[i + 1];
    if (np) {
        void *cbuf = AT(void *, cl, 0x88);
        void *pool = VT(np, 0x80, void *(*)(void *))(np);
        NVNCALL_GOT(0x2614720, nvnCommandBufferAddCommandMemory, void (*)(void *, void *, int64_t, uint64_t))(cbuf, pool, AT(int64_t, cl, 0x100), need);
        void *dm = AT(void *, np, 0x448);
        uint8_t *c2 = AT(uint8_t **, cl, 0xc0)[(int64_t)AT(int32_t, cl, 0xe8)];
        void *sm = AT(void *, c2, 0x448);
        int64_t len = *VT(c2, 0x38, const int32_t *(*)(void *))(c2);
        GR_FN(0x18fde50, void *(*)(void *, const void *, size_t))(dm, sm, (size_t)len);   // (memcpy, in nn's block: -0x90 in Sword)
        AT(uint64_t, cl, 0x110) = need;
    }
    SIGB_UNLOCK(cl + 0x58);
}

// ---------- SiGfxNXCommandCache (made by Device [25] main+0x4f9a30; 0xf8 bytes): +8 allocator base (+0x4bf710), +0x18 the device, +0x20 its kind, +0x28 an
//   embedded NVNcommandBuffer (to +0xc8), +0xc8 ?, +0xd0 its memory pool, +0xd8 the control memory, +0xe0 the pool's base, +0xe8 it aligned, +0xf0 initialized.
//   Its vtable through the GOT entry main+0x2614a00 (+0x10) ----------
static void sigB_cc_release(uint8_t *c) {   // (the two destructors' common part, up to the base's destructor)
    AT(void *, c, 0) = (uint8_t *)*(void *const *)(void *)(g_gr_main + 0x2614a00) + 0x10;
    if (c[0xf0]) { NVNCALL_GOT(0x26146f8, nvnCommandBufferFinalize, void (*)(void *))(c + 0x28); memset(c + 0x28, 0, 0xa0); c[0xf0] = 0; }
    if (AT(void *, c, 0xd8)) { void *a = AT(void *, c, 8); SIGB_FREE(a, AT(void *, c, 0xd8), STR_CC, 0x90); AT(void *, c, 0xd8) = NULL; }
    void *o = AT(void *, c, 0xd0);
    if (o) {
        SG_FN(0x5530c0, void (*)(void *, uint64_t))(o, AT(uint64_t, c, 0xe0));
        o = AT(void *, c, 0xd0);
        if (o) { VT(o, 0x18, int (*)(void *))(o); AT(void *, c, 0xd0) = NULL; }
    }
    AT(uint64_t, c, 0xc8) = 0; AT(uint64_t, c, 0xe0) = 0; AT(uint64_t, c, 0xe8) = 0;
}
// main+0x54d550: [1] destructor
void sig_cc_dtor(uint8_t *c) { sigB_cc_release(c); SG_FN(0x4bf750, void (*)(void *))(c + 8); }
// main+0x54d630: [2] deleting destructor (operator delete main+0xce0)
void sig_cc_delete(uint8_t *c) { sigB_cc_release(c); SG_FN(0x4bf750, void (*)(void *))(c + 8); SG_FN(0xce0, void (*)(void *))(c); }
// main+0x54d710: initialize(kind) → bool: the embedded NVNcommandBuffer on the device, a pool of 512 bytes rounded to the command alignment (flags 0), 512
//   bytes of command memory from it and 512 of control memory
int sig_cc_init(uint8_t *c, int32_t kind) {
    AT(int32_t, c, 0x20) = kind;
    void *dev = VT(AT(void *, c, 0x18), 0x2a8, void *(*)(void *))(AT(void *, c, 0x18));
    void *cb = c + 0x28;
    if ((NVNCALL_GOT(0x2614700, nvnCommandBufferInitialize, uint8_t (*)(void *, void *))(cb, dev) & 0xff) != 1) return 0;
    int32_t ctlal = 0, cmdal = 0;
    void (*geti)(void *, int, int32_t *) = NVNCALL_GOT(0x2613a38, nvnDeviceGetInteger, void (*)(void *, int, int32_t *));
    geti(dev, 0x13, &cmdal); geti(dev, 0x14, &ctlal);
    int64_t al = cmdal;
    uint64_t sz = ((uint64_t)al + 0x1ff) & (uint64_t)-al;
    void *o = VT(c, 0x28, void *(*)(void *))(c);
    void *np = VT(o, 0xf0, void *(*)(void *, int, void *))(o, 0, NULL);
    AT(void *, c, 0xd0) = np;
    uint8_t desc[0x58]; sigB_pool_desc(desc, (uint32_t)sz, 0);
    if (!(VT(np, 0x40, int (*)(void *, const void *))(np, desc) & 1)) return 0;
    if (!(SG_FN(0x553070, int (*)(void *, int64_t, int64_t, void *))(AT(void *, c, 0xd0), (int64_t)(int32_t)sz, (int64_t)cmdal, c + 0xe0) & 1)) return 0;
    int64_t a9 = cmdal;
    AT(uint64_t, c, 0xe8) = (AT(uint64_t, c, 0xe0) + (uint64_t)a9 - 1) & (uint64_t)-a9;
    void *a = AT(void *, c, 8);
    void *ctl = VT(a, 0x38, sigb_alloc_t)(a, 0x200, (uint32_t)ctlal, STR_CC, 0x6f);
    AT(void *, c, 0xd8) = ctl;
    if (!ctl) { NVNCALL_GOT(0x26146f8, nvnCommandBufferFinalize, void (*)(void *))(cb); return 0; }
    void *pool = VT(AT(void *, c, 0xd0), 0x80, void *(*)(void *))(AT(void *, c, 0xd0));
    NVNCALL_GOT(0x2614720, nvnCommandBufferAddCommandMemory, void (*)(void *, void *, int64_t, uint64_t))(cb, pool, AT(int64_t, c, 0xe8), 0x200);
    NVNCALL_GOT(0x2614728, nvnCommandBufferAddControlMemory, void (*)(void *, void *, uint64_t))(cb, AT(void *, c, 0xd8), 0x200);
    AT(uint64_t, c, 0xc8) = 0; c[0xf0] = 1;
    return 1;
}
