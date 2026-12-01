// The game renderer for Scarlet / Violet 4.0.0, round 2 (gr_api_pal_eng.c has round 1): Game Freak's engine renderer's remaining NVN users. The pass's downsample
//   list; the frame's timer read; the engine core's device, queue, window and sync set-up and the per-frame window acquire (main+0xbcb000..0xbce000); the buffer
//   upload helpers, the pools' and objects' finalizers (main+0x26xxxxx). Read from the instructions (Ghidra scarlet_main.elf, address = main + 0x100000: every number
//   here is a MAIN offset), not the decompile. Every function's words are the same in Violet's main.
//
// Every NVN call is NVNCALL with the slot the game read: the SDK's direct table (main+0x475cxxx, through the engine's GOT main+0x46d8da8 / +0x46e0bd0..), the
//   nn::gfx variables (main+0x46ffxxx, through the GOT main+0x46d2xxx: nvnProgramFinalize, nvnMemoryPoolFinalize), or the bootstrap's own pointer main+0x475dab8
//   (nvnDeviceInitialize, fetched by name at main+0x14c0050). Calls of other game functions stay calls (GR_FN).
//
// A resource reference r (+0x70 its owner, +0x30 its key) resolves to its entry {u8 valid; obj} by main+0xbcbbb0(*(owner + 0x110) + a frame offset, r + 0x30); a
//   buffer object's NVNbuffer is obj+0x20.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>

#define U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U16(p, o) (*(uint16_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define PF_V(obj, off, T) ((T)((*(void *const *const *)(void *)(obj))[(off) / 8]))
#define MAINP(off) ((void *)(g_gr_main + (off)))

typedef struct { uint64_t q[4]; } pf_r32;   // a 32-byte value returned through x8
typedef struct { uint64_t a, b; } pf_pair;  // a 16-byte value returned in x0 / x1

void paleg_downsample(uint8_t *ctx, const uint8_t *src, const uint8_t *dst);   // gr_api_pal_eng.c (main+0x260be44: not hookable)

