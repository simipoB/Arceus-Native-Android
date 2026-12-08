// The game renderer for Legends: Arceus 1.1.1, part 4: the remaining NVN users: buffer maps, state objects, resource objects (Game Freak's and the SDK's nn::gfx 11.4
//   resource code), each a host version doing exactly what the game's did, read from the instructions (Ghidra arceus_main.elf, address = main + 0x100000).
//   Every NVN call is NVNCALL (DM_GR=2: the host's nvn<name>; else the game's own pointer: GF's table entry at main+0x42f0030 + 8 x (index in names.txt, 0..522),
//   main+0x42f1088 nvnDeviceGetProcAddress, main+0x42f1090 nvnDeviceInitialize; or, for the SDK's nn::gfx code, its pointer variable (main+0x42a5ce8.., the
//   targets of the GOT entries main+0x4278650.. that main+0x778570 nvnLoadCProcs fills)). Helpers copied from gr_api_arc2.c under arc4_ names.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>
#include <pthread.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);

#define A4_U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define A4_U16(p, o) (*(uint16_t *)((uint8_t *)(p) + (o)))
#define A4_U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define A4_I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define A4_U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define A4_F32(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define A4_PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define A4_VFN(o, off, type) ((type)(*(void **)(A4_PTR(o, 0) + (off))))   // a virtual function of a C++ object (its vtable at +0)
#define A4_GV(off) ((uint8_t *)(g_gr_main + (off)))                         // main+off as a pointer (a global)

// a ring object's entry for this frame (the device's frame counter +0x98 -> +0x138 modulo the count at +0xa0, a mask for 1 or 2; resolved by main+0x2ac0470)
static __attribute__((unused)) uint8_t *arc4_ring(const uint8_t *obj) {
    uint64_t fc = A4_U64(A4_PTR(obj, 0x98), 0x138); uint32_t rn = A4_U32(obj, 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    return GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)i, obj + 0x58);
}
// a ring entry's object, or NULL when the entry is not valid ({u8 valid; obj *})
static __attribute__((unused)) uint8_t *arc4_obj(const uint8_t *e) { return e[0] ? A4_PTR(e, 8) : NULL; }

// nn::os (the SDK's, through main's PLT): GetCurrentThread main+0x32a3c30, WaitLightEvent +0x32a4540, SignalLightEvent +0x32a4550; the game's 64-bit lock word idiom
//   (a CAS of 0 to the current thread, waiting on the light event while held; release: store 0, signal)
static __attribute__((unused)) void arc4_lock(uint8_t *word, uint8_t *ev) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    for (;;) {
        uint64_t exp = 0;
        if (__atomic_compare_exchange_n((uint64_t *)word, &exp, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        GR_FN(0x32a4540, void (*)(void *))(ev);
    }
}
static __attribute__((unused)) void arc4_unlock(uint8_t *word, uint8_t *ev) { __atomic_store_n((uint64_t *)word, 0, __ATOMIC_RELEASE); GR_FN(0x32a4550, void (*)(void *))(ev); }
// the 128-bit variant (ldaxp / stxp: a {thread, 0} pair at word, both halves 0 when free)
static __attribute__((unused)) void arc4_lock128(uint8_t *word, uint8_t *ev) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    for (;;) {
        unsigned __int128 exp = 0, nv = (unsigned __int128)me;
        if (__atomic_compare_exchange_n((unsigned __int128 *)word, &exp, nv, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        GR_FN(0x32a4540, void (*)(void *))(ev);
    }
}

// the guest's tpidr_el0 (its ELF TLS block): the value the game's patched `mrs xN, tpidr_el0` reads (dm/host/loader.c dm_slot_set, slot KTLS)
extern pthread_key_t g_keytls;
static __attribute__((unused)) uint8_t *arc4_guest_tp(void) {
#ifdef __ANDROID__
    uint64_t *tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    return (uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)tp[2])[1 + 1];   // (the slot block in bionic's application slot; entry 1 + DM_SLOT_KTLS)
#else
    return (uint8_t *)pthread_getspecific(g_keytls);
#endif
}
// the thread-local deferral block (tp+0x80078): its flag byte tp+0x38d488 set once, with the pair tp+0x38d478 zeroed and __cxa_thread_atexit(main+0x2acbe54,
//   tp+0x80078, main+0x401a000); its count is the int at tp+0x38d480
static __attribute__((unused)) uint8_t *arc4_tls_block(void) {
    uint8_t *tp = arc4_guest_tp();
    if (!tp[0x38d488]) {
        tp[0x38d488] = 1; memset(tp + 0x38d478, 0, 16);
        GR_FN(0x32a4530, int (*)(void *, void *, void *))(g_gr_main + 0x2acbe54, tp + 0x80078, g_gr_main + 0x401a000);   // __cxa_thread_atexit
    }
    return tp;
}
// Game Freak's allocator free, as inlined everywhere: alloc->vt[0xc0]() bit 0 asks for the thread's deferral check; while the count is 1 or more the free is
//   deferred (main+0x2acc824(alloc, p, size, align)); else alloc->vt[0x18](alloc, p, size, align)
static __attribute__((unused)) void arc4_free(uint8_t *alloc, void *p, uint64_t size, uint64_t align) {
    if (A4_VFN(alloc, 0xc0, uint32_t (*)(void *))(alloc) & 1) {
        uint8_t *tp = arc4_tls_block();
        if (A4_I32(tp, 0x38d480) >= 1) { GR_FN(0x2acc824, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    }
    A4_VFN(alloc, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align);
}
// alloc->vt[0x10](size, align); NULL: alloc->vt[0xb8]() (out of memory), and the NULL is used
static __attribute__((unused)) uint8_t *arc4_alloc(uint8_t *alloc, uint64_t size, uint64_t align) {
    uint8_t *p = A4_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, align);
    if (!p) A4_VFN(alloc, 0xb8, void (*)(void *))(alloc);
    return p;
}
// a reference on a shared object (its count at +0x50): taken; dropped with obj->vt[0x10]() at zero
static __attribute__((unused)) void arc4_ref(uint8_t *o) { __atomic_add_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL); }
static __attribute__((unused)) void arc4_drop(uint8_t *o) { if (o && __atomic_sub_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL) == 0) A4_VFN(o, 0x10, void (*)(void *))(o); }
// a 32-byte {?, refcounted object, ?, ?} element's destructor, as inlined (main+0x2a9f8d0..): obj->vt[0x30](obj, e); the object word reread BEFORE the first two
//   words are cleared, and that object dropped; then the (now cleared) object word reread, +0x10 = -1, +0x18 = 0, dropped when set
static __attribute__((unused)) void arc4_elem_destroy(uint8_t *e) {
    uint8_t *o = A4_PTR(e, 8); if (!o) return;
    A4_VFN(o, 0x30, void (*)(void *, void *))(o, e);
    o = A4_PTR(e, 8);
    A4_U64(e, 0) = 0; A4_U64(e, 8) = 0;
    arc4_drop(o);
    o = A4_PTR(e, 8); A4_U64(e, 0x10) = ~0ull; A4_U64(e, 0x18) = 0;
    arc4_drop(o);
}
// the thread's allocator scope stack (the game's guarded static main+0x4279520 (guard) / +0x4279528 (TLS slot) / +0x4279530: on first use main+0x7a62a4(slot)
//   and __cxa_atexit-style registration main+0x250(+0x4279530 obj, slot, main+0x401a000); then nn::os::GetTlsValue(*slot) (main+0x32a3880) gives the stack: 16 entries
//   and a count at +0x80 (over 16: main+0x32a24d0, abort)). push: the entry, count + 1; returns the stack
static __attribute__((unused)) uint8_t *arc4_scope_stack(void) {
    uint8_t *guard = A4_PTR(A4_GV(0x4279520), 0);
    if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1)) {
        if (GR_FN(0x32a2e00, int (*)(void *))(guard)) {   // __cxa_guard_acquire
            uint8_t *slot = A4_PTR(A4_GV(0x4279528), 0);
            GR_FN(0x7a62a4, void (*)(void *))(slot);
            GR_FN(0x250, void (*)(void *, void *, void *))(A4_PTR(A4_GV(0x4279530), 0), slot, g_gr_main + 0x401a000);
            GR_FN(0x32a2e10, void (*)(void *))(guard);       // __cxa_guard_release
        }
    }
    return GR_FN(0x32a3880, uint8_t *(*)(uint32_t))(A4_U32(A4_PTR(A4_GV(0x4279528), 0), 0));
}
static __attribute__((unused)) uint8_t *arc4_scope_push(uint8_t *alloc) {
    uint8_t *s = arc4_scope_stack();
    uint64_t n = A4_U64(s, 0x80);
    if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
    A4_U64(s, 8 * n) = (uint64_t)(uintptr_t)alloc; A4_U64(s, 0x80) = A4_U64(s, 0x80) + 1;
    return s;
}
static __attribute__((unused)) void arc4_scope_pop(uint8_t *s) { A4_U64(s, 0x80) = A4_U64(s, 0x80) - 1; }

// ======== ports (one section per game function) ========

// ======== group bm1 ========

// ---- bm1: buffer-map users (nvnBufferMap, GF table main+0x42f0470): ring-buffer uploads and the frame's light / exposure setup (main+0x29b2420) ----
#define ARC4BM1_MAP(nb) NVNCALL(0x42f0470, nvnBufferMap, void *(*)(void *))(nb)

// nn::diag::detail::AbortImpl (main PLT +0x32a3260) with main+0x3896322 three times and 0, as every inlined "buffer object present" check does
static __attribute__((noreturn)) void arc4bm1_abort(void) {
    const char *s = (const char *)A4_GV(0x3896322);
    GR_FN(0x32a3260, void (*)(const char *, const char *, const char *, int32_t))(s, s, s, 0);
    __builtin_unreachable();
}
// a ring object's entry this frame + off (the frame index from the device's counter +0x98 -> +0x138, modulo / mask by the count +0xa0, plus w1, sign-extended;
//   main+0x2ac0470(index, obj + 0x58)) mapped: NULL when the entry is not valid or has no object; the object's NVNbuffer (+0x20) must be set (else abort)
static void *arc4bm1_map_off(const uint8_t *obj, int32_t off) {
    uint64_t fc = A4_U64(A4_PTR(obj, 0x98), 0x138); uint32_t rn = A4_U32(obj, 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    uint8_t *e = GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)(i + (uint32_t)off), obj + 0x58);
    uint8_t *o = arc4_obj(e);
    if (!o) return NULL;
    uint8_t *nb = A4_PTR(o, 0x20);
    if (!nb) arc4bm1_abort();
    return ARC4BM1_MAP(nb);
}
// the game's memcpy (main PLT +0x32a23b0): the wrappers tail-call it with the mapped pointer, NULL included (the game faults there too)
#define ARC4BM1_MEMCPY GR_FN(0x32a23b0, void *(*)(void *, const void *, uint64_t))

// main+0x29b81e4: obj's ring entry this frame + w1 mapped, and the 16 bytes at obj+0xa4 stored there (a NULL mapping is stored to, as the game does)
void *arc4_bm_29b81e4(uint8_t *obj, int32_t off) {
    uint8_t *volatile p = arc4bm1_map_off(obj, off);
    uint64_t a = A4_U64(obj, 0xa4), b = A4_U64(obj, 0xac);
    ((uint64_t *)p)[0] = a; ((uint64_t *)p)[1] = b;
    return p;
}
// main+0x29d2710 and main+0x29d34a8 (identical code): the 64 bytes at obj+0xa4 stored to the mapped ring entry this frame + w1
void *arc4_bm_29d2710(uint8_t *obj, int32_t off) {
    uint8_t *volatile p = arc4bm1_map_off(obj, off);
    for (int k = 0; k < 8; k++) ((uint64_t *)p)[k] = A4_U64(obj, 0xa4 + 8 * k);
    return p;
}
void *arc4_bm_29d34a8(uint8_t *obj, int32_t off) {
    uint8_t *volatile p = arc4bm1_map_off(obj, off);
    for (int k = 0; k < 8; k++) ((uint64_t *)p)[k] = A4_U64(obj, 0xa4 + 8 * k);
    return p;
}
// main+0x29d1420 / 0x29d17d4 / 0x29d1f4c / 0x29d3180 / 0x29d3314: memcpy(mapped ring entry this frame + w1, obj+0xa4, size) (a tail call; its result returned)
void *arc4_bm_29d1420(uint8_t *obj, int32_t off) { void *p = arc4bm1_map_off(obj, off); return ARC4BM1_MEMCPY(p, obj + 0xa4, 0x9a8); }
void *arc4_bm_29d17d4(uint8_t *obj, int32_t off) { void *p = arc4bm1_map_off(obj, off); return ARC4BM1_MEMCPY(p, obj + 0xa4, 0x1c0); }
void *arc4_bm_29d1f4c(uint8_t *obj, int32_t off) { void *p = arc4bm1_map_off(obj, off); return ARC4BM1_MEMCPY(p, obj + 0xa4, 0x140); }
void *arc4_bm_29d3180(uint8_t *obj, int32_t off) { void *p = arc4bm1_map_off(obj, off); return ARC4BM1_MEMCPY(p, obj + 0xa4, 0x218); }
void *arc4_bm_29d3314(uint8_t *obj, int32_t off) { void *p = arc4bm1_map_off(obj, off); return ARC4BM1_MEMCPY(p, obj + 0xa4, 0x2e0); }
// main+0x29d4ce8 / 0x29d5408: memcpy(mapped ring entry this frame + w1, obj+0xa8 begin, end obj+0xb0 - begin) (a vector's bytes)
void *arc4_bm_29d4ce8(uint8_t *obj, int32_t off) {
    void *p = arc4bm1_map_off(obj, off); uint8_t *b = A4_PTR(obj, 0xa8);
    return ARC4BM1_MEMCPY(p, b, (uint64_t)(A4_PTR(obj, 0xb0) - b));
}
void *arc4_bm_29d5408(uint8_t *obj, int32_t off) {
    void *p = arc4bm1_map_off(obj, off); uint8_t *b = A4_PTR(obj, 0xa8);
    return ARC4BM1_MEMCPY(p, b, (uint64_t)(A4_PTR(obj, 0xb0) - b));
}

// the matrix upload of main+0x29c96f4 / 0x29c983c: the ring object's entry this frame (no offset) mapped; nothing when the entry is not valid or has no object
//   (abort when its NVNbuffer +0x20 is not set); then for k < n (a signed 16-bit count, nothing below 1) with the map not NULL: idx = (int16) ids[k], skipped
//   when negative, else map[idx] (64 bytes) = A[k] x B[k] (4x4 floats, 64-byte strides): row i = B0 * A_i.x + B1 * A_i.y + B2 * A_i.z + B3 * A_i.w (fmul, then
//   fused fmla in that order)
static void arc4bm1_xform(const uint8_t *ring, const uint8_t *A, const uint8_t *B, const int16_t *ids, uint32_t n) {
    uint8_t *o = arc4_obj(arc4_ring(ring));
    if (!o) return;
    uint8_t *nb = A4_PTR(o, 0x20);
    if (!nb) arc4bm1_abort();
    uint8_t *map = ARC4BM1_MAP(nb);
    if ((int16_t)n < 1 || !map) return;
    for (uint64_t c = n & 0xffff, k = 0; c; c--, k++) {
        int64_t idx = ids[k];
        if (idx < 0) continue;
        const float *a = (const float *)(A + 0x40 * k), *b = (const float *)(B + 0x40 * k);
        float r[16];
        for (int i = 0; i < 4; i++)
            for (int l = 0; l < 4; l++) {
                float t = b[l] * a[4 * i + 0];
                t = __builtin_fmaf(b[4 + l], a[4 * i + 1], t);
                t = __builtin_fmaf(b[8 + l], a[4 * i + 2], t);
                t = __builtin_fmaf(b[12 + l], a[4 * i + 3], t);
                r[4 * i + l] = t;
            }
        memcpy(map + ((uint64_t)idx << 6), r, 64);
    }
}
// main+0x29c96f4: the ring object at self+0x60
void arc4_bm_29c96f4(uint8_t *self, const uint8_t *A, const uint8_t *B, const int16_t *ids, uint32_t n) { arc4bm1_xform(A4_PTR(self, 0x60), A, B, ids, n); }
// main+0x29c983c: the ring object at self+0x8
void arc4_bm_29c983c(uint8_t *self, const uint8_t *A, const uint8_t *B, const int16_t *ids, uint32_t n) { arc4bm1_xform(A4_PTR(self, 8), A, B, ids, n); }

// ---- main+0x29b2420 ----
// a hashed name the game builds on the stack: {hash, string, length (0x1f, or the real length), owner}; owner->vt[0x20]() after use when set (callees may fill it)
typedef struct { uint64_t hash; const void *str; uint64_t len; uint8_t *owner; } arc4bm1_key;
// an optional name {u8 has; key}
typedef struct { uint8_t has; arc4bm1_key k; } arc4bm1_opt;
typedef struct { uint64_t w[3]; } arc4bm1_sret;   // a smart pointer returned through x8
typedef float arc4bm1_v4 __attribute__((vector_size(16)));

static void arc4bm1_mk(arc4bm1_key *k, uint64_t hash, uint64_t str, uint64_t len) { k->hash = hash; k->str = A4_GV(str); k->len = len; k->owner = NULL; }
static void arc4bm1_done(arc4bm1_key *k) { if (k->owner) A4_VFN(k->owner, 0x20, void (*)(void *))(k->owner); }
static float arc4bm1_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t arc4bm1_u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
// a pass object's target binding main+0x2aae22c(o, 0, slot, -1, &none), the object referenced around it (called with NULL when there is none)
static void arc4bm1_target(uint8_t *o, void *slot) {
    arc4bm1_opt none; memset(&none, 0, sizeof none);
    if (o) arc4_ref(o);
    GR_FN(0x2aae22c, void (*)(void *, int32_t, void *, int32_t, void *))(o, 0, slot, -1, &none);
    arc4_drop(o);
}
// a pass object's {kind 2, id} binding in its 32-byte-element vector at o+0x120 {u32 kind; u32 id; refcounted obj}: found: the new object *slot referenced, stored,
//   the old one dropped; else main+0x2ab199c(o + 0x120, &kind, &id, slot, &none) adds it. o referenced around it; with o NULL the game reads the vector at 0x120
//   (it faults, as here). kind / id are the caller's stack words.
static void arc4bm1_bind(uint8_t *o, uint32_t *kind, uint32_t *id, uint8_t **slot, arc4bm1_opt *none) {
    if (o) arc4_ref(o);
    *kind = 2; none->has = 0;
    uint8_t *vec = (uint8_t *)((uintptr_t)o + 0x120);
    uint8_t *it = A4_PTR(vec, 0), *end = A4_PTR(vec, 8);
    for (; it != end; it += 0x20) if (A4_U32(it, 0) == 2 && A4_U32(it, 4) == *id) break;
    if (it != end) {
        uint8_t *n = *slot;
        if (n) arc4_ref(n);
        uint8_t *old = A4_PTR(it, 8); A4_PTR(it, 8) = n;
        arc4_drop(old);
    } else GR_FN(0x2ab199c, void (*)(void *, uint32_t *, uint32_t *, void *, void *))(vec, kind, id, slot, none);
    arc4_drop(o);
}
// main+0x2aaed28(o, 0, 0, 0, w, h) (a viewport), o referenced around it
static void arc4bm1_vp(uint8_t *o, float w, float h) {
    if (o) arc4_ref(o);
    GR_FN(0x2aaed28, void (*)(void *, int32_t, float, float, float, float))(o, 0, 0.0f, 0.0f, w, h);
    arc4_drop(o);
}
// main+0x2aafab0(o), o referenced around it
static void arc4bm1_fab0(uint8_t *o) {
    if (o) arc4_ref(o);
    GR_FN(0x2aafab0, void (*)(void *))(o);
    arc4_drop(o);
}
// main+0x2abd098(t+0x68, t+0x60, t+0x80, t+0x90) when both low bits of t+0xc8 are set
static void arc4bm1_flush(uint8_t *t) {
    if ((~A4_U32(t, 0xc8) & 3) == 0)
        GR_FN(0x2abd098, void (*)(void *, void *, void *, uint32_t))(A4_PTR(t, 0x68), t + 0x60, t + 0x80, A4_U32(t, 0x90));
}
#define ARC4BM1_SLOT(self, base, i) ((uint8_t **)((self) + (base) + 8 * (uint64_t)(i)))
#define ARC4BM1_PO(self, off) A4_PTR(A4_PTR(self, off), 0x80)   // a pass holder's object (+0x80)

// main+0x29b2420 (to 0x29b4220; 1920 instructions): a frame's lighting / exposure / scene-pass setup. self = the renderer node, P = its parameter object (vt +0x10 /
//   +0x20 / +0x30 / +0x38 set / get float, float4, int, float by name; +0x58 get int (returns found); +0x68 four floats). Its one NVN call: nvnBufferMap of the ring
//   object self+0x438's entry this frame (a GPU-written u64 counter read back, turned into an average over 5 frames at self+0x540.. and an exposure state
//   machine at self+0x534..0x53c, then cleared).
void arc4_bm_29b2420(uint8_t *self, uint8_t *P) {
#pragma clang fp contract(off)
    arc4bm1_key k, k2, k3; arc4bm1_opt none; memset(&none, 0, sizeof none);
    uint32_t s60 = 0, s40 = 0, kind = 2, id = 0;   // the stack words sp+0x60 / sp+0x40 (int or float), reused across the function as the game does
    uint8_t *glob = A4_GV(0x42ef000);              // the page of the game's globals +0x5a8 / +0x5b0 / +0x5e0 / +0x5e4 / +0x740
    A4_U8(A4_PTR(self, 0x3a8), 0x240) = A4_U8(glob, 0x5e4) ^ 1;
    float a = 1.0f, b = 1.0f;
    arc4bm1_mk(&k, 0x4aa9ba3dccea94eaull, 0x3982428, 0x1f); A4_VFN(P, 0x38, void (*)(void *, void *, float *))(P, &k, &a); arc4bm1_done(&k);
    arc4bm1_mk(&k, 0x66e7a756352d0d9full, 0x3982448, 0x1f); A4_VFN(P, 0x38, void (*)(void *, void *, float *))(P, &k, &b); arc4bm1_done(&k);
    if (A4_F32(self, 0x520) != a || A4_F32(self, 0x524) != b) { A4_U8(self, 0x4f0) = 1; A4_F32(self, 0x520) = a; A4_U32(self, 0x524) = arc4bm1_u(b); }
    uint8_t *g = A4_PTR(glob, 0x5b0);   // x21: referenced to the end
    if (g) arc4_ref(g);
    arc4bm1_mk(&k, 0x757527f9d900520eull, 0x3982b28, 0x1f);
    uint64_t h = GR_FN(0x2a1f8b0, uint64_t (*)(void *, void *))(g, &k);   // a handle (low byte: valid)
    arc4bm1_done(&k);
    uint32_t w24;
    {   int use408 = 0;
        if ((uint8_t)h) {
            float c = 0.0f;
            arc4bm1_mk(&k, 0xda3a9ef9c8c695a6ull, 0x3982ea8, 0x1f);
            uint32_t r = GR_FN(0x2a22400, uint32_t (*)(void *, uint64_t *, void *, void *))(g, &h, &k, &c);   // (the name is consumed: no owner check)
            use408 = (r & 1) && c > arc4bm1_f(0x3a83126f);
        }
        uint8_t *o = ARC4BM1_PO(self, 0x3a8);
        if (use408) {
            arc4bm1_target(o, self + 0x408);
            arc4bm1_target(ARC4BM1_PO(self, 0x3b8), ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
            w24 = 1;
        } else {
            arc4bm1_target(o, ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
            w24 = 0;
        }
    }
    {   uint8_t *o740 = A4_PTR(glob, 0x740);
        uint64_t r = A4_VFN(o740, 0x58, uint64_t (*)(void *, int32_t))(o740, 0);
        id = (uint32_t)(r >> 32); s60 = id;
        uint8_t *o = ARC4BM1_PO(self, 0x3b0);
        uint32_t kd;
        arc4bm1_bind(o, &kd, &s60, ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)), &none);
    }
    arc4bm1_target(ARC4BM1_PO(self, 0x3c8), ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
    arc4bm1_target(ARC4BM1_PO(self, 0x3d0), ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
    arc4bm1_target(ARC4BM1_PO(self, 0x3e8), ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
    arc4bm1_target(ARC4BM1_PO(self, 0x3d8), ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
    GR_FN(0x2ab0c88, void (*)(void *, int32_t, int32_t, void *))(A4_PTR(A4_PTR(self, 0x460), 0x60), 2, 0, ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)));
    {   uint32_t v;
        if (A4_U8(glob, 0x5e0) & 1) { A4_U8(self, 0x4f0) = 1; v = 1; } else v = A4_U8(self, 0x4f0);
        arc4bm1_mk(&k, 0xabfbe9053de2e6f9ull, 0x3982508, 0x1f); A4_VFN(P, 0x30, void (*)(void *, void *, uint32_t *))(P, &k, &v); arc4bm1_done(&k);
    }
    A4_U8(self, 0x4f0) = 1;
    arc4bm1_mk(&k, 0x6723799257d05608ull, 0x3982288, 0x1f);
    uint8_t *cam = GR_FN(0x2a11e64, uint8_t *(*)(void *, void *))(A4_PTR(glob, 0x5a8), &k);   // (the name is consumed)
    if (cam) {
        uint8_t *t = A4_PTR(self, 0x3a8);
        GR_FN(0x2abc868, void (*)(void *))(t);
        uint8_t *d = A4_PTR(t, 0x1a0);
        memcpy(d, cam + 0x50, 0x40);   // the view matrix rows
        // its inverse for a rigid transform: the 3x3 transposed (+0x40 / +0x50 / +0x60, w 0 / 0 / main+0x378a130's z), and -(R^T t) with w -1 negated (+0x70)
        const float *m = (const float *)(cam + 0x50), *cst = (const float *)A4_GV(0x378a130);
        float c0[4] = { m[0], m[4], m[8], 0.0f }, c1[4] = { m[1], m[5], m[9], 0.0f }, c2[4] = { m[2], m[6], m[10], cst[2] }, c3[4] = { m[3], m[7], m[11], cst[3] };
        const float *tr = m + 12; float v1[4], v0[4];
        for (int l = 0; l < 4; l++) {
            float x = c0[l] * tr[0];
            x = __builtin_fmaf(c1[l], tr[1], x); x = __builtin_fmaf(c2[l], tr[2], x); x = __builtin_fmaf(c3[l], tr[3], x);
            v1[l] = x;
        }
        v1[3] = -1.0f;
        for (int l = 0; l < 4; l++) v0[l] = 0.0f - v1[l];
        d = A4_PTR(t, 0x1a0);
        memcpy(d + 0x40, c0, 16); memcpy(d + 0x50, c1, 16); memcpy(d + 0x60, c2, 16); memcpy(d + 0x70, v0, 16);
        A4_U8(A4_PTR(t, 0x1a0), 0x180) = 1;
        GR_FN(0x2abce48, void (*)(void *, void *))(A4_PTR(self, 0x3a8), cam + 0x90);
        uint8_t *g2 = A4_PTR(glob, 0x5b0);
        if (g2) arc4_ref(g2);
        s60 = 0x40000000u; s40 = 0x3e800000u;   // 2.0, 0.25
        float sc; uint32_t w8;
        if ((uint8_t)h) {
            arc4bm1_mk(&k, 0x53d04f64b7656d24ull, 0x3982d48, 0x1f);
            GR_FN(0x2a22400, uint32_t (*)(void *, uint64_t *, void *, void *))(g2, &h, &k, &s60);
            arc4bm1_mk(&k, 0xd4998a2e5472b4d6ull, 0x3982d68, 0x1f);
            GR_FN(0x2a22400, uint32_t (*)(void *, uint64_t *, void *, void *))(g2, &h, &k, &s40);
            sc = arc4bm1_f(s60) * 30.0f; w8 = s40;
        } else { sc = 60.0f; w8 = 0x3e800000u; }
        A4_F32(A4_PTR(self, 0x4c8), 0xf0) = sc;
        A4_U32(A4_PTR(self, 0x4c8), 0xf8) = w8;
        arc4bm1_mk(&k, 0x63b0f5baf78d62eeull, 0x39824e8, 0x1f);
        arc4bm1_v4 vv = GR_FN(0x29d5d68, arc4bm1_v4 (*)(void *, void *))(A4_PTR(self, 0x4c8), cam + 0x50);
        A4_VFN(P, 0x20, void (*)(void *, void *, arc4bm1_v4 *))(P, &k, &vv); arc4bm1_done(&k);
        arc4_drop(g2);
    }
    // 0x29b2dec: the render size (two ints by name)
    uint32_t w22 = 0;
    arc4bm1_mk(&k, 0x385e1419bea9d841ull, 0x39823a8, 0x1f);
    if (A4_VFN(P, 0x58, uint32_t (*)(void *, void *, uint32_t *))(P, &k, &s60) & 1) {
        arc4bm1_mk(&k2, 0x3a6b9c3a7665a410ull, 0x39823c8, 0x1f);
        w22 = A4_VFN(P, 0x58, uint32_t (*)(void *, void *, uint32_t *))(P, &k2, &s40);
        arc4bm1_done(&k2);
    }
    arc4bm1_done(&k);
    float s8, s9, s10, s11;
    if (w22 & 1) {
        float s12 = (float)(int32_t)s60, s13 = (float)(int32_t)s40, s14 = 0.25f;
        s8 = A4_F32(self, 0x520); s9 = A4_F32(self, 0x524);
        arc4bm1_vp(ARC4BM1_PO(self, 0x3d0), s12, s13);
        arc4bm1_vp(ARC4BM1_PO(self, 0x3e0), s12, s13);
        arc4bm1_vp(ARC4BM1_PO(self, 0x3c8), s12, s13);
        s8 = s8 * s12; s9 = s9 * s13;
        arc4bm1_vp(ARC4BM1_PO(self, 0x3d8), s12, s13);
        void (*sz)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = GR_FN(0x2ab69fc, void (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t));
        { float x = s8 * 0.5f, y = s9 * 0.5f; sz(A4_PTR(A4_PTR(self, 0x478), 0x60), 0, 0, 0, (uint32_t)x, (uint32_t)y); }
        sz(A4_PTR(A4_PTR(self, 0x440), 0x60), 0, 0, 0, (uint32_t)s12, (uint32_t)s13);
        { float x = s12 * s14, y = s13 * s14; sz(A4_PTR(A4_PTR(self, 0x448), 0x60), 0, 0, 0, (uint32_t)x, (uint32_t)y); }
        sz(A4_PTR(A4_PTR(self, 0x458), 0x60), 0, 0, 0, A4_U32(self, 0x4e0), A4_U32(self, 0x4e8));
        float fx = (float)A4_U64(self, 0x4e0), fy = (float)A4_U64(self, 0x4e8);
        uint8_t *e = arc4_ring(A4_PTR(self, 0x438));
        s10 = s8 / fx; s11 = s9 / fy; s8 = s12 / fx; s9 = s13 / fy;
        uint8_t *o = arc4_obj(e);
        if (o) {
            uint8_t *nb = A4_PTR(o, 0x20);
            if (!nb) arc4bm1_abort();
            uint64_t *p = ARC4BM1_MAP(nb);   // the read-back counter
            if (p) {
                float t = s12 * s13; t = t * s14; t = t * s14;
                float avg = (float)p[0] / t;
                A4_F32(self, 0x540 + 4 * (uint64_t)A4_U32(self, 0x558)) = avg;
                avg = A4_F32(self, 0x540) + 0.0f;
                avg = A4_F32(self, 0x544) + avg; avg = A4_F32(self, 0x548) + avg; avg = A4_F32(self, 0x54c) + avg; avg = A4_F32(self, 0x550) + avg;
                avg = avg / 5.0f;
                A4_U32(self, 0x558) = (A4_U32(self, 0x558) + 1) % 5;
                A4_F32(self, 0x554) = avg;
                // the state machine at +0x534 (state) / +0x538 (blend 0..1) / +0x53c (frames), its thresholds and rates in the globals main+0x4181018..0x418102c
                uint32_t st; int go;   // go: 1 = rise (state 1), 2 = fall (state 4), 3 = hold (state 2), 0 = none
                if (avg > A4_F32(A4_GV(0x4181018), 0)) {
                    st = A4_U32(self, 0x534);
                    if ((st | 4) == 4) { A4_U32(self, 0x534) = 1; go = 1; goto sm; }
                } else {
                    st = A4_U32(self, 0x534);
                    if (avg < A4_F32(A4_GV(0x418101c), 0) && st == 3) { A4_U32(self, 0x534) = 4; go = 2; goto sm; }
                }
                go = st == 4 ? 2 : st == 2 ? 3 : st == 1 ? 1 : 0;
            sm:
                if (go == 1) {
                    float v = A4_F32(A4_GV(0x4181020), 0) + A4_F32(self, 0x538);
                    A4_F32(self, 0x538) = v;
                    if (v >= 1.0f) A4_U64(self, 0x534) = 0x3f80000000000002ull;   // state 2, blend 1.0
                } else if (go == 2) {
                    float v = A4_F32(self, 0x538) - A4_F32(A4_GV(0x4181024), 0);
                    A4_F32(self, 0x538) = v;
                    if (v <= 0.0f) { A4_U32(self, 0x53c) = 0; A4_U64(self, 0x534) = 0; }
                } else if (go == 3) {
                    uint32_t n = A4_U32(self, 0x53c) + 1; A4_U32(self, 0x53c) = n;
                    if (n >= A4_U32(A4_GV(0x4181028), 0)) A4_U32(self, 0x534) = 3;
                }
                {   float bl = A4_F32(self, 0x538);
                    arc4bm1_mk(&k, 0x2f6258d3af1f6020ull, 0x3982b08, 0x1f);
                    float m = bl * A4_F32(A4_GV(0x418102c), 0);
                    float f80 = 1.0f - m;
                    A4_VFN(P, 0x10, void (*)(void *, void *, float *))(P, &k, &f80); arc4bm1_done(&k);
                }
                p[0] = 0;
            }
        }
    } else { s10 = 1.0f; s11 = 1.0f; s8 = 1.0f; s9 = 1.0f; }

    // 0x29b2f44: with a valid handle, the exposure pass (its ping-pong index +0x498 flipped)
    if ((uint8_t)h) {
        uint8_t *g3 = A4_PTR(glob, 0x5b0);
        if (g3) arc4_ref(g3);
        arc4bm1_mk(&k, 0x8f457f2507b3ad8eull, 0x3982ee8, 0x1f);
        if (GR_FN(0x2a22400, uint32_t (*)(void *, uint64_t *, void *, void *))(g3, &h, &k, &s40) & 1) {
            uint32_t pp = 1 - A4_U32(self, 0x498);
            uint8_t *x0 = A4_PTR(self, 0x4b8);
            A4_U32(self, 0x498) = pp;
            A4_VFN(x0, 0x38, void (*)(void *, void *))(x0, ARC4BM1_SLOT(self, 0x480, pp));
            arc4bm1_target(ARC4BM1_PO(self, 0x470), ARC4BM1_SLOT(self, 0x480, A4_U32(self, 0x498)));
            uint8_t *o740 = A4_PTR(glob, 0x740);
            uint32_t hi = (uint32_t)(A4_VFN(o740, 0x58, uint64_t (*)(void *, int32_t))(o740, 0) >> 32);
            uint32_t kd, i3 = hi + 3, i4 = hi + 4;
            arc4bm1_bind(ARC4BM1_PO(self, 0x3a8), &kd, &i3, ARC4BM1_SLOT(self, 0x480, A4_U32(self, 0x498)), &none);
            arc4bm1_bind(ARC4BM1_PO(self, 0x3a8), &kd, &i4, ARC4BM1_SLOT(self, 0x480, 1 - A4_U32(self, 0x498)), &none);
            s60 = i4;
            float s12 = arc4bm1_f(s40);
            x0 = A4_PTR(self, 0x4b8);
            A4_VFN(x0, 0x40, void (*)(void *, float))(x0, s12);
            if (s12 > 0.0f) {
                arc4bm1_flush(A4_PTR(self, 0x478));
                x0 = A4_PTR(self, 0x4b8);
                A4_VFN(x0, 0x48, void (*)(void *, float, float))(x0, s10, s11);
                arc4bm1_flush(A4_PTR(self, 0x4a8));
                uint32_t n = A4_U32(self, 0x530);
                A4_U8(self, 0x4f0) = 0;
                if (n < A4_U32(self, 0x52c)) A4_U32(self, 0x530) = n + 1;
                else arc4bm1_fab0(ARC4BM1_PO(self, 0x470));
            }
        }
        arc4_drop(g3);
    }

    // 0x29b39d4: the exposure texture (by handle, else self+0x428) bound as id + 1
    {   uint8_t *g4 = A4_PTR(glob, 0x5b0);
        if (g4) arc4_ref(g4);
        uint8_t *tex = NULL;   // sp+0x80
        uint8_t *x23 = NULL;
        if ((uint8_t)h) {
            arc4bm1_mk(&k, 0xa0bfe077fcba5211ull, 0x3982068, 0x1f);
            arc4bm1_sret sr = GR_FN(0x2a226d0, arc4bm1_sret (*)(void *, uint64_t *, void *))(g4, &h, &k);
            x23 = (uint8_t *)(uintptr_t)sr.w[0]; s60 = 0;
            tex = x23;
            arc4bm1_done(&k);
        }
        if (!x23) {
            uint8_t *d = A4_PTR(self, 0x428);
            if (d) { arc4_ref(d); uint8_t *old = tex; tex = d; arc4_drop(old); }
            else tex = d;
        }
        uint8_t *o740 = A4_PTR(glob, 0x740);
        uint32_t hi = (uint32_t)(A4_VFN(o740, 0x58, uint64_t (*)(void *, int32_t))(o740, 0) >> 32);
        s40 = hi + 1;
        arc4bm1_bind(ARC4BM1_PO(self, 0x3a8), &s60, &s40, &tex, &none);
        arc4_drop(tex);
        arc4_drop(g4);
    }

    // 0x29b3ca0: the scene pass's clear (two ints by name: either set -> main+0x2aafab0, else four floats -> main+0x2aaf3ec)
    uint8_t *x22 = ARC4BM1_PO(self, 0x3c8);
    if (x22) arc4_ref(x22);
    uint32_t a4 = 0, a8 = 0;
    arc4bm1_mk(&k, 0xdca5acb5512330bdull, 0x3982468, 0x1f); A4_VFN(P, 0x58, uint32_t (*)(void *, void *, uint32_t *))(P, &k, &a4); arc4bm1_done(&k);
    arc4bm1_mk(&k, 0x2cdf244e558aa08full, 0x3982568, 0x1f); A4_VFN(P, 0x58, uint32_t (*)(void *, void *, uint32_t *))(P, &k, &a8); arc4bm1_done(&k);
    int fab0 = 1;
    if (!(a4 | a8)) {
        float f18, f80, f60, f40;
        A4_VFN(P, 0x68, void (*)(void *, float *, float *, float *, float *))(P, &f18, &f80, &f60, &f40);
        s60 = arc4bm1_u(f60); s40 = arc4bm1_u(f40);
        void (*cl)(void *, int32_t, float, float, float, float) = GR_FN(0x2aaf3ec, void (*)(void *, int32_t, float, float, float, float));
        cl(x22, 0, f18, f80, f60, f40);
        if (w24) {
            uint8_t *o = ARC4BM1_PO(self, 0x3a8);
            if (o) arc4_ref(o);
            cl(o, 0, f18, f80, f60, f40);
            arc4_drop(o);
            fab0 = 0;
        }
    } else GR_FN(0x2aafab0, void (*)(void *))(x22);
    if (fab0) arc4bm1_fab0(ARC4BM1_PO(self, 0x3a8));

    // 0x29b3e6c: the tone-map object self+0x4c0 by name
    {   uint8_t *tm = A4_PTR(self, 0x4c0);
        arc4bm1_mk(&k2, 0x9a33ee12e00dbfd0ull, 0x3895070, 8);
        arc4bm1_mk(&k3, 0x8d54cb407c20025dull, 0x37ce97c, 0xd);
        GR_FN(0x2a62868, void (*)(void *, void *, void *))(tm, &k2, &k3);
        arc4bm1_done(&k3); arc4bm1_done(&k2);
        arc4bm1_mk(&k, 0x2cdf244e558aa08full, 0x38027f4, 0xa);
        GR_FN(0x2a62580, void (*)(void *, void *, uint32_t))(A4_PTR(self, 0x4c0), &k, a4 == 0);
        arc4bm1_done(&k);
        GR_FN(0x2a62410, void (*)(void *))(A4_PTR(self, 0x4c0));
        tm = A4_PTR(self, 0x4c0);
        uint8_t *x23 = A4_PTR(self, 0x440);
        arc4bm1_opt opt; memset(&opt, 0, sizeof opt);
        if (A4_U8(tm, 0x118)) {
            opt.k.hash = A4_U64(tm, 0x120); opt.k.str = A4_PTR(tm, 0x128); opt.k.len = A4_U64(tm, 0x130); opt.k.owner = A4_PTR(tm, 0x138);
            if (opt.k.owner) A4_VFN(opt.k.owner, 0x18, void (*)(void *))(opt.k.owner);
            opt.has = 1;
        }
        GR_FN(0x2aa7ba0, void (*)(void *, void *, void *))(A4_PTR(x23, 0x60), NULL, &opt);
        if (opt.has) { arc4bm1_done(&opt.k); opt.has = 0; }
    }
    arc4_drop(x22);
    arc4bm1_flush(A4_PTR(self, 0x440));
    arc4bm1_flush(A4_PTR(self, 0x448));
    if (w24) arc4bm1_flush(A4_PTR(self, 0x450));
    arc4bm1_flush(A4_PTR(self, 0x458));
    {   uint8_t *x0 = A4_PTR(self, 0x4d0);
        A4_VFN(x0, 0x30, void (*)(void *, void *, void *, float, float))(x0, P, ARC4BM1_SLOT(self, 0x3f8, A4_U32(self, 0x528)), s8, s9);
        x0 = A4_PTR(self, 0x4d8);
        uint32_t i = A4_U32(self, 0x528), j = i ? i - 1 : 1;
        A4_VFN(x0, 0x30, void (*)(void *, void *, void *, void *, float, float))(x0, P, ARC4BM1_SLOT(self, 0x3f8, j), ARC4BM1_SLOT(self, 0x3f8, i), s8, s9);
    }
    arc4bm1_flush(A4_PTR(self, 0x460));
    arc4_drop(g);
    (void)kind; (void)id;
}

// ======== group bm2 ========

// ---- bm2: GF buffer-object uploads through nvnBufferMap (GF table main+0x42f0470, index 136) ----

// nn::diag::detail::AbortImpl (PLT main+0x32a3260) with the string at main+0x3896322 three times and line 0: a ring entry's object without an NVN buffer (+0x20)
static __attribute__((noreturn)) void arc4bm2_abort(void) {
    const char *s = (const char *)A4_GV(0x3896322);
    GR_FN(0x32a3260, void (*)(const char *, const char *, const char *, int))(s, s, s, 0);
    __builtin_unreachable();
}
// a ring object's entry at (this frame + d): the device's frame counter (+0x98 -> +0x138) modulo the count at +0xa0 (a mask for 1 or 2), plus d as a 32-bit add,
//   sign-extended, resolved by main+0x2ac0470(index, obj + 0x58)
static uint8_t *arc4bm2_ring_at(const uint8_t *obj, int32_t d) {
    uint64_t fc = A4_U64(A4_PTR(obj, 0x98), 0x138); uint32_t rn = A4_U32(obj, 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    i += (uint32_t)d;
    return GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)i, obj + 0x58);
}
// a ring entry ({u8 valid; obj *}) mapped: NULL when not valid or no object; the object's NVN buffer (+0x20) NULL aborts; else nvnBufferMap(buffer)
static void *arc4bm2_map(const uint8_t *e) {
    uint8_t *o = A4_PTR(e, 8);
    if (!e[0] || !o) return NULL;
    void *nb = A4_PTR(o, 0x20);
    if (!nb) arc4bm2_abort();
    return NVNCALL(0x42f0470, nvnBufferMap, void *(*)(void *))(nb);
}
// the shared body of the uploads below: map entry (frame + d), then copy `size` bytes of the object's shadow at +0xa4 into it
static void *arc4bm2_copy_a4(uint8_t *self, int32_t d, uint64_t size) {
    uint8_t *p = arc4bm2_map(arc4bm2_ring_at(self, d));
    memcpy(p, self + 0xa4, size);
    return p;
}

// main+0x2a02708: map this frame + d's buffer and memcpy 0x4000 bytes from self+0xa4 (a tail call of memcpy, PLT main+0x32a23b0; returns its result)
void *arc4_bm_copy4000_a(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x4000); }
// main+0x2a0289c: the same, another instance
void *arc4_bm_copy4000_b(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x4000); }
// main+0x2a0633c: map, copy 0x40 bytes from self+0xa4 (inline ldur/stp pairs); returns the mapped pointer (x0 left as is)
void *arc4_bm_copy40_a(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x40); }
// main+0x2a064f8: map, copy 0x70 bytes from self+0xa4; returns the mapped pointer
void *arc4_bm_copy70(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x70); }
// main+0x2a0688c: map, copy 0x40 bytes from self+0xa4; returns the mapped pointer
void *arc4_bm_copy40_b(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x40); }
// main+0x2a06a48: map, copy 0x60 bytes from self+0xa4; returns the mapped pointer
void *arc4_bm_copy60(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x60); }
// main+0x2a0b564: map, memcpy 0x100 bytes from self+0xa4 (tail call)
void *arc4_bm_copy100(uint8_t *self, int32_t d) { return arc4bm2_copy_a4(self, d, 0x100); }

// main+0x2b1c918: map, memcpy the byte vector self+0xa8 (begin) .. +0xb0 (end) into it (tail call)
void *arc4_bm_copyvec_a(uint8_t *self, int32_t d) {
    uint8_t *p = arc4bm2_map(arc4bm2_ring_at(self, d));
    uint8_t *b = A4_PTR(self, 0xa8), *e = A4_PTR(self, 0xb0);
    return memcpy(p, b, (uint64_t)(e - b));
}
// main+0x2b2294c: the same, another instance
void *arc4_bm_copyvec_b(uint8_t *self, int32_t d) {
    uint8_t *p = arc4bm2_map(arc4bm2_ring_at(self, d));
    uint8_t *b = A4_PTR(self, 0xa8), *e = A4_PTR(self, 0xb0);
    return memcpy(p, b, (uint64_t)(e - b));
}
// main+0x2ac04e0: the entry at (this frame + d) mapped (NULL when not valid / no object; tail call of nvnBufferMap)
void *arc4_bm_map_at(uint8_t *self, int32_t d) { return arc4bm2_map(arc4bm2_ring_at(self, d)); }

// ---- main+0x2b1563c: a terrain-style patch mesh: (n+1)^2 vertices and 9 index variants (plain, then edge-stitched: left, right, top, bottom, the 4 corners) ----
typedef struct { uint64_t w[3]; } arc4bm2_sret;   // (main+0x2a372c0 returns a refcounted object through x8: declared > 16 bytes so the call passes x8)
#define ARC4BM2_ODD(v) ((int32_t)(v) % 2 == 1)    // (the cmp/cinc lt/and ~1/sub/cmp #1 sequence: C's signed remainder)
// one index of variant k (1..8) for table offsets (a = column, b = row) at cell (row, col): x = col + a, y = row + b; on a stitched edge an odd coordinate along
//   it moves one on; index = y * (n + 1) + x (16-bit store)
static uint16_t arc4bm2_vtx(int k, int32_t a, int32_t b, int32_t row, int32_t col, int32_t n) {
    uint32_t un = (uint32_t)n, x = (uint32_t)col + (uint32_t)a, y = (uint32_t)row + (uint32_t)b;
    switch (k) {
    case 1: if (x == 0 && ARC4BM2_ODD(y)) y++; break;                                          // left   (2b15c38)
    case 2: if (un - (uint32_t)a == (uint32_t)col && ARC4BM2_ODD(y)) y++; break;               // right  (2b15a60)
    case 3: if (y == 0 && ARC4BM2_ODD(x)) x++; break;                                          // top    (2b15e48)
    case 4: if (y == un && ARC4BM2_ODD(x)) x++; break;                                         // bottom (2b15fd0)
    case 5: if (x == 0 && ARC4BM2_ODD(y)) { x = 0; y++; } else if (y == 0 && ARC4BM2_ODD(x)) x++; break;      // top-left (2b15dd8)
    case 6: if (un - (uint32_t)a == (uint32_t)col && ARC4BM2_ODD(y)) { x = un; y++; }
            else if (y == 0 && ARC4BM2_ODD(x)) x++; break;                                     // top-right (2b161c4)
    case 7: if (x == 0 && ARC4BM2_ODD(y)) { x = 0; y++; } else if (y == un && ARC4BM2_ODD(x)) x++; break;     // bottom-left (2b16238)
    default: if (un - (uint32_t)a == (uint32_t)col && ARC4BM2_ODD(y)) { x = un; y++; }
            else if (y == un && ARC4BM2_ODD(x)) x++; break;                                    // 8: bottom-right (2b16144)
    }
    return (uint16_t)(y * (un + 1) + x);
}
// whether variant k (1..8) uses the parity pattern (table row pair 2p) rather than pattern 0 at (row, col) (the csel conditions of each jump-table case)
static int arc4bm2_edge(int k, int32_t row, int32_t col, int32_t n) {
    switch (k) {
    case 1: return col == 0;
    case 2: return !(col < n - 1);
    case 3: return row == 0;
    case 4: return !(row < n - 1);
    case 5: return !(col != 0 && row != 0);
    case 6: return !(col < n - 1 && row != 0);
    case 7: return !(col != 0 && row < n - 1);
    default: return !(col < n - 1 && row < n - 1);
    }
}
static void arc4bm2_obj_new(uint8_t *self, uint8_t *sp, uint8_t **out) {
    uint8_t *ctx = A4_PTR(self, 0); A4_PTR(sp, 0x48) = ctx;
    uint8_t *o = GR_FN(0x1a34908, uint8_t *(*)(void *, void *, void *))(sp + 0x58, A4_PTR(ctx, 8), sp + 0x48);
    if (o) arc4_ref(o);
    *out = o;
}
void arc4_bm_patch_mesh(uint8_t *self, uint8_t **holder, int32_t n) {
    uint64_t spb[0x60 / 8] __attribute__((aligned(16)));   // the game's frame: a 0x48-byte element at sp, a word at sp+0x48, the result slot at sp+0x58
    uint8_t *sp = (uint8_t *)spb;
    uint8_t *m = holder[0];
    A4_U32(m, 0x178) |= 3;
    // a default 0x48-byte element (main+0x13bd284 destroys one): +0x18 = m+0x160, +0x20 = 0x1fffffffffffffff, the rest 0
    A4_U64(sp, 0x10) = 0; A4_U64(sp, 0x18) = A4_U64(m, 0x160); A4_U64(sp, 0) = 0; A4_U64(sp, 8) = 0;
    A4_U32(sp, 0x30) = 0; A4_U64(sp, 0x38) = 0; A4_U64(sp, 0x40) = 0; A4_U64(sp, 0x20) = 0x1fffffffffffffffull; A4_U64(sp, 0x28) = 0;
    // the element vector m+0x128 (begin) / +0x130 (end) resized to 1: empty -> main+0x29dbf4c(vec, 1, &element) appends; more than 1 -> destroyed from the back
    //   (each: its object at +0x38 dropped, then main+0x13bd284(element)), end = begin + 0x48
    uint8_t *vb = A4_PTR(m, 0x128), *ve = A4_PTR(m, 0x130);
    uint64_t cnt = (uint64_t)((int64_t)(ve - vb) >> 3) * 0x8e38e38e38e38e39ull;
    if (ve == vb) GR_FN(0x29dbf4c, void (*)(void *, uint64_t, void *))(m + 0x128, 1 - cnt, sp);
    else if (cnt >= 2) {
        uint8_t *keep = vb + 0x48, *e = ve;
        while (e != keep) {
            uint8_t *o = A4_PTR(e, -0x10);
            e -= 0x48;
            arc4_drop(o);
            GR_FN(0x13bd284, void (*)(void *))(e);
        }
        A4_PTR(m, 0x130) = keep;
    }
    arc4_drop(A4_PTR(sp, 0x38));
    GR_FN(0x13bd284, void (*)(void *))(sp);

    // the first element: two vertex attributes added by main+0x2a76540(elem, &u32, &u32) ({1, 0x22} then {0x18, 0x16}); the stride at +0x40 += 12 and += 8,
    //   +0x44 = (n+1)^2 (the vertex count)
    uint8_t *e0 = A4_PTR(m, 0x128);
    uint32_t n1 = (uint32_t)n + 1, n1sq = n1 * n1;
    A4_U32(sp, 0) = 0x22; A4_U32(sp, 0x48) = 1;
    GR_FN(0x2a76540, void (*)(void *, void *, void *))(e0, sp + 0x48, sp);
    A4_U32(e0, 0x40) = A4_U32(e0, 0x40) + 0xc;
    A4_U32(sp, 0) = 0x16; A4_U32(sp, 0x48) = 0x18;
    GR_FN(0x2a76540, void (*)(void *, void *, void *))(e0, sp + 0x48, sp);
    uint32_t stride = A4_U32(e0, 0x40) + 8;
    A4_U32(e0, 0x40) = stride; A4_U32(e0, 0x44) = n1sq;
    // the vertex buffer object: {size stride*(n+1)^2, align 4, 0} through main+0x1a34908(&slot, ctx+8, &ctx) (ctx = *self), referenced, then
    //   main+0x2abfe84(obj, &desc, 1, 0, 0); it replaces e0+0x38 (the old one dropped)
    A4_U32(sp, 0x10) = 0; A4_U64(sp, 0) = (uint64_t)(stride * n1sq); A4_U64(sp, 8) = 4;
    uint8_t *vbo; arc4bm2_obj_new(self, sp, &vbo);
    GR_FN(0x2abfe84, void (*)(void *, void *, int32_t, int32_t, uint64_t))(vbo, sp, 1, 0, 0);
    uint8_t *old = A4_PTR(e0, 0x38); A4_PTR(e0, 0x38) = NULL;
    arc4_drop(old);
    A4_PTR(e0, 0x38) = vbo;
    uint8_t *vm = arc4bm2_map(arc4_ring(vbo));
    if (n >= 0) {
        // 20-byte vertices, row i column j: {j/n, 0, -i/n, j/n, 1 - i/n}
        float fn = (float)n;
        uint64_t rowb = (uint64_t)((int64_t)(int32_t)n1 * 20);
        uint64_t i = 0;
        do {
            float fi = (float)(int32_t)i, yn = (-fi) / fn, yb = 1.0f - fi / fn;
            uint8_t *q = vm + 8 + i * rowb;
            uint64_t j = 0;
            do {
                float fj = (float)(int32_t)j / fn;
                A4_U32(q, -4) = 0; A4_F32(q, -8) = fj; A4_F32(q, 0) = yn; A4_F32(q, 4) = fj; A4_F32(q, 8) = yb;
                q += 20; j++;
            } while (j != (uint64_t)n1);
            i++;
        } while (i != (uint64_t)n1);
    }

    // the index buffer object: {size n*n*0x6c (9 variants x 6 16-bit indices per cell), align 4, 0}, same creation
    uint32_t nsq = (uint32_t)n * (uint32_t)n;
    A4_U32(sp, 0x10) = 0; A4_U64(sp, 0) = (uint64_t)(nsq * 0x6c); A4_U64(sp, 8) = 4;
    uint8_t *ibo; arc4bm2_obj_new(self, sp, &ibo);
    GR_FN(0x2abfe84, void (*)(void *, void *, int32_t, int32_t, uint64_t))(ibo, sp, 1, 0, 0);
    uint16_t *ib = (uint16_t *)arc4bm2_map(arc4_ring(ibo));
    // the pattern table main+0x398419c: 4 rows of 6 ints; rows 2p (column offsets) and 2p+1 (row offsets), p = (row + col) & 1
    const int32_t *tab = (const int32_t *)(const void *)A4_GV(0x398419c);
    int32_t w9 = 0;
    for (int k = 0; k < 9; k++) {
        if (n < 1) continue;
        for (int32_t row = 0; row < n; row++) {
            for (int32_t col = 0; col < n; col++) {
                uint16_t *o = ib + (int64_t)w9;
                if (k == 0) {   // the plain pair of triangles (2b162b4)
                    uint32_t r0 = (uint32_t)row * n1 + (uint32_t)col, r1 = ((uint32_t)row + 1) * n1 + (uint32_t)col;
                    o[0] = (uint16_t)r0; o[1] = (uint16_t)(r1 + 1); o[2] = (uint16_t)r1; o[3] = (uint16_t)r0; o[4] = (uint16_t)(r0 + 1); o[5] = (uint16_t)(r1 + 1);
                } else {
                    uint32_t sel = arc4bm2_edge(k, row, col, n) ? (((uint32_t)row + (uint32_t)col) & 1) << 1 : 0;
                    const int32_t *ta = tab + 6 * sel, *tb = tab + 6 * (sel | 1);
                    for (int j = 0; j < 6; j++) o[j] = arc4bm2_vtx(k, ta[j], tb[j], row, col, n);
                }
                w9 += 6;
            }
        }
    }

    // the mesh's index buffer (+0x168) replaced when different: flags +0x178 |= 4, the new one referenced, the old dropped, +0x170 = 0x10 (16-bit indices)
    uint8_t *h = holder[0], *cur = A4_PTR(h, 0x168);
    if (cur != ibo) {
        A4_U32(h, 0x178) |= 4;
        if (ibo) { arc4_ref(ibo); cur = A4_PTR(h, 0x168); }
        A4_PTR(h, 0x168) = ibo;
        arc4_drop(cur);
        A4_U32(h, 0x170) = 0x10;
        h = holder[0];
    }
    // 9 sub-meshes from main+0x2a372c0(mesh) (a referenced object through x8): count +0x118 = 6n^2, first index +0x120 = 6n^2 x variant, +0x11c = 0
    uint32_t n3 = nsq * 3, n6 = n3 * 2, n9 = nsq * 9;
    uint8_t *r = (uint8_t *)(uintptr_t)GR_FN(0x2a372c0, arc4bm2_sret (*)(void *))(h).w[0];
    A4_U32(r, 0x118) = n6; A4_U64(r, 0x11c) = 0;   // (an 8-byte store: +0x11c and +0x120)
    arc4_drop(r);
    const uint32_t first[8] = { n6, n3 * 4, n9 * 2, n3 * 8, nsq * 30, n9 * 4, nsq * 42, n3 * 16 };
    for (int s = 0; s < 8; s++) {
        r = (uint8_t *)(uintptr_t)GR_FN(0x2a372c0, arc4bm2_sret (*)(void *))(holder[0]).w[0];
        A4_U32(r, 0x118) = n6; A4_U32(r, 0x120) = first[s]; A4_U32(r, 0x11c) = 0;
        arc4_drop(r);
    }
    arc4_drop(ibo);
}

// ======== group ms ========

// ======== group ms: mesh / buffer fills (BufferMap users), the nn::gfx resource binder, the timestamp reader, an event deleter, the texture / sampler pools ========

// x0 / x1 as main+0x2973734 and main+0x2a60d3c return them
typedef struct { uint64_t x0, x1; } arc4ms_pair;
// a 32-byte value returned through x8 (the allocators' vt[0x28]: {?, memory pool object (vt[0x68]: its NVNmemoryPool), offset, ?})
typedef struct { uint64_t w[4]; } arc4ms_r32;
// a C++ object returned through x8 of which the game reads the first word: declared larger than 16 bytes so the call passes x8
typedef struct { uint64_t w[3]; } arc4ms_sret;

// a reference dropped where the game does not test for NULL first (ldaxr / subs / stlxr; at 0: obj->vt[0x10]())
static void arc4ms_unref(uint8_t *o) { if (__atomic_sub_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL) == 0) A4_VFN(o, 0x10, void (*)(void *))(o); }
// nn::diag::detail::AbortImpl (PLT main+0x32a3260) with the string main+0x3896322 three times and 0: the inlined NULL-buffer assertion
static __attribute__((noreturn)) void arc4ms_abort(void) {
    const char *s = (const char *)A4_GV(0x3896322);
    GR_FN(0x32a3260, void (*)(const char *, const char *, const char *, int32_t))(s, s, s, 0);
    __builtin_unreachable();
}
// a ring object's frame entry mapped, as inlined in every buffer fill: entry not valid ({u8 valid; obj *}): NULL; the object's NVNbuffer (+0x20) NULL: abort;
//   else nvnBufferMap(buffer)
static uint8_t *arc4ms_ring_map(const uint8_t *obj) {
    uint8_t *e = arc4_ring(obj);
    uint8_t *o = A4_PTR(e, 8);
    if (!e[0] || !o) return NULL;
    void *b = A4_PTR(o, 0x20);
    if (!b) arc4ms_abort();
    return NVNCALL(0x42f0470, nvnBufferMap, uint8_t *(*)(void *))(b);
}
// a buffer object created: main+0x1a34908(unused scratch, allocator (*holder)+8, &holder) (holder: the device holder pointer); a reference taken; then
//   main+0x2abfe84(obj, &desc, 1, 0, NULL) with desc = {u64 size, u64 4, u32 0} (built on the stack by the caller as here)
static uint8_t *arc4ms_buffer_new(uint8_t *holder, uint64_t size) {
    struct { uint64_t size, four; uint32_t zero; } d = {size, 4, 0};
    uint8_t *hp = holder, scratch[8];
    uint8_t *o = GR_FN(0x1a34908, uint8_t *(*)(void *, void *, void *))(scratch, A4_PTR(holder, 8), &hp);
    if (o) arc4_ref(o);
    GR_FN(0x2abfe84, void (*)(void *, void *, int32_t, int32_t, void *))(o, &d, 1, 0, NULL);
    return o;
}
// a mesh's vertex attribute added: main+0x2a76540(mesh, &kind, &format) and the stride (+0x40) grown by n
static void arc4ms_attr(uint8_t *mesh, uint32_t kind, uint32_t format, uint32_t n) {
    uint32_t k = kind, f = format;
    GR_FN(0x2a76540, void (*)(void *, void *, void *))(mesh, &k, &f);
    A4_U32(mesh, 0x40) = A4_U32(mesh, 0x40) + n;
}
// a mesh's buffer object (+0x38) replaced: the old one taken out (the word cleared, then dropped), the new one stored
static void arc4ms_mesh_set(uint8_t *mesh, uint8_t *o) {
    uint8_t *old = A4_PTR(mesh, 0x38); A4_U64(mesh, 0x38) = 0;
    arc4_drop(old);
    A4_U64(mesh, 0x38) = (uint64_t)(uintptr_t)o;
}
static uint32_t arc4ms_udiv(uint32_t a, uint32_t b) { return b ? a / b : 0; }   // (udiv: 0 when dividing by 0)
// a flatbuffer table's field: vtable = t - (int32)*t; offset = the u16 at vtable+voff (vtable size at +0 checked against min first when min != 0); the field's
//   address, or NULL for an absent field
static const uint8_t *arc4ms_fb_field(const uint8_t *t, uint32_t voff, uint32_t min) {
    const uint8_t *vt = t - (int64_t)*(const int32_t *)t;
    if (min && *(const uint16_t *)vt < min) return NULL;
    uint16_t o = *(const uint16_t *)(vt + voff);
    return o ? t + o : NULL;
}
static const uint8_t *arc4ms_fb_deref(const uint8_t *p) { return p + *(const uint32_t *)p; }   // (an offset field followed)

// main+0x2a3d740: one buffer object per element of a vector of 72-byte elements (v: {begin, end}) filled from a flatbuffer: tab's field 1 (vtable +6) is a
//   vector of tables; the element count = (end - begin) / 72; the vertex count = the length of table[base]'s field 0 (a byte vector) / element 0's stride (+0x40);
//   for element i: +0x44 = that count, a new buffer object (size stride x count) stored at +0x38 (the old dropped), its frame entry mapped and table[base + i]'s
//   bytes copied in (memcpy, through the PLT; to NULL when the entry is not valid, as the game does)
void arc4_ms_res_fill(uint8_t *v, uint8_t **holder, const uint8_t *tab, uint32_t base) {
    const uint8_t *f = arc4ms_fb_field(tab, 6, 7);
    const uint8_t *vec = f ? arc4ms_fb_deref(f) : NULL;
    uint32_t n = (uint32_t)((uint64_t)((int64_t)(A4_PTR(v, 8) - A4_PTR(v, 0)) >> 3) * 0x8e38e38e38e38e39ull);
    if (!n) return;
    const uint8_t *data = (const uint8_t *)((uintptr_t)vec + 4);   // (from NULL when the field is absent, as the game computes it)
    const uint8_t *t0 = arc4ms_fb_deref(data + 4 * (uint64_t)base);
    const uint8_t *f0 = t0 + *(const uint16_t *)(t0 - (int64_t)*(const int32_t *)t0 + 4);   // (field 0, no checks here)
    uint32_t cnt = arc4ms_udiv(*(const uint32_t *)arc4ms_fb_deref(f0), A4_U32(A4_PTR(v, 0), 0x40));
    for (uint64_t i = 0; i != n; i++) {
        const uint8_t *t = arc4ms_fb_deref(data + 4 * (uint64_t)(uint32_t)((uint32_t)i + base));
        const uint8_t *fb = arc4ms_fb_field(t, 4, 5);
        const uint8_t *bytes = fb ? arc4ms_fb_deref(fb) : NULL;
        uint8_t *b = A4_PTR(v, 0), *e = b + 0x48 * i;
        A4_U32(e, 0x44) = cnt;
        uint8_t *o = arc4ms_buffer_new(*holder, (uint64_t)(uint32_t)(A4_U32(e, 0x40) * cnt));
        uint8_t *old = A4_PTR(e, 0x38); A4_U64(e, 0x38) = 0;
        arc4_drop(old);
        A4_U64(e, 0x38) = (uint64_t)(uintptr_t)o;
        uint8_t *dst = arc4ms_ring_map(A4_PTR(b + 0x48 * i, 0x38));
        GR_FN(0x32a23b0, void *(*)(void *, const void *, uint64_t))(dst, (const uint8_t *)((uintptr_t)bytes + 4), (uint64_t)(uint32_t)(A4_U32(e, 0x40) * cnt));
    }
}