// ---------- helpers ----------
static const uint8_t *palf_res_at(const uint8_t *r, int64_t off) {
    return GR_FN(0xbcbbb0, const uint8_t *(*)(uint64_t, const uint8_t *))(U64(PTR(r, 0x70), 0x110) + (uint64_t)off, r + 0x30);
}
static void palf_abort31(void) {   // AbortImpl (main+0x343cf90): a buffer object without its NVNbuffer
    GR_FN(0x343cf90, void (*)(const char *, const char *, const char *, int))
        ((const char *)MAINP(0x3afe5ff), (const char *)MAINP(0x3b9a4a6), (const char *)MAINP(0x3b651f4), 0x31);
}
static void palf_abort58(void) {   // AbortImpl (main+0x343e5c0): a reference count below 0
    GR_FN(0x343e5c0, void (*)(const char *, const char *, const char *, int, const char *))
        ((const char *)MAINP(0x3b62fd2), (const char *)MAINP(0x3b4f8a8), (const char *)MAINP(0x3af6f55), 0x58, (const char *)MAINP(0x3b3adda));
}
static void palf_abort53(void) {   // AbortImpl: a reference count past its maximum
    GR_FN(0x343e5c0, void (*)(const char *, const char *, const char *, int, const char *))
        ((const char *)MAINP(0x3ba57aa), (const char *)MAINP(0x3b62fb7), (const char *)MAINP(0x3af6f55), 0x53, (const char *)MAINP(0x3ba57b5));
}
// an entry's buffer mapped (nvnBufferMap): NULL when the entry is not valid or has no object
static void *palf_map(const uint8_t *e) {
    if (!e[0] || !PTR(e, 8)) return NULL;
    void *nb = PTR(PTR(e, 8), 0x20); if (!nb) palf_abort31();
    return NVNCALL(0x475ce48, nvnBufferMap, void *(*)(void *))(nb);
}
// intrusive reference counts (+0x28): up (abort at -1), down (the object's vt+0x10 at 0, abort below)
static void palf_ref_up(uint8_t *o) { if (__atomic_fetch_add((uint32_t *)(o + 0x28), 1, __ATOMIC_ACQ_REL) == 0xffffffffu) palf_abort53(); }
static void palf_ref_down(uint8_t *o) {
    uint32_t old = __atomic_fetch_sub((uint32_t *)(o + 0x28), 1, __ATOMIC_ACQ_REL);
    if (old == 1) PF_V(o, 0x10, void (*)(void *))(o);
    else if (old == 0) palf_abort58();
}
// freeing through an allocator: vt+0xf8 & 1 with main+0xb4e600()+0x12c8 >= 1: main+0xb48fe8, else vt+0x18
static void palf_free(void *a, void *p, uint64_t size, uint64_t align) {
    if ((PF_V(a, 0xf8, uint32_t (*)(void *))(a) & 1) && I32(GR_FN(0xb4e600, uint8_t *(*)(void))(), 0x12c8) >= 1)
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
    else PF_V(a, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
}
// the same where the game asks main+0xb4e564(a) instead
static void palf_free2(void *a, void *p, uint64_t size, uint64_t align) {
    if (GR_FN(0xb4e564, uint32_t (*)(void *))(a) & 1) GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
    else PF_V(a, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(a, p, size, align);
}
// the thread's allocator scope (the TLS slot *main+0xf53840(): 16 allocators, the count at +0x80), as the containers push it around a construction
static uint8_t *palf_scope_push(void *a) {
    uint8_t *t = GR_FN(0x343da20, uint8_t *(*)(uint32_t))(*GR_FN(0xf53840, uint32_t *(*)(void))());
    uint64_t n = U64(t, 0x80); if (n >= 16) GR_FN(0x343c640, void (*)(void))();
    ((void **)t)[n] = a; U64(t, 0x80) = U64(t, 0x80) + 1;
    return t;
}
static void palf_scope_pop(uint8_t *t) { U64(t, 0x80) = U64(t, 0x80) - 1; }

// ---------- the pass's downsamples (main+0xb60fc4) ----------
// (obj, ctx): obj+0x250..+0x258, 16 bytes {index; destination reference}. Index < 0: the source from main+0xd02ad4(obj) (a counted reference); else the first entry
//   with that index in the list +0x48 of the material obj+0x58 (then of obj+0x148's, ...; 40 bytes {index; +8 the reference}), held while used. Downsample(source,
//   destination) by main+0x260be44 (not hookable: paleg_downsample does what it does)
void palf_downsamples(uint8_t *obj, uint8_t *ctx) {
    for (const uint8_t *e = PTR(obj, 0x250), *end = PTR(obj, 0x258); e != end; e += 0x10) {
        if (!PTR(e, 8)) continue;
        int32_t idx = I32(e, 0);
        if (idx < 0) {
            pf_r32 out; memset(&out, 0, sizeof out);
            out = GR_FN(0xd02ad4, pf_r32 (*)(uint8_t *))(obj);
            uint8_t *src = (uint8_t *)(uintptr_t)out.q[0]; if (!src) continue;
            const uint8_t *s = palf_res_at(src, 0), *d = palf_res_at(PTR(e, 8), 0);
            paleg_downsample(ctx, s, d);
            palf_ref_down(src);
            continue;
        }
        for (uint8_t *x = obj; x; x = PTR(x, 0x148)) {
            uint8_t *m = PTR(x, 0x58), *l;
            if (!m) l = *(uint8_t *volatile *)(uintptr_t)0x48;   // (the game reads address 0x48 here: a fault, as there)
            else { palf_ref_up(m); l = PTR(m, 0x48); palf_ref_down(m); }
            if (!l) continue;
            uint8_t *f = PTR(l, 0), *fe = PTR(l, 8);
            while (f != fe && I32(f, 0) != idx) f += 0x28;
            if (f == fe) continue;
            uint8_t *src = PTR(f, 8); if (!src) continue;
            palf_ref_up(src);
            const uint8_t *s = palf_res_at(src, 0), *d = palf_res_at(PTR(e, 8), 0);
            paleg_downsample(ctx, s, d);
            palf_ref_down(src);
            break;
        }
    }
}

// ---------- the frame's timer (main+0xb59b80) ----------
// (q): q+0x10 the counters' buffer (resolved one frame earlier than now: the frame word - 2), mapped: two NVNcounterData {counter; timestamp}: q+0x18 / +0x28 their
//   counters, q+0x20 / +0x30 their times (nvnDeviceGetTimestampInNanoseconds on the device q+0 + 0x10)
void palf_timer_read(uint8_t *q) {
    const uint8_t *r = palf_res_at(PTR(q, 0x10), -2);
    if (!r[0] || !PTR(r, 8)) return;
    void *nb = PTR(PTR(r, 8), 0x20); if (!nb) palf_abort31();
    uint8_t *dev = PTR(q, 0) + 0x10;
    uint8_t *p = NVNCALL(0x475ce48, nvnBufferMap, uint8_t *(*)(void *))(nb);
    if (!p) return;
    U64(q, 0x18) = U64(p, 0);
    U64(q, 0x20) = NVNCALL(0x475cac8, nvnDeviceGetTimestampInNanoseconds, uint64_t (*)(void *, const void *))(dev, p);
    U64(q, 0x28) = U64(p, 0x10);
    U64(q, 0x30) = NVNCALL(0x475cac8, nvnDeviceGetTimestampInNanoseconds, uint64_t (*)(void *, const void *))(dev, p + 0x10);
}

// ---------- the engine core: device, queue, window, sync (main+0xbcb000..) ----------
// main+0xbcbb30 (r, frame offset): the reference's buffer mapped, NULL when not valid
void *palf_buffer_map(const uint8_t *r, int32_t off) { return palf_map(palf_res_at(r, off)); }
// main+0xbcb5e4 (unused, device, builder): nvnDeviceInitialize through the bootstrap's pointer main+0x475dab8
uint32_t palf_device_initialize(void *unused, void *dev, const void *b) {
    (void)unused;
    return NVNCALL(0x475dab8, nvnDeviceInitialize, uint8_t (*)(void *, const void *))(dev, b) != 0;
}
// main+0xbcb51c (G, cfg): the window's native handle (main+0xbcb5d8(*(G+0x6030), cfg+0x38)); a device builder (defaults, flags cfg+0x36 << 8); the device G+0x10
//   initialised by main+0xbcb5e4 (G+0x6028's), then main+0xbcb610 (the procedure tables), main+0xbcb644 and G's vt+8(cfg): 1; 0 when it failed
uint32_t palf_device_create(uint8_t *G, uint8_t *cfg) {
    GR_FN(0xbcb5d8, void (*)(void *, void *))(*(void **)PTR(G, 0x6030), cfg + 0x38);
    _Alignas(16) uint8_t b[0x40];
    NVNCALL(0x475ca10, nvnDeviceBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x475ca18, nvnDeviceBuilderSetFlags, void (*)(void *, int32_t))(b, (int32_t)(cfg[0x36] << 8));
    if (!(GR_FN(0xbcb5e4, uint32_t (*)(void *, void *, void *))(PTR(G, 0x6028), G + 0x10, b) & 1)) return 0;
    GR_FN(0xbcb610, void (*)(void *, void *))(PTR(G, 0x6028), G + 0x10);
    GR_FN(0xbcb644, void (*)(uint8_t *))(G);
    PF_V(G, 8, void (*)(void *, void *))(G, cfg);
    return 1;
}
// main+0xbcb644 (G): the device G+0x10: window origin mode 1, depth mode 1, the fast clear colour main+0x3bab620 (format 0x25), then main+0xbcb6d8(G+0x3010, device)
void palf_device_setup(uint8_t *G) {
    void *dev = G + 0x10;
    NVNCALL(0x475ca88, nvnDeviceSetWindowOriginMode, void (*)(void *, int32_t))(dev, 1);
    NVNCALL(0x475ca90, nvnDeviceSetDepthMode, void (*)(void *, int32_t))(dev, 1);
    uint64_t c[2]; memcpy(c, MAINP(0x3bab620), 16);
    NVNCALL(0x475ca98, nvnDeviceRegisterFastClearColor, int32_t (*)(void *, const void *, int32_t))(dev, c, 0x25);
    GR_FN(0xbcb6d8, void (*)(void *, void *))(G + 0x3010, dev);
}
// main+0xbcc290 (Q, device): Q+0xc = 0, +0x10 = 0, +0x18 = 1; the device's integers 0x52, 0x55, 0x5c into Q+0, +4, +8
void palf_device_limits(uint8_t *Q, void *dev) {
    U32(Q, 0xc) = 0; U64(Q, 0x10) = 0; Q[0x18] = 1;
    void (*gi)(void *, int32_t, int32_t *) = NVNCALL(0x475ca48, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *));
    gi(dev, 0x52, (int32_t *)Q); gi(dev, 0x55, (int32_t *)(Q + 4)); gi(dev, 0x5c, (int32_t *)(Q + 8));
}
// main+0xbcca8c (W, device, textures, their NVNtexture pointers, n): a window builder (defaults, device, native window W+0x1c0, the n textures), the window W;
//   W+0x1c8 = 1 when it initialised; main+0xbccf8c(W+0x188, textures, textures + 16 x n)
void palf_window_init(uint8_t *W, void *dev, uint8_t *tex, void *const *list, uint32_t n) {
    _Alignas(16) uint8_t b[0x40];
    NVNCALL(0x475cbf8, nvnWindowBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x475cbf0, nvnWindowBuilderSetDevice, void (*)(void *, void *))(b, dev);
    NVNCALL(0x475cc00, nvnWindowBuilderSetNativeWindow, void (*)(void *, void *))(b, PTR(W, 0x1c0));
    NVNCALL(0x475cc08, nvnWindowBuilderSetTextures, void (*)(void *, int32_t, void *const *))(b, (int32_t)n, list);
    if (NVNCALL(0x475cc50, nvnWindowInitialize, uint8_t (*)(void *, void *))(W, b)) W[0x1c8] = 1;
    GR_FN(0xbccf8c, void (*)(void *, void *, void *))(W + 0x188, tex, tex + 16 * (uint64_t)n);
}
// main+0xbcc1c0 (allocator, &device) -> {sync, allocator, 0x48, 8} (x8): a 0x48-byte NVNsync from the allocator's vt+0x10, initialised in the allocator's scope
//   (+0x40 = 0, +0x42 = initialised); all zero when the allocation failed
pf_r32 palf_sync_create(void *a, void *const *devp) {
    pf_r32 r;
    uint8_t *s = PF_V(a, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a, 0x48, 8);
    if (!s) { memset(&r, 0, sizeof r); return r; }
    uint8_t *t = palf_scope_push(a);
    U16(s, 0x40) = 0;
    s[0x42] = NVNCALL(0x475d9b0, nvnSyncInitialize, uint8_t (*)(void *, void *))(s, *devp) != 0;
    r.q[0] = (uint64_t)(uintptr_t)s; r.q[1] = (uint64_t)(uintptr_t)a; r.q[2] = 0x48; r.q[3] = 8;
    palf_scope_pop(t);
    return r;
}
// main+0xbcd600 (allocator, &builder) -> {queue, allocator, 0x2028, 8} (x8): a 0x2028-byte NVNqueue (+0x2000..+0x2018 its memory holder = 0), initialised in the
//   allocator's scope (+0x2020 = initialised)
pf_r32 palf_queue_create(void *a, void *const *bp) {
    pf_r32 r;
    uint8_t *q = PF_V(a, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a, 0x2028, 8);
    if (!q) { memset(&r, 0, sizeof r); return r; }
    uint8_t *t = palf_scope_push(a);
    U64(q, 0x2018) = 0; U64(q, 0x2010) = 0; U64(q, 0x2008) = 0; U64(q, 0x2000) = 0;
    q[0x2020] = NVNCALL(0x475cbb8, nvnQueueInitialize, uint8_t (*)(void *, const void *))(q, *bp) != 0;
    r.q[0] = (uint64_t)(uintptr_t)q; r.q[1] = (uint64_t)(uintptr_t)a; r.q[2] = 0x2028; r.q[3] = 8;
    palf_scope_pop(t);
    return r;
}
// main+0xbcd35c (R, D {allocator; ..; +0x10 device}, cfg {command / 16, compute, control / 16, priority, .., +0x18 flag}): a queue builder; its memory (the builder's
//   size, 0x1000-aligned) from D's allocator; the queue (main+0xbcd600), its memory given to it (main+0xbcd574(q+0x2000, memory) and the holder's allocator, size,
//   alignment); R takes the queue (main+0xbcd6e0, its result returned); what is left is released (main+0xbdf7a4, +0xbcd574)
pf_pair palf_queue_builder(void *R, uint8_t *D, const uint8_t *cfg) {
    int64_t cmd = (int64_t)I32(cfg, 0) << 4, ctl = (int64_t)I32(cfg, 8) << 4;
    _Alignas(16) uint8_t b[0x40];
    NVNCALL(0x475cb28, nvnQueueBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x475cb20, nvnQueueBuilderSetDevice, void (*)(void *, void *))(b, PTR(D, 0x10));
    NVNCALL(0x475cb30, nvnQueueBuilderSetFlags, void (*)(void *, int32_t))(b, (cfg[0x18] == 0) << 1);
    NVNCALL(0x475cb38, nvnQueueBuilderSetCommandMemorySize, void (*)(void *, int64_t))(b, cmd);
    NVNCALL(0x475cb40, nvnQueueBuilderSetComputeMemorySize, void (*)(void *, int64_t))(b, (int64_t)I32(cfg, 4));
    NVNCALL(0x475cb48, nvnQueueBuilderSetControlMemorySize, void (*)(void *, int64_t))(b, ctl);
    NVNCALL(0x475cb68, nvnQueueBuilderSetQueuePriority, void (*)(void *, int32_t))(b, I32(cfg, 0xc) == 0 ? 1000 : 10);
    if (I32(cfg, 0) >= 0x100) NVNCALL(0x475cb60, nvnQueueBuilderSetCommandFlushThreshold, void (*)(void *, int64_t))(b, cmd);
    uint64_t qms = NVNCALL(0x475cb50, nvnQueueBuilderGetQueueMemorySize, uint64_t (*)(void *))(b);
    void *a = PTR(D, 0);
    void *mem = PF_V(a, 0x10, void *(*)(void *, uint64_t, uint64_t))(a, qms, 0x1000);
    uint64_t hold[4] = { 0, (uint64_t)(uintptr_t)a, qms, 0x1000 };   // (the game's sp+0x20: a memory holder {pointer; allocator, size, alignment})
    NVNCALL(0x475cb58, nvnQueueBuilderSetQueueMemory, void (*)(void *, void *, uint64_t))(b, mem, qms);
    void *bp = b;
    pf_r32 res = GR_FN(0xbcd600, pf_r32 (*)(void *, void **))(PTR(D, 0), &bp);
    uint8_t *q = (uint8_t *)(uintptr_t)res.q[0];
    hold[0] = 0;
    GR_FN(0xbcd574, void (*)(void *, void *))(q + 0x2000, mem);
    U64(q, 0x2018) = hold[3]; U64(q, 0x2010) = hold[2]; U64(q, 0x2008) = hold[1];
    pf_pair r = GR_FN(0xbcd6e0, pf_pair (*)(void *, pf_r32 *))(R, &res);
    void *left = (void *)(uintptr_t)res.q[0]; res.q[0] = 0;
    if (left) GR_FN(0xbdf7a4, void (*)(void *, void *))(&res.q[1], left);
    GR_FN(0xbcd574, void (*)(void *, void *))(hold, NULL);
    return r;
}
// main+0xbcbec8 (R, F): the frame's window acquire. R+0xc0 = 1; R+0xb0's two references (main+0xbcc070) to main+0xbcc4e8(R+0x30, R+0xc0, them, 2); a sync
//   (main+0xbcc09c) into R+0xd8 / +0xe0: when R+0xc0 and it was made, nvnWindowAcquireTexture(the window *(R+0x30)+0x6030 + 32 x R+0xc4, that sync) into the window's
//   +0x180; the index into R+0x108; a second sync into R+0xe8 / +0xf0 (main+0xbcc08c(.., 1, 0)); the device limits (main+0xbcc080) with F+0x5c..+0x68 over them
//   when >= 1, given to main+0xbcc17c into R+0xc8 / +0xd0; when R+0xc0, the present interval F+0x58 + 1
void palf_window_acquire(uint8_t *R, const uint8_t *F) {
    _Alignas(16) uint8_t L[0x40]; memset(L, 0, sizeof L);   // (the game's frame: limits at +0, the two references at +0x20 / +0x30)
    U64(R, 0xc0) = 1;
    L[0x20] = 0; L[0x30] = 0;
    memcpy(L + 0x20, GR_FN(0xbcc070, const uint8_t *(*)(void *, int32_t))(PTR(R, 0xb0), 0), 16);
    memcpy(L + 0x30, GR_FN(0xbcc070, const uint8_t *(*)(void *, int32_t))(PTR(R, 0xb0), 1), 16);
    GR_FN(0xbcc4e8, void (*)(void *, void *, void *, int32_t))(PTR(R, 0x30), R + 0xc0, L + 0x20, 2);
    pf_pair s = GR_FN(0xbcc09c, pf_pair (*)(void *, void *))(PTR(R, 0x30), NULL);
    U64(R, 0xd8) = s.a; U64(R, 0xe0) = s.b;
    int32_t idx = 0;
    if (R[0xc0] && (s.a & 0xff)) {
        uint8_t *w = *(uint8_t **)(PTR(PTR(R, 0x30), 0x6030) + 32 * (uint64_t)U32(R, 0xc4));
        int32_t ti = 0;
        NVNCALL(0x475cc68, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(w, (void *)(uintptr_t)s.b, &ti);
        idx = ti; I32(w, 0x180) = ti; memcpy(L, &ti, 4);
    }
    I32(R, 0x108) = idx;
    pf_pair s2 = GR_FN(0xbcc09c, pf_pair (*)(void *, void *))(PTR(R, 0x30), NULL);
    U64(R, 0xe8) = s2.a; U64(R, 0xf0) = s2.b;
    GR_FN(0xbcc08c, void (*)(void *, void *, int32_t, int32_t))(PTR(R, 0x30), R + 0xe8, 1, 0);
    pf_r32 lim = GR_FN(0xbcc080, pf_r32 (*)(void *))(PTR(R, 0x30)); memcpy(L, &lim, sizeof lim);
    if (I32(F, 0x5c) >= 1) I32(L, 0) = I32(F, 0x5c);
    if (I32(F, 0x60) >= 1) I32(L, 4) = I32(F, 0x60);
    if (I32(F, 0x64) >= 1) I32(L, 8) = I32(F, 0x64);
    if (I32(F, 0x68) >= 1) U64(L, 0x10) = (uint64_t)(uint32_t)I32(F, 0x68);
    pf_pair c = GR_FN(0xbcc17c, pf_pair (*)(void *, void *))(PTR(R, 0x30), L);
    U64(R, 0xc8) = c.a; U64(R, 0xd0) = c.b;
    if (R[0xc0]) {
        void *w = *(void **)(PTR(PTR(R, 0x30), 0x6030) + 32 * (uint64_t)U32(R, 0xc4));
        NVNCALL(0x475cc80, nvnWindowSetPresentInterval, void (*)(void *, int32_t))(w, I32(F, 0x58) + 1);
    }
}

// ---------- buffer uploads (main+0x26xxxxx): the reference's buffer for the frame (+ offset) mapped, the object's own copy written into it, the entry returned
//   (main+0xbcbbb0 again). The mapping is NULL when the entry is not valid: the game copies into it all the same ----------
static const uint8_t *palf_upload(const uint8_t *r, int32_t off, uint64_t n) {
    void *p = palf_map(palf_res_at(r, off));
    memcpy(p, r + 0x7c, n);
    return palf_res_at(r, off);
}
#define PALF_UP(name, n) const uint8_t *name(const uint8_t *r, int32_t off) { return palf_upload(r, off, n); }
PALF_UP(palf_upload_e70, 0xe70)     // main+0x262d830
PALF_UP(palf_upload_390, 0x390)     // main+0x262d8e4
PALF_UP(palf_upload_330, 0x330)     // main+0x262d998
PALF_UP(palf_upload_220, 0x220)     // main+0x262da4c
PALF_UP(palf_upload_120, 0x120)     // main+0x262de60
PALF_UP(palf_upload_80, 0x80)       // main+0x262df10
PALF_UP(palf_upload_440, 0x440)     // main+0x262dfc4
PALF_UP(palf_upload_6a0, 0x6a0)     // main+0x262e078
PALF_UP(palf_upload_40a, 0x40)      // main+0x262e12c
PALF_UP(palf_upload_10, 0x10)       // main+0x26313fc (two words, written directly)
PALF_UP(palf_upload_4000, 0x4000)   // main+0x2638824
PALF_UP(palf_upload_8000, 0x8000)   // main+0x26388d8
PALF_UP(palf_upload_50, 0x50)       // main+0x2638e48
PALF_UP(palf_upload_70a, 0x70)      // main+0x2638efc
PALF_UP(palf_upload_40b, 0x40)      // main+0x263aa30
PALF_UP(palf_upload_70b, 0x70)      // main+0x263aae4
PALF_UP(palf_upload_40c, 0x40)      // main+0x263adf0
PALF_UP(palf_upload_60, 0x60)       // main+0x263afe4
// the current frame's buffer (no offset) with a counted array: r+0x88 its data, r+0x80 its count of 16 (main+0x262dc14 / +0x262ddc4) or 64 (main+0x2633730) bytes
static const uint8_t *palf_upload_arr(const uint8_t *r, int shift) {
    void *p = palf_map(palf_res_at(r, 0));
    memcpy(p, PTR(r, 0x88), U64(r, 0x80) << shift);
    return palf_res_at(r, 0);
}
const uint8_t *palf_upload_arr16a(const uint8_t *r) { return palf_upload_arr(r, 4); }
const uint8_t *palf_upload_arr16b(const uint8_t *r) { return palf_upload_arr(r, 4); }
const uint8_t *palf_upload_arr64(const uint8_t *r) { return palf_upload_arr(r, 6); }
// main+0x26173e0 (r, writer, frame offset): the mapping given to a type-erased writer (its invoker the first word, called with writer+0x20 and &mapping)
const uint8_t *palf_upload_fn(const uint8_t *r, uint8_t *fn, int32_t off) {
    void *p = palf_map(palf_res_at(r, off));
    void (*inv)(void *, void **) = (void (*)(void *, void **))(void *)PTR(fn, 0);
    inv(fn + 0x20, &p);
    return palf_res_at(r, off);
}
// main+0x261761c (r, &a, &b, &c, &d, &e, &f): six 16-bit values (the low halves of six words) written into the mapping. The game builds a small type-erased writer
//   on its stack (its four functions from the GOT main+0x46e0e08..+0x46e0e20, the six pointers its state); its manager (main+0x46e0e10's) is called on the state at
//   the end, and its result returned
uint64_t palf_upload_u16x6(const uint8_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *c, const uint32_t *d, const uint32_t *e, const uint32_t *f) {
    uint64_t L[10] = { U64(g_gr_main, 0x46e0e08), U64(g_gr_main, 0x46e0e10), U64(g_gr_main, 0x46e0e18), U64(g_gr_main, 0x46e0e20),
                       (uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b, (uint64_t)(uintptr_t)c, (uint64_t)(uintptr_t)d, (uint64_t)(uintptr_t)e, (uint64_t)(uintptr_t)f };
    uint16_t *p = palf_map(palf_res_at(r, 0));
    uint64_t mgr = U64(g_gr_main, 0x46e0e10);
    if (p) { p[0] = (uint16_t)*a; p[1] = (uint16_t)*b; p[2] = (uint16_t)*c; p[3] = (uint16_t)*d; p[4] = (uint16_t)*e; p[5] = (uint16_t)*f; mgr = L[1]; }
    uint64_t ret = (uint64_t)(uintptr_t)palf_res_at(r, 0);
    if (mgr) { L[0] = L[1] = L[2] = L[3] = 0; ret = ((uint64_t (*)(void *))(uintptr_t)mgr)(&L[4]); }
    return ret;
}
// main+0x2629ba8 (obj, matrices, unused, indices, n): obj+0x38's buffer mapped; matrix k (64 bytes) into slot indices[k] where that is >= 0
const uint8_t *palf_upload_matrices(const uint8_t *obj, const uint8_t *src, void *unused, const int16_t *idx, uint32_t n) {
    (void)unused;
    const uint8_t *r = PTR(obj, 0x38);
    uint8_t *p = palf_map(palf_res_at(r, 0));
    if ((int16_t)n >= 1)
        for (uint64_t k = (uint16_t)n; k; k--, src += 0x40, idx++) if (*idx >= 0) memcpy(p + ((uint64_t)(uint16_t)*idx << 6), src, 0x40);
    return palf_res_at(r, 0);
}
// main+0x2629100 (obj, B, A, indices, n): slot indices[k] (>= 0) of obj+0x38's mapped buffer = A[k] x B[k] (4x4, column j = sum_i A col i * B col j [i], each a
//   multiply then three fused multiply-adds, as the game's NEON code). The game's type-erased worker on its stack (main+0x2abeb70 / +0x2abec34 / +0x2abec38 /
//   +0x2abec4c; state: &n, &indices, &B, &A): its manager main+0x2abec34 called on the state at the end, its result returned
uint64_t palf_upload_skin(const uint8_t *obj, const float *B, const float *A, const int16_t *idx, uint32_t n) {
    int16_t cnt = (int16_t)n; const int16_t *ix = idx; const float *bv = B, *av = A;
    uint64_t L[8] = { (uint64_t)(uintptr_t)MAINP(0x2abeb70), (uint64_t)(uintptr_t)MAINP(0x2abec34), (uint64_t)(uintptr_t)MAINP(0x2abec38), (uint64_t)(uintptr_t)MAINP(0x2abec4c),
                      (uint64_t)(uintptr_t)&cnt, (uint64_t)(uintptr_t)&ix, (uint64_t)(uintptr_t)&bv, (uint64_t)(uintptr_t)&av };
    const uint8_t *r = PTR(obj, 0x38);
    float *p = palf_map(palf_res_at(r, 0));
    for (int64_t k = 0; cnt >= 1 && k < (int64_t)cnt; k++) {
        int16_t s = ix[k]; if (s < 0) continue;
        const float *a = av + 16 * k, *b = bv + 16 * k; float *o = p + 16 * (uint64_t)(uint16_t)s;
        for (int j = 0; j < 4; j++) for (int l = 0; l < 4; l++) {
            float v = a[l] * b[4 * j];
            v = __builtin_fmaf(a[4 + l], b[4 * j + 1], v); v = __builtin_fmaf(a[8 + l], b[4 * j + 2], v); v = __builtin_fmaf(a[12 + l], b[4 * j + 3], v);
            o[4 * j + l] = v;
        }
    }
    uint64_t mgr = L[1];
    (void)palf_res_at(r, 0);
    L[0] = L[1] = L[2] = L[3] = 0;
    return ((uint64_t (*)(void *))(uintptr_t)mgr)(&L[4]);
}

// ---------- finalizers ----------
// main+0x261ab74 (o): nvnProgramFinalize(o+8) (the nn::gfx variable main+0x46ff8a8), o+8 = 0; o+0xd8's object p: its memory pool (nvnMemoryPoolFinalize on p,
//   main+0x46ff928) when p+0x100, its blocks p+0x100 / +0x110 freed (main+0x27b4b70), p+0x188 = 0, p freed; o+0 = 0
void palf_program_finalize(uint8_t *o) {
    NVNCALL(0x46ff8a8, nvnProgramFinalize, void (*)(void *))(PTR(o, 8));
    uint8_t *p = PTR(o, 0xd8); PTR(o, 8) = NULL;
    if (p) {
        if (PTR(p, 0x100)) { NVNCALL(0x46ff928, nvnMemoryPoolFinalize, void (*)(void *))(p); GR_FN(0x27b4b70, void (*)(void *))(PTR(p, 0x100)); U64(p, 0x100) = 0; U64(p, 0x108) = 0; }
        if (PTR(p, 0x110)) { GR_FN(0x27b4b70, void (*)(void *))(PTR(p, 0x110)); U64(p, 0x110) = 0; }
        U64(p, 0x188) = 0;
        GR_FN(0x27b4b70, void (*)(void *))(PTR(o, 0xd8)); U64(o, 0xd8) = 0;
    }
    o[0] = 0;
}
// main+0x264c70c (G): a global's pending object (*(*(main+0x46db018)) + 0x10, cleared; main+0x264c0e4(+0x18, it)); nvnDeviceFinalize(G+0x10); every window of
//   G+0x6030..+0x6038 (32 bytes, the window first) finalised when initialised (+0x1c8: main+0x264c798 inlined, not hookable itself); main+0x264c794(G+0x6028): 1
uint32_t palf_device_finalize(uint8_t *G) {
    uint8_t *g = *(uint8_t **)(uintptr_t)U64(g_gr_main, 0x46db018);   // (the GOT entry holds the global's address; the global holds the object)
    void *pend = PTR(g, 0x10); PTR(g, 0x10) = NULL;
    if (pend) GR_FN(0x264c0e4, void (*)(void *, void *))(g + 0x18, pend);
    NVNCALL(0x475ca30, nvnDeviceFinalize, void (*)(void *))(G + 0x10);
    for (uint8_t *e = PTR(G, 0x6030), *end = PTR(G, 0x6038); e != end; e += 0x20) {
        uint8_t *w = PTR(e, 0);
        if (w[0x1c8]) NVNCALL(0x475cc58, nvnWindowFinalize, void (*)(void *))(w);
    }
    GR_FN(0x264c794, void (*)(void *))(PTR(G, 0x6028));
    return 1;
}
// main+0x264c888 (o): a memory pool object's destructor: its vtables (main+0x44dacb0, +0xc8, +0xf8), nvnMemoryPoolFinalize(o+0x158), its storage o+0x138 freed
//   (allocator o+0x140, size +0x148, alignment +0x150), the base vtables (main+0x44dae00, ..), then main+0x264c974(o+0x40)
void palf_pool_destroy(uint8_t *o) {
    uint8_t *vt = g_gr_main + 0x44dacb0;
    PTR(o, 0) = vt; PTR(o, 0x20) = vt + 0xc8; PTR(o, 0x30) = vt + 0xf8;
    NVNCALL(0x475cd38, nvnMemoryPoolFinalize, void (*)(void *))(o + 0x158);
    void *m = PTR(o, 0x138); PTR(o, 0x138) = NULL;
    if (m) palf_free(PTR(o, 0x140), m, U64(o, 0x148), U64(o, 0x150));
    vt = g_gr_main + 0x44dae00;
    PTR(o, 0) = vt; PTR(o, 0x20) = vt + 0xc8; PTR(o, 0x30) = vt + 0xf8;
    GR_FN(0x264c974, void (*)(void *))(o + 0x40);
}
// main+0x2650948 / +0x265095c (o): nvnSamplerPoolFinalize / nvnTexturePoolFinalize(o+0xb0)
void palf_sampler_pool_finalize(uint8_t *o) { NVNCALL(0x475cdc8, nvnSamplerPoolFinalize, void (*)(void *))(o + 0xb0); }
void palf_texture_pool_finalize(uint8_t *o) { NVNCALL(0x475cd88, nvnTexturePoolFinalize, void (*)(void *))(o + 0xb0); }
// main+0x2653d94 (s): a sampler holder: when s+0x6c and s+0 is set, nvnSamplerFinalize(s+0) and the sampler released (main+0x12ea610(s+8, it)); s+0 = 0
void palf_sampler_finalize(uint8_t *s) {
    if (!s[0x6c] || !PTR(s, 0)) { PTR(s, 0) = NULL; return; }
    NVNCALL(0x475d220, nvnSamplerFinalize, void (*)(void *))(PTR(s, 0));
    void *x = PTR(s, 0); PTR(s, 0) = NULL;
    if (x) GR_FN(0x12ea610, void (*)(void *, void *))(s + 8, x);
}
// main+0x2654328 (deleter {allocator, size, alignment}, sync): under a guard (main+0xb4e5a0 / +0xb4e70c), nvnSyncFinalize when initialised (+0x42), then freed
void palf_sync_destroy(const uint64_t *del, uint8_t *sync) {
    _Alignas(16) uint8_t guard[0x30];
    GR_FN(0xb4e5a0, void (*)(void *, void *))(guard, NULL);
    if (sync[0x42]) NVNCALL(0x475d9b8, nvnSyncFinalize, void (*)(void *))(sync);
    palf_free2((void *)(uintptr_t)del[0], sync, del[1], del[2]);
    GR_FN(0xb4e70c, void (*)(void *))(guard);
}
// main+0x26545a8 (deleter, event): under a guard, nvnEventFinalize when initialised (+0x60), main+0x15879bc(+0x40), the counted object +0x48 released, then freed
void palf_event_destroy(const uint64_t *del, uint8_t *ev) {
    _Alignas(16) uint8_t guard[0x30];
    GR_FN(0xb4e5a0, void (*)(void *, void *))(guard, NULL);
    if (ev[0x60]) NVNCALL(0x475da20, nvnEventFinalize, void (*)(void *))(ev);
    GR_FN(0x15879bc, void (*)(void *))(ev + 0x40);
    uint8_t *x = PTR(ev, 0x48);
    if (x) palf_ref_down(x);
    palf_free2((void *)(uintptr_t)del[0], ev, del[1], del[2]);
    GR_FN(0xb4e70c, void (*)(void *))(guard);
}