// main+0x2a3ced4 (returns a refcounted object through x8, out): a resource built from desc and the flatbuffer *pp. out = main+0x2a3dc30(scratch, alloc (NULL:
//   this+8), desc), referenced; this+0x58's sub-object +0x58 vt[0x10](it, out) (registration); +0x1c0 = desc+0x60 (16 bytes), +0x22b = 1, +0x178 |= 3;
//   main+0x2a3d5a0(+0x128, desc+0x78) and the fill (main+0x2a3d740) of +0x128; per 40-byte desc+0x120 element its child (+0x1f0 table) set up the same way
//   (child +0x98.. = the element's +8.., +0xb0 = its +0x20 object (vt[0x18] taken twice, the old one's vt[0x20])), a running base index; then an index
//   buffer object (size = the length of the flatbuffer's first sub-table's field 0) mapped and filled (memcpy); +0x168 = it (+0x178 |= 4, +0x170 = 0x20 when
//   desc+0x70 is 2, else 0x10); +0x1a0.. = desc+0x20..; +0x22c from desc+0xe8; per 56-byte desc+0xb0 element a sub-object (main+0x2a372c0) given its values;
//   +0x229 = 0 when desc+0x160 is 1, or (when it is 0) some +0x128 element lists key 0x1c and some lists 0x1d, else 1; this+0x58's +0x58 vt[0x20](it, out)
__attribute__((visibility("hidden"))) void arc4ms_res_create_body(uint8_t *self, uint8_t *desc, uint8_t **pp, uint8_t *alloc, uint8_t **out) {
    if (!alloc) alloc = A4_PTR(self, 8);
    uint8_t scratch[0x18];
    uint8_t *r = GR_FN(0x2a3dc30, uint8_t *(*)(void *, void *, void *))(scratch, alloc, desc);
    *out = r;
    if (r) arc4_ref(r);
    { uint8_t *m = A4_PTR(self, 0x58) + 0x58; A4_VFN(m, 0x10, void (*)(void *, void *))(m, out); }
    uint8_t *p = *out;
    A4_U64(p, 0x1c0) = A4_U64(desc, 0x60); A4_U64(p, 0x1c8) = A4_U64(desc, 0x68);
    p[0x22b] = 1;
    p = *out;
    A4_U32(p, 0x178) = A4_U32(p, 0x178) | 3;
    GR_FN(0x2a3d5a0, void (*)(void *, void *))(p + 0x128, A4_PTR(desc, 0x78));
    GR_FN(0x2a3d740, void (*)(void *, void *, const void *, uint32_t))(p + 0x128, A4_PTR(self, 0x60) + 0x58, *pp, 0);
    uint32_t nel = (uint32_t)((uint64_t)(A4_PTR(desc, 0x128) - A4_PTR(desc, 0x120)) >> 3) * 0xcccccccdu;
    if (nel) {
        uint8_t *vb = A4_PTR(p, 0x128), *ve = A4_PTR(p, 0x130);
        uint8_t *par = *out;
        if (par) arc4_ref(par);
        uint8_t *dh = A4_PTR(self, 0x60);
        GR_FN(0x2a38294, void (*)(void *))(par);
        A4_U32(par, 0x178) = A4_U32(par, 0x178) | 0x20;
        uint8_t *e = A4_PTR(desc, 0x120), *ee = A4_PTR(desc, 0x128);
        if (e != ee) {
            uint32_t base = (uint32_t)((uint64_t)(ve - vb) >> 3) * 0x38e38e39u;
            for (uint64_t i = 0; e != ee; e += 0x28) {
                int64_t k = (int64_t)A4_I32(e, 0);
                uint64_t a = A4_U64(e, 8), b = A4_U64(e, 0x10), c = A4_U64(e, 0x18);
                uint8_t *ob = A4_PTR(e, 0x20);
                if (ob) A4_VFN(ob, 0x18, void (*)(void *))(ob);
                uint8_t *ch = A4_PTR(A4_PTR(par, 0x1f0), 8 * i);
                if (ch) arc4_ref(ch);
                GR_FN(0x2a3d5a0, void (*)(void *, void *))(ch + 0x58, A4_PTR(desc, 0x78) + k * 0x70);
                GR_FN(0x2a3d740, void (*)(void *, void *, const void *, uint32_t))(ch + 0x58, dh + 0x58, *pp, base);
                A4_U64(ch, 0x98) = a; A4_U64(ch, 0xa0) = b; A4_U64(ch, 0xa8) = c;
                if (ob) A4_VFN(ob, 0x18, void (*)(void *))(ob);
                uint8_t *old = A4_PTR(ch, 0xb0); A4_U64(ch, 0xb0) = (uint64_t)(uintptr_t)ob;
                if (old) A4_VFN(old, 0x20, void (*)(void *))(old);
                base += (uint32_t)((uint64_t)(A4_PTR(ch, 0x60) - A4_PTR(ch, 0x58)) >> 3) * 0x38e38e39u;
                i++;
                arc4ms_unref(ch);
                if (ob) A4_VFN(ob, 0x20, void (*)(void *))(ob);
            }
        }
        arc4ms_unref(par);
    }
    // the index data: the root's field 0 (no checks) is a vector; its first element a table whose field 0 (no checks) is a byte vector: its length
    const uint8_t *root = *pp;
    const uint8_t *f = root + *(const uint16_t *)(root - (int64_t)*(const int32_t *)root + 4);
    const uint8_t *vec = arc4ms_fb_deref(f) + 4;
    const uint8_t *t = vec + *(const uint32_t *)vec;
    const uint8_t *tf = t + *(const uint16_t *)(t - (int64_t)*(const int32_t *)t + 4);
    uint32_t isz = *(const uint32_t *)arc4ms_fb_deref(tf);
    uint8_t *ib = arc4ms_buffer_new(A4_PTR(A4_PTR(self, 0x60), 0x58), isz);
    uint8_t *dst = arc4ms_ring_map(ib);
    const uint8_t *src;
    { const uint8_t *vt = t - (int64_t)*(const int32_t *)t;
      const uint8_t *x = NULL;
      if (*(const uint16_t *)vt >= 5) { uint16_t o = *(const uint16_t *)(vt + 4); if (o) x = arc4ms_fb_deref(t + o); }
      src = (const uint8_t *)((uintptr_t)x + 4); }
    GR_FN(0x32a23b0, void *(*)(void *, const void *, uint64_t))(dst, src, isz);
    p = *out;
    uint8_t *cur = A4_PTR(p, 0x168);
    if (cur != ib) {
        uint32_t fl = A4_U32(p, 0x178) | 4;
        uint32_t kind = A4_U32(desc, 0x70);
        A4_U32(p, 0x178) = fl;
        if (ib) { arc4_ref(ib); cur = A4_PTR(p, 0x168); }
        A4_U64(p, 0x168) = (uint64_t)(uintptr_t)ib;
        arc4_drop(cur);
        A4_U32(p, 0x170) = kind == 2 ? 0x20 : 0x10;
        p = *out;
    }
    A4_U64(p, 0x1a0) = A4_U64(desc, 0x20); A4_U64(p, 0x1a8) = A4_U64(desc, 0x28); A4_U64(p, 0x1b0) = A4_U64(desc, 0x30);
    { uint8_t *o = A4_PTR(desc, 0x38);
      if (o) A4_VFN(o, 0x18, void (*)(void *))(o);
      uint8_t *old = A4_PTR(p, 0x1b8); A4_U64(p, 0x1b8) = (uint64_t)(uintptr_t)o;
      if (old) A4_VFN(old, 0x20, void (*)(void *))(old); }
    if (A4_PTR(desc, 0xf0) != A4_PTR(desc, 0xe8)) A4_U32(*out, 0x22c) = *(const uint32_t *)A4_PTR(desc, 0xe8);
    for (uint8_t *s = A4_PTR(desc, 0xb0), *se = A4_PTR(desc, 0xb8); s != se; s += 0x38) {
        uint8_t *so = (uint8_t *)(uintptr_t)GR_FN(0x2a372c0, arc4ms_sret (*)(void *))(*out).w[0];   // (x8: the result slot)
        A4_U64(so, 0x78) = A4_U64(s, 0x10); A4_U64(so, 0x80) = A4_U64(s, 0x18); A4_U64(so, 0x88) = A4_U64(s, 0x20);
        uint8_t *o = A4_PTR(s, 0x28);
        if (o) A4_VFN(o, 0x18, void (*)(void *))(o);
        uint8_t *old = A4_PTR(so, 0x90); A4_U64(so, 0x90) = (uint64_t)(uintptr_t)o;
        if (old) A4_VFN(old, 0x20, void (*)(void *))(old);
        A4_U32(so, 0x118) = A4_U32(s, 0); A4_U32(so, 0x120) = A4_U32(s, 4); A4_U32(so, 0x11c) = A4_U32(s, 8);
        arc4_drop(so);
    }
    uint32_t mode = A4_U32(desc, 0x160);
    p = *out;
    uint8_t flag = 1;
    if (mode == 1) flag = 0;
    else if (mode == 0) {
        uint8_t *b = A4_PTR(p, 0x128), *be = A4_PTR(p, 0x130);
        int has1c = 0;
        for (uint8_t *x = b; x != be && !has1c; x += 0x48)
            for (uint8_t *k = A4_PTR(x, 0); k != A4_PTR(x, 8); k += 8) if (A4_U32(k, 0) == 0x1c) { has1c = 1; break; }
        if (has1c)
            for (uint8_t *x = b; x != be && flag; x += 0x48)
                for (uint8_t *k = A4_PTR(x, 0); k != A4_PTR(x, 8); k += 8) if (A4_U32(k, 0) == 0x1d) { flag = 0; break; }
    }
    p[0x229] = flag;
    { uint8_t *m = A4_PTR(self, 0x58) + 0x58; A4_VFN(m, 0x20, void (*)(void *, void *))(m, out); }
    arc4_drop(ib);
}
// (the hook: x8, the result slot, passed on as the fifth argument)
__attribute__((naked)) void arc4_ms_res_create(void) { __asm__ volatile("mov x4, x8\n\tb arc4ms_res_create_body"); }

// main+0x2a5ab10: a sphere's vertex buffer: attributes position (kind 1, format 0x22, +12), normal when flags bit 1 (2, 0x22, +12), uv when bit 2 (0x18, 0x16,
//   +8); +0x44 = (slices + 1) x (stacks + 1); a buffer object of stride x that many bytes at +0x38; its frame entry mapped and the vertices written with the
//   game's own sine / cosine polynomials (constants through the GOT entries main+0x4272cf0 / +0xd20 / +0xd30 / +0xd38 / +0xd40 (5) / +0xd28 (5)), each
//   operation as the instructions do it (no fused multiply-add)
void arc4_ms_sphere_vb(uint8_t **self, uint8_t *mesh, const uint64_t *flags, int32_t slices, int32_t stacks) {
#pragma STDC FP_CONTRACT OFF
    arc4ms_attr(mesh, 1, 0x22, 0xc);
    if (*flags & 2) arc4ms_attr(mesh, 2, 0x22, 0xc);
    if (*flags & 4) arc4ms_attr(mesh, 0x18, 0x16, 8);
    uint32_t nv = (uint32_t)(stacks + 1) * (uint32_t)(slices + 1);
    uint32_t stride = A4_U32(mesh, 0x40);
    A4_U32(mesh, 0x44) = nv;
    uint8_t *o = arc4ms_buffer_new(*self, (uint64_t)(uint32_t)(stride * nv));
    arc4ms_mesh_set(mesh, o);
    uint8_t *w = arc4ms_ring_map(o);
    if (stacks < 0) return;
    const float sd = (float)stacks, s30 = (float)slices;
    #define MSK(g) (*(const float *)A4_PTR(A4_GV(g), 0))
    const float s1 = MSK(0x4272cf0), s2 = MSK(0x4272d20), s3 = MSK(0x4272d30), s4 = MSK(0x4272d38);
    const float *pc = (const float *)A4_PTR(A4_GV(0x4272d40), 0), *ps = (const float *)A4_PTR(A4_GV(0x4272d28), 0);
    #undef MSK
    const float s7 = pc[0], s16 = pc[1], s17 = pc[2], s18 = pc[3], s19 = pc[4];
    const float s20 = ps[0], s21 = ps[1], s22 = ps[2], s23 = ps[3], s24 = ps[4];
    const float s5 = -s4, s6 = -s1;
    for (int32_t i = 0; i != stacks + 1; i++) {
        float s31 = (float)i; s31 = s31 / sd;
        float s8 = s1 * s31;
        float s11 = s2 * s8;
        float s9 = s8 >= 0.0f ? 0.5f : -0.5f;
        s9 = s11 + s9;
        s9 = (float)(int32_t)s9; s9 = s3 * s9; s9 = s8 - s9;
        s11 = s6 - s9;
        float s12 = s1 - s9;
        int pl = !(s9 < s5), le = !(s9 > s4);
        s8 = pl ? 1.0f : -1.0f;
        float s10 = pl ? s9 : s11;
        s8 = le ? s8 : -1.0f;
        s10 = le ? s10 : s12;
        if (s9 > s4) s9 = s12;
        else if (s9 < s5) s9 = s11;
        if (slices < 0) continue;
        float t;
        s10 = s10 * s10;
        t = s7 * s10; t = s16 - t; t = s10 * t; t = t - s17; t = s10 * t; t = s18 + t; t = s10 * t; t = t - s19; s10 = s10 * t; s10 = s10 + 1.0f;
        s8 = s8 * s10;                                                         // (the cosine)
        s10 = s9 * s9;
        t = s20 * s10; t = s21 - t; t = s10 * t; t = t - s22; t = s10 * t; t = s23 + t; t = s10 * t; t = t - s24; s10 = s10 * t; s10 = s10 + 1.0f;
        s9 = s9 * s10;                                                         // (the sine)
        for (int32_t j = 0; j != slices + 1; j++) {
            float u = (float)j; u = u / s30;
            float a = -(s3 * u);
            a = slices == j ? 0.0f : a;
            float h = s2 * a;
            float r = a >= 0.0f ? 0.5f : -0.5f;
            r = h + r;
            r = (float)(int32_t)r; r = s3 * r; a = a - r;
            float s12b = s6 - a, s14 = s1 - a;
            int pl2 = !(a < s5), le2 = !(a > s4);
            float s13 = pl2 ? 1.0f : -1.0f;
            float s15 = pl2 ? a : s12b;
            s15 = le2 ? s15 : s14;
            s15 = s15 * s15;
            float c = s7 * s15; c = s16 - c; c = s15 * c; c = c - s17; c = s15 * c; c = s18 + c; c = s15 * c; c = c - s19; c = s15 * c; c = c + 1.0f;
            s13 = le2 ? s13 : -1.0f;
            s13 = s13 * c;                                                     // (the cosine)
            if (a > s4) a = s14;
            else if (a < s5) a = s12b;
            float q = a * a, m;
            m = s20 * q; m = s21 - m; m = q * m; m = m - s22; m = q * m; m = s23 + m; m = q * m; m = m - s24; m = q * m; m = m + 1.0f;
            float sn = a * m;                                                  // (the sine)
            float x = s9 * s13, z = s9 * sn;
            A4_F32(w, 0) = x; A4_F32(w, 4) = s8; A4_F32(w, 8) = z;
            if (*flags & 2) { A4_F32(w, 0xc) = x; A4_F32(w, 0x10) = s8; A4_F32(w, 0x14) = z; w += 0x18; }
            else w += 0xc;
            if (*flags & 4) { A4_F32(w, 0) = u; A4_F32(w, 4) = s31; w += 8; }
        }
    }
}

// main+0x2a5afe0 (returns the buffer object through x8, out): a sphere's index buffer (u16): a buffer object of ((stacks - 2) x 2 slices + 2 slices) x 6
//   bytes, referenced into out; its frame entry mapped (not valid or NULL: done); the top fan, the middle rows (two triangles a quad), the bottom fan
__attribute__((visibility("hidden"))) void arc4ms_sphere_ib_body(uint8_t **self, int32_t n, int32_t m, uint8_t **out) {
    uint32_t n2 = (uint32_t)n << 1;
    uint32_t sz = ((uint32_t)(m - 2) * n2 + n2) * 3 * 2;
    struct { uint64_t size, four; uint32_t zero; } d = {sz, 4, 0};
    uint8_t *hp = *self, scratch[8];
    uint8_t *o = GR_FN(0x1a34908, uint8_t *(*)(void *, void *, void *))(scratch, A4_PTR(hp, 8), &hp);
    *out = o;
    uint8_t *ob = NULL;
    if (o) { arc4_ref(o); ob = *out; }
    GR_FN(0x2abfe84, void (*)(void *, void *, int32_t, int32_t, void *))(ob, &d, 1, 0, NULL);
    uint8_t *e = arc4_ring(ob);
    if (!e[0] || !A4_PTR(e, 8)) return;
    void *b = A4_PTR(A4_PTR(e, 8), 0x20);
    if (!b) arc4ms_abort();
    uint16_t *p = NVNCALL(0x42f0470, nvnBufferMap, uint16_t *(*)(void *))(b);
    if (!p) return;
    uint32_t t = 0;   // (triangles written)
    if (n >= 1) {
        uint32_t w10 = 2;
        for (uint64_t k = 0; k != (uint64_t)(uint32_t)n; k++) {
            uint32_t a = (uint32_t)n + (uint32_t)k;
            p[(uint32_t)(w10 - 2)] = (uint16_t)k;
            p[(uint32_t)(w10 - 1)] = (uint16_t)(a + 1);
            p[w10] = (uint16_t)(a + 2);
            w10 += 3;
        }
        t = (uint32_t)n;
    }
    int32_t rows = m - 1;
    if (rows <= 1) {
        rows = 1;
        if (n < 1) return;
    } else {
        if (n < 1) return;
        uint32_t step = (uint32_t)n + 1, w10 = n2 + 2, w13 = (uint32_t)n + 1;
        for (int32_t r = 1; r != rows; r++) {
            int32_t x = (int32_t)(t * 3 + 5);
            uint32_t a = w13, c = w10;
            for (int32_t k = n; k != 0; k--) {
                uint32_t c1 = c + 1;
                p[(int64_t)(x - 5)] = (uint16_t)a;
                p[(int64_t)(x - 4)] = (uint16_t)c1;
                p[(int64_t)(x - 3)] = (uint16_t)(a + 1);
                p[(int64_t)(x - 2)] = (uint16_t)a;
                p[(int64_t)(x - 1)] = (uint16_t)c;
                p[(int64_t)x] = (uint16_t)c1;
                t += 2; x += 6;
                a = a + 1; c = c1;
            }
            w10 += step; w13 += step;
        }
    }
    uint32_t w9 = (uint32_t)rows * ((uint32_t)n + 1), w11 = w9 + (uint32_t)n;
    uint8_t *q = (uint8_t *)p + (int64_t)(int32_t)t * 6;
    for (uint32_t k = 0; k != (uint32_t)n; k++, q += 6) {
        A4_U16(q, 0) = (uint16_t)(w9 + k);
        A4_U16(q, 2) = (uint16_t)(w11 + k + 1);
        A4_U16(q, 4) = (uint16_t)(w9 + k + 1);
    }
}
__attribute__((naked)) void arc4_ms_sphere_ib(void) { __asm__ volatile("mov x3, x8\n\tb arc4ms_sphere_ib_body"); }

// main+0x2a5b250: a cube's vertex buffer: the same attributes as the sphere's; +0x44 = 24; a buffer object of stride x 24 bytes at +0x38; mapped (written
//   through NULL when the entry is not valid, as the game does); per face (main+0x3983e2c: 6 x 4 corner indices into the 8 corners (+-1)) the corners x 0.5,
//   the face normal when flags bit 1, uv (0,0) (0,1) (1,1) (1,0) when bit 2
void arc4_ms_cube_vb(uint8_t **self, uint8_t *mesh, const uint64_t *flags) {
#pragma STDC FP_CONTRACT OFF
    arc4ms_attr(mesh, 1, 0x22, 0xc);
    if (*flags & 2) arc4ms_attr(mesh, 2, 0x22, 0xc);
    if (*flags & 4) arc4ms_attr(mesh, 0x18, 0x16, 8);
    uint32_t stride = A4_U32(mesh, 0x40);
    A4_U32(mesh, 0x44) = 0x18;
    uint8_t *o = arc4ms_buffer_new(*self, (uint64_t)(uint32_t)(stride * 3 * 8));
    arc4ms_mesh_set(mesh, o);
    uint8_t *w = arc4ms_ring_map(o);
    // the stack tables as the instructions build them: corners (sp+0x48, 8 x 3 floats) and normals (sp+0, 6 x 3 floats)
    static const float pos[24] = { 1, 1, -1, 1, -1, -1, -1, -1, -1, -1, 1, -1, 1, 1, 1, 1, -1, 1, -1, -1, 1, -1, 1, 1 };
    static const float nrm[18] = { 0, 0, -1, -1, 0, 0, 0, 0, 1, 1, 0, 0, 0, -1, 0, 0, 1, 0 };
    static const uint64_t uv[4] = { 0, 0x3f80000000000000ull, 0x3f8000003f800000ull, 0x3f800000ull };
    const uint32_t *idx = (const uint32_t *)A4_GV(0x3983e2c);
    for (uint32_t f = 0; f != 6; f++) {
        for (uint32_t c = 0; c != 4; c++) {
            const float *v = pos + 3 * (uint64_t)idx[4 * f + c];
            A4_F32(w, 0) = v[0] * 0.5f; A4_F32(w, 4) = v[1] * 0.5f; A4_F32(w, 8) = v[2] * 0.5f;
            if (*flags & 2) { memcpy(w + 0xc, nrm + 3 * f, 12); w += 0x18; }
            else w += 0xc;
            if (*flags & 4) { memcpy(w, &uv[c], 8); w += 8; }
        }
    }
}

// main+0x2a5b660 (returns the buffer object through x8, out): the cube's index buffer: a 0x48-byte buffer object referenced into out, mapped (not valid or
//   NULL: done) and the 36 indices (two triangles a face) stored
__attribute__((visibility("hidden"))) void arc4ms_cube_ib_body(uint8_t **self, uint8_t **out) {
    struct { uint64_t size, four; uint32_t zero; } d = {0x48, 4, 0};
    uint8_t *hp = *self, scratch[8];
    uint8_t *o = GR_FN(0x1a34908, uint8_t *(*)(void *, void *, void *))(scratch, A4_PTR(hp, 8), &hp);
    *out = o;
    uint8_t *ob = NULL;
    if (o) { arc4_ref(o); ob = *out; }
    GR_FN(0x2abfe84, void (*)(void *, void *, int32_t, int32_t, void *))(ob, &d, 1, 0, NULL);
    uint8_t *e = arc4_ring(ob);
    if (!e[0] || !A4_PTR(e, 8)) return;
    void *b = A4_PTR(A4_PTR(e, 8), 0x20);
    if (!b) arc4ms_abort();
    uint8_t *p = NVNCALL(0x42f0470, nvnBufferMap, uint8_t *(*)(void *))(b);
    if (!p) return;
    static const uint16_t ix[36] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7, 8, 9, 10, 8, 10, 11, 12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23 };
    memcpy(p, ix, sizeof ix);
}
__attribute__((naked)) void arc4_ms_cube_ib(void) { __asm__ volatile("mov x1, x8\n\tb arc4ms_cube_ib_body"); }

// main+0x2a60d3c (nn::gfx-side, returns x0 / x1): main+0x2973734(this); unless its byte 4 is set and x1's low word 0, returned as is. Else, for the object
//   o = this+0x258 (allocator holder this+0x260): o+0xb8 = main+0x776bbc(o+0x58); the block = nn::util::BinaryFileHeader::GetFirstBlock(that) (PLT
//   main+0x32a2e30); main+0x77c958(block, o+0x78 -> +0x58 + 0x3010, 0, 0, 0); the 32-byte element vector o+0x80 (allocator +0x98, max +0xa0) resized to the
//   block's count (+0x1c): grown in place (main+0x2a61898 constructs), or reallocated (moves main+0x2a61974, the old destroyed and freed), or shrunk; then per
//   entry (block+0x20, 64 bytes; the object at the offset main+0x4185538[block+0x14]): main+0x77ccc4(obj+0x68, dev, obj) nonzero: return; size =
//   main+0x77c824(obj, dev) (0: next); the alignment nvnDeviceGetInteger(device, 0x19) (SDK pointer variable main+0x42a5d20); the holder's allocator +0x10
//   vt[0x28](size, alignment) moved into element i (the old object dropped)
static void arc4ms_elem_new(uint8_t *h, uint8_t *p) { GR_FN(0x2a61898, void (*)(void *, void *))(h, p); }
arc4ms_pair arc4_ms_gfx_bind(uint8_t *self) {
    arc4ms_pair ret = GR_FN(0x2973734, arc4ms_pair (*)(void *))(self);
    if (!(ret.x0 & 0xff00000000ull) || (uint32_t)ret.x1) goto done;
    uint8_t *o = A4_PTR(self, 0x258);
    uint8_t *ah = A4_PTR(self, 0x260);
    void *hdr = GR_FN(0x776bbc, void *(*)(void *))(A4_PTR(o, 0x58));
    A4_U64(o, 0xb8) = (uint64_t)(uintptr_t)hdr;
    uint8_t *blk = GR_FN(0x32a2e30, uint8_t *(*)(void *))(hdr);
    GR_FN(0x77c958, void (*)(void *, void *, void *, void *, void *))(blk, A4_PTR(A4_PTR(o, 0x78), 0x58) + 0x3010, NULL, NULL, NULL);
    {
        uint8_t *h = o + 0x98;
        uint8_t *beg = A4_PTR(o, 0x80), *end = A4_PTR(o, 0x88);
        uint64_t size = (uint64_t)((int64_t)(end - beg) >> 5);
        uint64_t n = (uint64_t)(int64_t)A4_I32(blk, 0x1c);
        if (size < n) {
            uint64_t k = n - size;
            uint8_t *cap = A4_PTR(o, 0x90);
            if (k <= (uint64_t)((int64_t)(cap - end) >> 5)) {
                uint8_t *pp = end;
                for (;;) {
                    arc4ms_elem_new(h, pp);
                    pp = A4_PTR(o, 0x88) + 0x20; A4_U64(o, 0x88) = (uint64_t)(uintptr_t)pp;
                    if (--k == 0) break;
                }
            } else {
                uint64_t mx = A4_U64(o, 0xa0); if (mx >= 0x7fffffffffffffffull) mx = 0x7fffffffffffffffull;
                if (mx < n) { GR_FN(0x32a31a0, void (*)(void))(); __builtin_unreachable(); }   // (std::__vector_base_common::__throw_length_error)
                int64_t cb = cap - beg;
                uint64_t ccnt = (uint64_t)(cb >> 5), dbl = (uint64_t)(cb >> 4);
                uint64_t want = dbl < n ? n : dbl;
                uint64_t nc = ccnt >= (mx >> 1) ? mx : want;
                uint8_t *nb = nc ? arc4_alloc(A4_PTR(h, 0), nc << 5, 8) : NULL;
                uint8_t *pos = nb + (size << 5), *ne = pos;
                for (;;) { arc4ms_elem_new(h, ne); ne += 0x20; if (--k == 0) break; }
                uint8_t *ncap = nb + (nc << 5);
                uint8_t *ob = A4_PTR(o, 0x80), *oe = A4_PTR(o, 0x88);
                if (oe != ob) {
                    for (uint8_t *s = oe; s != ob; ) { pos -= 0x20; s -= 0x20; GR_FN(0x2a61974, void (*)(void *, void *, void *))(h, pos, s); }
                    ob = A4_PTR(o, 0x80); oe = A4_PTR(o, 0x88);
                } else ob = oe;
                uint8_t *ocap = A4_PTR(o, 0x90);
                A4_U64(o, 0x90) = (uint64_t)(uintptr_t)ncap;
                A4_U64(o, 0x80) = (uint64_t)(uintptr_t)pos; A4_U64(o, 0x88) = (uint64_t)(uintptr_t)ne;
                for (uint8_t *s = oe; s != ob; ) { s -= 0x20; arc4_elem_destroy(s); }
                if (ob) arc4_free(A4_PTR(h, 0), ob, (uint64_t)(ocap - ob), 8);
            }
        } else if (size != n) {
            uint8_t *ne = beg + (n << 5);
            for (uint8_t *s = end; s != ne; ) { s -= 0x20; arc4_elem_destroy(s); }
            A4_U64(o, 0x88) = (uint64_t)(uintptr_t)ne;
        }
    }
    if (A4_I32(blk, 0x1c) < 1) goto done;
    for (int64_t i = 0; ; ) {
        uint64_t off = A4_U64(A4_GV(0x4185538), 8 * (uint64_t)blk[0x14]);
        uint8_t *obj = A4_PTR(A4_PTR(blk, 0x20) + ((uint64_t)i << 6), off);
        if (GR_FN(0x77ccc4, int32_t (*)(void *, void *, void *))(A4_PTR(obj, 0x68), A4_PTR(A4_PTR(o, 0x78), 0x58) + 0x3010, obj)) goto done;
        uint64_t sz = GR_FN(0x77c824, uint64_t (*)(void *, void *))(obj, A4_PTR(A4_PTR(o, 0x78), 0x58) + 0x3010);
        if (sz) {
            int32_t align;
            NVNCALL(0x42a5d20, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(A4_PTR(A4_PTR(A4_PTR(o, 0x78), 0x58), 0x3010), 0x19, &align);   // (a query)
            uint8_t *al = A4_PTR(ah, 0x10);
            arc4ms_r32 rv = A4_VFN(al, 0x28, arc4ms_r32 (*)(void *, uint64_t, int64_t))(al, sz, (int64_t)align);
            uint8_t R[32] __attribute__((aligned(16))); memcpy(R, &rv, 32);
            uint8_t *vb = A4_PTR(o, 0x80), *e = vb + ((uint64_t)i << 5);
            A4_U64(e, 0) = A4_U64(R, 0);
            uint8_t *old = A4_PTR(e, 8); A4_U64(e, 8) = 0;
            arc4_drop(old);
            uint64_t ro = A4_U64(R, 8); A4_U64(R, 8) = 0; A4_U64(e, 8) = ro;
            A4_U64(e, 0x10) = A4_U64(R, 0x10); A4_U64(e, 0x18) = A4_U64(R, 0x18);
            // the moved-from local's destructor (its object word is 0 here)
            uint8_t *lo = A4_PTR(R, 8); A4_U64(R, 0) = 0; A4_U64(R, 8) = 0;
            if (!lo) { A4_U64(R, 0x10) = ~0ull; A4_U64(R, 0x18) = 0; }
            else {
                arc4_drop(lo);
                lo = A4_PTR(R, 8); A4_U64(R, 0x10) = ~0ull; A4_U64(R, 0x18) = 0;
                if (lo) arc4_elem_destroy(R);
            }
        }
        i++;
        if (i >= (int64_t)A4_I32(blk, 0x1c)) break;
    }
done:
    ret.x1 &= 0xffffffffull;
    return ret;
}

// main+0x2aa457c: a GPU timestamp pair read back: the ring object this+0x10's entry for (frame index - 2) (main+0x2ac0470); not valid: done; its NVNbuffer
//   (+0x20) NULL: abort; mapped (NULL: done): +0x18 = counter 0's first word, +0x20 = its nanoseconds, +0x28 = counter 1's (at +0x10) first word, +0x30 = its
//   nanoseconds (nvnDeviceGetTimestampInNanoseconds, the device this+0 -> +0x10)
void arc4_ms_ts_read(uint8_t *self) {
    uint8_t *obj = A4_PTR(self, 0x10);
    uint8_t *dev = A4_PTR(self, 0);
    uint64_t fc = A4_U64(A4_PTR(obj, 0x98), 0x138); uint32_t rn = A4_U32(obj, 0xa0);
    uint64_t i = rn <= 2 ? (fc & (uint32_t)(rn - 1)) : fc - fc / rn * rn;
    uint8_t *e = GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)((uint32_t)i - 2), obj + 0x58);
    if (!e[0] || !A4_PTR(e, 8)) return;
    void *b = A4_PTR(A4_PTR(e, 8), 0x20);
    if (!b) arc4ms_abort();
    uint8_t *m = NVNCALL(0x42f0470, nvnBufferMap, uint8_t *(*)(void *))(b);
    if (!m) return;
    typedef uint64_t (*ts_t)(void *, const void *);
    A4_U64(self, 0x18) = A4_U64(m, 0);
    A4_U64(self, 0x20) = NVNCALL(0x42f00e8, nvnDeviceGetTimestampInNanoseconds, ts_t)(dev + 0x10, m);
    A4_U64(self, 0x28) = A4_U64(m, 0x10);
    A4_U64(self, 0x30) = NVNCALL(0x42f00e8, nvnDeviceGetTimestampInNanoseconds, ts_t)(dev + 0x10, m + 0x10);
}

// main+0x2a9e648: an event object's deleter (d = {allocator, size, align}): a deferral scope (main+0x2acbe58(local, 0)); nvnEventFinalize when +0x60; the
//   32-byte element at +0x40 destroyed; the object freed through d; the scope's end (count - 1; at 0 main+0x2acc320() and tp+0x38d484 = 0)
void arc4_ms_event_delete(const uint8_t *d, uint8_t *ev) {
    uint64_t scope[3] = {0};
    GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL);
    if (ev[0x60]) NVNCALL(0x42f1010, nvnEventFinalize, void (*)(void *))(ev);
    arc4_elem_destroy(ev + 0x40);
    arc4_free(A4_PTR(d, 0), ev, A4_U64(d, 8), A4_U64(d, 0x10));
    uint8_t *tp = arc4_tls_block();
    int32_t c = A4_I32(tp, 0x38d480) - 1; A4_I32(tp, 0x38d480) = c;
    if (c == 0) {
        GR_FN(0x2acc320, void (*)(void))();
        tp = arc4_tls_block(); A4_U32(tp, 0x38d484) = 0;
    }
}

// the descriptor pool set-up shared by main+0x2a956ec (texture) and main+0x2a99f30 (sampler): +0x108 = nvnDeviceGetInteger(reserved descriptors); the
//   descriptor size likewise; the allocator (ctx+8 -> +0) vt[0x28](size x count, descriptor size) returns {?, pool object, offset, ?}: +0x90 = word 0, +0x98
//   cleared and the old object dropped, +0x98.. = the rest (moved in); nvn<Texture|Sampler>PoolInitialize(+0xb0, the pool object's vt[0x68]() (or NULL),
//   +0xa0, count); then main+0x776ecc / +0x776f2c(+0x110, +0xb0)
static void arc4ms_pool_init(uint8_t *self, uint8_t *ctx, int32_t count, int32_t qres, int32_t qsize, int tex) {
    typedef void (*gi_t)(void *, int32_t, int32_t *);
    int32_t v = 0, dsz = 0;
    NVNCALL(0x42f0068, nvnDeviceGetInteger, gi_t)(A4_PTR(ctx, 0x10), qres, &v);   // (a query)
    A4_I32(self, 0x108) = v;
    NVNCALL(0x42f0068, nvnDeviceGetInteger, gi_t)(A4_PTR(ctx, 0x10), qsize, &dsz);   // (a query)
    uint8_t *al = A4_PTR(A4_PTR(ctx, 8), 0);
    arc4ms_r32 r = A4_VFN(al, 0x28, arc4ms_r32 (*)(void *, uint64_t, int64_t))(al, (uint64_t)(uint32_t)(dsz * count), (int64_t)dsz);
    uint8_t *old = A4_PTR(self, 0x98);
    A4_U64(self, 0x90) = r.w[0]; A4_U64(self, 0x98) = 0;
    arc4_drop(old);
    A4_U64(self, 0x98) = r.w[1]; A4_U64(self, 0xa0) = r.w[2]; A4_U64(self, 0xa8) = r.w[3];
    uint8_t *po = A4_PTR(self, 0x98);
    void *mp = po ? A4_VFN(po, 0x68, void *(*)(void *))(po) : NULL;
    typedef uint8_t (*init_t)(void *, void *, int64_t, int32_t);
    if (tex) {
        NVNCALL(0x42f03a0, nvnTexturePoolInitialize, init_t)(self + 0xb0, mp, (int64_t)A4_U64(self, 0xa0), count);
        GR_FN(0x776ecc, void (*)(void *, void *))(self + 0x110, self + 0xb0);
    } else {
        NVNCALL(0x42f03e0, nvnSamplerPoolInitialize, init_t)(self + 0xb0, mp, (int64_t)A4_U64(self, 0xa0), count);
        GR_FN(0x776f2c, void (*)(void *, void *))(self + 0x110, self + 0xb0);
    }
}
// main+0x2a956ec: the texture descriptor pool (queries 0x11 reserved texture descriptors, 0xf texture descriptor size)
void arc4_ms_texpool_init(uint8_t *self, uint8_t *ctx, int32_t count) { arc4ms_pool_init(self, ctx, count, 0x11, 0xf, 1); }
// main+0x2a99f30: the sampler descriptor pool (queries 0x12 reserved sampler descriptors, 0x10 sampler descriptor size)
void arc4_ms_smppool_init(uint8_t *self, uint8_t *ctx, int32_t count) { arc4ms_pool_init(self, ctx, count, 0x12, 0x10, 0); }

// ======== group st ========

// ======== group st ========

// ---- group st: Game Freak's NVN state-object caches (main+0x2a808c4 .. +0x2a884c0) ----
// Nine look-up-or-build functions, one per NVN state type, all the same shape (read from the instructions):
//   f(cache o, allocator **pa, const desc *d[, u32 count]) -> {1, index}
// The cache: a vector of 0x20-byte entries {state object +0, its deleter {allocator +8, size +0x10, align +0x18}} (begin +0, end +8, cap +0x10, the vector's
//   allocator +0x18, max size +0x20); light event +0x44; a 128-bit lock {owner thread +0x50, reader count +0x58}.
// 1. Reader lock (no owner, or the owner is this thread: count + 1); each entry's object compared with d through the NVN getters; reader unlock (count - 1, then the
//    event signalled). A match returns {1, its index}.
// 2. Else a new object allocated from *pa, its NVN defaults set inside an allocator scope (*pa pushed on the thread's scope stack), its "initialized" flag byte set,
//    then the NVN setters from d; a temporary entry {obj, *pa, size, align}.
// 3. Writer lock (CAS {0, 0} -> {thread, 0}); the entry moved to the end of the vector (grown as libc++ does, each move through the function's own helper);
//    index = size - 1; writer unlock ({0, count kept}, signalled); the (moved-from) temporary released. Returns {1, index}.
// The two vertex caches (attrib / stream) hold an object of 0x40 bytes: a vector of NVN states (begin +0, end +8, cap +0x10, allocator +0x18, max size +0x20,
//   +0x28 = 0, u32 +0x30 = 0, flag +0x39), one per desc element (16 bytes each), with `count` elements.
// Every NVN call is NVNCALL on GF's table (main+0x42f0030 + 8 x index).

typedef struct { uint64_t x0, x1; } arc4st_pair;

// the reader lock, as inlined: an atomic read of the pair (ldxp / stxp); while the owner is set and not this thread, nn::os::WaitLightEvent(o+0x44) and reread;
//   then CAS {owner, count} -> {owner, count + 1} (ldaxp / stlxp; a changed pair is rechecked)
static void arc4st_rlock(uint8_t *o) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    unsigned __int128 *w = (unsigned __int128 *)(o + 0x50);
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    for (;;) {
        uint64_t own = (uint64_t)old;
        if (own && own != me) {
            GR_FN(0x32a4540, void (*)(void *))(o + 0x44);
            old = __atomic_load_n(w, __ATOMIC_RELAXED);
            continue;
        }
        unsigned __int128 nv = (unsigned __int128)own | ((unsigned __int128)((uint64_t)(old >> 64) + 1) << 64);
        if (__atomic_compare_exchange_n(w, &old, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    }
}
// the reader unlock: an atomic read, then CAS {owner, count} -> {owner, count - 1} (retried with the new pair); then nn::os::SignalLightEvent(o+0x44)
static void arc4st_runlock(uint8_t *o) {
    unsigned __int128 *w = (unsigned __int128 *)(o + 0x50);
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    for (;;) {
        unsigned __int128 nv = (unsigned __int128)(uint64_t)old | ((unsigned __int128)((uint64_t)(old >> 64) - 1) << 64);
        if (__atomic_compare_exchange_n(w, &old, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) break;
    }
    GR_FN(0x32a4550, void (*)(void *))(o + 0x44);
}
// the writer unlock: an atomic read, then CAS {owner, count} -> {0, count}; then the event signalled
static void arc4st_wunlock(uint8_t *o) {
    unsigned __int128 *w = (unsigned __int128 *)(o + 0x50);
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(w, &old, (old >> 64) << 64, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    GR_FN(0x32a4550, void (*)(void *))(o + 0x44);
}

// a state object freed with its deleter dl = {allocator, size, align}, as inlined in the seven single-state functions: main+0x2acbe58(scope, 0) (the thread's
//   deferral scope opened); the free (arc4_free); the scope's end: the count tp+0x38d480 minus 1, at 0 main+0x2acc320() and the int tp+0x38d484 = 0
static void arc4st_delete(uint8_t *p, const uint64_t *dl) {
    uint64_t scope[4] = {0};   // (0x18 bytes on the game's stack)
    GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL);
    arc4_free((uint8_t *)(uintptr_t)dl[0], p, dl[1], dl[2]);
    uint8_t *tp = arc4_tls_block();
    int32_t c = A4_I32(tp, 0x38d480) - 1; A4_I32(tp, 0x38d480) = c;
    if (c == 0) {
        GR_FN(0x2acc320, void (*)(void))();
        tp = arc4_tls_block(); A4_U32(tp, 0x38d484) = 0;
    }
}
// an entry's object released: the vertex caches call their own deleter function del(deleter, obj); the others inline arc4st_delete
static void arc4st_release(uint32_t del, uint8_t *dl, uint8_t *p) {
    if (del) GR_FN(del, void (*)(void *, void *))(dl, p);
    else arc4st_delete(p, (const uint64_t *)dl);
}

// step 3 (under the writer lock): the temporary entry tmp moved to the vector's end; mv = the function's move helper (dst, src through the vector's allocator +0x18,
//   inside its allocator scope; the source's object cleared). Full: libc++ growth: n + 1 over min(max size +0x20, 2^63 - 1): main+0x32a31a0(o) (length error,
//   no return); new capacity max(2 x cap, n + 1), or that limit once cap >= limit / 2; storage from allocator->vt[0x10](cap x 0x20, 8) (NULL: allocator->vt[0xb8]());
//   the new entry built at index n, the old ones moved down from the end; the old entries destroyed from the end (object cleared, released when set); the old
//   storage freed (cap - begin bytes, align 8). Returns (size >> 5) - 1.
static uint64_t arc4st_insert(uint8_t *o, uint64_t *tmp, uint32_t mv, uint32_t del) {
    typedef void (*mvfn)(void *, void *, void *);
    uintptr_t end = (uintptr_t)A4_PTR(o, 8), cap = (uintptr_t)A4_PTR(o, 0x10);
    if (end < cap) {
        GR_FN(mv, mvfn)(o + 0x18, (void *)end, tmp);
        A4_U64(o, 8) = A4_U64(o, 8) + 0x20;
    } else {
        uintptr_t b = (uintptr_t)A4_PTR(o, 0);
        uint64_t n = (uint64_t)((int64_t)(end - b) >> 5), need = n + 1;
        uint64_t mx = A4_U64(o, 0x20);
        if (!(mx < 0x7fffffffffffffffull)) mx = 0x7fffffffffffffffull;
        if (mx < need) { GR_FN(0x32a31a0, void (*)(void *))(o); __builtin_unreachable(); }
        int64_t cb = (int64_t)(cap - b);
        uint64_t c = (uint64_t)(cb >> 5), c2 = (uint64_t)(cb >> 4);
        uint64_t nc = c2 < need ? need : c2;
        if (c >= mx >> 1) nc = mx;
        uintptr_t nb = 0;
        if (nc) {
            uint8_t *a = A4_PTR(o, 0x18);
            nb = (uintptr_t)A4_VFN(a, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a, nc << 5, 8);
            if (!nb) { a = A4_PTR(o, 0x18); A4_VFN(a, 0xb8, void (*)(void *))(a); }
        }
        uintptr_t ins = nb + (n << 5), ncap = nb + (nc << 5);
        GR_FN(mv, mvfn)(o + 0x18, (void *)ins, tmp);
        uintptr_t ob = (uintptr_t)A4_PTR(o, 0), oe = (uintptr_t)A4_PTR(o, 8), nbeg = ins;
        if (oe != ob) {
            uintptr_t s = oe;
            do { nbeg -= 0x20; s -= 0x20; GR_FN(mv, mvfn)(o + 0x18, (void *)nbeg, (void *)s); } while (s != ob);
            ob = (uintptr_t)A4_PTR(o, 0); oe = (uintptr_t)A4_PTR(o, 8);
        }
        uintptr_t ocap = (uintptr_t)A4_PTR(o, 0x10);
        A4_U64(o, 0) = nbeg; A4_U64(o, 8) = ins + 0x20; A4_U64(o, 0x10) = ncap;
        for (uintptr_t e = oe; e != ob;) {
            e -= 0x20;
            uint8_t *p = A4_PTR((uint8_t *)e, 0);
            A4_U64((uint8_t *)e, 0) = 0;
            if (p) arc4st_release(del, (uint8_t *)e + 8, p);
        }
        if (ob) arc4_free(A4_PTR(o, 0x18), (void *)ob, ocap - ob, 8);
    }
    return (uint64_t)(((int64_t)((uintptr_t)A4_PTR(o, 8) - (uintptr_t)A4_PTR(o, 0)) >> 5) - 1);
}

// steps 3 and the temporary's release, shared by all nine
static arc4st_pair arc4st_publish(uint8_t *o, uint64_t *tmp, uint32_t mv, uint32_t del) {
    arc4_lock128(o + 0x50, o + 0x44);   // the writer lock: CAS {0, 0} -> {thread, 0}, waiting on the event
    uint64_t idx = arc4st_insert(o, tmp, mv, del);
    arc4st_wunlock(o);
    uint8_t *p = (uint8_t *)(uintptr_t)tmp[0];
    tmp[0] = 0;
    if (p) arc4st_release(del, (uint8_t *)&tmp[1], p);
    return (arc4st_pair){1, idx};
}

// the seven single-state functions: match / init (SetDefaults) / set are the type's NVN parts; size, align of the object; flag: its "initialized" byte;
//   mv: the function's move helper. A failed allocation leaves the temporary all zero and the setters still run on NULL (as the game does).
typedef int (*arc4st_match_fn)(uint8_t *s, const uint8_t *d);
typedef void (*arc4st_init_fn)(uint8_t *s);
typedef void (*arc4st_set_fn)(uint8_t *s, const uint8_t *d);
static arc4st_pair arc4st_single(uint8_t *o, uint8_t **pa, const uint8_t *d, uint64_t size, uint64_t align, uint32_t flag, uint32_t mv,
                                 arc4st_match_fn match, arc4st_init_fn init, arc4st_set_fn set) {
    arc4st_rlock(o);
    int found = 0; uint32_t i = 0;
    for (uint8_t *e = A4_PTR(o, 0), *end = A4_PTR(o, 8); e != end; e += 0x20, i++)
        if (match(A4_PTR(e, 0), d)) { found = 1; break; }
    arc4st_runlock(o);
    if (found) return (arc4st_pair){1, i};

    uint8_t *alloc = *pa;
    uint8_t *s = A4_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, align);   // (no out-of-memory call here)
    uint64_t tmp[4] = {0, 0, 0, 0};
    if (s) {
        uint8_t *st = arc4_scope_push(alloc);
        init(s);
        s[flag] = 1;
        tmp[0] = (uint64_t)(uintptr_t)s; tmp[1] = (uint64_t)(uintptr_t)alloc; tmp[2] = size; tmp[3] = align;
        arc4_scope_pop(st);
    }
    set(s, d);
    return arc4st_publish(o, tmp, mv, 0);
}

// the two vertex caches: count states of 1 << sh bytes each (desc elements 16 bytes); ctor / mv / del: the function's helpers (a state zeroed in place, an entry
//   moved, an object freed with its deleter); max: the inner vector's max size. elem_match / defaults / elem_set: the NVN parts.
typedef int (*arc4st_ematch_fn)(uint8_t *s, const uint8_t *de);
static arc4st_pair arc4st_array(uint8_t *o, uint8_t **pa, const uint8_t *d, uint32_t count32, unsigned sh, uint64_t max, uint32_t ctor, uint32_t mv,
                                uint32_t del, arc4st_ematch_fn elem_match, arc4st_init_fn defaults, arc4st_set_fn elem_set) {
    const uint64_t count = count32, esz = 1ull << sh;
    arc4st_rlock(o);
    int found = 0; uint32_t i = 0;
    for (uint8_t *e = A4_PTR(o, 0), *end = A4_PTR(o, 8); e != end; e += 0x20, i++) {
        uint8_t *obj = A4_PTR(e, 0);
        if (count != (uint64_t)((int64_t)(A4_PTR(obj, 8) - A4_PTR(obj, 0)) >> sh)) continue;
        uint64_t k = 0;
        for (; k < count; k++)
            if (!elem_match(A4_PTR(obj, 0) + (k << sh), d + k * 0x10)) break;
        if (k == count) { found = 1; break; }
    }
    arc4st_runlock(o);
    if (found) return (arc4st_pair){1, i};

    uint8_t *alloc = *pa;
    uint8_t *obj = A4_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, 0x40, 8);
    if (!obj) __builtin_trap();   // (the game zeroes its temporary, then reads NULL + 0x80: a fault)
    uint8_t *st = arc4_scope_push(alloc);
    A4_U64(obj, 0) = 0; A4_U64(obj, 8) = 0; A4_U64(obj, 0x10) = 0;
    // the inner vector's allocator: the scope stack's top entry when the stack exists and is not empty and that entry is set; else the thread's default (TLS
    //   tp+0x20; when 0 it becomes the pointer held at main+0x42f1798)
    uint8_t *st2 = arc4_scope_stack();
    uint8_t *tp = arc4_guest_tp();
    uint8_t *va = NULL;
    if (st2 && A4_U64(st2, 0x80)) va = A4_PTR(st2, 8 * (A4_U64(st2, 0x80) - 1));
    if (!va) {
        va = A4_PTR(tp, 0x20);
        if (!va) { va = A4_PTR(A4_GV(0x42f1798), 0); A4_PTR(tp, 0x20) = va; }
    }
    A4_PTR(obj, 0x18) = va;
    uintptr_t b = (uintptr_t)A4_PTR(obj, 0), e = (uintptr_t)A4_PTR(obj, 8);
    A4_U32(obj, 0x30) = 0; A4_U64(obj, 0x20) = max; A4_U64(obj, 0x28) = 0;
    uint64_t sz = (uint64_t)((int64_t)(e - b) >> sh);
    if (sz >= count) {
        if (sz > count) A4_U64(obj, 8) = b + (count << sh);
    } else {
        uint64_t need = count - sz;
        uintptr_t cap = (uintptr_t)A4_PTR(obj, 0x10);
        typedef void (*ctorfn)(void *, void *);
        if (need <= (uint64_t)((int64_t)(cap - e) >> sh)) {
            uintptr_t p = e;
            for (uint64_t k = 0; k < need; k++) {
                GR_FN(ctor, ctorfn)(obj + 0x18, (void *)p);
                p = (uintptr_t)A4_PTR(obj, 8) + esz; A4_U64(obj, 8) = p;
            }
        } else {
            // libc++ growth: max size once cap > max / 2 - 1, else max(2 x cap, count); 0 (no storage) when that is 0
            int64_t cb = (int64_t)(cap - b);
            uint64_t nc; int doalloc = 1;
            if ((uint64_t)(cb >> sh) > (max >> 1) - 1) nc = max;
            else {
                uint64_t t = (uint64_t)(cb >> (sh - 1));
                if (t < count) nc = count;
                else { nc = t; if (!cb) { nc = 0; doalloc = 0; } }
            }
            uintptr_t nb = 0;
            if (doalloc) {
                nb = (uintptr_t)A4_VFN(va, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(va, nc << sh, esz);
                if (!nb) { uint8_t *a = A4_PTR(obj, 0x18); A4_VFN(a, 0xb8, void (*)(void *))(a); }
            }
            uintptr_t pos = nb + (sz << sh), p = pos;
            for (uint64_t k = 0; k < need; k++) { GR_FN(ctor, ctorfn)(obj + 0x18, (void *)p); p += esz; }
            uintptr_t ob = (uintptr_t)A4_PTR(obj, 0), oe = (uintptr_t)A4_PTR(obj, 8), np = pos;
            if (oe != ob) {
                // the old states copied down from the end, each inside the allocator's scope when the thread has a scope stack
                do {
                    uint8_t *a = A4_PTR(obj, 0x18);
                    uint8_t *s3 = arc4_scope_stack();
                    if (s3) {
                        uint64_t n = A4_U64(s3, 0x80);
                        if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
                        A4_U64(s3, 8 * n) = (uint64_t)(uintptr_t)a; A4_U64(s3, 0x80) = A4_U64(s3, 0x80) + 1;
                    }
                    if (sh == 2) *(uint32_t *)(np - 4) = *(const uint32_t *)(oe - 4);
                    else *(uint64_t *)(np - 8) = *(const uint64_t *)(oe - 8);
                    if (s3) A4_U64(s3, 0x80) = A4_U64(s3, 0x80) - 1;
                    oe -= esz; np -= esz;
                } while (ob != oe);
                ob = (uintptr_t)A4_PTR(obj, 0);
            }
            A4_U64(obj, 0) = np; A4_U64(obj, 8) = p;
            uintptr_t ocap = (uintptr_t)A4_PTR(obj, 0x10);
            A4_U64(obj, 0x10) = nb + (nc << sh);
            if (ob) arc4_free(A4_PTR(obj, 0x18), (void *)ob, ocap - ob, esz);
        }
    }
    for (uintptr_t p = (uintptr_t)A4_PTR(obj, 0), pe = (uintptr_t)A4_PTR(obj, 8); p != pe; p += esz) defaults((uint8_t *)p);
    A4_U8(obj, 0x39) = 1;
    uint64_t tmp[4] = {(uint64_t)(uintptr_t)obj, (uint64_t)(uintptr_t)alloc, 0x40, 8};
    arc4_scope_pop(st);
    uint8_t *sb = A4_PTR(obj, 0);
    uint64_t n = (uint64_t)((int64_t)(A4_PTR(obj, 8) - sb) >> sh);
    for (uint64_t k = 0; k < n; k++) elem_set(sb + (k << sh), d + k * 0x10);
    return arc4st_publish(o, tmp, mv, del);
}

// ---- vertex attribs (main+0x2a808c4): 4-byte NVNvertexAttribState; desc element {i64 relative offset +0, format +8, stream index +0xc} ----
static int arc4st_va_match(uint8_t *s, const uint8_t *de) {
    if (A4_I32(de, 0xc) != NVNCALL(0x42f0b00, nvnVertexAttribStateGetStreamIndex, int32_t (*)(const void *))(s)) return 0;
    int32_t fmt; int64_t off;
    NVNCALL(0x42f0af8, nvnVertexAttribStateGetFormat, void (*)(const void *, int32_t *, int64_t *))(s, &fmt, &off);
    return A4_I32(de, 8) == fmt && A4_U64(de, 0) == (uint64_t)off;
}
static void arc4st_va_defaults(uint8_t *s) { NVNCALL(0x42f0ae0, nvnVertexAttribStateSetDefaults, void (*)(void *))(s); }
static void arc4st_va_set(uint8_t *s, const uint8_t *de) {
    int32_t fmt = A4_I32(de, 8);
    if (!fmt) return;   // (format 0: the state left at its defaults)
    NVNCALL(0x42f0ae8, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t))(s, fmt, (int64_t)A4_U64(de, 0));
    NVNCALL(0x42f0af0, nvnVertexAttribStateSetStreamIndex, void (*)(void *, int32_t))(s, A4_I32(de, 0xc));
}
// main+0x2a808c4: the vertex attrib state cache (helpers: zero a state main+0x2a813e4, move an entry +0x2a814b0, free an object +0x2a81594)
arc4st_pair arc4_st_vertex_attribs(uint8_t *o, uint8_t **pa, const uint8_t *d, uint32_t count) {
    return arc4st_array(o, pa, d, count, 2, 0x3fffffffffffffffull, 0x2a813e4, 0x2a814b0, 0x2a81594, arc4st_va_match, arc4st_va_defaults, arc4st_va_set);
}

// ---- vertex streams (main+0x2a818f4): 8-byte NVNvertexStreamState; desc element {i64 stride +0, divisor +8} ----
static int arc4st_vs_match(uint8_t *s, const uint8_t *de) {
    if ((int64_t)A4_U64(de, 0) != NVNCALL(0x42f0b20, nvnVertexStreamStateGetStride, int64_t (*)(const void *))(s)) return 0;
    return A4_I32(de, 8) == NVNCALL(0x42f0b28, nvnVertexStreamStateGetDivisor, int32_t (*)(const void *))(s);
}
static void arc4st_vs_defaults(uint8_t *s) { NVNCALL(0x42f0b08, nvnVertexStreamStateSetDefaults, void (*)(void *))(s); }
static void arc4st_vs_set(uint8_t *s, const uint8_t *de) {
    NVNCALL(0x42f0b10, nvnVertexStreamStateSetStride, void (*)(void *, int64_t))(s, (int64_t)A4_U64(de, 0));
    NVNCALL(0x42f0b18, nvnVertexStreamStateSetDivisor, void (*)(void *, int32_t))(s, A4_I32(de, 8));
}
// main+0x2a818f4: the vertex stream state cache (helpers: zero a state main+0x2a823e0, move an entry +0x2a824ac, free an object +0x2a82590)
arc4st_pair arc4_st_vertex_streams(uint8_t *o, uint8_t **pa, const uint8_t *d, uint32_t count) {
    return arc4st_array(o, pa, d, count, 3, 0x1fffffffffffffffull, 0x2a823e0, 0x2a824ac, 0x2a82590, arc4st_vs_match, arc4st_vs_defaults, arc4st_vs_set);
}

// ---- polygon (main+0x2a828f0): object 8 bytes (align 4), flag +5; desc {front face +0, cull face +4, fill mode +8 (1 -> 0, 2 -> 1, else 2), offset enables +0xc} ----
static int32_t arc4st_pg_mode(int32_t m) { return m == 2 ? 1 : (m != 1) << 1; }
static int arc4st_pg_match(uint8_t *s, const uint8_t *d) {
    if (A4_I32(d, 4) != NVNCALL(0x42f0a58, nvnPolygonStateGetCullFace, int32_t (*)(const void *))(s)) return 0;
    if (A4_I32(d, 0) != NVNCALL(0x42f0a60, nvnPolygonStateGetFrontFace, int32_t (*)(const void *))(s)) return 0;
    if (arc4st_pg_mode(A4_I32(d, 8)) != NVNCALL(0x42f0a68, nvnPolygonStateGetPolygonMode, int32_t (*)(const void *))(s)) return 0;
    return A4_I32(d, 0xc) == NVNCALL(0x42f0a70, nvnPolygonStateGetPolygonOffsetEnables, int32_t (*)(const void *))(s);
}
static void arc4st_pg_init(uint8_t *s) { NVNCALL(0x42f0a30, nvnPolygonStateSetDefaults, void (*)(void *))(s); }
static void arc4st_pg_set(uint8_t *s, const uint8_t *d) {
    NVNCALL(0x42f0a38, nvnPolygonStateSetCullFace, void (*)(void *, int32_t))(s, A4_I32(d, 4));
    NVNCALL(0x42f0a40, nvnPolygonStateSetFrontFace, void (*)(void *, int32_t))(s, A4_I32(d, 0));
    NVNCALL(0x42f0a48, nvnPolygonStateSetPolygonMode, void (*)(void *, int32_t))(s, arc4st_pg_mode(A4_I32(d, 8)));
    NVNCALL(0x42f0a50, nvnPolygonStateSetPolygonOffsetEnables, void (*)(void *, int32_t))(s, A4_I32(d, 0xc));
}
// main+0x2a828f0: the polygon state cache (move helper main+0x2a833d4)
arc4st_pair arc4_st_polygon(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 8, 4, 5, 0x2a833d4, arc4st_pg_match, arc4st_pg_init, arc4st_pg_set);
}

// ---- multisample (main+0x2a834b8): object 0x20 bytes (align 8), flag +0x19; desc {bool multisample +0, alpha to coverage +1, its dither +2, samples +4,
//   raster samples +8, coverage modulation +0xc, bool coverage to color +0x10, its output +0x14, bool sample locations +0x18, its grid +0x19}; a desc with
//   sample locations (+0x18) never matches ----
static int arc4st_ms_match(uint8_t *s, const uint8_t *d) {
    typedef uint8_t (*gb)(const void *); typedef int32_t (*gi)(const void *);
    if (d[0x18]) return 0;
    if (d[0] != (NVNCALL(0x42f09a0, nvnMultisampleStateGetMultisampleEnable, gb)(s) != 0)) return 0;
    if (d[1] != (NVNCALL(0x42f09b0, nvnMultisampleStateGetAlphaToCoverageEnable, gb)(s) != 0)) return 0;
    if (d[2] != (NVNCALL(0x42f09b8, nvnMultisampleStateGetAlphaToCoverageDither, gb)(s) != 0)) return 0;
    if (A4_I32(d, 4) != NVNCALL(0x42f09a8, nvnMultisampleStateGetSamples, gi)(s)) return 0;
    if (A4_I32(d, 8) != NVNCALL(0x42f09c8, nvnMultisampleStateGetRasterSamples, gi)(s)) return 0;
    if (A4_I32(d, 0xc) != NVNCALL(0x42f09d8, nvnMultisampleStateGetCoverageModulationMode, gi)(s)) return 0;
    if (d[0x10] != (NVNCALL(0x42f09e8, nvnMultisampleStateGetCoverageToColorEnable, gb)(s) != 0)) return 0;
    return A4_I32(d, 0x14) == NVNCALL(0x42f09f8, nvnMultisampleStateGetCoverageToColorOutput, gi)(s);
}
static void arc4st_ms_init(uint8_t *s) { NVNCALL(0x42f0978, nvnMultisampleStateSetDefaults, void (*)(void *))(s); }
static void arc4st_ms_set(uint8_t *s, const uint8_t *d) {
    typedef void (*sb)(void *, uint8_t); typedef void (*si)(void *, int32_t);
    NVNCALL(0x42f0980, nvnMultisampleStateSetMultisampleEnable, sb)(s, d[0]);
    NVNCALL(0x42f0990, nvnMultisampleStateSetAlphaToCoverageEnable, sb)(s, d[1]);
    NVNCALL(0x42f0998, nvnMultisampleStateSetAlphaToCoverageDither, sb)(s, d[2]);
    NVNCALL(0x42f0988, nvnMultisampleStateSetSamples, si)(s, A4_I32(d, 4));
    NVNCALL(0x42f09c0, nvnMultisampleStateSetRasterSamples, si)(s, A4_I32(d, 8));
    NVNCALL(0x42f09d0, nvnMultisampleStateSetCoverageModulationMode, si)(s, A4_I32(d, 0xc));
    NVNCALL(0x42f09e0, nvnMultisampleStateSetCoverageToColorEnable, sb)(s, d[0x10]);
    NVNCALL(0x42f09f0, nvnMultisampleStateSetCoverageToColorOutput, si)(s, A4_I32(d, 0x14));
    NVNCALL(0x42f0a00, nvnMultisampleStateSetSampleLocationsEnable, sb)(s, d[0x18]);
    NVNCALL(0x42f0a18, nvnMultisampleStateSetSampleLocationsGridEnable, sb)(s, d[0x19]);
}
// main+0x2a834b8: the multisample state cache (move helper main+0x2a84088)
arc4st_pair arc4_st_multisample(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 0x20, 8, 0x19, 0x2a84088, arc4st_ms_match, arc4st_ms_init, arc4st_ms_set);
}

// ---- depth / stencil (main+0x2a8416c): object 0x10 bytes (align 8), flag +9; desc {bool depth test +0, bool depth write +1, depth func +4, bool stencil test +8,
//   front (face 1): func +0xc, ops fail / depth fail / depth pass +0x10 +0x14 +0x18; back (face 2): func +0x1c, ops +0x20 +0x24 +0x28} ----
static int arc4st_ds_match(uint8_t *s, const uint8_t *d) {
    typedef uint8_t (*gb)(const void *);
    typedef int32_t (*gf)(const void *, int32_t);
    typedef void (*gop)(const void *, int32_t, int32_t *, int32_t *, int32_t *);
    if (d[0] != (NVNCALL(0x42f0ab0, nvnDepthStencilStateGetDepthTestEnable, gb)(s) != 0)) return 0;
    if (d[1] != (NVNCALL(0x42f0ab8, nvnDepthStencilStateGetDepthWriteEnable, gb)(s) != 0)) return 0;
    if (A4_I32(d, 4) != NVNCALL(0x42f0ac0, nvnDepthStencilStateGetDepthFunc, int32_t (*)(const void *))(s)) return 0;
    if (d[8] != (NVNCALL(0x42f0ac8, nvnDepthStencilStateGetStencilTestEnable, gb)(s) != 0)) return 0;
    if (A4_I32(d, 0xc) != NVNCALL(0x42f0ad0, nvnDepthStencilStateGetStencilFunc, gf)(s, 1)) return 0;
    if (A4_I32(d, 0x1c) != NVNCALL(0x42f0ad0, nvnDepthStencilStateGetStencilFunc, gf)(s, 2)) return 0;
    int32_t f, df, dp;
    NVNCALL(0x42f0ad8, nvnDepthStencilStateGetStencilOp, gop)(s, 1, &f, &df, &dp);
    if (A4_I32(d, 0x10) != f || A4_I32(d, 0x14) != df || A4_I32(d, 0x18) != dp) return 0;
    NVNCALL(0x42f0ad8, nvnDepthStencilStateGetStencilOp, gop)(s, 2, &f, &df, &dp);
    return A4_I32(d, 0x20) == f && A4_I32(d, 0x24) == df && A4_I32(d, 0x28) == dp;
}
static void arc4st_ds_init(uint8_t *s) { NVNCALL(0x42f0a78, nvnDepthStencilStateSetDefaults, void (*)(void *))(s); }
static void arc4st_ds_set(uint8_t *s, const uint8_t *d) {
    typedef void (*sb)(void *, uint8_t);
    typedef void (*sf)(void *, int32_t, int32_t);
    typedef void (*sop)(void *, int32_t, int32_t, int32_t, int32_t);
    NVNCALL(0x42f0a80, nvnDepthStencilStateSetDepthTestEnable, sb)(s, d[0]);
    NVNCALL(0x42f0a88, nvnDepthStencilStateSetDepthWriteEnable, sb)(s, d[1]);
    NVNCALL(0x42f0a90, nvnDepthStencilStateSetDepthFunc, void (*)(void *, int32_t))(s, A4_I32(d, 4));
    NVNCALL(0x42f0a98, nvnDepthStencilStateSetStencilTestEnable, sb)(s, d[8]);
    NVNCALL(0x42f0aa0, nvnDepthStencilStateSetStencilFunc, sf)(s, 1, A4_I32(d, 0xc));
    NVNCALL(0x42f0aa8, nvnDepthStencilStateSetStencilOp, sop)(s, 1, A4_I32(d, 0x10), A4_I32(d, 0x14), A4_I32(d, 0x18));
    NVNCALL(0x42f0aa0, nvnDepthStencilStateSetStencilFunc, sf)(s, 2, A4_I32(d, 0x1c));
    NVNCALL(0x42f0aa8, nvnDepthStencilStateSetStencilOp, sop)(s, 2, A4_I32(d, 0x20), A4_I32(d, 0x24), A4_I32(d, 0x28));
}
// main+0x2a8416c: the depth / stencil state cache (move helper main+0x2a84d7c)
arc4st_pair arc4_st_depth_stencil(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 0x10, 8, 9, 0x2a84d7c, arc4st_ds_match, arc4st_ds_init, arc4st_ds_set);
}

// ---- color (main+0x2a84e60): object 8 bytes (align 4), flag +5; desc {bool blend enable per target 0..7 +0..+7, alpha test +8, logic op +0xc} ----
static int arc4st_cs_match(uint8_t *s, const uint8_t *d) {
    for (int32_t t = 0; t < 8; t++)
        if ((NVNCALL(0x42f0948, nvnColorStateGetBlendEnable, uint8_t (*)(const void *, int32_t))(s, t) != 0) != d[t]) return 0;
    if (A4_I32(d, 8) != NVNCALL(0x42f0958, nvnColorStateGetAlphaTest, int32_t (*)(const void *))(s)) return 0;
    return A4_I32(d, 0xc) == NVNCALL(0x42f0950, nvnColorStateGetLogicOp, int32_t (*)(const void *))(s);
}
static void arc4st_cs_init(uint8_t *s) { NVNCALL(0x42f0928, nvnColorStateSetDefaults, void (*)(void *))(s); }
static void arc4st_cs_set(uint8_t *s, const uint8_t *d) {
    for (int32_t t = 0; t < 8; t++) NVNCALL(0x42f0930, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, uint8_t))(s, t, d[t]);
    NVNCALL(0x42f0938, nvnColorStateSetLogicOp, void (*)(void *, int32_t))(s, A4_I32(d, 0xc));
    NVNCALL(0x42f0940, nvnColorStateSetAlphaTest, void (*)(void *, int32_t))(s, A4_I32(d, 8));
}
// main+0x2a84e60: the color state cache (move helper main+0x2a85aac)
arc4st_pair arc4_st_color(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 8, 4, 5, 0x2a85aac, arc4st_cs_match, arc4st_cs_init, arc4st_cs_set);
}

// ---- channel masks (main+0x2a85b90): object 8 bytes (align 4), flag +5; desc: per target 0..7 four bools r g b a at +4 x target ----
static int arc4st_cm_match(uint8_t *s, const uint8_t *d) {
    for (int32_t t = 0; t < 8; t++) {
        uint8_t r, g, b, a;
        NVNCALL(0x42f0970, nvnChannelMaskStateGetChannelMask, void (*)(const void *, int32_t, uint8_t *, uint8_t *, uint8_t *, uint8_t *))(s, t, &r, &g, &b, &a);
        const uint8_t *m = d + 4 * t;
        if (m[0] != (r != 0) || m[1] != (g != 0) || m[2] != (b != 0) || m[3] != (a != 0)) return 0;
    }
    return 1;
}
static void arc4st_cm_init(uint8_t *s) { NVNCALL(0x42f0960, nvnChannelMaskStateSetDefaults, void (*)(void *))(s); }
static void arc4st_cm_set(uint8_t *s, const uint8_t *d) {
    for (int32_t t = 0; t < 8; t++) {
        const uint8_t *m = d + 4 * t;
        NVNCALL(0x42f0968, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, uint8_t, uint8_t, uint8_t, uint8_t))(s, t, m[0], m[1], m[2], m[3]);
    }
}
// main+0x2a85b90: the channel mask state cache (move helper main+0x2a86b58)
arc4st_pair arc4_st_channel_mask(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 8, 4, 5, 0x2a86b58, arc4st_cm_match, arc4st_cm_init, arc4st_cm_set);
}

// ---- blend (main+0x2a86c3c): object 0x10 bytes (align 8), flag +9; desc {target +0, src func +4, color equation +8, dst func +0xc, src alpha func +0x10,
//   alpha equation +0x14, dst alpha func +0x18} ----
static int arc4st_bl_match(uint8_t *s, const uint8_t *d) {
    if (NVNCALL(0x42f08f0, nvnBlendStateGetBlendTarget, int32_t (*)(const void *))(s) != A4_I32(d, 0)) return 0;
    int32_t sf, df, sa, da;
    NVNCALL(0x42f08f8, nvnBlendStateGetBlendFunc, void (*)(const void *, int32_t *, int32_t *, int32_t *, int32_t *))(s, &sf, &df, &sa, &da);
    if (A4_I32(d, 4) != sf || A4_I32(d, 0xc) != df || A4_I32(d, 0x10) != sa || A4_I32(d, 0x18) != da) return 0;
    int32_t ce, ae;
    NVNCALL(0x42f0900, nvnBlendStateGetBlendEquation, void (*)(const void *, int32_t *, int32_t *))(s, &ce, &ae);
    return A4_I32(d, 8) == ce && A4_I32(d, 0x14) == ae;
}
static void arc4st_bl_init(uint8_t *s) { NVNCALL(0x42f08b0, nvnBlendStateSetDefaults, void (*)(void *))(s); }
static void arc4st_bl_set(uint8_t *s, const uint8_t *d) {
    NVNCALL(0x42f08b8, nvnBlendStateSetBlendTarget, void (*)(void *, int32_t))(s, A4_I32(d, 0));
    NVNCALL(0x42f08c0, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(s, A4_I32(d, 4), A4_I32(d, 0xc), A4_I32(d, 0x10), A4_I32(d, 0x18));
    NVNCALL(0x42f08c8, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(s, A4_I32(d, 8), A4_I32(d, 0x14));
}
// main+0x2a86c3c: the blend state cache (move helper main+0x2a87734)
arc4st_pair arc4_st_blend(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 0x10, 8, 9, 0x2a87734, arc4st_bl_match, arc4st_bl_init, arc4st_bl_set);
}

// ---- texture views (main+0x2a87818): object 0x30 bytes (align 8), flag +0x29; desc {base level +0, levels +4, min layer +8, layers +0xc, format +0x10,
//   swizzle r g b a +0x14..+0x20, depth/stencil mode +0x24, dimension +0x28, its flag +0x2c} ----
// the dimension to an NVN texture target (the game's byte tables main+0x3983eab / +0x3983eb4: 0 -> 0, 1 -> 3, 2 -> 5 / 1 (flag set / clear), 3 -> 6 / 4, 4 -> 2,
//   5 -> 8, 6 -> 9, 7 -> 7, 8 -> 10, above 8 -> 1)
static int32_t arc4st_tv_target(uint32_t t, int32_t f) {
    switch (t) {
    case 0: return 0;
    case 1: return 3;
    case 2: return f ? 5 : 1;
    case 3: return f ? 6 : 4;
    case 4: return 2;
    case 5: return 8;
    case 6: return 9;
    case 7: return 7;
    case 8: return 10;
    default: return 1;
    }
}
static int arc4st_tv_match(uint8_t *s, const uint8_t *d) {
    typedef uint8_t (*g2)(const void *, int32_t *, int32_t *);
    typedef void (*g1)(const void *, int32_t *);
    int32_t a, b;
    NVNCALL(0x42f0640, nvnTextureViewGetLevels, g2)(s, &a, &b);
    if (A4_I32(d, 0) != a || A4_I32(d, 4) != b) return 0;
    NVNCALL(0x42f0648, nvnTextureViewGetLayers, g2)(s, &a, &b);
    if (A4_I32(d, 8) != a || A4_I32(d, 0xc) != b) return 0;
    int32_t v;
    NVNCALL(0x42f0650, nvnTextureViewGetFormat, g1)(s, &v);
    if (A4_I32(d, 0x10) != v) return 0;
    NVNCALL(0x42f0660, nvnTextureViewGetDepthStencilMode, g1)(s, &v);
    if (A4_I32(d, 0x24) != v) return 0;
    NVNCALL(0x42f0668, nvnTextureViewGetTarget, g1)(s, &v);
    if (arc4st_tv_target(A4_U32(d, 0x28), A4_I32(d, 0x2c)) != v) return 0;
    int32_t r, g, bl, al;
    NVNCALL(0x42f0658, nvnTextureViewGetSwizzle, void (*)(const void *, int32_t *, int32_t *, int32_t *, int32_t *))(s, &r, &g, &bl, &al);
    // (the game compares alpha with +0x1c, the blue entry, not +0x20)
    return A4_I32(d, 0x14) == r && A4_I32(d, 0x18) == g && A4_I32(d, 0x1c) == bl && A4_I32(d, 0x1c) == al;
}
static void arc4st_tv_init(uint8_t *s) { NVNCALL(0x42f0608, nvnTextureViewSetDefaults, void (*)(void *))(s); }
static void arc4st_tv_set(uint8_t *s, const uint8_t *d) {
    typedef void (*s2)(void *, int32_t, int32_t);
    typedef void (*s1)(void *, int32_t);
    NVNCALL(0x42f0610, nvnTextureViewSetLevels, s2)(s, A4_I32(d, 0), A4_I32(d, 4));
    NVNCALL(0x42f0618, nvnTextureViewSetLayers, s2)(s, A4_I32(d, 8), A4_I32(d, 0xc));
    NVNCALL(0x42f0620, nvnTextureViewSetFormat, s1)(s, A4_I32(d, 0x10));
    NVNCALL(0x42f0630, nvnTextureViewSetDepthStencilMode, s1)(s, A4_I32(d, 0x24));
    NVNCALL(0x42f0638, nvnTextureViewSetTarget, s1)(s, arc4st_tv_target(A4_U32(d, 0x28), A4_I32(d, 0x2c)));
    NVNCALL(0x42f0628, nvnTextureViewSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(s, A4_I32(d, 0x14), A4_I32(d, 0x18), A4_I32(d, 0x1c), A4_I32(d, 0x20));
}
// main+0x2a87818: the texture view cache (move helper main+0x2a884c0)
arc4st_pair arc4_st_texture_view(uint8_t *o, uint8_t **pa, const uint8_t *d) {
    return arc4st_single(o, pa, d, 0x30, 8, 0x29, 0x2a884c0, arc4st_tv_match, arc4st_tv_init, arc4st_tv_set);
}

// ======== group rs1 ========

// ======== group rs1 ========
// ---------- group rs1: Game Freak's NVN resource objects (program delete, memory pool object create / destroy, texture register, texture/buffer destroy) ----------

// a deferral scope opened by main+0x2acbe58(scope, 0) (it saves the thread's count tp+0x38d480 and pair tp+0x38d478 into the 0x18-byte scope, count + 1)
static void arc4rs1_defer_begin(uint64_t *scope) { GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL); }
// its end, as inlined: the count (tp+0x38d480) minus 1; at 0: main+0x2acc320() (the deferred frees) and the int tp+0x38d484 = 0
static void arc4rs1_defer_end(void) {
    uint8_t *tp = arc4_tls_block();
    int32_t n = A4_I32(tp, 0x38d480) - 1; A4_I32(tp, 0x38d480) = n;
    if (n != 0) return;
    GR_FN(0x2acc320, void (*)(void))();
    tp = arc4_tls_block(); A4_U32(tp, 0x38d484) = 0;
}
// the 128-bit unlock (ldxp/stxp reads the pair, then an ldaxp / stlxp CAS loop stores {0, high half}), then nn::os::SignalLightEvent (main+0x32a4550)
static void arc4rs1_unlock128(uint8_t *word, uint8_t *ev) {
    unsigned __int128 *w = (unsigned __int128 *)word;
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(w, &old, old & ((unsigned __int128)~0ull << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    GR_FN(0x32a4550, void (*)(void *))(ev);
}

// ---------- main+0x2a8b43c delete a program object o with the deleter d = {allocator, size, align} (read from the instructions): inside a deferral scope,
//   nvnProgramFinalize(*(o+0)) when the byte o+0x18 is set; o+8 (an object) ->vt[0x20]() when set; o freed with d; the scope left
void arc4_program_delete(const uint8_t *d, uint8_t *o) {
    uint64_t scope[4] = {0};
    arc4rs1_defer_begin(scope);
    if (A4_U8(o, 0x18)) NVNCALL(0x42f02e8, nvnProgramFinalize, void (*)(void *))(A4_PTR(o, 0));
    uint8_t *sub = A4_PTR(o, 8);
    if (sub) A4_VFN(sub, 0x20, void (*)(void *))(sub);
    uint8_t *al = A4_PTR(d, 0); uint64_t sz = A4_U64(d, 8), algn = A4_U64(d, 0x10);
    arc4_free(al, o, sz, algn);
    arc4rs1_defer_end();
}

// ---------- main+0x2a8cf9c create a memory pool object (0x280 bytes, align 8): args (alloc, &storage allocator, &size, &{NVNdevice *, u32 flags}).
//   Inside an allocator scope push of alloc: o = alloc->vt[0x10](0x280, 8) (vt[0xb8] when NULL); base fields and vtables (GOT main+0x42796d0 +0x10, then
//   main+0x4185f40 / +0x4185fd0 / +0x4186000 for the bases at +0/+0x48/+0x58, final main+0x4185e58 / +0x4185ee8 / +0x4185f18); +8 = the scope stack's top
//   allocator (later overwritten); nn::os::InitializeLightEvent(+0x6c, false, 1); two {allocator, 0x038e38e38e38e38e max} containers moved in from a stack
//   temporary that main+0x2a92754 then destroys; two empty trees (+0x100, +0x130 headers) and a list (+0x118); the pool storage: storage allocator ->vt[0x10]
//   (size & ~0xfff, 0x1000) at +0x160 (allocator/size/align at +0x168/+0x170/+0x178; an old one, none here, freed), a MemoryPoolBuilder on the stack
//   (SetDefaults, SetDevice, SetFlags, SetStorage) and nvnMemoryPoolInitialize(o+0x180); main+0x2a91894(o+0x68, size, 0); +8 = alloc, +0x10 = o,
//   +0x18 = 0x280, +0x20 = 8; the scope popped. Returns o.
uint8_t *arc4_pool_create(uint8_t *alloc, uint8_t *const *pal, const uint64_t *psize, const uint8_t *dinfo) {
    uint8_t *s = arc4_scope_push(alloc);
    uint8_t *o = arc4_alloc(alloc, 0x280, 8);
    uint8_t *sal = *pal;                       // the storage allocator
    uint64_t size = *psize;
    A4_U64(o, 0x38) = 0; A4_U32(o, 0x40) = 0;
    A4_U64(o, 0x10) = 0; A4_U64(o, 0x18) = 0; A4_U64(o, 0x20) = 0; A4_U64(o, 0x28) = 0;
    A4_PTR(o, 0) = A4_PTR(A4_GV(0x42796d0), 0) + 0x10;   // a vtable through its GOT entry
    A4_U32(o, 0x30) = 0;
    // the scope stack's top allocator (0 when the stack is NULL or empty)
    uint8_t *s2 = arc4_scope_stack(); uint64_t top = 0;
    if (s2) { uint64_t n = A4_U64(s2, 0x80); if (n) top = A4_U64(s2, 8 * (n - 1)); }
    A4_U32(o, 0x50) = 0;
    A4_PTR(o, 0) = A4_GV(0x4185f40); A4_U64(o, 8) = top;
    A4_PTR(o, 0x58) = A4_GV(0x4186000); A4_U64(o, 0x60) = 0;
    A4_PTR(o, 0x48) = A4_GV(0x4185fd0);
    GR_FN(0x32a4620, void (*)(void *, int, int))(o + 0x6c, 0, 1);   // nn::os::InitializeLightEvent(ev, false, clear mode 1)
    const uint64_t K = 0x038e38e38e38e38eull;
    // the stack temporary (0x70 bytes at sp+0x10) after its two containers were moved out: all zero except {sal, K} at +0x20 and +0x50
    //   (the u32s at +0x38 / +0x68 were stored as 0 and read back as 8-byte words; their padding halves are written here as 0)
    __attribute__((aligned(16))) uint8_t tmp[0x70];
    memset(tmp, 0, sizeof tmp);
    A4_PTR(tmp, 0x20) = sal; A4_U64(tmp, 0x28) = K;
    A4_PTR(tmp, 0x50) = sal; A4_U64(tmp, 0x58) = K;
    A4_U64(o, 0x78) = 0; A4_U64(o, 0x80) = 0;
    A4_U64(o, 0x98) = 0; A4_U64(o, 0x88) = 0; A4_U64(o, 0x90) = 0;
    A4_U64(o, 0xb0) = 0; A4_U64(o, 0xb8) = 0;
    A4_PTR(o, 0xa0) = sal; A4_U64(o, 0xa8) = K;
    A4_U64(o, 0xc0) = 0; A4_U64(o, 0xc8) = 0;
    A4_U64(o, 0xe0) = 0; A4_U64(o, 0xe8) = 0;
    A4_PTR(o, 0xd0) = sal; A4_U64(o, 0xd8) = K;
    GR_FN(0x2a92754, void (*)(void *))(tmp);   // the temporary's destructor
    A4_U64(o, 0xf8) = 0; A4_PTR(o, 0x100) = o + 0x100;
    A4_PTR(o, 0x108) = o + 0x100; A4_U64(o, 0x110) = 0;
    A4_PTR(o, 0x138) = o + 0x130;
    A4_U8(o, 0x150) = 0; A4_U64(o, 0x158) = 0;
    A4_PTR(o, 0x140) = o + 0x130; A4_U64(o, 0x148) = 0;
    A4_PTR(o, 0) = A4_GV(0x4185e58);
    A4_PTR(o, 0x118) = o + 0x118; A4_PTR(o, 0x120) = o + 0x118;
    A4_PTR(o, 0x48) = A4_GV(0x4185ee8); A4_PTR(o, 0x58) = A4_GV(0x4185f18);
    A4_U64(o, 0x128) = 0; A4_U64(o, 0x130) = 0;
    A4_U64(o, 0x170) = 0; A4_U64(o, 0x178) = 0;
    A4_U64(o, 0x160) = 0; A4_U64(o, 0x168) = 0;
    uint8_t *b = tmp;   // the NVNmemoryPoolBuilder (0x40 bytes) reuses the temporary's stack space
    NVNCALL(0x42f0318, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f0310, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(b, A4_PTR(dinfo, 0));
    NVNCALL(0x42f0328, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(b, A4_I32(dinfo, 8));
    uint64_t asz = size & ~0xfffull;
    // the storage: the native renderer's own Vulkan memory where DM_NR_POOL_OWN=1 (gr.h gr_pool_own_alloc). Its only free is the destructor body below, which all
    //   six destructor entries reach (main+0x2a8d414 / +0x2a8d580 / +0x2a8da20 / +0x2a8db8c / +0x2a8dd8c / +0x2a8def8: the only six readers of the finalize slot
    //   main+0x42f0360, all hooked); the pool's range allocator (+0x68, main+0x2a91894(size, 0)) hands out offsets, not pointers
    uint8_t *p = (uint8_t *)gr_pool_own_alloc(asz, "Arceus GF pool object");
    if (!p) p = A4_VFN(sal, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(sal, asz, 0x1000);
    uint8_t *old = A4_PTR(o, 0x160);
    A4_PTR(o, 0x160) = p;
    if (old) {
        uint8_t *oal = A4_PTR(o, 0x168); uint64_t osz = A4_U64(o, 0x170), oalg = A4_U64(o, 0x178);
        if (!gr_pool_own_free(old)) arc4_free(oal, old, osz, oalg);
    }
    A4_PTR(o, 0x168) = sal; A4_U64(o, 0x170) = asz;
    A4_U64(o, 0x178) = 0x1000;
    NVNCALL(0x42f0320, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(b, A4_PTR(o, 0x160), asz);
    NVNCALL(0x42f0350, nvnMemoryPoolInitialize, uint32_t (*)(void *, const void *))(o + 0x180, b);
    GR_FN(0x2a91894, void (*)(void *, uint64_t, uint64_t))(o + 0x68, asz, 0);
    A4_PTR(o, 8) = alloc; A4_PTR(o, 0x10) = o;
    A4_U64(o, 0x18) = 0x280; A4_U64(o, 0x20) = 8;
    arc4_scope_pop(s);
    return o;
}

// the memory pool object's destructor body (o = the object's start; the six game functions differ only in the this-adjustment, 0 / +0x48 / +0x58):
//   final vtables (main+0x4185e58 / +0x4185ee8 / +0x4185f18 at +0/+0x48/+0x58); nvnMemoryPoolFinalize(o+0x180); the storage +0x160 taken (cleared) and freed
//   with {+0x168 allocator, +0x170 size, +0x178 align}; base vtables (main+0x4185f40 / +0x4185fd0 / +0x4186000); tail call main+0x2a91764(o+0x68)
static uint64_t arc4rs1_pool_dtor(uint8_t *o) {
    A4_PTR(o, 0) = A4_GV(0x4185e58);
    A4_PTR(o, 0x48) = A4_GV(0x4185ee8);
    A4_PTR(o, 0x58) = A4_GV(0x4185f18);
    NVNCALL(0x42f0360, nvnMemoryPoolFinalize, void (*)(void *))(o + 0x180);
    uint8_t *p = A4_PTR(o, 0x160);
    A4_U64(o, 0x160) = 0;
    if (p && !gr_pool_own_free(p)) {   // (own memory: back to the native renderer, which keeps it a moment as the game's deferred free would)
        uint8_t *al = A4_PTR(o, 0x168); uint64_t sz = A4_U64(o, 0x170), algn = A4_U64(o, 0x178);
        arc4_free(al, p, sz, algn);
    }
    A4_PTR(o, 0) = A4_GV(0x4185f40);
    A4_PTR(o, 0x48) = A4_GV(0x4185fd0);
    A4_PTR(o, 0x58) = A4_GV(0x4186000);
    return GR_FN(0x2a91764, uint64_t (*)(void *))(o + 0x68);
}
// ---------- main+0x2a8d414 / main+0x2a8d580 the memory pool object's destructor (this = the object)
uint64_t arc4_pool_dtor_a(uint8_t *self) { return arc4rs1_pool_dtor(self); }
uint64_t arc4_pool_dtor_b(uint8_t *self) { return arc4rs1_pool_dtor(self); }
// ---------- main+0x2a8da20 / main+0x2a8db8c the same through the base at +0x48 (this = object + 0x48)
uint64_t arc4_pool_dtor_48a(uint8_t *self) { return arc4rs1_pool_dtor(self - 0x48); }
uint64_t arc4_pool_dtor_48b(uint8_t *self) { return arc4rs1_pool_dtor(self - 0x48); }
// ---------- main+0x2a8dd8c / main+0x2a8def8 the same through the base at +0x58 (this = object + 0x58)
uint64_t arc4_pool_dtor_58a(uint8_t *self) { return arc4rs1_pool_dtor(self - 0x58); }
uint64_t arc4_pool_dtor_58b(uint8_t *self) { return arc4rs1_pool_dtor(self - 0x58); }

// ---------- main+0x2a96d44 destroy a texture/buffer object t (read from the instructions): when the byte t+0x8a is set: nvnTextureFinalize(t+0x48) and
//   nvnBufferFinalize(t+0x20) for the set ones, then the texture storage t+0x48 taken (cleared) and, inside a deferral scope, freed with {+0x50 allocator,
//   +0x58 size, +0x60 align}; when clear: t+0x20 = t+0x48 = 0. Then the buffer storage t+0x20 taken (cleared) and freed the same way ({+0x28, +0x30, +0x38})
//   inside a scope; then t's own 32-byte {?, refcounted object, ?, ?} header destroyed (obj->vt[0x30](obj, t), dropped twice as arc4_elem_destroy)
void arc4_tex_destroy(uint8_t *t) {
    uint64_t scope[4] = {0};
    if (A4_U8(t, 0x8a)) {
        if (A4_PTR(t, 0x48)) NVNCALL(0x42f0688, nvnTextureFinalize, void (*)(void *))(A4_PTR(t, 0x48));
        if (A4_PTR(t, 0x20)) NVNCALL(0x42f0468, nvnBufferFinalize, void (*)(void *))(A4_PTR(t, 0x20));
        uint8_t *p = A4_PTR(t, 0x48);
        A4_U64(t, 0x48) = 0;
        if (p) {
            arc4rs1_defer_begin(scope);
            uint8_t *al = A4_PTR(t, 0x50); uint64_t sz = A4_U64(t, 0x58), algn = A4_U64(t, 0x60);
            arc4_free(al, p, sz, algn);
            arc4rs1_defer_end();
        }
    } else {
        A4_U64(t, 0x20) = 0; A4_U64(t, 0x48) = 0;
    }
    uint8_t *p = A4_PTR(t, 0x20);
    A4_U64(t, 0x20) = 0;
    if (p) {
        arc4rs1_defer_begin(scope);
        uint8_t *al = A4_PTR(t, 0x28); uint64_t sz = A4_U64(t, 0x30), algn = A4_U64(t, 0x38);
        arc4_free(al, p, sz, algn);
        arc4rs1_defer_end();
    }
    arc4_elem_destroy(t);
}

// the owning pointer the creators return (32 bytes, through x8): {object, deleter {allocator, size, align}}
typedef struct { uint8_t *p; uint8_t *alloc; uint64_t size, align; } arc4rs1_uptr_t;
typedef struct { uint64_t ok; uint8_t *obj; } arc4rs1_ret_t;   // returned in x0 / x1

// a texture descriptor id: popped from the free list (self+0xd0 begin / +0xd8 end, u32s) or the next one (self+0x108, post-incremented)
static uint32_t arc4rs1_id(uint8_t *self) {
    uint8_t *b = A4_PTR(self, 0xd0), *e = A4_PTR(self, 0xd8);
    if (b != e) { e -= 4; uint32_t id = *(uint32_t *)e; A4_PTR(self, 0xd8) = e; return id; }
    uint32_t id = A4_U32(self, 0x108); A4_U32(self, 0x108) = id + 1;
    return id;
}
// the shared body of the three register functions (read from the instructions; they differ only in the creator and its second argument): the object
//   created by the creator (owning pointer on the stack); under self's 128-bit lock (+0x80, light event +0x74): when t+0x88 is set an id gets
//   nvnTexturePoolRegisterTexture(self+0xb0, id, t+0x48, t+0x68) and t+0x80 = id; when t+0x89 is set, likewise nvnTexturePoolRegisterImage and t+0x84 = id;
//   self+0 = t; main+0x2a95f00(self+8, self) gives the map slot {object, deleter}; the slot's old object (if any) destroyed (main+0x2a96d44) and freed with the
//   slot's deleter inside a deferral scope; the slot gets t and the new deleter; self+0 reread as the result; unlocked; the (now empty) local owning pointer's
//   destructor. Returns {1, self+0}.
static arc4rs1_ret_t arc4rs1_register(uint8_t *self, uint32_t creator, uint64_t a1, uint64_t a2, uint32_t a3, uint64_t a4) {
    arc4rs1_uptr_t u = GR_FN(creator, arc4rs1_uptr_t (*)(uint64_t, uint64_t, uint32_t, uint64_t))(a1, a2, a3, a4);
    uint64_t scope[4] = {0};
    arc4_lock128(self + 0x80, self + 0x74);
    uint8_t *t = u.p;
    uint8_t *tex = A4_PTR(t, 0x48), *view = A4_PTR(t, 0x68);
    if (A4_U8(t, 0x88)) {
        uint32_t id = arc4rs1_id(self);
        NVNCALL(0x42f03b8, nvnTexturePoolRegisterTexture, void (*)(void *, int32_t, const void *, const void *))(self + 0xb0, (int32_t)id, tex, view);
        A4_U32(t, 0x80) = id;
    }
    if (A4_U8(t, 0x89)) {
        uint32_t id = arc4rs1_id(self);
        NVNCALL(0x42f03c0, nvnTexturePoolRegisterImage, void (*)(void *, int32_t, const void *, const void *))(self + 0xb0, (int32_t)id, tex, view);
        A4_U32(t, 0x84) = id;
    }
    A4_PTR(self, 0) = t;
    uint8_t *slot = GR_FN(0x2a95f00, uint8_t *(*)(void *, void *))(self + 8, self);
    u.p = NULL;
    uint8_t *old = A4_PTR(slot, 0);
    A4_PTR(slot, 0) = t;
    if (old) {
        arc4rs1_defer_begin(scope);
        GR_FN(0x2a96d44, void (*)(void *))(old);
        uint8_t *al = A4_PTR(slot, 8); uint64_t sz = A4_U64(slot, 0x10), algn = A4_U64(slot, 0x18);
        arc4_free(al, old, sz, algn);
        arc4rs1_defer_end();
    }
    A4_U64(slot, 0x10) = u.size; A4_U64(slot, 0x18) = u.align;
    A4_PTR(slot, 8) = u.alloc;
    uint8_t *res = A4_PTR(self, 0);
    arc4rs1_unlock128(self + 0x80, self + 0x74);
    uint8_t *lp = u.p; u.p = NULL;
    if (lp) {   // (the moved-from local: never taken)
        arc4rs1_defer_begin(scope);
        GR_FN(0x2a96d44, void (*)(void *))(lp);
        arc4_free(u.alloc, lp, u.size, u.align);
        arc4rs1_defer_end();
    }
    return (arc4rs1_ret_t){1, res};
}
// ---------- main+0x2a940d4 create (main+0x2a972a0(a1, a2, a3, a4)) and register a texture object
arc4rs1_ret_t arc4_tex_register_a(uint8_t *self, uint64_t a1, uint64_t a2, uint32_t a3, uint64_t a4) {
    return arc4rs1_register(self, 0x2a972a0, a1, a2, a3, a4);
}
// ---------- main+0x2a94740 the same with the creator main+0x2a97d4c
arc4rs1_ret_t arc4_tex_register_b(uint8_t *self, uint64_t a1, uint64_t a2, uint32_t a3, uint64_t a4) {
    return arc4rs1_register(self, 0x2a97d4c, a1, a2, a3, a4);
}
// ---------- main+0x2a94dac the same with the creator main+0x2a98874, whose second argument is the 64-bit word *a2
arc4rs1_ret_t arc4_tex_register_c(uint8_t *self, uint64_t a1, const uint64_t *a2, uint32_t a3, uint64_t a4) {
    return arc4rs1_register(self, 0x2a98874, a1, *a2, a3, a4);
}

// ======== group rs2 ========

// ---- rs2: Game Freak's NVN resource objects (buffers, textures, samplers and the sampler cache), main+0x2a972a0..0x2a9bbf0 ----

// a 32-byte object returned through x8 (an owning pointer with its deleter {obj, alloc, size, align}, or a pool element {?, mem object, offset, ?})
typedef struct { uint64_t w[4]; } arc4rs2_h32;
// {1, object} returned in x0 / x1
typedef struct { uint64_t ok; uint8_t *obj; } arc4rs2_pair;

// the owning pointer's free of its old object, as inlined everywhere here: main+0x2acbe58(local 0x18 bytes, 0) opens a deferral scope (count tp+0x38d480 + 1);
//   then (the caller reads the deleter's fields) Game Freak's free (arc4_free); then the scope closes inline: the count - 1, at 0 main+0x2acc320() and the int at
//   tp+0x38d484 = 0 (each tp access with the block's lazy init)
static void arc4rs2_dbegin(uint64_t *loc) { GR_FN(0x2acbe58, void (*)(void *, void *))(loc, NULL); }
static void arc4rs2_dend(uint8_t *alloc, void *p, uint64_t size, uint64_t align) {
    arc4_free(alloc, p, size, align);
    uint8_t *tp = arc4_tls_block();
    int32_t n = A4_I32(tp, 0x38d480) - 1; A4_I32(tp, 0x38d480) = n;
    if (n == 0) {
        GR_FN(0x2acc320, void (*)(void))();
        tp = arc4_tls_block(); A4_I32(tp, 0x38d484) = 0;
    }
}
// the scope stack note after a successful allocation, as inlined here: the allocator stored at entry [count] (count over 15: abort) and the count left as it
//   was (the push and pop folded)
static void arc4rs2_scope_note(uint8_t *alloc) {
    uint8_t *s = arc4_scope_stack();
    uint64_t n = A4_U64(s, 0x80);
    if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
    A4_U64(s, 8 * n) = (uint64_t)(uintptr_t)alloc;
}
// a pool element's memory pool: its object (+8) ->vt[0x68](), or NULL
static void *arc4rs2_mempool(const uint8_t *e) { uint8_t *o = A4_PTR(e, 8); return o ? A4_VFN(o, 0x68, void *(*)(void *))(o) : NULL; }

// the owning pointer at o+at ({obj, alloc +8, size +0x10, align +0x18}) set to a new allocation from alloc (size, 8): the old object freed with the old deleter,
//   the new deleter {alloc, size, 8} (all 0 when the allocation failed) stored after; returns the (reread) object word. Inlined in 2a975dc / 2a97950 / 2a97d4c /
//   2a9b86c the same way: allocate; note the scope stack; swap; free old; store deleter
static uint8_t *arc4rs2_uptr_new(uint8_t *o, uint32_t at, uint8_t *alloc, uint64_t size) {
    uint8_t *p = A4_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, 8);
    uint64_t sz = 0, al = 0;
    if (p) { arc4rs2_scope_note(alloc); sz = size; al = 8; } else alloc = NULL;
    uint8_t *old = A4_PTR(o, at); A4_PTR(o, at) = p;
    if (old) {
        uint64_t loc[3]; arc4rs2_dbegin(loc);
        arc4rs2_dend(A4_PTR(o, at + 8), old, A4_U64(o, at + 0x10), A4_U64(o, at + 0x18));
        p = A4_PTR(o, at);
    }
    A4_PTR(o, at + 8) = alloc; A4_U64(o, at + 0x10) = sz; A4_U64(o, at + 0x18) = al;
    return p;
}

// main+0x2a975dc: a resource object's buffer from a buffer builder: o+0x70 = BufferBuilderGetSize, o+0x78 = 1; the NVNbuffer (0x30 bytes from alloc) owned at
//   o+0x20 (deleter +0x28..+0x38); BufferInitialize; o+0x40 = its GPU address (returned, as x0 holds it)
uint64_t arc4_res_buffer_init(uint8_t *o, uint8_t *alloc, void *builder) {
    A4_U64(o, 0x70) = NVNCALL(0x42f0450, nvnBufferBuilderGetSize, uint64_t (*)(void *))(builder);
    A4_U64(o, 0x78) = 1;
    uint8_t *buf = arc4rs2_uptr_new(o, 0x20, alloc, 0x30);
    NVNCALL(0x42f0458, nvnBufferInitialize, uint8_t (*)(void *, void *))(buf, builder);
    uint64_t a = NVNCALL(0x42f0478, nvnBufferGetAddress, uint64_t (*)(void *))(A4_PTR(o, 0x20));
    A4_U64(o, 0x40) = a;
    return a;
}

// main+0x2a97950: a resource object's texel-buffer view: o+0x70 (the byte size) /= the element size (0 when it is 0, as udiv); a TEXTURE_BUFFER (target 10)
//   builder over the object's storage (memory object o+8 ->vt[0x68], offset o+0x10), format fmt, width o+0x70; the NVNtexture (0xc0 bytes from ctx->alloc +0)
//   owned at o+0x48 (deleter +0x50..+0x60), o+0x68 = tag; TextureInitialize; o+0x89 = 1
void arc4_res_texbuf_init(uint8_t *o, uint8_t *ctx, uint32_t fmt, uint32_t elem, uint64_t tag) {
    uint64_t n = A4_U64(o, 0x70);
    A4_U64(o, 0x70) = elem ? n / elem : 0;
    uint64_t b[16];   // NVNtextureBuilder (0x80 bytes)
    NVNCALL(0x42f04b8, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f04b0, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, A4_PTR(ctx, 0x10));
    NVNCALL(0x42f04c8, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, 10);
    NVNCALL(0x42f0508, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, (int32_t)fmt);
    NVNCALL(0x42f04d0, nvnTextureBuilderSetWidth, void (*)(void *, int32_t))(b, (int32_t)A4_U32(o, 0x70));
    void *mp = arc4rs2_mempool(o);
    NVNCALL(0x42f0538, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, mp, (int64_t)A4_U64(o, 0x10));
    uint8_t *tex = arc4rs2_uptr_new(o, 0x48, A4_PTR(ctx, 0), 0xc0);
    A4_U64(o, 0x68) = tag;
    NVNCALL(0x42f0678, nvnTextureInitialize, uint8_t (*)(void *, void *))(tex, b);
    A4_U8(o, 0x89) = 1;
}

// main+0x2a972a0: a buffer resource from a descriptor {size +0, align (u32) +8, format +0xc, pool index (int, < 4) +0x10}: a buffer builder on ctx's device
//   (+0x10) over an element from pool ctx+8[index] (->vt[0x28](size, align), returned through x8); the resource object (main+0x2a97450(ctx->alloc, &elem), a 0x90-byte
//   object owned by the returned holder) gets its buffer (main+0x2a975dc); for mode 2 or 3 also its texel view (main+0x2a97950 with the format's element size,
//   main+0x2a59060); the element destroyed. Returns the holder through x8
arc4rs2_h32 arc4_res_buffer_create(uint8_t *ctx, uint8_t *desc, uint32_t mode, uint64_t tag) {
    uint64_t b[8];   // NVNbufferBuilder (0x40 bytes)
    NVNCALL(0x42f0428, nvnBufferBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f0420, nvnBufferBuilderSetDevice, void (*)(void *, void *))(b, A4_PTR(ctx, 0x10));
    int32_t idx = A4_I32(desc, 0x10);
    if ((uint32_t)idx >= 4) { GR_FN(0x2a62030, void (*)(void))(); __builtin_unreachable(); }
    uint8_t *pool = ((uint8_t **)(void *)A4_PTR(ctx, 8))[idx];
    arc4rs2_h32 e = A4_VFN(pool, 0x28, arc4rs2_h32 (*)(void *, uint64_t, uint64_t))(pool, A4_U64(desc, 0), A4_U32(desc, 8));
    void *mp = arc4rs2_mempool((uint8_t *)&e);
    NVNCALL(0x42f0430, nvnBufferBuilderSetStorage, void (*)(void *, void *, int64_t, uint64_t))(b, mp, (int64_t)e.w[2], A4_U64(desc, 0));
    arc4rs2_h32 r = GR_FN(0x2a97450, arc4rs2_h32 (*)(void *, void *))(A4_PTR(ctx, 0), &e);
    GR_FN(0x2a975dc, uint64_t (*)(void *, void *, void *))((void *)(uintptr_t)r.w[0], A4_PTR(ctx, 0), b);
    if ((mode | 1) == 3) {
        uint32_t fmt = A4_U32(desc, 0xc);
        uint8_t *ro = (uint8_t *)(uintptr_t)r.w[0];
        uint32_t es = GR_FN(0x2a59060, uint32_t (*)(uint64_t))(fmt);
        GR_FN(0x2a97950, void (*)(void *, void *, uint64_t, uint32_t, uint64_t))(ro, ctx, fmt, es, tag);
    }
    arc4_elem_destroy((uint8_t *)&e);
    return r;
}

// main+0x2a97d4c: a texture resource from a descriptor {width +0, height +8, depth +0x10, stride +0x18, levels +0x20, alignment (0: the builder's) +0x24,
//   kind +0x28, samples / array flag +0x2c, format +0x30, swizzle +0x34..+0x40, depth-stencil mode +0x44, flags +0x48, pool index +0x4c}: a texture builder
//   (target and size from the kind, samples for the multisample kinds), storage from pool ctx+8[index] (->vt[0x28](storage size, alignment)), the resource
//   object (main+0x2a97450) with width / height at +0x70 / +0x78 and its NVNtexture (0xc0 bytes) owned at +0x48 (deleter +0x50..+0x60, +0x68 = 0); mode 1 or 3:
//   +0x88 = 1, mode 2 or 3: +0x89 = 1 (the bits as `orr #2` / `orr #1` == 3); flags & 0x50 also give it a buffer over the same memory (0x30 bytes at +0x20,
//   size = height x the texture's stride, address at +0x40). The element destroyed; the holder returned through x8
arc4rs2_h32 arc4_res_texture_create(uint8_t *ctx, uint8_t *desc, uint32_t mode) {
    uint64_t b[16];   // NVNtextureBuilder (0x80 bytes)
    NVNCALL(0x42f04b8, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f04b0, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, A4_PTR(ctx, 0x10));
    NVNCALL(0x42f04c0, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(b, A4_I32(desc, 0x48));
    NVNCALL(0x42f0500, nvnTextureBuilderSetLevels, void (*)(void *, int32_t))(b, A4_I32(desc, 0x20));
    NVNCALL(0x42f0508, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, A4_I32(desc, 0x30));
    NVNCALL(0x42f0520, nvnTextureBuilderSetDepthStencilMode, void (*)(void *, int32_t))(b, A4_I32(desc, 0x44));
    NVNCALL(0x42f0550, nvnTextureBuilderSetStride, void (*)(void *, int64_t))(b, (int64_t)A4_U64(desc, 0x18));
    NVNCALL(0x42f0518, nvnTextureBuilderSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(b, A4_I32(desc, 0x34), A4_I32(desc, 0x38),
                                                                                                           A4_I32(desc, 0x3c), A4_I32(desc, 0x40));
    // the target from the kind (jump table main+0x3983ebe): 0 -> 0, 1 -> 3, 2 -> (samples ? 5 : 1), 3 -> (samples ? 6 : 4), 4 -> 2, 5 -> 8, 6 -> 9, 7 -> 7, 8 -> 10,
    //   else 1
    uint32_t kind = A4_U32(desc, 0x28); int32_t tgt;
    switch (kind) {
    case 0: tgt = 0; break;
    case 1: tgt = 3; break;
    case 2: tgt = A4_U32(desc, 0x2c) ? 5 : 1; break;
    case 3: tgt = A4_U32(desc, 0x2c) == 0 ? 4 : 6; break;
    case 4: tgt = 2; break;
    case 5: tgt = 8; break;
    case 6: tgt = 9; break;
    case 7: tgt = 7; break;
    case 8: tgt = 10; break;
    default: tgt = 1; break;
    }
    NVNCALL(0x42f04c8, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, tgt);
    // the size from the kind (jump table main+0x3983ec8): 0 1D; 1, 5, 6, 7 2D; 2 2D then samples; 3 3D then samples; 4 3D; else nothing. Samples (tables
    //   main+0x3983ed8 / +0x3983edc) for samples / array value 1..4: 2, 4, 8, 16, else none
    int smp = 0;
    switch (A4_U32(desc, 0x28)) {
    case 0: NVNCALL(0x42f04e8, nvnTextureBuilderSetSize1D, void (*)(void *, int32_t))(b, A4_I32(desc, 0)); break;
    case 1: case 5: case 6: case 7:
        NVNCALL(0x42f04f0, nvnTextureBuilderSetSize2D, void (*)(void *, int32_t, int32_t))(b, A4_I32(desc, 0), A4_I32(desc, 8)); break;
    case 2: NVNCALL(0x42f04f0, nvnTextureBuilderSetSize2D, void (*)(void *, int32_t, int32_t))(b, A4_I32(desc, 0), A4_I32(desc, 8)); smp = 1; break;
    case 3:
        NVNCALL(0x42f04f8, nvnTextureBuilderSetSize3D, void (*)(void *, int32_t, int32_t, int32_t))(b, A4_I32(desc, 0), A4_I32(desc, 8), A4_I32(desc, 0x10));
        smp = 1; break;
    case 4:
        NVNCALL(0x42f04f8, nvnTextureBuilderSetSize3D, void (*)(void *, int32_t, int32_t, int32_t))(b, A4_I32(desc, 0), A4_I32(desc, 8), A4_I32(desc, 0x10));
        break;
    default: break;
    }
    if (smp) {
        uint32_t s = A4_U32(desc, 0x2c) - 1;
        if (s <= 3) NVNCALL(0x42f0510, nvnTextureBuilderSetSamples, void (*)(void *, int32_t))(b, 2 << s);
    }
    uint64_t align = A4_U32(desc, 0x24);
    if (!align) align = NVNCALL(0x42f0530, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(void *))(b);
    uint8_t **pools = (uint8_t **)(void *)A4_PTR(ctx, 8);
    int32_t idx = A4_I32(desc, 0x4c);
    uint64_t ssz = NVNCALL(0x42f0528, nvnTextureBuilderGetStorageSize, uint64_t (*)(void *))(b);
    if ((uint32_t)idx >= 4) { GR_FN(0x2a62030, void (*)(void))(); __builtin_unreachable(); }
    uint8_t *pool = pools[idx];
    arc4rs2_h32 e = A4_VFN(pool, 0x28, arc4rs2_h32 (*)(void *, uint64_t, uint64_t))(pool, ssz, align);
    void *mp = arc4rs2_mempool((uint8_t *)&e);
    NVNCALL(0x42f0538, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, mp, (int64_t)e.w[2]);
    arc4rs2_h32 r = GR_FN(0x2a97450, arc4rs2_h32 (*)(void *, void *))(A4_PTR(ctx, 0), &e);
    uint8_t *ro = (uint8_t *)(uintptr_t)r.w[0];
    uint8_t *alloc = A4_PTR(ctx, 0);
    A4_U64(ro, 0x70) = (uint64_t)(int64_t)NVNCALL(0x42f0580, nvnTextureBuilderGetWidth, int32_t (*)(void *))(b);
    A4_U64(ro, 0x78) = (uint64_t)(int64_t)NVNCALL(0x42f0588, nvnTextureBuilderGetHeight, int32_t (*)(void *))(b);
    uint8_t *tex = arc4rs2_uptr_new(ro, 0x48, alloc, 0xc0);
    A4_U64(ro, 0x68) = 0;
    NVNCALL(0x42f0678, nvnTextureInitialize, uint8_t (*)(void *, void *))(tex, b);
    if ((mode | 2) == 3) A4_U8(ro, 0x88) = 1;
    if ((mode | 1) == 3) A4_U8(ro, 0x89) = 1;
    if (A4_U8(desc, 0x48) & 0x50) {
        uint64_t bb[8];   // NVNbufferBuilder (0x40 bytes)
        uint8_t *o = (uint8_t *)(uintptr_t)r.w[0];
        NVNCALL(0x42f0428, nvnBufferBuilderSetDefaults, void (*)(void *))(bb);
        NVNCALL(0x42f0420, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, A4_PTR(ctx, 0x10));
        int64_t stride = NVNCALL(0x42f06f8, nvnTextureGetStride, int64_t (*)(void *))(A4_PTR(o, 0x48));
        uint64_t sz = A4_U64(o, 0x78) * (uint64_t)stride;
        void *bmp = arc4rs2_mempool(o);
        NVNCALL(0x42f0430, nvnBufferBuilderSetStorage, void (*)(void *, void *, int64_t, uint64_t))(bb, bmp, (int64_t)A4_U64(o, 0x10), sz);
        uint8_t *buf = arc4rs2_uptr_new(o, 0x20, A4_PTR(ctx, 0), 0x30);
        NVNCALL(0x42f0458, nvnBufferInitialize, uint8_t (*)(void *, void *))(buf, bb);
        A4_U64(o, 0x40) = NVNCALL(0x42f0478, nvnBufferGetAddress, uint64_t (*)(void *))(A4_PTR(o, 0x20));
    }
    arc4_elem_destroy((uint8_t *)&e);
    return r;
}

// main+0x2a989ec: a resource object wrapping an existing NVNtexture: o+0x70 / +0x78 = its width / height (TextureGetWidth / GetHeight, sign-extended); the
//   texture stored at o+0x48 (the old one there freed with the deleter at +0x50..+0x60, which is left as it was); o+0x68 = tag, o+0x8a = 0; mode 1 or 3: +0x88 = 1;
//   mode 2 or 3: +0x89 = 1
void arc4_res_texture_wrap(uint8_t *o, void *tex, uint32_t mode, uint64_t tag) {
    A4_U64(o, 0x70) = (uint64_t)(int64_t)NVNCALL(0x42f06b8, nvnTextureGetWidth, int32_t (*)(void *))(tex);
    int32_t h = NVNCALL(0x42f06c0, nvnTextureGetHeight, int32_t (*)(void *))(tex);
    uint8_t *old = A4_PTR(o, 0x48);
    A4_U64(o, 0x78) = (uint64_t)(int64_t)h;
    A4_PTR(o, 0x48) = (uint8_t *)tex;
    if (old) {
        uint64_t loc[3]; arc4rs2_dbegin(loc);
        arc4rs2_dend(A4_PTR(o, 0x50), old, A4_U64(o, 0x58), A4_U64(o, 0x60));
    }
    A4_U64(o, 0x68) = tag; A4_U8(o, 0x8a) = 0;
    if ((mode | 2) == 3) A4_U8(o, 0x88) = 1;
    if ((mode | 1) == 3) A4_U8(o, 0x89) = 1;
}

// main+0x2a9b338: a sampler holder's release ({NVNsampler +0, alloc +8, size +0x10, align +0x18, ..., owned +0x6c}): not owned: +0 = 0 (twice); owned and set:
//   SamplerFinalize, +0 = 0, the sampler freed with the deleter
void arc4_sampler_destroy(uint8_t *s) {
    if (!A4_U8(s, 0x6c)) { A4_U64(s, 0) = 0; A4_U64(s, 0) = 0; return; }
    if (!A4_PTR(s, 0)) { A4_U64(s, 0) = 0; return; }
    NVNCALL(0x42f0840, nvnSamplerFinalize, void (*)(void *))(A4_PTR(s, 0));
    uint8_t *p = A4_PTR(s, 0); A4_U64(s, 0) = 0;
    if (!p) return;
    uint64_t loc[3]; arc4rs2_dbegin(loc);
    arc4rs2_dend(A4_PTR(s, 8), p, A4_U64(s, 0x10), A4_U64(s, 0x18));
}

// main+0x2a9b86c: a sampler holder's NVNsampler: 0x60 bytes from alloc owned at +0 (deleter +8..+0x18), SamplerInitialize from the builder, and the 0x45-byte
//   descriptor copied to +0x20 (the game's overlapping quadword stores write the same bytes)
void arc4_sampler_init(uint8_t *s, uint8_t *alloc, void *builder, const uint8_t *desc) {
    uint8_t *p = arc4rs2_uptr_new(s, 0, alloc, 0x60);
    NVNCALL(0x42f0838, nvnSamplerInitialize, uint8_t (*)(void *, void *))(p, builder);
    memcpy(s + 0x20, desc, 0x45);
}

// main+0x2a9b5bc: a sampler from a descriptor {min +0, mip +4, mag +8, reduction +0xc, max anisotropy +0x10, lod min / max +0x14 / +0x18, lod bias +0x1c,
//   lod snap +0x20, wrap s / t / r +0x24..+0x2c, border colour +0x30, compare func +0x40, compare mode (u8) +0x44}: a sampler builder on ctx's device (+0x10);
//   the holder (main+0x2a9b730(ctx->alloc), 0x70 bytes, returned through x8) initialised by main+0x2a9b86c
arc4rs2_h32 arc4_sampler_create(uint8_t *ctx, uint8_t *desc) {
    uint64_t b[12];   // NVNsamplerBuilder (0x60 bytes)
    NVNCALL(0x42f0778, nvnSamplerBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f0770, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(b, A4_PTR(ctx, 0x10));
    // min filter: linear min (+0 == 1) gives mip (+8 == 1) ? 5 : 3, else (+8 == 1) ? 4 : 2; mag: +4 == 1
    int32_t mip1 = A4_I32(desc, 8) == 1;
    int32_t minf = A4_I32(desc, 0) == 1 ? (mip1 ? 5 : 3) : (mip1 ? 4 : 2);
    NVNCALL(0x42f0780, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, int32_t, int32_t))(b, minf, A4_I32(desc, 4) == 1);
    NVNCALL(0x42f0788, nvnSamplerBuilderSetWrapMode, void (*)(void *, int32_t, int32_t, int32_t))(b, A4_I32(desc, 0x24), A4_I32(desc, 0x28), A4_I32(desc, 0x2c));
    NVNCALL(0x42f0790, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(b, A4_F32(desc, 0x14), A4_F32(desc, 0x18));
    NVNCALL(0x42f0798, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(b, A4_F32(desc, 0x1c));
    NVNCALL(0x42f07a0, nvnSamplerBuilderSetCompare, void (*)(void *, int32_t, int32_t))(b, A4_U8(desc, 0x44), A4_I32(desc, 0x40));
    NVNCALL(0x42f07a8, nvnSamplerBuilderSetBorderColor, void (*)(void *, const float *))(b, (const float *)(void *)(desc + 0x30));
    float an = A4_F32(desc, 0x10);
    NVNCALL(0x42f07c0, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(b, an > 0.0f ? an : 1.0f);   // fcsel gt (NaN: 1)
    NVNCALL(0x42f07c8, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, A4_I32(desc, 0xc));
    NVNCALL(0x42f07d0, nvnSamplerBuilderSetLodSnap, void (*)(void *, float))(b, A4_F32(desc, 0x20));
    arc4rs2_h32 r = GR_FN(0x2a9b730, arc4rs2_h32 (*)(void *))(A4_PTR(ctx, 0));
    GR_FN(0x2a9b86c, void (*)(void *, void *, void *, void *))((void *)(uintptr_t)r.w[0], A4_PTR(ctx, 0), b, desc);
    return r;
}

// the sampler cache's reader / writer lock: a 128-bit {owner thread, readers} pair at c+0x80, the light event at c+0x74. Read: while another thread owns it wait;
//   readers + 1 (ldaxp / stlxp CAS). Read release: readers - 1, signal. Write: arc4_lock128 ({0, 0} -> {me, 0}). Write release: owner = 0 (readers kept), signal
static void arc4rs2_rlock(uint8_t *c) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    unsigned __int128 *w = (unsigned __int128 *)(void *)(c + 0x80);
    unsigned __int128 cur = __atomic_load_n(w, __ATOMIC_RELAXED);
    for (;;) {
        uint64_t own = (uint64_t)cur;
        if (own && own != me) { GR_FN(0x32a4540, void (*)(void *))(c + 0x74); cur = __atomic_load_n(w, __ATOMIC_RELAXED); continue; }
        unsigned __int128 nv = ((unsigned __int128)((uint64_t)(cur >> 64) + 1) << 64) | own;
        if (__atomic_compare_exchange_n(w, &cur, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
}
static void arc4rs2_runlock(uint8_t *c) {
    unsigned __int128 *w = (unsigned __int128 *)(void *)(c + 0x80);
    unsigned __int128 cur = __atomic_load_n(w, __ATOMIC_RELAXED), nv;
    do nv = ((unsigned __int128)((uint64_t)(cur >> 64) - 1) << 64) | (uint64_t)cur;
    while (!__atomic_compare_exchange_n(w, &cur, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    GR_FN(0x32a4550, void (*)(void *))(c + 0x74);
}
static void arc4rs2_wunlock(uint8_t *c) {
    unsigned __int128 *w = (unsigned __int128 *)(void *)(c + 0x80);
    unsigned __int128 cur = __atomic_load_n(w, __ATOMIC_RELAXED), nv;
    do nv = (unsigned __int128)(uint64_t)(cur >> 64) << 64;
    while (!__atomic_compare_exchange_n(w, &cur, nv, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    GR_FN(0x32a4550, void (*)(void *))(c + 0x74);
}
// the cache insert both lookups inline after a miss (holder h from the create call): write lock; an id from the free list (vector +0xd0 / +0xd8, its last
//   entry popped) or the counter +0x108 (post-increment); SamplerPoolRegisterSampler(c+0xb0, id, sampler); holder +0x68 = id; c+0 = holder (the key slot);
//   main+0x2a9a4f4(c+8, c) gives the map's value {holder, deleter}: the holder moved in (the old one released, main+0x2a9b338, and freed), the deleter copied;
//   the result = c+0 reread; write release; the (now empty) moved-from holder released the same way; returns the result
static uint8_t *arc4rs2_sampler_add(uint8_t *c, arc4rs2_h32 *h) {
    arc4_lock128(c + 0x80, c + 0x74);
    uint8_t *hold = (uint8_t *)(uintptr_t)h->w[0];
    void *smp = A4_PTR(hold, 0);
    uint32_t id;
    uint64_t end = A4_U64(c, 0xd8);
    if (A4_U64(c, 0xd0) != end) { end -= 4; id = *(uint32_t *)(uintptr_t)end; A4_U64(c, 0xd8) = end; }
    else { id = A4_U32(c, 0x108); A4_U32(c, 0x108) = id + 1; }
    NVNCALL(0x42f03f8, nvnSamplerPoolRegisterSampler, void (*)(void *, int32_t, void *))(c + 0xb0, (int32_t)id, smp);
    hold = (uint8_t *)(uintptr_t)h->w[0];
    A4_U32(hold, 0x68) = id;
    A4_PTR(c, 0) = hold;
    uint8_t *slot = GR_FN(0x2a9a4f4, uint8_t *(*)(void *, void *))(c + 8, c);
    hold = (uint8_t *)(uintptr_t)h->w[0]; h->w[0] = 0;
    uint8_t *old = A4_PTR(slot, 0); A4_PTR(slot, 0) = hold;
    if (old) {
        uint64_t loc[3]; arc4rs2_dbegin(loc);
        GR_FN(0x2a9b338, void (*)(void *))(old);
        arc4rs2_dend(A4_PTR(slot, 8), old, A4_U64(slot, 0x10), A4_U64(slot, 0x18));
    }
    A4_U64(slot, 0x10) = h->w[2]; A4_U64(slot, 0x18) = h->w[3]; A4_U64(slot, 8) = h->w[1];
    uint8_t *res = A4_PTR(c, 0);
    arc4rs2_wunlock(c);
    uint8_t *p = (uint8_t *)(uintptr_t)h->w[0]; h->w[0] = 0;
    if (p) {
        uint64_t loc[3]; arc4rs2_dbegin(loc);
        GR_FN(0x2a9b338, void (*)(void *))(p);
        arc4rs2_dend((uint8_t *)(uintptr_t)h->w[1], p, h->w[2], h->w[3]);
    }
    return res;
}

// main+0x2a98cbc: the sampler cache lookup by descriptor: read lock; the list c+0x38 (node: next +0, holder +0x10, key +0x18) searched with main+0x2a9be60(key,
//   desc); found: read release, {1, holder}; else read release, a new sampler (main+0x2a9b5bc(ctx, desc)) added (see arc4rs2_sampler_add), {1, it}
arc4rs2_pair arc4_sampler_get(uint8_t *c, uint8_t *ctx, uint8_t *desc) {
    arc4rs2_rlock(c);
    for (uint8_t *n = A4_PTR(c, 0x38); n; n = A4_PTR(n, 0)) {
        if (GR_FN(0x2a9be60, uint32_t (*)(void *, void *))(A4_PTR(n, 0x18), desc) & 1) {
            uint8_t *r = A4_PTR(n, 0x10);
            arc4rs2_runlock(c);
            return (arc4rs2_pair){1, r};
        }
    }
    arc4rs2_runlock(c);
    arc4rs2_h32 h = GR_FN(0x2a9b5bc, arc4rs2_h32 (*)(void *, void *))(ctx, desc);
    return (arc4rs2_pair){1, arc4rs2_sampler_add(c, &h)};
}

// main+0x2a99478: the sampler cache lookup by an existing NVNsampler (*ps): read lock; the list c+0x38 searched for a key holder not owning its sampler (+0x6c 0)
//   with a set sampler that SamplerCompare finds equal; found: read release, {1, holder}; else read release, a holder wrapping it (main+0x2a9bbf0(ctx, *ps))
//   added, {1, it}
arc4rs2_pair arc4_sampler_get_nvn(uint8_t *c, uint8_t *ctx, void **ps) {
    arc4rs2_rlock(c);
    for (uint8_t *n = A4_PTR(c, 0x38); n; n = A4_PTR(n, 0)) {
        uint8_t *k = A4_PTR(n, 0x18);
        if (A4_U8(k, 0x6c)) continue;
        void *s = A4_PTR(k, 0);
        if (!s) continue;
        if (NVNCALL(0x42f08a0, nvnSamplerCompare, uint8_t (*)(void *, void *))(s, *ps)) {
            uint8_t *r = A4_PTR(n, 0x10);
            arc4rs2_runlock(c);
            return (arc4rs2_pair){1, r};
        }
    }
    arc4rs2_runlock(c);
    arc4rs2_h32 h = GR_FN(0x2a9bbf0, arc4rs2_h32 (*)(void *, void *))(ctx, *ps);
    return (arc4rs2_pair){1, arc4rs2_sampler_add(c, &h)};
}

// ======== group gr ========

// ---- group gr: the SDK's nn::gfx 11.4 NVN backend resource code (main+0x776ecc..0x77ef14) and its two game-side users (main+0x176ce0, main+0x18ed60..) ----
// Each NVN call goes through the SDK pointer variable the game loads (GOT main+0x4278xxx / 0x4272xxx / 0x4273xxx / 0x4279xxx -> variable main+0x42a5xxx..0x42a6xxx).
// Builders the game keeps on its stack are host locals of at least the game's size (8-byte aligned).
#define A4GR_DEV(p) (*(void **)(p))                      // a DeviceImpl / MemoryPoolImpl: its NVN object pointer at +0
typedef int32_t (*arc4gr_geti_t)(void *, int32_t, int32_t *);
static int32_t arc4gr_geti(void *dev, int32_t pname, int32_t *v) { return NVNCALL(0x42a5d20, nvnDeviceGetInteger, arc4gr_geti_t)(dev, pname, v); }

// main+0x776ecc DescriptorPoolImpl::Initialize for a texture pool (o, NVNtexturePool *): o[1] = 1 (type), o+4 = nvnTexturePoolGetSize(pool), o+8 = 0x100, o[2] |= 1,
//   o+0x10 = pool, o[0] = 1
void arc4_gr_texture_pool_init(uint8_t *o, void *pool) {
    o[1] = 1;
    int32_t n = NVNCALL(0x42a6090, nvnTexturePoolGetSize, int32_t (*)(void *))(pool);
    A4_I32(o, 4) = n; A4_U32(o, 8) = 0x100;
    uint8_t f = o[2] | 1;
    A4_PTR(o, 0x10) = pool; o[0] = 1; o[2] = f;
}
// main+0x776f2c the same for a sampler pool: o[1] = 2, nvnSamplerPoolGetSize
void arc4_gr_sampler_pool_init(uint8_t *o, void *pool) {
    o[1] = 2;
    int32_t n = NVNCALL(0x42a60d0, nvnSamplerPoolGetSize, int32_t (*)(void *))(pool);
    A4_I32(o, 4) = n; A4_U32(o, 8) = 0x100;
    o[2] = o[2] | 1;
    A4_PTR(o, 0x10) = pool; o[0] = 1;
}

// main+0x7771a0 BufferImpl's required alignment (DeviceImpl *, gpu access bits): 8, raised to nvnDeviceGetInteger 4 (bit 0x10), 0xd and 0x35 (bit 0x200), 0xa
//   (bit 0x800); 0x20 at least for bit 0x40; 0x200 at least for any of 0x1a0
int64_t arc4_gr_buffer_alignment(uint8_t *dev, uint32_t bits) {
    int32_t a = 8, v4, v8, vc;
    if (bits & 0x10) { arc4gr_geti(A4GR_DEV(dev), 4, &vc); if (vc > 8) a = vc; }
    if (bits & 0x200) {
        arc4gr_geti(A4GR_DEV(dev), 0xd, &v8); if (a < v8) a = v8;
        arc4gr_geti(A4GR_DEV(dev), 0x35, &v8); if (a < v8) a = v8;
    }
    if (bits & 0x800) { arc4gr_geti(A4GR_DEV(dev), 0xa, &v4); if (a < v4) a = v4; }
    int32_t b = (a <= 0x20 && (bits & 0x40)) ? 0x20 : a;
    return (b <= 0x200 && (bits & 0x1a0)) ? 0x200 : (int64_t)b;
}

// main+0x7772c0 BufferImpl::Initialize(o, DeviceImpl *, BufferInfo *, MemoryPoolImpl *, offset): a buffer builder (0x40 on the stack): SetDefaults, SetDevice,
//   SetStorage(pool, offset, size = the info's u32 at +0); o+8 = o+0x10, nvnBufferInitialize(o+0x10, builder); o[1]: bit 1 = the pool's flags bit 2 (CPU cached),
//   bit 0 cleared; o[0] = 1
void arc4_gr_buffer_init(uint8_t *o, uint8_t *dev, const uint8_t *info, uint8_t *pool, int64_t offset) {
    uint64_t b[0x40 / 8];
    NVNCALL(0x42a60e0, nvnBufferBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42a60d8, nvnBufferBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    NVNCALL(0x42a60e8, nvnBufferBuilderSetStorage, void (*)(void *, void *, int64_t, uint64_t))(b, A4GR_DEV(pool), offset, (uint64_t)A4_U32(info, 0));
    A4_PTR(o, 8) = o + 0x10;
    NVNCALL(0x42a6110, nvnBufferInitialize, uint8_t (*)(void *, const void *))(o + 0x10, b);
    int32_t fl = NVNCALL(0x42a6050, nvnMemoryPoolGetFlags, int32_t (*)(void *))(A4GR_DEV(pool));
    uint8_t f = o[1];
    f = (fl & 4) ? (uint8_t)(f | 2) : (uint8_t)(f & 0xfc);
    o[1] = f & 0xfe; o[0] = 1;
}
// main+0x7773a4 BufferImpl::Finalize: nvnBufferFinalize(o+8), o+8 = 0, o[0] = 0
void arc4_gr_buffer_finalize(uint8_t *o) {
    NVNCALL(0x42a6120, nvnBufferFinalize, void (*)(void *))(A4_PTR(o, 8));
    A4_PTR(o, 8) = NULL; o[0] = 0;
}
// main+0x7773dc BufferImpl::Map (a leaf: ADRP first, after the RET at +0x7773d8): nvnBufferMap(o+8)
void *arc4_gr_buffer_map(uint8_t *o) { return NVNCALL(0x42a6128, nvnBufferMap, void *(*)(void *))(A4_PTR(o, 8)); }
// main+0x7773f4 BufferImpl::FlushMappedRange(offset, size) (a leaf: LDRB first, after the RET at +0x7773f0): only when o[1] bit 1 (the pool is CPU cached)
void arc4_gr_buffer_flush(uint8_t *o, int64_t off, uint64_t size) {
    if (o[1] & 2) NVNCALL(0x42a6138, nvnBufferFlushMappedRange, void (*)(void *, int64_t, uint64_t))(A4_PTR(o, 8), off, size);
}
// main+0x777414 BufferImpl::InvalidateMappedRange(offset, size) (a leaf: LDRB first, after the BR at +0x777410): the same with nvnBufferInvalidateMappedRange
void arc4_gr_buffer_invalidate(uint8_t *o, int64_t off, uint64_t size) {
    if (o[1] & 2) NVNCALL(0x42a6140, nvnBufferInvalidateMappedRange, void (*)(void *, int64_t, uint64_t))(A4_PTR(o, 8), off, size);
}
// main+0x777434 BufferImpl::GetGpuAddress(GpuAddress *out): out = {nvnBufferGetAddress(o+8), 0}
void arc4_gr_buffer_gpu_address(uint8_t *o, uint64_t *out) {
    uint64_t a = NVNCALL(0x42a6130, nvnBufferGetAddress, uint64_t (*)(void *))(A4_PTR(o, 8));
    out[0] = a; out[1] = 0;
}

// main+0x778498 MemoryPoolImpl::Initialize(o, DeviceImpl *, MemoryPoolInfo *): o+0 = o+0x10, o+8 = the info's memory (+8); a builder (0x40 on the stack):
//   SetDevice, then main+0x77c33c (defaults, flags, storage from the info); nvnMemoryPoolInitialize(o+0x10, builder); o[0x111] bit 0 cleared, o[0x110] = 1
void arc4_gr_memory_pool_init(uint8_t *o, uint8_t *dev, uint8_t *info) {
    uint64_t b[0x40 / 8];
    A4_PTR(o, 0) = o + 0x10; A4_U64(o, 8) = A4_U64(info, 8);
    NVNCALL(0x42a5fc8, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    GR_FN(0x77c33c, void (*)(void *, uint8_t *))(b, info);
    NVNCALL(0x42a6008, nvnMemoryPoolInitialize, uint8_t (*)(void *, const void *))(A4_PTR(o, 0), b);
    o[0x111] &= 0xfe; o[0x110] = 1;
}
// main+0x778520 MemoryPoolImpl::Finalize: nvnMemoryPoolFinalize(o+0), o+8 = 0, o[0x110] = 0
void arc4_gr_memory_pool_finalize(uint8_t *o) {
    NVNCALL(0x42a6018, nvnMemoryPoolFinalize, void (*)(void *))(A4_PTR(o, 0));
    A4_U64(o, 8) = 0; o[0x110] = 0;
}
// main+0x778558 MemoryPoolImpl::Map (a leaf: ADRP first, after the RET at +0x778554): nvnMemoryPoolMap(o+0)
void *arc4_gr_memory_pool_map(uint8_t *o) { return NVNCALL(0x42a6020, nvnMemoryPoolMap, void *(*)(void *))(A4_PTR(o, 0)); }

// main+0x77c080 the device's feature bits (NVNdevice *): nvnDeviceGetInteger 0x28 -> bit 0; 0x29, 0x2a, 0x32 -> bits 1..3 (set when nonzero); 0x3b, 0x42..0x4c,
//   0x57, 0x5a -> bits 4..16 (set when nonzero, else cleared); one int reused for every query, as the game's stack slot
uint32_t arc4_gr_device_features(void *dev) {
    static const int32_t q1[3] = { 0x29, 0x2a, 0x32 };
    static const int32_t q2[13] = { 0x3b, 0x42, 0x43, 0x44, 0x45, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x57, 0x5a };
    int32_t v = 0; uint32_t r;
    arc4gr_geti(dev, 0x28, &v); r = v != 0;
    for (int i = 0; i < 3; i++) { arc4gr_geti(dev, q1[i], &v); if (v != 0) r |= 2u << i; }
    for (int i = 0; i < 13; i++) { arc4gr_geti(dev, q2[i], &v); uint32_t bit = 0x10u << i; r = v != 0 ? (r | bit) : (r & ~bit); }
    return r;
}

// main+0x77c33c a memory pool builder from a MemoryPoolInfo {u32 flags, u32 size, void *memory}: SetDefaults, SetFlags, SetStorage (tail call)
void arc4_gr_memory_pool_builder(void *b, const uint8_t *info) {
    NVNCALL(0x42a5fd0, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42a5fe0, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(b, A4_I32(info, 0));
    NVNCALL(0x42a5fd8, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(b, A4_PTR(info, 8), (uint64_t)A4_U32(info, 4));
}

// main+0x77c39c a texture builder from a TextureInfo: target index main+0x777120(dimension [1], array length [0x20] > 1, samples [8] > 1) -> NVN target (table
//   main+0x39751c8); SetDefaults, Width [0x14], Height ([0x18], or the array length for index 4), Depth ([0x1c], or the array length for NVN targets 4 / 6), Levels
//   [6], Samples [8] when 2 or more, Target, Format (binary search of {gfx format, NVN format}[0x62] at main+0x40b39e8, 0 when absent), Stride for a linear
//   texture ([2] == 1: the row size main+0x777060(width, format >> 8) rounded to 0x20 / 0x80), Flags; PackagedTextureLayout(+0x24) when [0] bit 0 (tail call)
void arc4_gr_texture_builder(void *b, const uint8_t *info) {
    int32_t alen = A4_I32(info, 0x20);
    uint32_t ti = GR_FN(0x777120, uint32_t (*)(uint32_t, uint32_t, uint32_t))(info[1], alen > 1, A4_U16(info, 8) > 1);
    int32_t tgt = A4_I32(A4_GV(0x39751c8), 4 * (uint64_t)ti);
    NVNCALL(0x42a6170, nvnTextureBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42a6188, nvnTextureBuilderSetWidth, void (*)(void *, int32_t))(b, A4_I32(info, 0x14));
    NVNCALL(0x42a6190, nvnTextureBuilderSetHeight, void (*)(void *, int32_t))(b, ti == 4 ? alen : A4_I32(info, 0x18));
    NVNCALL(0x42a6198, nvnTextureBuilderSetDepth, void (*)(void *, int32_t))(b, (tgt | 2) == 6 ? alen : A4_I32(info, 0x1c));
    NVNCALL(0x42a61b8, nvnTextureBuilderSetLevels, void (*)(void *, int32_t))(b, A4_U16(info, 6));
    uint32_t smp = A4_U16(info, 8);
    if (smp >= 2) NVNCALL(0x42a61c8, nvnTextureBuilderSetSamples, void (*)(void *, int32_t))(b, (int32_t)smp);
    NVNCALL(0x42a6180, nvnTextureBuilderSetTarget, void (*)(void *, int32_t))(b, tgt);
    int32_t gf = A4_I32(info, 0xc);
    const int32_t *it = (const int32_t *)A4_GV(0x40b39e8), *end = (const int32_t *)A4_GV(0x40b3cf8);
    for (uint64_t n = 0x62; n; ) {   // (lower_bound on the key)
        uint64_t h = n >> 1; const int32_t *m = it + 2 * h;
        if (m[0] < gf) { it = m + 2; n = n - h - 1; } else n = h;
    }
    int32_t fmt = (it == end || it[0] > gf) ? 0 : it[1];
    NVNCALL(0x42a61c0, nvnTextureBuilderSetFormat, void (*)(void *, int32_t))(b, fmt);
    uint32_t acc = A4_U32(info, 0x10), rt = acc & 0x180, tm = A4_U16(info, 2);
    uint32_t fl = (tm == 1 || rt == 0) ? 4 : 0xc;
    fl = (fl & ~1u) | ((acc >> 10) & 1);
    fl = (fl & ~0x20u) | (((uint32_t)info[0] >> 2 & 1) << 5);
    if (tm == 1) {
        uint64_t al = rt == 0 ? 0x20 : 0x80;
        fl |= rt == 0 ? 0x10 : 0x40;
        uint32_t row = GR_FN(0x777060, uint32_t (*)(int32_t, int32_t))(A4_I32(info, 0x14), A4_I32(info, 0xc) >> 8);
        NVNCALL(0x42a6208, nvnTextureBuilderSetStride, void (*)(void *, int64_t))(b, (int64_t)((al + row - 1) & (0 - al)));
    }
    NVNCALL(0x42a6178, nvnTextureBuilderSetFlags, void (*)(void *, int32_t))(b, (int32_t)fl);
    if (info[0] & 1) NVNCALL(0x42a6200, nvnTextureBuilderSetPackagedTextureLayout, void (*)(void *, const void *))(b, info + 0x24);
}

// main+0x77c600 a sampler builder from a SamplerInfo: SetDefaults; the filter mode u16 [6]: min filter (bits 4-5: 1 -> 2 or 4 (mip 2), 2 -> 3, 1 or 5; else
//   nn::detail::UnexpectedDefaultImpl, noreturn), mag (bits 2-3: 1 -> 0, 2 -> 1; else the same abort); WrapMode (table main+0x39752b8 of [0], [1], [2]), LodClamp
//   [8] [0xc], LodBias [0x10], Compare (bit 7, table main+0x3788780 of [3]), BorderColor (main+0x39752f0 + 16 [4]), MaxAnisotropy [5] when bit 6, ReductionFilter
//   (table main+0x39752e4 of bits 8-9, tail call)
static __attribute__((noreturn)) void arc4gr_unexpected(void) {
    const char *e = (const char *)A4_GV(0x3896322);
    GR_FN(0x32a2fd0, void (*)(const char *, const char *, int32_t))(e, e, 0); __builtin_unreachable();
}
void arc4_gr_sampler_builder(void *b, const uint8_t *info) {
    NVNCALL(0x42a6430, nvnSamplerBuilderSetDefaults, void (*)(void *))(b);
    uint32_t m = A4_U16(info, 6), mn = (m >> 4) & 3, mip = m & 3, a, c, mag;
    if (mn == 2) { a = mip == 2 ? 5 : 1; c = 3; }
    else if (mn == 1) { a = (uint32_t)(mip == 2) << 2; c = 2; }
    else arc4gr_unexpected();
    uint32_t min = mip == 1 ? c : a;
    uint32_t mg = (m >> 2) & 3;
    if (mg == 1) mag = 0; else if (mg == 2) mag = 1; else arc4gr_unexpected();
    NVNCALL(0x42a6438, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, int32_t, int32_t))(b, (int32_t)min, (int32_t)mag);
    const int32_t *wt = (const int32_t *)A4_GV(0x39752b8);
    NVNCALL(0x42a6440, nvnSamplerBuilderSetWrapMode, void (*)(void *, int32_t, int32_t, int32_t))(b, wt[info[0]], wt[info[1]], wt[info[2]]);
    NVNCALL(0x42a6448, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(b, A4_F32(info, 8), A4_F32(info, 0xc));
    NVNCALL(0x42a6450, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(b, A4_F32(info, 0x10));
    m = A4_U16(info, 6);
    NVNCALL(0x42a6458, nvnSamplerBuilderSetCompare, void (*)(void *, int32_t, int32_t))(b, (int32_t)((m >> 7) & 1), ((const int32_t *)A4_GV(0x3788780))[info[3]]);
    NVNCALL(0x42a6460, nvnSamplerBuilderSetBorderColor, void (*)(void *, const float *))(b, (const float *)(A4_GV(0x39752f0) + 16 * (uint64_t)info[4]));
    m = A4_U16(info, 6);
    if (m & 0x40) {
        NVNCALL(0x42a6478, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(b, (float)info[5]);
        m = A4_U16(info, 6);
    }
    NVNCALL(0x42a6480, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, ((const int32_t *)A4_GV(0x39752e4))[(m >> 8) & 3]);
}

// main+0x77c824 the scratch memory a set of shaders needs (o: 6 stage pointers at +8..+0x30, each with {per-warp, total} u32s at +0x28; DeviceImpl *): the largest of
//   each; none -> 0; a zero per-warp size: nvnDeviceGetInteger 0x18 (warps) x total; rounded up to nvnDeviceGetInteger 0x1a (granularity)
uint64_t arc4_gr_scratch_size(uint8_t *o, uint8_t *dev) {
    uint32_t a = 0, t = 0;
    for (int i = 0; i < 6; i++) {
        uint8_t *s = A4_PTR(o, 8 + 8 * i); if (!s) continue;
        uint32_t sa = A4_U32(s, 0x28), st = A4_U32(s, 0x2c);
        if (i == 0) { a = sa; t = st; continue; }
        if (a < sa) a = sa;
        if (t < st) t = st;
    }
    if (a == 0) {
        if (t == 0) return 0;
        int32_t w; arc4gr_geti(A4GR_DEV(dev), 0x18, &w); a = (uint32_t)w * t;
    }
    int32_t g; arc4gr_geti(A4GR_DEV(dev), 0x1a, &g);
    return (uint32_t)((a + (uint32_t)g - 1) / (uint32_t)g * (uint32_t)g);
}

// main+0x77c958 a shader container's code memory (o, DeviceImpl *, MemoryPoolImpl * or NULL, the code's address in that pool's memory): r = o+0x28;
//   a pool: r+0x30 = it, base = (addr - o) + r+8 + nvnMemoryPoolGetBufferAddress(pool); none: the container's own pool r+0x20 initialized by main+0x778498(r+0x20,
//   device, r), r+0x30 = it, base = its buffer address. Then for each of the o+0x1c programs (pointers at o+0x20 + *(main GOT+0x4272850) + 0x40 i), each of its
//   6 stages main+0x77cb60(program, stage): stage+0 = base - r+8 + stage+0x10. o[0x14] = 0
void arc4_gr_shader_container_init(uint8_t *o, uint8_t *dev, uint8_t *pool, uint8_t *addr) {
    uint8_t *r = A4_PTR(o, 0x28); uint64_t base;
    typedef uint64_t (*gba_t)(void *);
    if (pool) {
        A4_PTR(r, 0x30) = pool;
        uint64_t rb = A4_U64(r, 8);
        uint64_t ga = NVNCALL(0x42a6038, nvnMemoryPoolGetBufferAddress, gba_t)(A4GR_DEV(pool));
        base = (uint64_t)(addr - o) + rb + ga;
    } else {
        uint8_t *own = A4_PTR(r, 0x20);
        GR_FN(0x778498, void (*)(uint8_t *, uint8_t *, uint8_t *))(own, dev, r);
        A4_PTR(r, 0x30) = own;
        base = NVNCALL(0x42a6038, nvnMemoryPoolGetBufferAddress, gba_t)(A4GR_DEV(own));
    }
    int64_t n = A4_I32(o, 0x1c);
    if (n >= 1) {
        const uint64_t *gv = (const uint64_t *)A4_PTR(A4_GV(0x4272850), 0);
        for (uint64_t off = 0; ; off += 0x40) {
            uint8_t *p = A4_PTR(A4_PTR(o, 0x20) + *gv, off);
            if (p) for (uint32_t s = 0; s < 6; s++) {
                uint8_t *st = GR_FN(0x77cb60, uint8_t *(*)(uint8_t *, uint32_t))(p, s);
                if (st) A4_U64(st, 0) = base - A4_U64(r, 8) + A4_U64(st, 0x10);
            }
            if (--n == 0) break;
        }
    }
    o[0x14] = 0;
}

// main+0x77cb9c SamplerImpl::Initialize(o, DeviceImpl *, SamplerInfo *): a builder (0x60 on the stack): SetDevice, main+0x77c600; ReductionFilter(0) unless the
//   device's byte +0x300c bit 0; o+8 = o+0x10, nvnSamplerInitialize(o+0x10, builder); o[1] bit 0 cleared, o[0] = 1
void arc4_gr_sampler_init(uint8_t *o, uint8_t *dev, const uint8_t *info) {
    uint64_t b[0x60 / 8];
    NVNCALL(0x42a6428, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    GR_FN(0x77c600, void (*)(void *, const uint8_t *))(b, info);
    if (!(dev[0x300c] & 1)) NVNCALL(0x42a6480, nvnSamplerBuilderSetReductionFilter, void (*)(void *, int32_t))(b, 0);
    A4_PTR(o, 8) = o + 0x10;
    NVNCALL(0x42a64f0, nvnSamplerInitialize, uint8_t (*)(void *, const void *))(o + 0x10, b);
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x77cc48 SamplerImpl::Finalize: nvnSamplerFinalize(o+8), o+8 = 0, o[0] = 0
void arc4_gr_sampler_finalize(uint8_t *o) {
    NVNCALL(0x42a64f8, nvnSamplerFinalize, void (*)(void *))(A4_PTR(o, 8));
    A4_PTR(o, 8) = NULL; o[0] = 0;
}

// main+0x77ccc4 ShaderImpl::Initialize(o, DeviceImpl *, ShaderInfo *) -> result (0 ok, 1 bad code type, 3 failed). o+8 = o+0x10, o[1] = info[0];
//   nvnProgramInitialize(o+0x10, device). Code type info[1]:
//   0 binary: info[0] bit 1 clear: each present stage (main+0x77cb60(info, 0..5)) {+0, +8} -> nvnProgramSetShaders; bit 1 set: {+0, +8, +0x30} per stage, with the
//     stage's patch list (+0x20: a header and up to 5 blobs copied into the control at the header's offsets) -> nvnProgramSetShadersExt, then o+0xd0 = info+0x78
//   2 source: the online compiler (GLSLC: its table main+0x77c7c0 (+0x10 initialize, +0x18 finalize, +0x20 compile, +0x28 get version), loaded by main+0x77ef14
//     unless main+0x77efc8 says so) under the static mutex main+0x42a6d98 (guard +0x42a6d90); the version checked against nvnDeviceGetInteger 0x2e..0x31; each
//     stage's source copied into a std::string; the compiled GPU code sections copied into a 0x190 block (o+0xd8: its own memory pool +0, the storage +0x100 / +0x108,
//     the output copy +0x110, NVNshaderData[] +0x118, count +0x178, scratch +0x180, reflection +0x188) -> nvnProgramSetShaders
//   other: 1. Success: o+4 = 0x20 when stage 5 (compute) is present else 0x1f, unless info[0] bit 0; o[1] bit 2 cleared, o[0] = 1
static void arc4gr_str_free(uint8_t *s) { if (s[0] & 1) GR_FN(0x2779bd0, void (*)(void *))(A4_PTR(s, 0x10)); }
typedef struct { uint8_t b[0x38]; } arc4gr_glslc_ver;   // (returned in memory: x8)
static uint8_t *arc4gr_glslc(void) { return GR_FN(0x77c7c0, uint8_t *(*)(void))(); }
static int32_t arc4gr_shader_source(uint8_t *o, uint8_t *dev, uint8_t *info) {
    typedef uint8_t *(*stage_t)(uint8_t *, uint32_t);
    uint64_t co[0x200 / 8];             // the GLSLC compile object (the game: sp+0x120.., at most 0xf8 bytes before its pool builder)
    uint64_t strs[6 * 3];               // six libc++ std::strings (sp+0x90)
    const char *src[6]; uint32_t stg[6];
    int32_t vmaj_lo, vmaj_hi, vmin_lo, vmin_hi; int32_t res = 3;
    uint8_t *gd = A4_GV(0x42a6d90), *mtx = A4_GV(0x42a6d98);
    memset(co, 0, sizeof co);
    if (!(__atomic_load_n(gd, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x32a2e00, int (*)(void *))(gd)) {   // __cxa_guard_acquire
        GR_FN(0x32a3110, void (*)(void *, uint8_t, int32_t))(mtx, 0, 0);                              // nn::os::InitializeMutex
        GR_FN(0x250, void (*)(void *, void *, void *))(A4_PTR(A4_GV(0x4273970), 0), mtx, g_gr_main + 0x401a000);
        GR_FN(0x32a2e10, void (*)(void *))(gd);                                                       // __cxa_guard_release
    }
    GR_FN(0x32a30f0, void (*)(void *))(mtx);                                                          // nn::os::LockMutex
    if (!(GR_FN(0x77efc8, uint32_t (*)(uint8_t *))(arc4gr_glslc()) & 1)) GR_FN(0x77ef14, void (*)(uint8_t *))(arc4gr_glslc());
    arc4gr_glslc_ver ver = (*(arc4gr_glslc_ver (**)(void))(arc4gr_glslc() + 0x28))();
    arc4gr_geti(A4GR_DEV(dev), 0x2f, &vmaj_lo); arc4gr_geti(A4GR_DEV(dev), 0x2e, &vmaj_hi);
    arc4gr_geti(A4GR_DEV(dev), 0x31, &vmin_lo); arc4gr_geti(A4GR_DEV(dev), 0x30, &vmin_hi);
    int32_t gmaj, gmin; memcpy(&gmaj, ver.b + 8, 4); memcpy(&gmin, ver.b + 0xc, 4);
    if (gmaj < vmaj_lo || gmaj > vmaj_hi || gmin < vmin_lo || gmin > vmin_hi) goto unlock;
    {
        uint8_t *c = (uint8_t *)co;
        if (!((*(uint8_t (**)(void *))(arc4gr_glslc() + 0x10))(c) & 1) || A4_I32(c, 0xd8) != 1) goto unlock;
        uint64_t f = (A4_U64(c, 0x20) & ~0x1ffffull) | (info[0] & 1u);
        A4_U64(c, 0x20) = f | 0x2214;
        uint64_t e = GR_FN(0x77efe0, uint64_t (*)(void))() & 1;
        f = A4_U64(c, 0x20);
        A4_U32(c, 0x30) = 0; A4_U32(c, 0x60) = 0; A4_U64(c, 0x58) = 0; A4_U64(c, 0x18) = 0;
        memset(strs, 0, sizeof strs); c[0xb8] = 0;
        A4_U64(c, 0x20) = (f & ~0x60000ull) | (e << 17); A4_U64(c, 0x28) = 0;
        A4_PTR(c, 0xa8) = (uint8_t *)src; A4_PTR(c, 0xb0) = (uint8_t *)stg;
        for (uint32_t s = 0; s < 6; s++) {
            uint8_t *p = GR_FN(0x77cb60, stage_t)(info, s); if (!p) continue;
            uint8_t k = c[0xb8], *str = (uint8_t *)strs + 0x18 * (uint64_t)k;
            GR_FN(0x32a4510, void *(*)(void *, const void *, uint64_t))(str, A4_PTR(p, 8), (uint64_t)A4_U32(p, 0));   // std::string::assign(ptr, size)
            k = c[0xb8]; str = (uint8_t *)strs + 0x18 * (uint64_t)k;
            src[k] = (str[0] & 1) ? (const char *)A4_PTR(str, 0x10) : (const char *)str + 1;
            stg[k] = GR_FN(0x77c018, uint32_t (*)(uint32_t))(s);
            c[0xb8] = (uint8_t)(c[0xb8] + 1);
        }
        int ok = (*(uint8_t (**)(void *))(arc4gr_glslc() + 0x20))(c) & 1;
        res = 3;
        if (ok) {
            uint8_t *rs = A4_PTR(c, 0), *cs = A4_PTR(rs, 0);
            if (!cs[0xd] && cs[0xc]) {
                uint8_t *blk = GR_FN(0x2779850, uint8_t *(*)(uint64_t))(0x190);
                A4_PTR(o, 0xd8) = blk; A4_U64(blk, 0x108) = 0; A4_U64(blk, 0x110) = 0;
                uint8_t *out = A4_PTR(rs, 8);
                uint8_t *cp = GR_FN(0x2779850, uint8_t *(*)(uint64_t))((uint64_t)A4_U32(out, 0x44));
                A4_PTR(blk, 0x110) = cp;
                if (cp) {
                    uint64_t sz[6] = { 0 }; const uint8_t *dp[6] = { 0 }; uint64_t tot = 0; int32_t nsec = 0;
                    GR_FN(0x32a23b0, void *(*)(void *, const void *, uint64_t))(cp, out, (uint64_t)A4_U32(out, 0x44));   // memcpy
                    A4_I32(blk, 0x178) = 0; A4_U64(blk, 0x180) = 0;
                    uint8_t *cpy = cp;
                    for (int64_t k = 0, off = 0; k < (int64_t)A4_I32(cpy, 0x4c); k++, off += 0x90) {
                        uint8_t *h = cpy + off; int32_t ty = A4_I32(h, 0x98);
                        if (ty == 3) { A4_PTR(blk, 0x188) = h + 0x90; continue; }
                        if (ty != 0) continue;
                        uint64_t csz = A4_U32(h, 0xc8); tot += csz; sz[nsec] = csz;
                        uint8_t *d = cpy + A4_U32(h, 0x94);
                        dp[nsec] = d + A4_U32(h, 0xc4);
                        A4_PTR(blk, 0x120 + 16 * (int64_t)nsec) = d + A4_U32(h, 0xc0);
                        nsec++; A4_I32(blk, 0x178) = nsec;
                        uint64_t scr = A4_U32(h, 0xd0), cur = A4_U64(blk, 0x180);
                        cpy = A4_PTR(blk, 0x110);
                        tot = (tot + 0xff) & ~0xffull;
                        A4_U64(blk, 0x180) = cur < scr ? scr : cur;
                    }
                    uint64_t psz = (tot + 0x13ff) & ~0xfffull;
                    uint8_t *mem = GR_FN(0x2779850, uint8_t *(*)(uint64_t))(psz + 0x1000);
                    A4_PTR(blk, 0x100) = mem;
                    if (mem) {
                        uint8_t *w = (uint8_t *)(((uintptr_t)mem + 0xfff) & ~(uintptr_t)0xfff);
                        uint64_t pb[0x40 / 8];
                        A4_PTR(blk, 0x108) = w;
                        for (int64_t k = 0; nsec >= 1 && k < (int64_t)A4_I32(blk, 0x178); k++) {
                            GR_FN(0x32a23b0, void *(*)(void *, const void *, uint64_t))(w, dp[k], sz[k]);
                            w = (uint8_t *)(((uintptr_t)w + sz[k] + 0xff) & ~(uintptr_t)0xff);
                        }
                        NVNCALL(0x42a5fc8, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(pb, A4GR_DEV(dev));
                        NVNCALL(0x42a5fd0, nvnMemoryPoolBuilderSetDefaults, void (*)(void *))(pb);
                        NVNCALL(0x42a5fe0, nvnMemoryPoolBuilderSetFlags, void (*)(void *, int32_t))(pb, 0x61);
                        NVNCALL(0x42a5fd8, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(pb, A4_PTR(blk, 0x108), psz);
                        NVNCALL(0x42a6008, nvnMemoryPoolInitialize, uint8_t (*)(void *, const void *))(blk, pb);
                        uint64_t ga = NVNCALL(0x42a6038, nvnMemoryPoolGetBufferAddress, uint64_t (*)(void *))(blk);
                        uint64_t so = 0;
                        for (int64_t k = 0; k < (int64_t)A4_I32(blk, 0x178); k++) {
                            A4_U64(blk, 0x118 + 16 * k) = so + ga;
                            so = (sz[k] + (so | 0xff)) & ~0xffull;
                        }
                        res = 0;
                    }
                }
            }
        }
        for (int k = 5; k >= 0; k--) arc4gr_str_free((uint8_t *)strs + 0x18 * k);
        (*(void (**)(void *))(arc4gr_glslc() + 0x18))(c);
        if (res == 0) {
            uint8_t *blk = A4_PTR(o, 0xd8);
            uint8_t r = NVNCALL(0x42a5fb0, nvnProgramSetShaders, uint8_t (*)(void *, int32_t, const void *))(A4_PTR(o, 8), A4_I32(blk, 0x178), blk + 0x118);
            res = r == 1 ? 0 : 3;
        }
    }
unlock:
    GR_FN(0x32a3100, void (*)(void *))(mtx);                                                          // nn::os::UnlockMutex
    return res;
}
int32_t arc4_gr_shader_init(uint8_t *o, uint8_t *dev, uint8_t *info) {
    typedef uint8_t *(*stage_t)(uint8_t *, uint32_t);
    A4_PTR(o, 8) = o + 0x10; o[1] = info[0];
    NVNCALL(0x42a5f98, nvnProgramInitialize, uint8_t (*)(void *, void *))(o + 0x10, A4GR_DEV(dev));
    uint8_t ty = info[1];
    if (ty == 2) {
        int32_t r = arc4gr_shader_source(o, dev, info);
        if (r) return r;
    } else if (ty != 0) {
        return 1;
    } else if (!(info[0] & 2)) {
        uint64_t sd[6 * 2]; int32_t n = 0;
        for (uint32_t s = 0; s < 6; s++) {
            uint8_t *p = GR_FN(0x77cb60, stage_t)(info, s);
            if (p) { sd[2 * n] = A4_U64(p, 0); sd[2 * n + 1] = A4_U64(p, 8); n++; }
        }
        if (!(NVNCALL(0x42a5fb0, nvnProgramSetShaders, uint8_t (*)(void *, int32_t, const void *))(A4_PTR(o, 8), n, sd))) return 3;
    } else {
        uint64_t sd[6 * 3]; int32_t n = 0;
        typedef void *(*cpy_t)(void *, const void *, uint64_t);
        for (uint32_t s = 0; s < 6; s++) {
            uint8_t *p = GR_FN(0x77cb60, stage_t)(info, s); if (!p) continue;
            sd[3 * n] = A4_U64(p, 0); sd[3 * n + 1] = A4_U64(p, 8); sd[3 * n + 2] = A4_U64(p, 0x30);
            uint8_t *pl = A4_PTR(p, 0x20); n++;
            if (!pl) continue;
            uint8_t *h = A4_PTR(pl, 0), *ctl = A4_PTR(p, 8);
            GR_FN(0x32a23b0, cpy_t)(ctl, h, (uint64_t)(int64_t)A4_I32(h, 0x14));
            if (A4_PTR(pl, 8)) GR_FN(0x32a23b0, cpy_t)(ctl + (int64_t)A4_I32(h, 0x14), A4_PTR(pl, 8), (uint64_t)(int64_t)A4_I32(h, 0x18));
            if (A4_PTR(pl, 0x20)) GR_FN(0x32a23b0, cpy_t)(ctl + (int64_t)A4_I32(h, 0x20), A4_PTR(pl, 0x20), (uint64_t)(int64_t)A4_I32(h, 0x1c));
            if (A4_PTR(pl, 0x10)) GR_FN(0x32a23b0, cpy_t)(ctl + (int64_t)A4_I32(h, 0x6f0), A4_PTR(pl, 0x10), (uint64_t)(int64_t)A4_I32(h, 0x6f4));
            if (A4_PTR(pl, 0x18)) GR_FN(0x32a23b0, cpy_t)(ctl + (int64_t)A4_I32(h, 0x7c8), A4_PTR(pl, 0x18), (uint64_t)(int64_t)A4_I32(h, 0x7cc));
            if (A4_PTR(pl, 0x28)) GR_FN(0x32a23b0, cpy_t)(ctl + (int64_t)A4_I32(h, 0x7e8), A4_PTR(pl, 0x28), (uint64_t)(int64_t)A4_I32(h, 0x7ec));
        }
        if (!(NVNCALL(0x42a5fb8, nvnProgramSetShadersExt, uint8_t (*)(void *, int32_t, const void *))(A4_PTR(o, 8), n, sd))) return 3;
        if (info[0] & 2) A4_U64(o, 0xd0) = A4_U64(info, 0x78);
    }
    if (!(info[0] & 1)) A4_U32(o, 4) = GR_FN(0x77cb60, stage_t)(info, 5) ? 0x20 : 0x1f;
    o[1] &= 0xfb; o[0] = 1;
    return 0;
}
// main+0x77d828 ShaderImpl::Finalize: nvnProgramFinalize(o+8); the compiled block o+0xd8: its pool finalized and its storage freed (main+0x27798b0) when +0x100,
//   +0x100 / +0x108 = 0; the output copy +0x110 freed, = 0; +0x188 = 0; the block freed, o+0xd8 = 0; o+8 = 0, o[0] = 0
void arc4_gr_shader_finalize(uint8_t *o) {
    NVNCALL(0x42a5fa0, nvnProgramFinalize, void (*)(void *))(A4_PTR(o, 8));
    uint8_t *b = A4_PTR(o, 0xd8);
    A4_PTR(o, 8) = NULL;
    if (b) {
        typedef void (*free_t)(void *);
        if (A4_PTR(b, 0x100)) {
            NVNCALL(0x42a6018, nvnMemoryPoolFinalize, void (*)(void *))(b);
            GR_FN(0x27798b0, free_t)(A4_PTR(b, 0x100));
            A4_U64(b, 0x100) = 0; A4_U64(b, 0x108) = 0;
        }
        if (A4_PTR(b, 0x110)) { GR_FN(0x27798b0, free_t)(A4_PTR(b, 0x110)); A4_U64(b, 0x110) = 0; }
        A4_U64(b, 0x188) = 0;
        GR_FN(0x27798b0, free_t)(A4_PTR(o, 0xd8));
        A4_U64(o, 0xd8) = 0;
    }
    o[0] = 0;
}

// main+0x77dddc RasterizerStateImpl::Initialize(o, device, info): the polygon state o+0 (SetDefaults; CullFace main+0x77c06c([2]), FrontFace main+0x77bfe8([1]),
//   PolygonMode main+0x77bff8([0])); o+0x20 = (float) depth bias [0xc], +0x24 = slope [0x10], +0x28 = clamp [8]; PolygonOffsetEnables 7 when any is nonzero, else 0;
//   o+0x1c = sample mask [0x1c]; the multisample state o+4 (SetDefaults, MultisampleEnable [4] bit 1, Samples [0x18] when over 1 else 0, AlphaToCoverage [0x1a]
//   bit 0); o[0x2d] bits: 0 = [4] bit 1, 1 = no [4] bit 2, 2 = no [4] bit 0, 3 = [6] == 1 (stored one at a time); o[0x2c] = 1
void arc4_gr_rasterizer_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef void (*seti_t)(void *, int32_t);
    uint8_t *ms = o + 4;
    NVNCALL(0x42a66e8, nvnPolygonStateSetDefaults, void (*)(void *))(o);
    NVNCALL(0x42a66f0, nvnPolygonStateSetCullFace, seti_t)(o, GR_FN(0x77c06c, int32_t (*)(uint32_t))(info[2]));
    NVNCALL(0x42a66f8, nvnPolygonStateSetFrontFace, seti_t)(o, GR_FN(0x77bfe8, int32_t (*)(uint32_t))(info[1]));
    NVNCALL(0x42a6700, nvnPolygonStateSetPolygonMode, seti_t)(o, GR_FN(0x77bff8, int32_t (*)(uint32_t))(info[0]));
    int32_t bias = A4_I32(info, 0xc);
    A4_F32(o, 0x20) = (float)bias;
    float slope = A4_F32(info, 0x10); A4_F32(o, 0x24) = slope;
    float clamp = A4_F32(info, 8); A4_F32(o, 0x28) = clamp;
    int en = !(clamp == 0.0f && slope == 0.0f && bias == 0);
    NVNCALL(0x42a6708, nvnPolygonStateSetPolygonOffsetEnables, seti_t)(o, en ? 7 : 0);
    A4_U32(o, 0x1c) = A4_U32(info, 0x1c);
    NVNCALL(0x42a6630, nvnMultisampleStateSetDefaults, void (*)(void *))(ms);
    NVNCALL(0x42a6638, nvnMultisampleStateSetMultisampleEnable, seti_t)(ms, (info[4] >> 1) & 1);
    NVNCALL(0x42a6640, nvnMultisampleStateSetSamples, seti_t)(ms, info[0x18] > 1 ? info[0x18] : 0);
    NVNCALL(0x42a6648, nvnMultisampleStateSetAlphaToCoverageEnable, seti_t)(ms, info[0x1a] & 1);
    uint8_t f = o[0x2d];
    f = (A4_U16(info, 4) & 2) ? (uint8_t)(f | 1) : (uint8_t)(f & 0xfe); o[0x2d] = f;
    f = (A4_U16(info, 4) & 4) ? (uint8_t)(f & 0xfd) : (uint8_t)(f | 2); o[0x2d] = f;
    f = (A4_U16(info, 4) & 1) ? (uint8_t)(f & 0xfb) : (uint8_t)(f | 4); o[0x2d] = f;
    f = info[6] == 1 ? (uint8_t)(f | 8) : (uint8_t)(f & 0xf7); o[0x2d] = f;
    o[0x2c] = 1;
}

// main+0x77dfe0 BlendStateImpl::Initialize(o, device, info): o+0x10.. = the blend color [4..0x10]; the color state o+8 and channel mask state o+0xc SetDefaults;
//   o[0x25] = target count [0]; per target i (info +0x18: 32-byte target infos, [0] unless [2] bit 2 (independent)): ColorState BlendEnable(i, [0] bit 0); the blend
//   state o->[0] + 8 i: SetDefaults, BlendTarget(i), BlendFunc (main+0x77bfc8 of [1], [2], [4], [5]), BlendEquation (main+0x77bfb8 of [3], [6]); ChannelMask(i,
//   [7] bits 0..3); LogicOp main+0x77bfd8([1]) when [2] bit 3; o[0x24] = 1
void arc4_gr_blend_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef int32_t (*cv_t)(uint32_t);
    const uint8_t *ts = A4_PTR(info, 0x18);
    A4_U32(o, 0x10) = A4_U32(info, 4); A4_U32(o, 0x14) = A4_U32(info, 8); A4_U32(o, 0x18) = A4_U32(info, 0xc); A4_U32(o, 0x1c) = A4_U32(info, 0x10);
    uint8_t *bs = A4_PTR(o, 0), *cs = o + 8, *cm = o + 0xc;
    NVNCALL(0x42a65e0, nvnColorStateSetDefaults, void (*)(void *))(cs);
    NVNCALL(0x42a6618, nvnChannelMaskStateSetDefaults, void (*)(void *))(cm);
    o[0x25] = info[0];
    uint32_t n = info[0], fl = A4_U16(info, 2);
    for (uint64_t i = 0; n && i < n; ) {
        const uint8_t *t = ts + 32 * ((fl & 4) ? i : 0);
        NVNCALL(0x42a65e8, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, int32_t))(cs, (int32_t)i, t[0] & 1);
        NVNCALL(0x42a6568, nvnBlendStateSetDefaults, void (*)(void *))(bs);
        NVNCALL(0x42a6570, nvnBlendStateSetBlendTarget, void (*)(void *, int32_t))(bs, (int32_t)i);
        int32_t s1 = GR_FN(0x77bfc8, cv_t)(t[1]), d1 = GR_FN(0x77bfc8, cv_t)(t[2]), s2 = GR_FN(0x77bfc8, cv_t)(t[4]), d2 = GR_FN(0x77bfc8, cv_t)(t[5]);
        NVNCALL(0x42a6578, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(bs, s1, d1, s2, d2);
        int32_t e1 = GR_FN(0x77bfb8, cv_t)(t[3]), e2 = GR_FN(0x77bfb8, cv_t)(t[6]);
        NVNCALL(0x42a6580, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(bs, e1, e2);
        uint8_t m = t[7];
        NVNCALL(0x42a6620, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, int32_t, int32_t, int32_t, int32_t))(cm, (int32_t)i, m & 1, (m >> 1) & 1, (m >> 2) & 1, (m >> 3) & 1);
        n = info[0]; i++; bs += 8; fl = A4_U16(info, 2);
    }
    if (fl & 8) NVNCALL(0x42a65f0, nvnColorStateSetLogicOp, void (*)(void *, int32_t))(cs, GR_FN(0x77bfd8, cv_t)(info[1]));
    o[0x24] = 1;
}

// main+0x77e204 DepthStencilStateImpl::Initialize(o, device, info): o+0x1a = u16 [4]; SetDefaults; DepthTest / DepthWrite / StencilTest = [4] bits 0 / 1 / 2;
//   DepthFunc main+0x77bf88([0]); back (2): StencilFunc main+0x77bfa8([0x1b]), StencilOp main+0x77bf98 of [0x18..0x1a]; front (1): [0xb], [8..0xa]; o+0x10 = [0x1c],
//   +0x14 = [0xc], +8 = [1], +0xc = [2] (bytes as u32s); o[0x18] = 1
void arc4_gr_depth_stencil_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef int32_t (*cv_t)(uint32_t); typedef void (*seti_t)(void *, int32_t);
    typedef void (*sf_t)(void *, int32_t, int32_t); typedef void (*so_t)(void *, int32_t, int32_t, int32_t, int32_t);
    A4_U16(o, 0x1a) = A4_U16(info, 4);
    NVNCALL(0x42a6730, nvnDepthStencilStateSetDefaults, void (*)(void *))(o);
    NVNCALL(0x42a6738, nvnDepthStencilStateSetDepthTestEnable, seti_t)(o, info[4] & 1);
    NVNCALL(0x42a6740, nvnDepthStencilStateSetDepthWriteEnable, seti_t)(o, (info[4] >> 1) & 1);
    NVNCALL(0x42a6750, nvnDepthStencilStateSetStencilTestEnable, seti_t)(o, (info[4] >> 2) & 1);
    NVNCALL(0x42a6748, nvnDepthStencilStateSetDepthFunc, seti_t)(o, GR_FN(0x77bf88, cv_t)(info[0]));
    NVNCALL(0x42a6758, nvnDepthStencilStateSetStencilFunc, sf_t)(o, 2, GR_FN(0x77bfa8, cv_t)(info[0x1b]));
    int32_t a = GR_FN(0x77bf98, cv_t)(info[0x18]), b = GR_FN(0x77bf98, cv_t)(info[0x19]), c = GR_FN(0x77bf98, cv_t)(info[0x1a]);
    NVNCALL(0x42a6760, nvnDepthStencilStateSetStencilOp, so_t)(o, 2, a, b, c);
    NVNCALL(0x42a6758, nvnDepthStencilStateSetStencilFunc, sf_t)(o, 1, GR_FN(0x77bfa8, cv_t)(info[0xb]));
    a = GR_FN(0x77bf98, cv_t)(info[8]); b = GR_FN(0x77bf98, cv_t)(info[9]); c = GR_FN(0x77bf98, cv_t)(info[0xa]);
    NVNCALL(0x42a6760, nvnDepthStencilStateSetStencilOp, so_t)(o, 1, a, b, c);
    A4_U32(o, 0x10) = info[0x1c]; A4_U32(o, 0x14) = info[0xc]; A4_U32(o, 8) = info[1]; A4_U32(o, 0xc) = info[2];
    o[0x18] = 1;
}

// main+0x77e444 VertexStateImpl::Initialize(o, device, info, ShaderImpl * or NULL): o+4 = stream count [2]; o+0x18 = o->[0x10] + 8 count (the attribute states);
//   each stream i (8-byte states at o->[0x10], infos {int stride, int divisor} at info->[0x10]): SetDefaults, Stride, Divisor. A 256-bit nn::util::BitArray on the
//   stack (reset by main+0x32a4520). Each attribute (0x28-byte infos at info->[8], count u16 [0]): its location from the shader (main+0x77d8bc(shader, 0, 0, name
//   +0x10)) when it has a name and a shader is given, else s16 +2; negative: skipped; else the attribute state o->[0x18] + 4 loc: SetDefaults, Format(main+0x77bf1c(
//   +0xc), offset +8), StreamIndex(u16 +4), its bit set; the largest location kept. o+8 = largest + 1 (0 without attributes); then every unset location below it
//   gets SetDefaults (unless the largest is below the used count or negative); o[0] = 1
void arc4_gr_vertex_state_init(uint8_t *o, void *dev, const uint8_t *info, uint8_t *shader) {
    (void)dev;
    struct { uint64_t *buf; int32_t len; } ba; uint64_t bits[4];
    typedef void (*def_t)(void *);
    A4_U32(o, 4) = A4_U16(info, 2);
    uint8_t *st = A4_PTR(o, 0x10);
    A4_PTR(o, 0x18) = st + 8 * (uint64_t)A4_U16(info, 2);
    if (A4_U16(info, 2)) {
        for (uint64_t i = 0; ; i++) {
            uint8_t *s = st + 8 * i;
            const uint8_t *si = A4_PTR(info, 0x10);
            NVNCALL(0x42a67c0, nvnVertexStreamStateSetDefaults, def_t)(s);
            si += 0x10 * i;
            NVNCALL(0x42a67c8, nvnVertexStreamStateSetStride, void (*)(void *, int64_t))(s, (int64_t)A4_I32(si, 0));
            NVNCALL(0x42a67d0, nvnVertexStreamStateSetDivisor, void (*)(void *, int32_t))(s, A4_I32(si, 4));
            if (i + 1 >= A4_U16(info, 2)) break;
            st = A4_PTR(o, 0x10);
        }
    }
    ba.buf = bits; ba.len = 0x100; memset(bits, 0, sizeof bits);
    GR_FN(0x32a4520, void (*)(void *))(&ba);   // nn::util::BitArray::reset
    uint32_t cnt = A4_U16(info, 0); int32_t used = 0, hi = -1; uint32_t w9;
    if (cnt == 0) { w9 = 0; }
    else {
        for (uint64_t k = 0; k < cnt; ) {
            const uint8_t *a = A4_PTR(info, 8) + 0x28 * k; int32_t loc;
            if (shader && A4_PTR(a, 0x10)) loc = GR_FN(0x77d8bc, int32_t (*)(uint8_t *, int32_t, int32_t, const void *))(shader, 0, 0, A4_PTR(a, 0x10));
            else loc = (int16_t)A4_U16(a, 2);
            if (loc >= 0) {
                uint8_t *as = A4_PTR(o, 0x18) + 4 * (int64_t)loc;
                NVNCALL(0x42a6798, nvnVertexAttribStateSetDefaults, def_t)(as);
                int32_t fmt = GR_FN(0x77bf1c, int32_t (*)(uint32_t))(A4_U32(a, 0xc));
                NVNCALL(0x42a67a0, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t))(as, fmt, (int64_t)A4_U32(a, 8));
                NVNCALL(0x42a67a8, nvnVertexAttribStateSetStreamIndex, void (*)(void *, int32_t))(as, A4_U16(a, 4));
                ba.buf[(uint32_t)loc >> 6] |= 1ull << ((uint32_t)loc & 63);
                if (hi < loc) hi = loc;
                used++;
                cnt = A4_U16(info, 0);
            } else if (shader) cnt = A4_U16(info, 0);
            k++;
        }
        w9 = (cnt & 0xffff) ? (uint32_t)(hi + 1) : 0;
    }
    A4_U32(o, 8) = w9;
    if (!(hi < used) && hi >= 0) {
        uint32_t n = (uint32_t)(hi + 1);
        for (uint64_t i = 0; i != n; i++)
            if (!(ba.buf[i >> 6] & (1ull << (i & 63)))) NVNCALL(0x42a6798, nvnVertexAttribStateSetDefaults, def_t)(A4_PTR(o, 0x18) + 4 * i);
    }
    o[0] = 1;
}

// main+0x77e978 TextureImpl's storage alignment (DeviceImpl *, TextureInfo *): a texture builder (0x80 on the stack): SetDevice, main+0x77c39c,
//   nvnTextureBuilderGetStorageAlignment
uint64_t arc4_gr_texture_alignment(uint8_t *dev, const uint8_t *info) {
    uint64_t b[0x80 / 8];
    NVNCALL(0x42a6168, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    GR_FN(0x77c39c, void (*)(void *, const uint8_t *))(b, info);
    return NVNCALL(0x42a61e8, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(b);
}
// main+0x77e9d4 TextureImpl's storage size and alignment (u64 *size, u64 *align, DeviceImpl *, TextureInfo *): the same builder; *size = GetStorageSize,
//   *align = GetStorageAlignment
void arc4_gr_texture_size(uint64_t *size, uint64_t *align, uint8_t *dev, const uint8_t *info) {
    uint64_t b[0x80 / 8];
    NVNCALL(0x42a6168, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    GR_FN(0x77c39c, void (*)(void *, const uint8_t *))(b, info);
    *size = NVNCALL(0x42a61e0, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(b);
    *align = NVNCALL(0x42a61e8, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(b);
}
// main+0x77ea9c TextureImpl::Initialize(o, DeviceImpl *, TextureInfo *, MemoryPoolImpl *, offset, size): the builder (SetDevice, main+0x77c39c, SetStorage(pool,
//   offset)); main+0x77ef00 (an empty function) when the info's +0x10 bit 5; o+8 = o+0x10, nvnTextureInitialize(o+0x10, builder); o[1] bit 0 cleared, o[0] = 1
void arc4_gr_texture_init(uint8_t *o, uint8_t *dev, const uint8_t *info, uint8_t *pool, int64_t offset, uint64_t size) {
    uint64_t b[0x80 / 8];
    NVNCALL(0x42a6168, nvnTextureBuilderSetDevice, void (*)(void *, void *))(b, A4GR_DEV(dev));
    GR_FN(0x77c39c, void (*)(void *, const uint8_t *))(b, info);
    NVNCALL(0x42a61f0, nvnTextureBuilderSetStorage, void (*)(void *, void *, int64_t))(b, A4GR_DEV(pool), offset);
    if (info[0x10] & 0x20) GR_FN(0x77ef00, void (*)(void *, uint8_t *, int64_t, uint64_t))(b, pool, offset, size);
    A4_PTR(o, 8) = o + 0x10;
    NVNCALL(0x42a6330, nvnTextureInitialize, uint8_t (*)(void *, const void *))(o + 0x10, b);
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x77eb6c TextureImpl::Finalize: nvnTextureFinalize(o+8), o+8 = 0, o[0] = 0
void arc4_gr_texture_finalize(uint8_t *o) {
    NVNCALL(0x42a6340, nvnTextureFinalize, void (*)(void *))(A4_PTR(o, 8));
    A4_PTR(o, 8) = NULL; o[0] = 0;
}

// main+0x77ebc0 TextureViewImpl::Initialize(o, device, TextureViewInfo *): o+8 = the texture's NVN texture (info->[0x30]->[8]), o+0x10 = o+0x18 (the view);
//   SetDefaults, Levels(u16 [0x10], u16 [0x12]), Layers([0x20], [0x24]) unless [0] == 2, Format via main+0x77ef04(view, main+0x77bec0([4]), texture), Swizzle
//   (table main+0x39753e8 of [8..0xb]), DepthStencilMode([1] != 0), Target main+0x77bf78([0]); o[1] bit 0 cleared, o[0] = 1
void arc4_gr_texture_view_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef void (*seti_t)(void *, int32_t); typedef void (*set2_t)(void *, int32_t, int32_t);
    A4_U64(o, 8) = A4_U64(A4_PTR(info, 0x30), 8); A4_PTR(o, 0x10) = o + 0x18;
    NVNCALL(0x42a62c0, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL(0x42a62c8, nvnTextureViewSetLevels, set2_t)(A4_PTR(o, 0x10), A4_U16(info, 0x10), A4_U16(info, 0x12));
    if (info[0] != 2) NVNCALL(0x42a62d0, nvnTextureViewSetLayers, set2_t)(A4_PTR(o, 0x10), A4_I32(info, 0x20), A4_I32(info, 0x24));
    uint8_t *v = A4_PTR(o, 0x10);
    int32_t fmt = GR_FN(0x77bec0, int32_t (*)(int32_t))(A4_I32(info, 4));
    GR_FN(0x77ef04, void (*)(void *, int32_t, void *))(v, fmt, A4_PTR(o, 8));
    const int32_t *sw = (const int32_t *)A4_GV(0x39753e8);
    NVNCALL(0x42a62e0, nvnTextureViewSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(A4_PTR(o, 0x10), sw[info[8]], sw[info[9]], sw[info[0xa]], sw[info[0xb]]);
    NVNCALL(0x42a62e8, nvnTextureViewSetDepthStencilMode, seti_t)(A4_PTR(o, 0x10), info[1] != 0);
    v = A4_PTR(o, 0x10);
    NVNCALL(0x42a62f0, nvnTextureViewSetTarget, seti_t)(v, GR_FN(0x77bf78, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x77ed20 ColorTargetViewImpl::Initialize(o, device, ColorTargetViewInfo *): o+8 = info->[0x18]->[8], o+0x10 = o+0x18; SetDefaults, Levels(u16 [2], 1),
//   Layers([8], [0xc]), Format main+0x77bec0([4]), Target main+0x77bf78([0]); o[1] bit 0 cleared, o[0] = 1
void arc4_gr_color_target_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef void (*seti_t)(void *, int32_t); typedef void (*set2_t)(void *, int32_t, int32_t);
    A4_U64(o, 8) = A4_U64(A4_PTR(info, 0x18), 8); A4_PTR(o, 0x10) = o + 0x18;
    NVNCALL(0x42a62c0, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL(0x42a62c8, nvnTextureViewSetLevels, set2_t)(A4_PTR(o, 0x10), A4_U16(info, 2), 1);
    NVNCALL(0x42a62d0, nvnTextureViewSetLayers, set2_t)(A4_PTR(o, 0x10), A4_I32(info, 8), A4_I32(info, 0xc));
    uint8_t *v = A4_PTR(o, 0x10);
    NVNCALL(0x42a62d8, nvnTextureViewSetFormat, seti_t)(v, GR_FN(0x77bec0, int32_t (*)(int32_t))(A4_I32(info, 4)));
    v = A4_PTR(o, 0x10);
    NVNCALL(0x42a62f0, nvnTextureViewSetTarget, seti_t)(v, GR_FN(0x77bf78, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x77ee20 DepthStencilViewImpl::Initialize: the same without a format (Levels(u16 [2], 1), Layers([8], [0xc]), Target)
void arc4_gr_depth_target_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev; typedef void (*set2_t)(void *, int32_t, int32_t);
    A4_U64(o, 8) = A4_U64(A4_PTR(info, 0x18), 8); A4_PTR(o, 0x10) = o + 0x18;
    NVNCALL(0x42a62c0, nvnTextureViewSetDefaults, void (*)(void *))(o + 0x18);
    NVNCALL(0x42a62c8, nvnTextureViewSetLevels, set2_t)(A4_PTR(o, 0x10), A4_U16(info, 2), 1);
    NVNCALL(0x42a62d0, nvnTextureViewSetLayers, set2_t)(A4_PTR(o, 0x10), A4_I32(info, 8), A4_I32(info, 0xc));
    uint8_t *v = A4_PTR(o, 0x10);
    NVNCALL(0x42a62f0, nvnTextureViewSetTarget, void (*)(void *, int32_t))(v, GR_FN(0x77bf78, int32_t (*)(uint32_t))(info[0]));
    o[1] &= 0xfe; o[0] = 1;
}
// main+0x77ef04 a texture view's format (view, format, texture: unused) (a leaf: ADRP first, after the RET at +0x77ef00, 16 bytes): nvnTextureViewSetFormat (tail call)
void arc4_gr_view_set_format(void *view, int32_t fmt, void *tex) {
    (void)tex; NVNCALL(0x42a62d8, nvnTextureViewSetFormat, void (*)(void *, int32_t))(view, fmt);
}

// main+0x176ce0 the game's 32x32x32 colour lookup texture (o, DeviceImpl *, allocator): TextureInfo (0x40, sp+0x60: main+0x776d98 defaults; [1] = 3, [0xc] = 0xb01,
//   [0x10] [0x14] [0x18] [0x1c] = 0x20) and MemoryPoolInfo (0x10, sp+0x40: main+0x776bb0 defaults, flags 0x24); main+0x77e9d4 -> o+0x248 = size, align; o+0x258 =
//   size + align rounded to main+0x778470(device, pool info); memory main+0x171680(o+0x258, main+0x778468(device, pool info)) -> o+0x250, the pool info's memory and
//   size; the pool main+0x778498(o, ...); o+0x240 = memory + align. 0x20000 bytes from allocator->vt[0x10](0x20000, 0x80) filled from main+0x38d017a (3 bytes per
//   texel, each ^ 0x80, as 0xff BGR); u16 [6] = 1; texture main+0x77ea9c(o+0x168, device, info, o, align, o+0x248); view (sp: main+0x776dc8 defaults, [0] = 2,
//   [4] = 0xb01, [0x30] = o+0x168) main+0x77ebc0(o+0x120, ...); nvnTextureWriteTexels(o->[0x170], NULL, {0, 0, 0, 32, 32, 32}, texels), FlushTexels; vt[0x18](texels)
void arc4_gr_lut_texture_init(uint8_t *o, uint8_t *dev, uint8_t *alloc) {
    uint64_t ti[0x40 / 8], mi[0x20 / 8], vi[0x40 / 8]; uint64_t align;
    memset(ti, 0, sizeof ti);
    GR_FN(0x776d98, void (*)(void *))(ti);
    uint8_t *t = (uint8_t *)ti, *m = (uint8_t *)mi, *v = (uint8_t *)vi;
    A4_U32(t, 0x14) = 0x20; A4_U32(t, 0x18) = 0x20; A4_U32(t, 0x1c) = 0x20;
    mi[2] = 0; mi[3] = 0; t[1] = 3; A4_U32(t, 0xc) = 0xb01; A4_U32(t, 0x10) = 0x20;
    mi[0] = 0; mi[1] = 0;
    GR_FN(0x776bb0, void (*)(void *))(mi);
    A4_U32(m, 0) = 0x24;
    GR_FN(0x77e9d4, void (*)(uint64_t *, uint64_t *, uint8_t *, const uint8_t *))((uint64_t *)(o + 0x248), &align, dev, t);
    uint64_t sz = A4_U64(o, 0x248) + align;
    A4_U64(o, 0x258) = sz;
    uint64_t pa = GR_FN(0x778470, uint64_t (*)(uint8_t *, void *))(dev, mi);
    sz = (sz + pa - 1) & (0 - pa);
    A4_U64(o, 0x258) = sz;
    uint64_t gr = GR_FN(0x778468, uint64_t (*)(uint8_t *, void *))(dev, mi);
    uint8_t *mem = GR_FN(0x171680, uint8_t *(*)(uint64_t, uint64_t))(sz, gr);
    uint64_t psz = A4_U64(o, 0x258);
    A4_PTR(o, 0x250) = mem; A4_PTR(m, 8) = mem; A4_U32(m, 4) = (uint32_t)psz;
    GR_FN(0x778498, void (*)(uint8_t *, uint8_t *, uint8_t *))(o, dev, m);
    A4_U64(o, 0x240) = A4_U64(o, 0x250) + align;
    uint8_t *tx = A4_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, 0x20000, 0x80);
    const uint8_t *src = A4_GV(0x38d017a); int32_t si = 0;
    for (uint64_t z = 0; z < 0x20; z++)
        for (uint64_t y = 0; y < 0x20; y++)
            for (uint64_t x = 0; x < 0x80; x += 4) {
                const uint8_t *p = src + (int64_t)si; si += 3;
                uint32_t px = ((uint32_t)(p[1] ^ 0x80) << 8) | ((uint32_t)(p[0] ^ 0x80) << 16) | (uint32_t)(p[2] ^ 0x80) | 0xff000000u;
                A4_U32(tx, z * 0x1000 + y * 0x80 + x) = px;
            }
    A4_U16(t, 6) = 1;
    GR_FN(0x77ea9c, void (*)(uint8_t *, uint8_t *, const uint8_t *, uint8_t *, uint64_t, uint64_t))(o + 0x168, dev, t, o, align, A4_U64(o, 0x248));
    memset(vi, 0, sizeof vi);
    GR_FN(0x776dc8, void (*)(void *))(vi);
    v[0] = 2; A4_PTR(v, 0x30) = o + 0x168; A4_U32(v, 4) = 0xb01;
    GR_FN(0x77ebc0, void (*)(uint8_t *, uint8_t *, const uint8_t *))(o + 0x120, dev, v);
    vi[0] = 0; vi[1] = 0x2000000000ull; vi[2] = 0x2000000020ull;   // NVNcopyRegion {0, 0, 0, 32, 32, 32}
    NVNCALL(0x42a63c8, nvnTextureWriteTexels, void (*)(void *, const void *, const void *, const void *))(A4_PTR(o, 0x170), NULL, vi, tx);
    NVNCALL(0x42a63e8, nvnTextureFlushTexels, void (*)(void *, const void *, const void *))(A4_PTR(o, 0x170), NULL, vi);
    A4_VFN(alloc, 0x18, void (*)(void *, void *))(alloc, tx);
}

// main+0x18ed60 / 0x18ed80 / 0x18eda0 the game's debug labels (leaves: ADRP first, after UDF padding): nvnMemoryPoolSetDebugLabel(o->[0]), nvnBufferSetDebugLabel(
//   o->[8]), nvnSamplerSetDebugLabel(o->[8]) (tail calls)
void arc4_gr_pool_label(uint8_t *o, const char *l) { NVNCALL(0x42a6010, nvnMemoryPoolSetDebugLabel, void (*)(void *, const char *))(A4_PTR(o, 0), l); }
void arc4_gr_buffer_label(uint8_t *o, const char *l) { NVNCALL(0x42a6118, nvnBufferSetDebugLabel, void (*)(void *, const char *))(A4_PTR(o, 8), l); }
void arc4_gr_sampler_label(uint8_t *o, const char *l) { NVNCALL(0x42a6500, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(A4_PTR(o, 8), l); }
