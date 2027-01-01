// The game renderer for Legends: Arceus 1.1.1, part 3: Game Freak's NVN object lifetimes, queue, window, sync, present and submit (and the SDK's nn::gfx 11.4
//   users), each a host version doing exactly what the game's did, read from the instructions (Ghidra arceus_main.elf, address = main + 0x100000).
//   Every NVN call is NVNCALL (DM_GR=2: the host's nvn<name>; else the game's own pointer: GF's table entry at main+0x42f0030 + 8 x (index in names.txt, 0..522),
//   main+0x42f1088 nvnDeviceGetProcAddress, main+0x42f1090 nvnDeviceInitialize; or, for the SDK's nn::gfx code, its pointer variable (main+0x42a5ce8.., the
//   targets of the GOT entries main+0x4278650.. that main+0x778570 nvnLoadCProcs fills)). Helpers copied from gr_api_arc2.c under arc3_ names.
#include "gr.h"
#include "gr_cl.h"
#include <string.h>
#include <pthread.h>

void *gr_nvn_put(void *cb, uint16_t op, uint32_t payload);

#define A3_U8(p, o)  (*(uint8_t *)((uint8_t *)(p) + (o)))
#define A3_U16(p, o) (*(uint16_t *)((uint8_t *)(p) + (o)))
#define A3_U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define A3_I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define A3_U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define A3_F32(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define A3_PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define A3_VFN(o, off, type) ((type)(*(void **)(A3_PTR(o, 0) + (off))))   // a virtual function of a C++ object (its vtable at +0)
#define A3_GV(off) ((uint8_t *)(g_gr_main + (off)))                         // main+off as a pointer (a global)

// a ring object's entry for this frame (the device's frame counter +0x98 -> +0x138 modulo the count at +0xa0, a mask for 1 or 2; resolved by main+0x2ac0470)
static __attribute__((unused)) uint8_t *arc3_ring(const uint8_t *obj) {
    uint64_t fc = A3_U64(A3_PTR(obj, 0x98), 0x138); uint32_t rn = A3_U32(obj, 0xa0);
    uint32_t i = rn <= 2 ? (uint32_t)(fc & (uint32_t)(rn - 1)) : (uint32_t)(fc - fc / rn * rn);
    return GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))((int64_t)(int32_t)i, obj + 0x58);
}
// a ring entry's object, or NULL when the entry is not valid ({u8 valid; obj *})
static __attribute__((unused)) uint8_t *arc3_obj(const uint8_t *e) { return e[0] ? A3_PTR(e, 8) : NULL; }

// nn::os (the SDK's, through main's PLT): GetCurrentThread main+0x32a3c30, WaitLightEvent +0x32a4540, SignalLightEvent +0x32a4550; the game's 64-bit lock word idiom
//   (a CAS of 0 to the current thread, waiting on the light event while held; release: store 0, signal)
static __attribute__((unused)) void arc3_lock(uint8_t *word, uint8_t *ev) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    for (;;) {
        uint64_t exp = 0;
        if (__atomic_compare_exchange_n((uint64_t *)word, &exp, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        GR_FN(0x32a4540, void (*)(void *))(ev);
    }
}
static __attribute__((unused)) void arc3_unlock(uint8_t *word, uint8_t *ev) { __atomic_store_n((uint64_t *)word, 0, __ATOMIC_RELEASE); GR_FN(0x32a4550, void (*)(void *))(ev); }
// the 128-bit variant (ldaxp / stxp: a {thread, 0} pair at word, both halves 0 when free)
static __attribute__((unused)) void arc3_lock128(uint8_t *word, uint8_t *ev) {
    uint64_t me = (uint64_t)(uintptr_t)GR_FN(0x32a3c30, void *(*)(void))();
    for (;;) {
        unsigned __int128 exp = 0, nv = (unsigned __int128)me;
        if (__atomic_compare_exchange_n((unsigned __int128 *)word, &exp, nv, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        GR_FN(0x32a4540, void (*)(void *))(ev);
    }
}

// the guest's tpidr_el0 (its ELF TLS block): the value the game's patched `mrs xN, tpidr_el0` reads (dm/host/loader.c dm_slot_set, slot KTLS)
extern pthread_key_t g_keytls;
static __attribute__((unused)) uint8_t *arc3_guest_tp(void) {
#ifdef __ANDROID__
    uint64_t *tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    return (uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)tp[2])[1 + 1];   // (the slot block in bionic's application slot; entry 1 + DM_SLOT_KTLS)
#else
    return (uint8_t *)pthread_getspecific(g_keytls);
#endif
}
// the thread-local deferral block (tp+0x80078): its flag byte tp+0x38d488 set once, with the pair tp+0x38d478 zeroed and __cxa_thread_atexit(main+0x2acbe54,
//   tp+0x80078, main+0x401a000); its count is the int at tp+0x38d480
static __attribute__((unused)) uint8_t *arc3_tls_block(void) {
    uint8_t *tp = arc3_guest_tp();
    if (!tp[0x38d488]) {
        tp[0x38d488] = 1; memset(tp + 0x38d478, 0, 16);
        GR_FN(0x32a4530, int (*)(void *, void *, void *))(g_gr_main + 0x2acbe54, tp + 0x80078, g_gr_main + 0x401a000);   // __cxa_thread_atexit
    }
    return tp;
}
// Game Freak's allocator free, as inlined everywhere: alloc->vt[0xc0]() bit 0 asks for the thread's deferral check; while the count is 1 or more the free is
//   deferred (main+0x2acc824(alloc, p, size, align)); else alloc->vt[0x18](alloc, p, size, align)
static __attribute__((unused)) void arc3_free(uint8_t *alloc, void *p, uint64_t size, uint64_t align) {
    if (A3_VFN(alloc, 0xc0, uint32_t (*)(void *))(alloc) & 1) {
        uint8_t *tp = arc3_tls_block();
        if (A3_I32(tp, 0x38d480) >= 1) { GR_FN(0x2acc824, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    }
    A3_VFN(alloc, 0x18, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align);
}
// alloc->vt[0x10](size, align); NULL: alloc->vt[0xb8]() (out of memory), and the NULL is used
static __attribute__((unused)) uint8_t *arc3_alloc(uint8_t *alloc, uint64_t size, uint64_t align) {
    uint8_t *p = A3_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, align);
    if (!p) A3_VFN(alloc, 0xb8, void (*)(void *))(alloc);
    return p;
}
// a reference on a shared object (its count at +0x50): taken; dropped with obj->vt[0x10]() at zero
static __attribute__((unused)) void arc3_ref(uint8_t *o) { __atomic_add_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL); }
static __attribute__((unused)) void arc3_drop(uint8_t *o) { if (o && __atomic_sub_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL) == 0) A3_VFN(o, 0x10, void (*)(void *))(o); }
// a 32-byte {?, refcounted object, ?, ?} element's destructor, as inlined (main+0x2a9f8d0..): obj->vt[0x30](obj, e); the object word reread BEFORE the first two
//   words are cleared, and that object dropped; then the (now cleared) object word reread, +0x10 = -1, +0x18 = 0, dropped when set
static __attribute__((unused)) void arc3_elem_destroy(uint8_t *e) {
    uint8_t *o = A3_PTR(e, 8); if (!o) return;
    A3_VFN(o, 0x30, void (*)(void *, void *))(o, e);
    o = A3_PTR(e, 8);
    A3_U64(e, 0) = 0; A3_U64(e, 8) = 0;
    arc3_drop(o);
    o = A3_PTR(e, 8); A3_U64(e, 0x10) = ~0ull; A3_U64(e, 0x18) = 0;
    arc3_drop(o);
}
// the thread's allocator scope stack (the game's guarded static main+0x4279520 (guard) / +0x4279528 (TLS slot) / +0x4279530: on first use main+0x7a62a4(slot)
//   and __cxa_atexit-style registration main+0x250(+0x4279530 obj, slot, main+0x401a000); then nn::os::GetTlsValue(*slot) (main+0x32a3880) gives the stack: 16 entries
//   and a count at +0x80 (over 16: main+0x32a24d0, abort)). push: the entry, count + 1; returns the stack
static __attribute__((unused)) uint8_t *arc3_scope_stack(void) {
    uint8_t *guard = A3_PTR(A3_GV(0x4279520), 0);
    if (!(__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1)) {
        if (GR_FN(0x32a2e00, int (*)(void *))(guard)) {   // __cxa_guard_acquire
            uint8_t *slot = A3_PTR(A3_GV(0x4279528), 0);
            GR_FN(0x7a62a4, void (*)(void *))(slot);
            GR_FN(0x250, void (*)(void *, void *, void *))(A3_PTR(A3_GV(0x4279530), 0), slot, g_gr_main + 0x401a000);
            GR_FN(0x32a2e10, void (*)(void *))(guard);       // __cxa_guard_release
        }
    }
    return GR_FN(0x32a3880, uint8_t *(*)(uint32_t))(A3_U32(A3_PTR(A3_GV(0x4279528), 0), 0));
}
static __attribute__((unused)) uint8_t *arc3_scope_push(uint8_t *alloc) {
    uint8_t *s = arc3_scope_stack();
    uint64_t n = A3_U64(s, 0x80);
    if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
    A3_U64(s, 8 * n) = (uint64_t)(uintptr_t)alloc; A3_U64(s, 0x80) = A3_U64(s, 0x80) + 1;
    return s;
}
static __attribute__((unused)) void arc3_scope_pop(uint8_t *s) { A3_U64(s, 0x80) = A3_U64(s, 0x80) - 1; }

// ======== ports (one section per game function) ========

// ======== group cb ========

// ---------- group cb: Game Freak's command buffer objects (main+0x2a9e938 create, main+0x2aa0084 delete) ----------
// The 0x158-byte command buffer object (read from the instructions): +0x00..+0xa0 the NVNcommandBuffer, +0xa8/+0xb0/+0xb8 a vector of 32-byte elements
//   (begin / end / capacity) with its allocator at +0xc0, +0xc8 = 0x7ffffffffffffff, +0xd0 = 0, +0xd8 (u32) = 0, +0xe0/+0xe8/+0xf0 a second vector (allocator
//   +0xf8), +0x100 = 0x7ffffffffffffff, +0x108 = 0, +0x110 (u32) = 0, +0x118 = +0x120 = 0x400, +0x128/+0x130/+0x138 the create args {allocator, ?, NVNdevice},
//   +0x140 = 0, +0x148 (u8) = 0, +0x150 (u8) nvnCommandBufferInitialize succeeded.

// the 128-bit unlock (ldxp/stxp reads the pair, then an ldaxp / stlxp CAS loop stores {0, high half}), then SignalLightEvent (main+0x32a4550)
static void arc3cb_unlock128(uint8_t *word, uint8_t *ev) {
    unsigned __int128 *w = (unsigned __int128 *)word;
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(w, &old, old & ((unsigned __int128)~0ull << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    GR_FN(0x32a4550, void (*)(void *))(ev);
}
// the 32-byte element destructor as inlined here: obj = e+8; obj->vt[0x30](obj, e); the object word REREAD, then e+0 / e+8 cleared and the reread object
//   dropped (+0x50 count, vt[0x10] at zero); e+8 read again, +0x10 = -1, +0x18 = 0, that one dropped too. (Differs from arc3_elem_destroy, which drops after
//   clearing: the instructions load the object before the stp xzr, xzr.)
static void arc3cb_elem_destroy(uint8_t *e) {
    uint8_t *o = A3_PTR(e, 8); if (!o) return;
    A3_VFN(o, 0x30, void (*)(void *, void *))(o, e);
    o = A3_PTR(e, 8);
    A3_U64(e, 0) = 0; A3_U64(e, 8) = 0;
    arc3_drop(o);
    o = A3_PTR(e, 8); A3_U64(e, 0x10) = ~0ull; A3_U64(e, 0x18) = 0;
    arc3_drop(o);
}
// the thread's deferral count tp+0x38d480 decremented (the inlined end of main+0x2acbe58's scope); at zero main+0x2acc320() runs and tp+0x38d484 = 0
static void arc3cb_defer_leave(void) {
    uint8_t *tp = arc3_tls_block();
    int32_t c = A3_I32(tp, 0x38d480) - 1; A3_I32(tp, 0x38d480) = c;
    if (c == 0) {
        GR_FN(0x2acc320, void (*)(void))();
        tp = arc3_tls_block(); A3_U32(tp, 0x38d484) = 0;
    }
}
// a command buffer object destroyed (as inlined in both functions): main+0x2acbe58(scope, 0) on the stack; nvnCommandBufferFinalize when +0x150; main+0x2a8b0e8
//   (the +0xe0 vector); the +0xa8 vector's elements destroyed from the end, end = begin, its storage freed (cap - begin bytes, align 8, allocator +0xc0); the
//   object freed with the deleter d = {allocator, size, align}; then the deferral count left
static void arc3cb_destroy(uint8_t *o, const uint8_t *d) {
    uint64_t scope[4] = {0};
    GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL);
    if (A3_U8(o, 0x150)) NVNCALL(0x42f0b38, nvnCommandBufferFinalize, void (*)(void *))(o);
    GR_FN(0x2a8b0e8, void (*)(void *))(o + 0xe0);
    uint8_t *b = A3_PTR(o, 0xa8);
    if (b) {
        uint8_t *e = A3_PTR(o, 0xb0), *nb = b;
        if (e != b) {
            while (e != b) { e -= 0x20; arc3cb_elem_destroy(e); }
            nb = A3_PTR(o, 0xa8);
        }
        A3_PTR(o, 0xb0) = b;
        uint8_t *cap = A3_PTR(o, 0xb8), *al = A3_PTR(o, 0xc0);
        arc3_free(al, nb, (uint64_t)(cap - nb), 8);
    }
    uint8_t *al = A3_PTR(d, 0); uint64_t sz = A3_U64(d, 8), algn = A3_U64(d, 0x10);
    arc3_free(al, o, sz, algn);
    arc3cb_defer_leave();
}
// libc++'s hash bucket for h with bc buckets (power of two: h & (bc - 1); else h when below bc, h % bc otherwise)
static uint64_t arc3cb_bucket(uint64_t h, uint64_t bc, int pow2) { return pow2 ? (h & (bc - 1)) : (h < bc ? h : h % bc); }
// fcvtpu (round toward +inf to u64, saturating; NaN and negatives give 0)
static uint64_t arc3cb_fcvtpu(float f) {
    if (!(f > 0.0f)) return 0;
    if (f >= 18446744073709551616.0f) return ~0ull;
    return (uint64_t)__builtin_ceilf(f);
}

typedef struct { uint64_t ok; uint8_t *obj; } arc3cb_ret_t;   // returned in x0 / x1

// ---------- main+0x2a9e938 create a command buffer object (self = the device's +0x6100 object; args = {allocator (dev+8), dev+0x6098, NVNdevice (dev+0x10)}).
//   Under self's 128-bit lock (+0x80, light event +0x74): the object (0x158 bytes, align 8, args[0]->vt[0x10], no out-of-memory call) gets, inside an allocator
//   scope push of args[0], its fields, both vectors reserved to 2 elements (moves main+0x2a61974 / main+0x2aa04a8, split buffer main+0x2aa058c) and
//   nvnCommandBufferInitialize(obj, args[2]) -> +0x150; then (even when the allocation failed) the args at +0x128, the memory callback main+0x2a9f680 with obj as
//   its data, main+0x2a9f690(obj), main+0x2a9faf0(obj). self+0 = obj, and self's unordered_map<obj, unique_ptr> (buckets +8, count +0x10, first node +0x38,
//   node allocator +0x40, size +0x60, max load factor +0x68; 0x38-byte nodes {next, hash, key, value, deleter allocator, size, align}) gets obj as key and value
//   (insert with libc++'s rehash: main+0x2aa0808, next prime main+0x32a3660); a previous value is destroyed. Returns {1, self+0} ----------
arc3cb_ret_t arc3_cb_create(uint8_t *self, uint64_t *args) {
    arc3_lock128(self + 0x80, self + 0x74);
    uint8_t *a0 = (uint8_t *)(uintptr_t)args[0];
    uint8_t *obj = A3_VFN(a0, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(a0, 0x158, 8);
    uint8_t *dal = NULL; uint64_t dsz = 0, dalign = 0;   // the unique_ptr's deleter ([sp+0x10], x27, x26)
    if (obj) {
        uint8_t *s = arc3_scope_push(a0);
        uint8_t *al = (uint8_t *)(uintptr_t)args[0];
        dal = a0;
        A3_PTR(obj, 0xc0) = al;
        A3_U64(obj, 0xa8) = 0; A3_U64(obj, 0xb0) = 0; A3_U64(obj, 0xb8) = 0;
        A3_U32(obj, 0xd8) = 0;
        A3_U64(obj, 0xc8) = 0x7ffffffffffffffull; A3_U64(obj, 0xd0) = 0;
        A3_U64(obj, 0xf0) = 0; A3_U64(obj, 0xe0) = 0; A3_U64(obj, 0xe8) = 0;
        A3_PTR(obj, 0xf8) = al;
        A3_U32(obj, 0x110) = 0; A3_U64(obj, 0x140) = 0; A3_U8(obj, 0x148) = 0;
        A3_U64(obj, 0x100) = 0x7ffffffffffffffull; A3_U64(obj, 0x108) = 0;
        A3_U64(obj, 0x118) = 0x400; A3_U64(obj, 0x120) = 0x400;
        // vector +0xa8 reserved to 2 (0x40 bytes): elements moved backwards into the new storage, the old ones destroyed and freed
        uint8_t *buf = A3_VFN(al, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(al, 0x40, 8);
        if (!buf) { uint8_t *x = A3_PTR(obj, 0xc0); A3_VFN(x, 0xb8, void (*)(void *))(x); }
        uint8_t *ob = A3_PTR(obj, 0xa8), *oe = A3_PTR(obj, 0xb0), *nb = buf;
        if (oe != ob) {
            for (uint8_t *p = oe; p != ob; ) { nb -= 0x20; p -= 0x20; GR_FN(0x2a61974, void (*)(void *, void *, void *))(obj + 0xc0, nb, p); }
            ob = A3_PTR(obj, 0xa8); oe = A3_PTR(obj, 0xb0);
        } else oe = ob;
        A3_PTR(obj, 0xa8) = nb; A3_PTR(obj, 0xb0) = buf;
        uint8_t *ocap = A3_PTR(obj, 0xb8); A3_PTR(obj, 0xb8) = buf + 0x40;
        while (oe != ob) { oe -= 0x20; arc3cb_elem_destroy(oe); }
        if (ob) arc3_free(A3_PTR(obj, 0xc0), ob, (uint64_t)(ocap - ob), 8);
        // vector +0xe0 reserved to 2 when its capacity is 1 element or less (libc++ split buffer {first, begin, end, cap, &allocator} destroyed by main+0x2aa058c)
        if ((uint64_t)((int64_t)(A3_PTR(obj, 0xf0) - A3_PTR(obj, 0xe0)) >> 5) <= 1) {
            uint64_t n = (uint64_t)((int64_t)(A3_PTR(obj, 0xe8) - A3_PTR(obj, 0xe0)) >> 5);
            uint8_t *al2 = A3_PTR(obj, 0xf8);
            uint8_t *b2 = A3_VFN(al2, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(al2, 0x40, 8);
            if (!b2) { uint8_t *x = A3_PTR(obj, 0xf8); A3_VFN(x, 0xb8, void (*)(void *))(x); }
            uint8_t *mid = b2 + (n << 5), *ncap = b2 + 0x40, *nb2 = mid;
            uint64_t sb[5] = { (uint64_t)(uintptr_t)b2, (uint64_t)(uintptr_t)mid, (uint64_t)(uintptr_t)mid, (uint64_t)(uintptr_t)ncap, (uint64_t)(uintptr_t)(obj + 0xf8) };
            uint8_t *b = A3_PTR(obj, 0xe0), *e = A3_PTR(obj, 0xe8), *x8, *x23;
            if (e != b) {
                for (uint8_t *p = e; p != b; ) { nb2 -= 0x20; p -= 0x20; GR_FN(0x2aa04a8, void (*)(void *, void *, void *))(obj + 0xf8, nb2, p); }
                sb[1] = (uint64_t)(uintptr_t)nb2;
                x8 = A3_PTR(obj, 0xe0); x23 = A3_PTR(obj, 0xe8);
            } else x8 = x23 = b;
            A3_PTR(obj, 0xe0) = nb2; A3_PTR(obj, 0xe8) = mid;
            sb[1] = (uint64_t)(uintptr_t)x8; sb[2] = (uint64_t)(uintptr_t)x23;
            uint64_t oc = A3_U64(obj, 0xf0); A3_PTR(obj, 0xf0) = ncap;
            sb[3] = oc; sb[0] = (uint64_t)(uintptr_t)x8;
            GR_FN(0x2aa058c, void (*)(void *))(sb);
        }
        uint8_t ok = NVNCALL(0x42f0b30, nvnCommandBufferInitialize, uint8_t (*)(void *, void *))(obj, (void *)(uintptr_t)args[2]);
        A3_U8(obj, 0x150) = ok != 0;
        arc3_scope_pop(s);
        dsz = 0x158; dalign = 8;
    }
    // (with a failed allocation obj is NULL here and the game writes through it as well)
    A3_U64(obj, 0x128) = args[0]; A3_U64(obj, 0x130) = args[1]; A3_U64(obj, 0x138) = args[2];
    NVNCALL(0x42f0b48, nvnCommandBufferSetMemoryCallback, void (*)(void *, void *))(obj, g_gr_main + 0x2a9f680);
    NVNCALL(0x42f0b50, nvnCommandBufferSetMemoryCallbackData, void (*)(void *, void *))(obj, obj);
    GR_FN(0x2a9f690, void (*)(void *))(obj);
    GR_FN(0x2a9faf0, void (*)(void *))(obj);

    // self+0 = obj; then map[obj] (find, else insert a new node)
    A3_PTR(self, 0) = obj;
    const uint64_t key = (uint64_t)(uintptr_t)obj;
    uint64_t bc = A3_U64(self, 0x10), idx = 0;
    uint8_t *node = NULL;
    if (bc) {
        int pow2 = __builtin_popcountll(bc) <= 1;
        idx = arc3cb_bucket(key, bc, pow2);
        uint8_t *p = A3_PTR(A3_PTR(self, 8), 8 * idx);
        if (p) {
            for (p = A3_PTR(p, 0); p; p = A3_PTR(p, 0)) {
                uint64_t h = A3_U64(p, 8);
                if (h != key && arc3cb_bucket(h, bc, pow2) != idx) break;
                if (A3_U64(p, 0x10) == key) { node = p; break; }
            }
        }
    }
    if (!node) {
        uint8_t *na = A3_PTR(self, 0x40);
        node = A3_VFN(na, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(na, 0x38, 8);
        if (!node) { uint8_t *x = A3_PTR(self, 0x40); A3_VFN(x, 0xb8, void (*)(void *))(x); }
        uint8_t *sal = A3_PTR(self, 0x40);
        uint8_t *s = arc3_scope_stack();
        if (!s) {   // (this inlined copy checks GetTlsValue's result: no push when NULL)
            uint64_t k = A3_U64(self, 0);
            A3_U64(node, 0x30) = 0; A3_U64(node, 0x20) = 0; A3_U64(node, 0x28) = 0;
            A3_U64(node, 0x10) = k; A3_U64(node, 0x18) = 0;
        } else {
            uint64_t n = A3_U64(s, 0x80);
            if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
            A3_U64(s, 8 * n) = (uint64_t)(uintptr_t)sal; A3_U64(s, 0x80) = A3_U64(s, 0x80) + 1;
            A3_U64(node, 0x10) = A3_U64(self, 0); A3_U64(node, 0x18) = 0;
            A3_U64(node, 0x30) = 0; A3_U64(node, 0x20) = 0; A3_U64(node, 0x28) = 0;
            A3_U64(s, 0x80) = A3_U64(s, 0x80) - 1;
        }
        A3_U64(node, 0) = 0; A3_U64(node, 8) = key;
        float s0 = (float)(A3_U64(self, 0x60) + 1), mlf = A3_F32(self, 0x68);
        if (bc == 0 || mlf * (float)bc < s0) {
            // libc++ rehash(max(2 * bc + !(bc is a power of two >= 3), ceil((size + 1) / mlf)))
            uint64_t na2 = (uint64_t)((bc < 3) || (bc & (bc - 1)) != 0) | (bc << 1);
            uint64_t nn = arc3cb_fcvtpu(s0 / mlf);
            uint64_t n = na2 < nn ? nn : na2;
            if (n == 1) n = 2;
            else if (n & (n - 1)) n = GR_FN(0x32a3660, uint64_t (*)(uint64_t))(n);
            uint64_t cur = A3_U64(self, 0x10);
            if (n > cur) GR_FN(0x2aa0808, void (*)(void *, uint64_t))(self + 8, n);
            else if (n < cur) {
                uint64_t m = arc3cb_fcvtpu((float)A3_U64(self, 0x60) / A3_F32(self, 0x68));
                if (cur >= 3 && __builtin_popcountll(cur) <= 1) m = m < 2 ? m : (1ull << ((64 - __builtin_clzll(m - 1)) & 63));
                else m = GR_FN(0x32a3660, uint64_t (*)(uint64_t))(m);
                uint64_t r = n < m ? m : n;
                if (r < cur) GR_FN(0x2aa0808, void (*)(void *, uint64_t))(self + 8, r);
            }
            bc = A3_U64(self, 0x10);
            idx = arc3cb_bucket(key, bc, (bc & (bc - 1)) == 0);
        }
        uint8_t **slot = (uint8_t **)(A3_PTR(self, 8) + 8 * idx);
        uint8_t *prev = *slot;
        if (prev) {
            A3_PTR(node, 0) = A3_PTR(prev, 0);
            A3_PTR(prev, 0) = node;
        } else {
            A3_PTR(node, 0) = A3_PTR(self, 0x38);
            A3_PTR(self, 0x38) = node;
            *(uint8_t **)(A3_PTR(self, 8) + 8 * idx) = self + 0x38;
            uint8_t *nx = A3_PTR(node, 0);
            if (nx) {
                uint64_t h = arc3cb_bucket(A3_U64(nx, 8), bc, (bc & (bc - 1)) == 0);
                *(uint8_t **)(A3_PTR(self, 8) + 8 * h) = node;
            }
        }
        A3_U64(self, 0x60) = A3_U64(self, 0x60) + 1;
    }
    // the value: obj; an old object destroyed with the node's old deleter; then the deleter = {allocator, 0x158, 8} (or zeros when the allocation failed)
    uint8_t *old = A3_PTR(node, 0x18);
    A3_PTR(node, 0x18) = obj;
    if (old) arc3cb_destroy(old, node + 0x20);
    A3_PTR(node, 0x20) = dal; A3_U64(node, 0x28) = dsz; A3_U64(node, 0x30) = dalign;
    uint8_t *ret = A3_PTR(self, 0);
    arc3cb_unlock128(self + 0x80, self + 0x74);
    return (arc3cb_ret_t){ 1, ret };
}

// ---------- main+0x2aa0084 a command buffer object's unique_ptr reset (x0 unused; up+8 the object, taken and cleared; up+0x10/+0x18/+0x20 its deleter
//   {allocator, size, align}): the object destroyed as above (Finalize when +0x150, main+0x2a8b0e8, vector frees, the object freed, the deferral count left) ----------
void arc3_cb_delete(void *unused, uint8_t *up) {
    (void)unused;
    uint8_t *o = A3_PTR(up, 8);
    A3_U64(up, 8) = 0;
    if (!o) return;
    arc3cb_destroy(o, up + 0x10);
}

// ======== group pr ========

// ---- group pr: window init, present (with the frame's deferred command buffer destruction), device finalize ----

// libc++'s bucket index (__constrain_hash, inlined): a power of two (popcount <= 1) masks, else h < bc ? h : h % bc
static uint64_t arc3pr_bidx(uint64_t h, uint64_t bc, uint64_t pc) {
    if (pc <= 1) return h & (bc - 1);
    return h < bc ? h : h % bc;
}
// a refcounted object's drop as inlined here (count at +0x50, ldaxr/subs/stlxr; zero: obj->vt[0x10](obj))
static void arc3pr_drop(uint8_t *o) {
    if (__atomic_sub_fetch((int32_t *)(o + 0x50), 1, __ATOMIC_ACQ_REL) == 0) A3_VFN(o, 0x10, void (*)(void *))(o);
}

// main+0x2a7e270: initialize a window. dev = the GF device object; win = a {u8 valid; u32 index} handle (nothing when not valid) into dev+0x6030's window
//   array (32-byte entries, the window object at +0); tex = n 16-byte {u8 valid; obj *} texture handles, each object's NVNtexture * at +0x48 (NULL handle: read at
//   0+0x48, as the game does). The pointers go into a temporary vector (begin/end/cap, its allocator *(dev+8), max 0x1fffffffffffffff entries; elements
//   constructed through main+0x2a8b010(&allocator, where, &value); growth = max(2 x capacity, size + 1), capacity at half the max or more: the max; over the max:
//   std::__vector_base_common::__throw_length_error via main+0x32a31a0); then WindowBuilder SetDefaults / SetDevice(dev+0x10) / SetNativeWindow(*(win+0x1d0)) /
//   SetTextures(n, the array) and nvnWindowInitialize(win, &builder) (its result unused); main+0x2a91400(win+0x198, tex, tex + n) keeps the handles; the vector freed
void arc3_window_init(uint8_t *dev, const uint8_t *win, const uint8_t *tex, uint32_t n) {
    if (!win[0]) return;
    uint8_t *w = A3_PTR(A3_PTR(dev, 0x6030), (uint64_t)A3_U32(win, 4) << 5);
    // the vector, laid out as the game's stack frame: begin, end, cap, allocator, max size, 0, (u32) 0
    struct { uint64_t *begin, *end, *cap; uint8_t *alloc; uint64_t maxsz, z; uint32_t z32; } v;
    v.begin = v.end = v.cap = NULL; v.alloc = A3_PTR(dev, 8); v.maxsz = 0x1fffffffffffffffull; v.z = 0; v.z32 = 0;
    typedef void (*construct_t)(void *, void *, void *);
    __attribute__((aligned(16))) uint8_t b[0x40];   // the builder (sp+0x60; the first 8 bytes double as the value temporary, as in the game)
    uint64_t *arr = NULL; uint32_t cnt = 0;
    if (n) {
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = tex + 16 * (uint64_t)i;
            const uint8_t *o = e[0] ? A3_PTR(e, 8) : NULL;
            A3_U64(b, 0) = A3_U64(o, 0x48);
            if (v.end < v.cap) {
                GR_FN(0x2a8b010, construct_t)(&v.alloc, v.end, b);
                v.end = v.end + 1;
                continue;
            }
            uint64_t size = (uint64_t)((int64_t)((uint8_t *)v.end - (uint8_t *)v.begin) >> 3), want = size + 1;
            uint64_t mx = v.maxsz < 0x7fffffffffffffffull ? v.maxsz : 0x7fffffffffffffffull;
            if (mx < want) { GR_FN(0x32a31a0, void (*)(void *))(&v); __builtin_unreachable(); }
            int64_t capb = (uint8_t *)v.cap - (uint8_t *)v.begin;
            uint64_t ccount = (uint64_t)(capb >> 3), twice = (uint64_t)(capb >> 2);
            uint64_t ncap = twice < want ? want : twice;
            if (ccount >= (mx >> 1)) ncap = mx;
            uint64_t *nb = NULL;
            if (ncap) nb = (uint64_t *)arc3_alloc(v.alloc, ncap << 3, 8);
            uint64_t *pos = nb + size, *ncapend = nb + ncap;
            GR_FN(0x2a8b010, construct_t)(&v.alloc, pos, b);
            uint64_t *nend = pos + 1;
            uint64_t *ob = v.begin, *oe = v.end;
            while (oe != ob) { pos--; oe--; GR_FN(0x2a8b010, construct_t)(&v.alloc, pos, oe); }
            ob = v.begin;
            uint64_t *ocap = v.cap;
            v.begin = pos; v.end = nend; v.cap = ncapend;
            if (ob) arc3_free(v.alloc, ob, (uint64_t)((uint8_t *)ocap - (uint8_t *)ob), 8);
        }
        arr = v.begin; cnt = n;
    }
    NVNCALL(0x42f0228, nvnWindowBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f0220, nvnWindowBuilderSetDevice, void (*)(void *, void *))(b, dev + 0x10);
    NVNCALL(0x42f0230, nvnWindowBuilderSetNativeWindow, void (*)(void *, void *))(b, A3_PTR(w, 0x1d0));
    NVNCALL(0x42f0238, nvnWindowBuilderSetTextures, void (*)(void *, int32_t, void *))(b, (int32_t)n, arr);
    NVNCALL(0x42f0280, nvnWindowInitialize, int32_t (*)(void *, void *))(w, b);
    GR_FN(0x2a91400, void (*)(void *, const void *, const void *))(w + 0x198, tex, tex + 16 * (uint64_t)cnt);
    if (v.begin) { uint64_t *p = v.begin; v.end = p; arc3_free(v.alloc, p, (uint64_t)((uint8_t *)v.cap - (uint8_t *)p), 8); }
}

// main+0x2a7e6c0: present, then retire a frame's deferred command buffers. dev = the GF device object; q = a {u8 valid; .., u64 index at +8} queue handle into
//   the vector *(dev+0x60a0) (32-byte entries, the NVNqueue * at +0; out of range: NULL); win = a {u8 valid; u32 index} window handle (dev+0x6030, 32-byte entries).
//   Nothing when either is not valid. nvnQueuePresentTexture(queue, window, *(int *)(window+0x190)); then under dev's lock (word +0x62c0, light event +0x62b4) the
//   frame index dev+0x6370 = (index + 1) % 3; then the frame (index + 1) % 3's deferred list (dev + 0x38 x that + 0x62c8 begin / +0x62d0 end; 16-byte
//   {u8 set; u64 key} entries): for each set entry, under the 128-bit lock of the map m = *(dev+0x6100) (pair m+0x80, event m+0x74), the key is erased from m's
//   unordered_map (buckets m+8, count m+0x10, before-begin node m+0x38, size m+0x60; identity hash; nodes {next, hash, key, value, allocator, size, align}, 0x38
//   bytes, freed to *(m+0x40)) and its value, a GF command buffer object, destroyed; the list's end is set to its begin
void arc3_present(uint8_t *dev, const uint8_t *q, const uint8_t *win) {
    if (!q[0] || !win[0]) return;
    uint8_t *w = A3_PTR(A3_PTR(dev, 0x6030), (uint64_t)A3_U32(win, 4) << 5);
    uint8_t *qv = A3_PTR(dev, 0x60a0);
    uint8_t *qb = A3_PTR(qv, 0), *qe = A3_PTR(qv, 8);
    uint64_t qi = A3_U64(q, 8);
    uint8_t *queue = qi < (uint64_t)((int64_t)(qe - qb) >> 5) ? A3_PTR(qb, qi << 5) : NULL;
    NVNCALL(0x42f0210, nvnQueuePresentTexture, void (*)(void *, void *, int32_t))(queue, w, A3_I32(w, 0x190));

    arc3_lock(dev + 0x62c0, dev + 0x62b4);
    A3_U32(dev, 0x6370) = (A3_U32(dev, 0x6370) + 1) % 3;
    arc3_unlock(dev + 0x62c0, dev + 0x62b4);

    uint32_t f = (A3_U32(dev, 0x6370) + 1) % 3;
    uint8_t *fr = dev + 0x38 * (uint64_t)f;
    uint8_t **pbegin = (uint8_t **)(fr + 0x62c8), **pend = (uint8_t **)(fr + 0x62d0);
    uint8_t *it = *pbegin, *end = *pend;
    if (it == end) { *pend = it; return; }
    for (; it != end; it += 0x10) {
        if (!it[0]) continue;
        uint8_t *m = A3_PTR(dev, 0x6100);
        unsigned __int128 *lk = (unsigned __int128 *)(m + 0x80);
        arc3_lock128(m + 0x80, m + 0x74);
        uint64_t bc = A3_U64(m, 0x10);
        if (bc) {
            uint64_t pc = (uint64_t)__builtin_popcountll(bc);
            uint64_t key = A3_U64(it, 8);
            uint64_t bi = arc3pr_bidx(key, bc, pc);
            uint8_t **bk = (uint8_t **)A3_PTR(m, 8);
            uint8_t *nd = bk[bi] ? *(uint8_t **)bk[bi] : NULL;
            // find (libc++, inlined): hash equal -> compare the key (+0x10); else leave when the node's bucket differs
            while (nd) {
                uint64_t h = A3_U64(nd, 8);
                if (h == key) { if (A3_U64(nd, 0x10) == key) break; }
                else if (arc3pr_bidx(h, bc, pc) != bi) { nd = NULL; break; }
                nd = A3_PTR(nd, 0);
            }
            if (nd) {
                // remove (libc++ __hash_table::remove, inlined)
                uint64_t ix = arc3pr_bidx(key, bc, pc);
                uint8_t *pn = bk[ix];
                while (A3_PTR(pn, 0) != nd) pn = A3_PTR(pn, 0);
                if (pn == m + 0x38 || arc3pr_bidx(A3_U64(pn, 8), bc, pc) != ix) {
                    uint8_t *nx = A3_PTR(nd, 0);
                    if (!nx || arc3pr_bidx(A3_U64(nx, 8), bc, pc) != ix) bk[ix] = NULL;
                }
                uint8_t *nx = A3_PTR(nd, 0);
                if (nx) {
                    uint64_t nh = arc3pr_bidx(A3_U64(nx, 8), bc, pc);
                    if (nh != ix) { ((uint8_t **)A3_PTR(m, 8))[nh] = pn; nx = A3_PTR(nd, 0); }
                }
                A3_PTR(pn, 0) = nx;
                A3_U64(nd, 0) = 0;
                A3_U64(m, 0x60) = A3_U64(m, 0x60) - 1;
                uint8_t *cb = A3_PTR(nd, 0x18);
                A3_U64(nd, 0x18) = 0;
                if (cb) {
                    __attribute__((aligned(16))) uint8_t scope[0x20];   // main+0x2acbe58(&scope, 0): the thread's deferral scope (count + 1)
                    GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL);
                    if (A3_U8(cb, 0x150)) NVNCALL(0x42f0b38, nvnCommandBufferFinalize, void (*)(void *))(cb);
                    GR_FN(0x2a8b0e8, void (*)(void *))(cb + 0xe0);
                    // the vector cb+0xa8 (begin) / +0xb0 (end) / +0xb8 (cap) / +0xc0 (allocator) of 32-byte {?, object, ?, ?} elements, destroyed back to front
                    uint8_t *vb = A3_PTR(cb, 0xa8);
                    if (vb) {
                        uint8_t *ve = A3_PTR(cb, 0xb0);
                        while (ve != vb) {
                            uint8_t *e = ve - 0x20; ve = e;
                            uint8_t *o = A3_PTR(e, 8);
                            if (!o) continue;
                            A3_VFN(o, 0x30, void (*)(void *, void *))(o, e);
                            o = A3_PTR(e, 8);
                            A3_U64(e, 0) = 0; A3_U64(e, 8) = 0;
                            if (o) arc3pr_drop(o);
                            o = A3_PTR(e, 8);
                            A3_U64(e, 0x10) = ~0ull; A3_U64(e, 0x18) = 0;
                            if (o) arc3pr_drop(o);
                        }
                        vb = A3_PTR(cb, 0xa8);
                        uint8_t *vcap = A3_PTR(cb, 0xb8), *va = A3_PTR(cb, 0xc0);
                        A3_PTR(cb, 0xb0) = vb;
                        arc3_free(va, vb, (uint64_t)(vcap - vb), 8);
                    }
                    // the value's deleter in the node: allocator +0x20, size +0x28, align +0x30
                    arc3_free(A3_PTR(nd, 0x20), cb, A3_U64(nd, 0x28), A3_U64(nd, 0x30));
                    // the scope's end, inlined: count - 1; at zero main+0x2acc320() (the deferred frees) and the int tp+0x38d484 = 0
                    uint8_t *tp = arc3_tls_block();
                    int32_t c = A3_I32(tp, 0x38d480) - 1; A3_I32(tp, 0x38d480) = c;
                    if (c == 0) {
                        GR_FN(0x2acc320, void (*)(void))();
                        tp = arc3_tls_block();
                        A3_U32(tp, 0x38d484) = 0;
                    }
                }
                arc3_free(A3_PTR(m, 0x40), nd, 0x38, 8);
            }
        }
        // the 128-bit unlock: the pair's first word to 0, its second kept (ldaxp / stlxp loop), then the light event signalled
        unsigned __int128 old = __atomic_load_n(lk, __ATOMIC_RELAXED);
        while (!__atomic_compare_exchange_n(lk, &old, old & ((unsigned __int128)~0ull << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
        GR_FN(0x32a4550, void (*)(void *))(m + 0x74);
    }
    *pend = *pbegin;
}

// main+0x2a8c6c0: finalize the device. A global (through GOT main+0x4288100) has its +0x10 cleared, the old value handed to main+0x2a8cb8c(global+0x18, old) when set;
//   nvnDeviceFinalize(obj+0x10); then for each window (obj+0x6030 .. +0x6038, 32-byte entries, the object at +0) whose +0x180 is set: nvnWindowFinalize(win) and
//   nn::vi::DestroyLayer(*(win+0x188)) (main+0x32a4fb0, PLT); returns 1
int arc3_device_finalize(uint8_t *obj) {
    uint8_t *g = A3_PTR(A3_PTR(A3_GV(0x4288100), 0), 0);
    uint8_t *old = A3_PTR(g, 0x10);
    A3_U64(g, 0x10) = 0;
    if (old) GR_FN(0x2a8cb8c, void (*)(void *, void *))(g + 0x18, old);
    NVNCALL(0x42f0050, nvnDeviceFinalize, void (*)(void *))(obj + 0x10);
    uint8_t *it = A3_PTR(obj, 0x6030), *end = A3_PTR(obj, 0x6038);
    for (; it != end; it += 0x20) {
        uint8_t *w = A3_PTR(it, 0);
        if (!A3_U64(w, 0x180)) continue;
        NVNCALL(0x42f0288, nvnWindowFinalize, void (*)(void *))(w);
        GR_FN(0x32a4fb0, void (*)(void *))(A3_PTR(w, 0x188));
    }
    return 1;
}

// ======== group qs ========

// ---- group qs: the queue list (main+0x2a9c10c / +0x2a9c7b4) and the sync map (main+0x2a9d2b4 / +0x2a9dd50) ----

// x0 / x1 as these functions return them ({1, index} / {1, sync})
typedef struct { uint64_t x0, x1; } arc3qs_pair;

// the game's 128-bit lock release, as inlined: an atomic read of the pair (ldxp / stxp), then a CAS loop (ldaxp / stlxp) storing {0, high half kept}; then the
//   light event is signalled
static void arc3qs_unlock128(uint8_t *word, uint8_t *ev) {
    unsigned __int128 *w = (unsigned __int128 *)word;
    unsigned __int128 old = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(w, &old, (old >> 64) << 64, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    GR_FN(0x32a4550, void (*)(void *))(ev);   // nn::os::SignalLightEvent
}

// the end of a deferral scope opened by main+0x2acbe58(local, 0), as inlined: the thread's count (tp+0x38d480) minus 1; at 0: main+0x2acc320() (runs the
//   deferred frees) and the int tp+0x38d484 = 0
static void arc3qs_defer_end(void) {
    uint8_t *tp = arc3_tls_block();
    int32_t n = A3_I32(tp, 0x38d480) - 1; A3_I32(tp, 0x38d480) = n;
    if (n != 0) return;
    GR_FN(0x2acc320, void (*)(void))();
    tp = arc3_tls_block(); A3_U32(tp, 0x38d484) = 0;
}

// fcvtpu (float to u64, rounding up; NaN and negatives 0, saturating)
static uint64_t arc3qs_fcvtpu(float f) {
    if (!(f > 0.0f)) return 0;
    if (f >= 18446744073709551616.0f) return UINT64_MAX;
    uint64_t u = (uint64_t)f;
    return (float)u < f ? u + 1 : u;
}

// main+0x2a9c10c: create a queue and add it to the list. o: the owner (a vector of 32-byte {queue, deleter {alloc, size, align}} elements: begin +0, end +8,
//   capacity end +0x10, its allocator holder +0x18, a max element count +0x20; lock {thread, 0} at +0x50, light event +0x44); ctx: {alloc +0, device +0x10};
//   desc: {command memory int +0, compute int +4, control int +8, priority flag int +0xc, flush threshold u64 +0x10, byte +0x18}.
//   The queue (0x2028 bytes): its memory +0x2000 (alloc +0x2008, size +0x2010, alignment +0x2018), initialized flag byte +0x2020. Returns {1, the new index}.
arc3qs_pair arc3_queue_init(uint8_t *o, uint8_t *ctx, const uint8_t *desc) {
    uint64_t b[8];   // the NVNqueueBuilder (sp+0x20..+0x60)
    NVNCALL(0x42f0150, nvnQueueBuilderSetDefaults, void (*)(void *))(b);
    NVNCALL(0x42f0148, nvnQueueBuilderSetDevice, void (*)(void *, void *))(b, A3_PTR(ctx, 0x10));
    NVNCALL(0x42f0158, nvnQueueBuilderSetFlags, void (*)(void *, int32_t))(b, desc[0x18] == 0 ? 2 : 0);
    NVNCALL(0x42f0160, nvnQueueBuilderSetCommandMemorySize, void (*)(void *, int64_t))(b, (int64_t)A3_I32(desc, 0));
    NVNCALL(0x42f0168, nvnQueueBuilderSetComputeMemorySize, void (*)(void *, int64_t))(b, (int64_t)A3_I32(desc, 4));
    NVNCALL(0x42f0170, nvnQueueBuilderSetControlMemorySize, void (*)(void *, int64_t))(b, (int64_t)A3_I32(desc, 8));
    NVNCALL(0x42f0190, nvnQueueBuilderSetQueuePriority, void (*)(void *, int32_t))(b, A3_U32(desc, 0xc) == 0 ? 1000 : 10);
    if (A3_U64(desc, 0x10) >= 0x1000)
        NVNCALL(0x42f0188, nvnQueueBuilderSetCommandFlushThreshold, void (*)(void *, uint64_t))(b, A3_U64(desc, 0x10));
    uint64_t size = NVNCALL(0x42f0178, nvnQueueBuilderGetQueueMemorySize, uint64_t (*)(void *))(b);
    uint8_t *alloc = A3_PTR(ctx, 0);
    uint8_t *mem = A3_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, size, 0x1000);   // (no out-of-memory call here)
    NVNCALL(0x42f0180, nvnQueueBuilderSetQueueMemory, void (*)(void *, void *, uint64_t))(b, mem, size);
    uint8_t *qa = A3_PTR(ctx, 0);
    uint8_t *q = A3_VFN(qa, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(qa, 0x2028, 8);
    uint64_t loc[4];   // the new element {queue, alloc, 0x2028, 8} (sp+0..+0x20)
    if (q) {
        uint8_t *st = arc3_scope_push(qa);
        A3_U64(q, 0x2018) = 0; A3_U64(q, 0x2010) = 0; A3_U64(q, 0x2008) = 0; A3_U64(q, 0x2000) = 0;
        uint8_t r = NVNCALL(0x42f01e0, nvnQueueInitialize, uint8_t (*)(void *, void *))(q, b);
        A3_U8(q, 0x2020) = r != 0;
        loc[0] = (uint64_t)(uintptr_t)q; loc[1] = (uint64_t)(uintptr_t)qa; loc[2] = 0x2028; loc[3] = 8;
        arc3_scope_pop(st);
    } else {
        // the game goes on with the NULL queue and faults reading NULL+0x2000
        (void)*(volatile uint64_t *)(uintptr_t)0x2000;
        __builtin_trap();
    }
    uint8_t *old = A3_PTR(q, 0x2000);
    A3_PTR(q, 0x2000) = mem;
    if (old) {
        uint8_t *oa = A3_PTR(q, 0x2008); uint64_t osz = A3_U64(q, 0x2010), oal = A3_U64(q, 0x2018);
        arc3_free(oa, old, osz, oal);
    }
    A3_PTR(q, 0x2008) = alloc; A3_U64(q, 0x2010) = size; A3_U64(q, 0x2018) = 0x1000;

    arc3_lock128(o + 0x50, o + 0x44);
    // push_back(move(loc)); main+0x2a9cb20(holder, dst, src) move-constructs an element
    typedef void (*mv_t)(void *, void *, void *);
    uint8_t *hold = o + 0x18;
    uint8_t *end = A3_PTR(o, 8);
    if (end < A3_PTR(o, 0x10)) {
        GR_FN(0x2a9cb20, mv_t)(hold, end, loc);
        A3_PTR(o, 8) = A3_PTR(o, 8) + 0x20;
    } else {
        int64_t n = (int64_t)(end - A3_PTR(o, 0)) >> 5;
        uint64_t need = (uint64_t)n + 1;
        uint64_t mx = A3_U64(o, 0x20); if (mx >= 0x7fffffffffffffffull) mx = 0x7fffffffffffffffull;
        if (mx < need) { GR_FN(0x32a31a0, void (*)(void *))(o); __builtin_unreachable(); }   // (length error)
        int64_t cb = (int64_t)(A3_PTR(o, 0x10) - A3_PTR(o, 0));
        uint64_t c = (uint64_t)(cb >> 5), d = (uint64_t)(cb >> 4);
        uint64_t m = d < need ? need : d;
        uint64_t nc = c >= (mx >> 1) ? mx : m;
        uint8_t *nb = NULL;
        if (nc) {
            uint8_t *ha = A3_PTR(hold, 0);
            nb = A3_VFN(ha, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(ha, nc << 5, 8);
            if (!nb) { ha = A3_PTR(hold, 0); A3_VFN(ha, 0xb8, void (*)(void *))(ha); }
        }
        uint8_t *pos = nb + ((uint64_t)n << 5), *ncap = nb + (nc << 5);
        GR_FN(0x2a9cb20, mv_t)(hold, pos, loc);
        uint8_t *ne = pos + 0x20;
        uint8_t *ob = A3_PTR(o, 0), *oe = A3_PTR(o, 8);
        if (oe != ob) {
            do { pos -= 0x20; oe -= 0x20; GR_FN(0x2a9cb20, mv_t)(hold, pos, oe); } while (ob != oe);
            ob = A3_PTR(o, 0); oe = A3_PTR(o, 8);
        } else oe = ob;
        A3_PTR(o, 0) = pos; A3_PTR(o, 8) = ne;
        uint8_t *ocap = A3_PTR(o, 0x10);
        A3_PTR(o, 0x10) = ncap;
        // the old elements destroyed, last first: the queue word cleared, then main+0x2a9c7b4(&deleter, queue) when it was set
        for (uint8_t *e = oe; e != ob;) {
            e -= 0x20;
            uint8_t *p = A3_PTR(e, 0); A3_U64(e, 0) = 0;
            if (p) GR_FN(0x2a9c7b4, void (*)(void *, void *))(e + 8, p);
        }
        if (ob) arc3_free(A3_PTR(hold, 0), ob, (uint64_t)(ocap - ob), 8);
    }
    uint64_t idx = (uint64_t)(((int64_t)(A3_PTR(o, 8) - A3_PTR(o, 0)) >> 5) - 1);
    arc3qs_unlock128(o + 0x50, o + 0x44);
    // the local element's destructor
    uint8_t *p = (uint8_t *)(uintptr_t)loc[0]; loc[0] = 0;
    if (p) GR_FN(0x2a9c7b4, void (*)(void *, void *))(&loc[1], p);
    return (arc3qs_pair){1, idx};
}

// main+0x2a9c7b4: a queue's deleter (del: {alloc, size, align}): inside a deferral scope, nvnQueueFinalize when initialized (+0x2020), the queue memory freed, the
//   queue object freed with the deleter's allocator
void arc3_queue_finalize(uint8_t *del, uint8_t *q) {
    uint64_t loc[3];   // the deferral scope (sp+8..+0x20)
    GR_FN(0x2acbe58, void (*)(void *, uint64_t))(loc, 0);
    if (A3_U8(q, 0x2020)) NVNCALL(0x42f01e8, nvnQueueFinalize, void (*)(void *))(q);
    uint8_t *mem = A3_PTR(q, 0x2000);
    A3_U64(q, 0x2000) = 0;
    if (mem) {
        uint8_t *ma = A3_PTR(q, 0x2008); uint64_t msz = A3_U64(q, 0x2010), mal = A3_U64(q, 0x2018);
        arc3_free(ma, mem, msz, mal);
    }
    uint8_t *a = A3_PTR(del, 0); uint64_t sz = A3_U64(del, 8), al = A3_U64(del, 0x10);
    arc3_free(a, q, sz, al);
    arc3qs_defer_end();
}

// main+0x2a9d2b4: create a sync (0x48 bytes: u16 +0x40 = 0, initialized flag byte +0x42) and put it in the map, keyed and hashed by its own address. o: the owner:
//   last created sync +0; a libc++ unordered_map {buckets +8, bucket count +0x10, before-begin node +0x38, node allocator +0x40, size +0x60, max load factor
//   float +0x68}; lock {thread, 0} at +0x80, light event +0x74. Nodes (0x38 bytes): next +0, hash +8, key +0x10, the sync +0x18, its deleter {alloc +0x20,
//   size +0x28, align +0x30}. A sync replaced in an existing node is finalized and freed. ctx: {alloc +0, device +0x10}. Returns {1, o[0]}.
arc3qs_pair arc3_sync_create(uint8_t *o, uint8_t *ctx) {
    uint8_t *alloc = A3_PTR(ctx, 0);
    uint8_t *s = A3_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, 0x48, 8);   // (no out-of-memory call here)
    uint64_t lsz, lal;   // the deleter's size and alignment (sp+8, sp+0x10)
    if (s) {
        uint8_t *st = arc3_scope_push(alloc);
        A3_U16(s, 0x40) = 0;
        uint8_t r = NVNCALL(0x42f0fa0, nvnSyncInitialize, uint8_t (*)(void *, void *))(s, A3_PTR(ctx, 0x10));
        A3_U8(s, 0x42) = r != 0;
        arc3_scope_pop(st);
        lal = 8; lsz = 0x48;
    } else { alloc = NULL; lsz = 0; lal = 0; }

    arc3_lock128(o + 0x80, o + 0x74);
    uint64_t bc = A3_U64(o, 0x10);
    A3_PTR(o, 0) = s;
    uint64_t key = (uint64_t)(uintptr_t)s, idx = 0;
    uint8_t *nd = NULL;
    // find
    if (bc) {
        unsigned pc = (unsigned)__builtin_popcountll(bc);
        idx = pc <= 1 ? (key & (bc - 1)) : (bc > key ? key : key % bc);
        nd = A3_PTR(A3_PTR(o, 8), idx * 8);
        if (nd) {
            for (;;) {
                nd = A3_PTR(nd, 0);
                if (!nd) break;
                uint64_t h = A3_U64(nd, 8);
                if (h != key) {
                    uint64_t hi = pc <= 1 ? (h & (bc - 1)) : (h < bc ? h : h % bc);
                    if (hi != idx) { nd = NULL; break; }
                }
                if (A3_U64(nd, 0x10) == key) break;
            }
        }
    }
    if (!nd) {
        // a new node
        uint8_t *na = A3_PTR(o, 0x40);
        nd = A3_VFN(na, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(na, 0x38, 8);
        if (!nd) { na = A3_PTR(o, 0x40); A3_VFN(na, 0xb8, void (*)(void *))(na); }
        uint8_t *na2 = A3_PTR(o, 0x40);
        uint8_t *st = arc3_scope_stack();
        if (st) {
            uint64_t n = A3_U64(st, 0x80);
            if (n >= 0x10) { GR_FN(0x32a24d0, void (*)(void))(); __builtin_unreachable(); }
            A3_U64(st, 8 * n) = (uint64_t)(uintptr_t)na2; A3_U64(st, 0x80) = A3_U64(st, 0x80) + 1;
            A3_U64(nd, 0x10) = A3_U64(o, 0); A3_U64(nd, 0x18) = 0;
            A3_U64(nd, 0x30) = 0; A3_U64(nd, 0x20) = 0; A3_U64(nd, 0x28) = 0;
            A3_U64(st, 0x80) = A3_U64(st, 0x80) - 1;
        } else {
            A3_U64(nd, 0x10) = A3_U64(o, 0); A3_U64(nd, 0x18) = 0;
            A3_U64(nd, 0x20) = 0; A3_U64(nd, 0x28) = 0; A3_U64(nd, 0x30) = 0;
        }
        A3_U64(nd, 0) = 0; A3_U64(nd, 8) = key;
        // grow when (size + 1) > bucket count x max load factor (main+0x32a3660: the next prime; main+0x2a9e1ec(table, n): rehash)
        float n1 = (float)(A3_U64(o, 0x60) + 1), mlf = A3_F32(o, 0x68);
        if (bc == 0 || (float)bc * mlf < n1) {
            uint64_t a = (bc << 1) | (uint64_t)(bc < 3 || (bc & (bc - 1)) != 0);
            uint64_t want = arc3qs_fcvtpu(n1 / mlf);
            uint64_t n = a < want ? want : a;
            if (n == 1) n = 2;
            else if (n & (n - 1)) n = GR_FN(0x32a3660, uint64_t (*)(uint64_t))(n);
            uint64_t cur = A3_U64(o, 0x10);
            if (n > cur) GR_FN(0x2a9e1ec, void (*)(void *, uint64_t))(o + 8, n);
            else if (n < cur) {
                uint64_t m = arc3qs_fcvtpu((float)A3_U64(o, 0x60) / A3_F32(o, 0x68));
                if (cur < 3 || __builtin_popcountll(cur) > 1) m = GR_FN(0x32a3660, uint64_t (*)(uint64_t))(m);
                else if (m >= 2) m = 1ull << ((unsigned)(-(int)__builtin_clzll(m - 1)) & 63);
                uint64_t t = n < m ? m : n;
                if (t < cur) GR_FN(0x2a9e1ec, void (*)(void *, uint64_t))(o + 8, t);
            }
            bc = A3_U64(o, 0x10);
            idx = (bc & (bc - 1)) == 0 ? ((bc - 1) & key) : (bc > key ? key : key % bc);
        }
        // link it in
        uint8_t *p = A3_PTR(A3_PTR(o, 8), idx * 8);
        if (p) {
            A3_PTR(nd, 0) = A3_PTR(p, 0);
            A3_PTR(p, 0) = nd;
        } else {
            uint8_t *bb = o + 0x38;
            A3_PTR(nd, 0) = A3_PTR(bb, 0);
            A3_PTR(bb, 0) = nd;
            A3_PTR(A3_PTR(o, 8), idx * 8) = bb;
            uint8_t *nx = A3_PTR(nd, 0);
            if (nx) {
                uint64_t h = A3_U64(nx, 8);
                uint64_t hi = (bc & (bc - 1)) == 0 ? (h & (bc - 1)) : (h < bc ? h : h % bc);
                A3_PTR(A3_PTR(o, 8), hi * 8) = nd;
            }
        }
        A3_U64(o, 0x60) = A3_U64(o, 0x60) + 1;
    }
    // the node's sync replaced; the old one finalized (when initialized, +0x42) and freed with the node's deleter, inside a deferral scope
    uint8_t *old = A3_PTR(nd, 0x18);
    A3_PTR(nd, 0x18) = s;
    if (old) {
        uint64_t loc[3];   // (sp+0x18..+0x30)
        GR_FN(0x2acbe58, void (*)(void *, uint64_t))(loc, 0);
        if (A3_U8(old, 0x42)) NVNCALL(0x42f0fa8, nvnSyncFinalize, void (*)(void *))(old);
        uint8_t *da = A3_PTR(nd, 0x20); uint64_t dsz = A3_U64(nd, 0x28), dal = A3_U64(nd, 0x30);
        arc3_free(da, old, dsz, dal);
        arc3qs_defer_end();
    }
    A3_PTR(nd, 0x20) = alloc; A3_U64(nd, 0x28) = lsz; A3_U64(nd, 0x30) = lal;
    uint64_t ret = A3_U64(o, 0);
    arc3qs_unlock128(o + 0x80, o + 0x74);
    return (arc3qs_pair){1, ret};
}

// main+0x2a9dd50: the sync map's table destructor (t = the owner + 8: buckets +0, bucket count +8, bucket allocator +0x10, first node +0x30, node allocator
//   +0x38): each node's sync finalized (nvnSyncFinalize when +0x42) and freed with its deleter inside a deferral scope, the node freed (0x38, 8); then the buckets
//   (count x 8, 8)
void arc3_sync_map_destroy(uint8_t *t) {
    for (uint8_t *nd = A3_PTR(t, 0x30); nd;) {
        uint8_t *s = A3_PTR(nd, 0x18);
        A3_U64(nd, 0x18) = 0;
        uint8_t *next = A3_PTR(nd, 0);
        if (s) {
            uint64_t loc[3];   // (sp+8..+0x20)
            GR_FN(0x2acbe58, void (*)(void *, uint64_t))(loc, 0);
            if (A3_U8(s, 0x42)) NVNCALL(0x42f0fa8, nvnSyncFinalize, void (*)(void *))(s);
            uint8_t *da = A3_PTR(nd, 0x20); uint64_t dsz = A3_U64(nd, 0x28), dal = A3_U64(nd, 0x30);
            arc3_free(da, s, dsz, dal);
            arc3qs_defer_end();
        }
        arc3_free(A3_PTR(t, 0x38), nd, 0x38, 8);
        nd = next;
    }
    uint8_t *b = A3_PTR(t, 0);
    A3_U64(t, 0) = 0;
    if (b) {
        uint64_t n = A3_U64(t, 8); uint8_t *ba = A3_PTR(t, 0x10);
        arc3_free(ba, b, n << 3, 8);   // (a tail call in the game)
    }
}

// ======== group sb ========

// ---- main+0x2ac2460: the frame submit (group sb) ----
// nn::os through main's PLT: LockMutex main+0x32a30f0, UnlockMutex +0x32a3100, SignalConditionVariable +0x32a3780, WaitConditionVariable +0x32a3790;
//   std::__vector_base_common<true>::__throw_length_error +0x32a31a0 (noreturn)
#define ARC3SB_LOCK(m)    GR_FN(0x32a30f0, void (*)(void *))(m)
#define ARC3SB_UNLOCK(m)  GR_FN(0x32a3100, void (*)(void *))(m)
#define ARC3SB_SIGNAL(c)  GR_FN(0x32a3780, void (*)(void *))(c)
#define ARC3SB_WAIT(c, m) GR_FN(0x32a3790, void (*)(void *, void *))(c, m)

// hands one job to each of the submitter's two workers (S+0xf8, S+0x100): S+0x138 (the busy count) + 1, lock the worker's mutex +0x448, a 128-byte job
//   {fn[4], S, &slot} pushed onto its list +0x410 by main+0x2ac2330, the local job destroyed (when fn[1] is set: fn[0..3] cleared, fn[1](job + 0x20)), its
//   condition variable +0x468 signalled, unlocked
static void arc3sb_post(uint8_t *S, uint64_t f0, uint64_t f1, uint64_t f2, uint64_t f3, uint8_t **slot) {
    static const uint32_t wk[2] = { 0xf8, 0x100 };
    for (int k = 0; k < 2; k++) {
        uint8_t *W = A3_PTR(S, wk[k]);
        uint64_t job[16];
        A3_U32(S, 0x138) = A3_U32(S, 0x138) + 1;
        ARC3SB_LOCK(W + 0x448);
        job[0] = f0; job[1] = f1; job[2] = f2; job[3] = f3;
        job[4] = (uint64_t)(uintptr_t)S; job[5] = (uint64_t)(uintptr_t)slot;
        GR_FN(0x2ac2330, void (*)(void *, void *))(W + 0x410, job);
        uint64_t d = *(volatile uint64_t *)&job[1];
        if (d) { job[2] = 0; job[3] = 0; job[0] = 0; job[1] = 0; ((void (*)(void *))(uintptr_t)d)(&job[4]); }
        ARC3SB_SIGNAL(W + 0x468);
        ARC3SB_UNLOCK(W + 0x448);
    }
}
// waits (mutex S+0x118, condition S+0x108) until the busy count S+0x138 is back to 1
static void arc3sb_join(uint8_t *S) {
    ARC3SB_LOCK(S + 0x118);
    while (A3_U32(S, 0x138) != 1) ARC3SB_WAIT(S + 0x108, S + 0x118);
    ARC3SB_UNLOCK(S + 0x118);
}

// arg: its first word is the submitter S. S: +0x00 the device object D, +0x08 (passed to main+0x2ab814c), +0x10 submit enabled (byte), +0x18 the queue index,
//   +0x20/+0x28 a vector of 16-byte {item, index} work entries, +0x70/+0x78/+0x80 a vector of command-list objects (allocator S+0x88, max size S+0x90),
//   +0xa8 + 32 x i two handle vectors (i = S+0xe8, flipped each frame: {owner, begin, end, cap, allocator, max size}), +0xf8/+0x100 the two workers,
//   +0x108 / +0x110 condition variables, +0x118 mutex, +0x138 busy count, +0x13c a done byte, +0x140 the shared work index (atomic).
//   D: +0x58 -> +0x6030 the windows (32 bytes each, index D+0xec), +0x78 the frame's command lists (vector at +0x70), +0xe8 crop on, +0x100/+0x108 and
//   +0x110/+0x118 two {valid, NVNsync *}, +0x120.. the crop rectangle, +0x138 the frame counter.
void nvn_lag_site(int on); void nvn_lag_finish(void);   // nvn_frame.c
void arc3_submit(uint8_t *arg) {
    uint8_t *S = A3_PTR(arg, 0);
    uint8_t *D = A3_PTR(S, 0);
    if (A3_U8(D, 0xe8)) {
        uint8_t *wins = A3_PTR(A3_PTR(D, 0x58), 0x6030);
        void *win = A3_PTR(wins + ((uint64_t)A3_U32(D, 0xec) << 5), 0);
        NVNCALL(0x42f02b8, nvnWindowSetCrop, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(win, A3_I32(D, 0x120), A3_I32(D, 0x124), A3_I32(D, 0x128), A3_I32(D, 0x12c));
        D = A3_PTR(S, 0);
    }
    GR_FN(0x2aba6fc, void (*)(void *))(A3_PTR(D, 0x78));

    // stage 1: the workers and this thread take work entries by the shared index; each is main+0x2ac1b38(S, item->+0x88 + 0x30 x index, item)
    uint8_t *volatile slot = S;
    arc3sb_post(S, (uint64_t)(uintptr_t)(g_gr_main + 0x2ac2f64), (uint64_t)(uintptr_t)(g_gr_main + 0x2ac301c), (uint64_t)(uintptr_t)(g_gr_main + 0x2ac3020),
                (uint64_t)(uintptr_t)(g_gr_main + 0x2ac302c), (uint8_t **)&slot);
    {
        uint8_t *T = slot;
        uint32_t n = (uint32_t)((A3_U64(T, 0x28) - A3_U64(T, 0x20)) >> 4);
        for (;;) {
            uint32_t i = __atomic_fetch_add((uint32_t *)(T + 0x140), 1, __ATOMIC_ACQ_REL);
            if (i >= n) break;
            uint8_t *e = A3_PTR(T, 0x20) + ((uint64_t)i << 4);
            uint8_t *item = A3_PTR(e, 0);
            GR_FN(0x2ac1b38, void (*)(void *, void *, void *))(T, A3_PTR(item, 0x88) + (uint64_t)A3_U32(e, 8) * 0x30, item);
        }
    }
    arc3sb_join(S);

    // the work vector and the command-list vector cleared; the frame's lists (D->+0x78 vector +0x70..+0x78) that are live (+0x240) and have work
    //   (their state object +0x80: entry +0x270 of its 24-byte table +0x238 has byte 0 or byte +0x10 set, or the list's +0x241) are prepared by
    //   main+0x2ab814c(state, S+8) (the state referenced around it) and pushed onto S+0x70
    A3_U64(S, 0x28) = A3_U64(S, 0x20);
    A3_U64(S, 0x78) = A3_U64(S, 0x70);
    {
        uint8_t *lists = A3_PTR(A3_PTR(S, 0), 0x78);
        uint8_t **it = (uint8_t **)A3_PTR(lists, 0x70), **ie = (uint8_t **)A3_PTR(lists, 0x78);
        for (; it != ie; it++) {
            uint8_t *l = *it;
            if (!A3_U8(l, 0x240)) continue;
            uint8_t *st = A3_PTR(l, 0x80);
            uint64_t si = A3_U32(st, 0x270);
            uint8_t *tab = A3_PTR(st, 0x238);
            if (!tab[si * 0x18] && !A3_U8(tab + si * 0x18, 0x10) && !A3_U8(l, 0x241)) continue;
            if (st) {
                arc3_ref(st);
                GR_FN(0x2ab814c, void (*)(void *, void *))(st, A3_PTR(S, 8));
                arc3_drop(st);
            } else {
                GR_FN(0x2ab814c, void (*)(void *, void *))(NULL, A3_PTR(S, 8));
            }
            // push_back (the allocator's construct main+0x2ac2e8c(S+0x88, dst, &src))
            uint64_t tmp = (uint64_t)(uintptr_t)*it;
            uint8_t *end = A3_PTR(S, 0x78), *cap = A3_PTR(S, 0x80);
            if (end < cap) {
                GR_FN(0x2ac2e8c, void (*)(void *, void *, void *))(S + 0x88, end, &tmp);
                A3_U64(S, 0x78) = A3_U64(S, 0x78) + 8;
                continue;
            }
            uint8_t *b = A3_PTR(S, 0x70);
            int64_t sz = (int64_t)(end - b) >> 3;
            uint64_t need = (uint64_t)sz + 1;
            uint64_t mx = A3_U64(S, 0x90); if (!(mx < 0x7fffffffffffffffull)) mx = 0x7fffffffffffffffull;
            if (mx < need) { GR_FN(0x32a31a0, void (*)(void *))(S + 0x70); __builtin_unreachable(); }
            int64_t cb = cap - b;
            uint64_t capn = (uint64_t)(cb >> 3), twice = (uint64_t)(cb >> 2);
            uint64_t nc = twice < need ? need : twice;
            if (capn >= (mx >> 1)) nc = mx;
            uint8_t *nb = NULL;
            if (nc) {
                uint8_t *al = A3_PTR(S, 0x88);
                nb = A3_VFN(al, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(al, nc << 3, 8);
                if (!nb) { al = A3_PTR(S, 0x88); A3_VFN(al, 0xb8, void (*)(void *))(al); }
            }
            uint8_t *pos = nb + ((uint64_t)sz << 3), *ncap = nb + (nc << 3);
            GR_FN(0x2ac2e8c, void (*)(void *, void *, void *))(S + 0x88, pos, &tmp);
            uint8_t *ob = A3_PTR(S, 0x70), *oe = A3_PTR(S, 0x78), *nend = pos + 8;
            if (oe != ob) {
                do { pos -= 8; oe -= 8; GR_FN(0x2ac2e8c, void (*)(void *, void *, void *))(S + 0x88, pos, oe); } while (ob != oe);
                ob = A3_PTR(S, 0x70);
            }
            uint8_t *ocap = A3_PTR(S, 0x80);
            A3_PTR(S, 0x70) = pos; A3_PTR(S, 0x78) = nend; A3_PTR(S, 0x80) = ncap;
            if (ob) arc3_free(A3_PTR(S, 0x88), ob, (uint64_t)(ocap - ob), 8);
        }
    }

    // flip to the other handle vector and resize it to the command-list count (new handles default-constructed by main+0x2ac1ce4(V+0x20, p); growth through a
    //   split buffer swapped in by main+0x1d8445c(V+8, sb))
    uint64_t cnt = (uint64_t)((int64_t)(A3_PTR(S, 0x78) - A3_PTR(S, 0x70)) >> 3);
    A3_U32(S, 0xe8) = ~A3_U32(S, 0xe8) & 1;
    {
        uint8_t *V = A3_PTR(S + ((uint64_t)A3_U32(S, 0xe8) << 5), 0xa8);
        uint8_t *vb = A3_PTR(V, 8), *ve = A3_PTR(V, 0x10);
        uint64_t cur = (uint64_t)((int64_t)(ve - vb) >> 3);
        if (cnt > cur) {
            uint8_t *vc = A3_PTR(V, 0x18);
            if (cnt - cur <= (uint64_t)((int64_t)(vc - ve) >> 3)) {
                uint64_t k = cur - cnt;
                uint8_t *p = ve;
                do {
                    GR_FN(0x2ac1ce4, void (*)(void *, void *))(V + 0x20, p);
                    p = A3_PTR(V, 0x10) + 8; A3_PTR(V, 0x10) = p;
                } while (++k != 0);
            } else {
                uint64_t mx = A3_U64(V, 0x28); if (!(mx < 0x7fffffffffffffffull)) mx = 0x7fffffffffffffffull;
                if (mx < cnt) { GR_FN(0x32a31a0, void (*)(void *))(V + 8); __builtin_unreachable(); }
                int64_t cb = vc - vb;
                uint64_t capn = (uint64_t)(cb >> 3), twice = (uint64_t)(cb >> 2);
                uint64_t nc = twice < cnt ? cnt : twice;
                if (capn >= (mx >> 1)) nc = mx;
                uint64_t sb[5];   // __split_buffer {first, begin, end, cap, &allocator}
                sb[3] = 0; sb[4] = (uint64_t)(uintptr_t)(V + 0x20);
                uint8_t *nb = NULL;
                if (nc) {
                    uint8_t *al = A3_PTR(V, 0x20);
                    nb = A3_VFN(al, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(al, nc << 3, 8);
                    if (!nb) { al = A3_PTR(V, 0x20); A3_VFN(al, 0xb8, void (*)(void *))(al); }
                }
                uint8_t *p = nb + (cur << 3);
                sb[0] = (uint64_t)(uintptr_t)nb; sb[1] = (uint64_t)(uintptr_t)p; sb[2] = (uint64_t)(uintptr_t)p; sb[3] = (uint64_t)(uintptr_t)(nb + (nc << 3));
                uint64_t k = cur - cnt;
                do { GR_FN(0x2ac1ce4, void (*)(void *, void *))(V + 0x20, p); p += 8; } while (++k != 0);
                sb[2] = (uint64_t)(uintptr_t)p;
                GR_FN(0x1d8445c, void (*)(void *, void *))(V + 8, sb);
                if (sb[2] != sb[1]) sb[2] = sb[2] + ((~((sb[2] - sb[1] - 8) >> 3)) << 3);
                if (sb[0]) arc3_free(A3_PTR((uint8_t *)(uintptr_t)sb[4], 0), (void *)(uintptr_t)sb[0], sb[3] - sb[0], 8);
            }
        } else if (cnt < cur) {
            A3_PTR(V, 0x10) = vb + (cnt << 3);
        }
    }

    // stage 2: the shared index reset; the workers and this thread record the command lists: main+0x2abd634(list i, handle vector, i, {i == first, i == last})
    __atomic_store_n((uint32_t *)(S + 0x140), 0, __ATOMIC_RELEASE);
    slot = S;
    arc3sb_post(S, (uint64_t)(uintptr_t)(g_gr_main + 0x2ac3038), (uint64_t)(uintptr_t)(g_gr_main + 0x2ac3108), (uint64_t)(uintptr_t)(g_gr_main + 0x2ac310c),
                (uint64_t)(uintptr_t)(g_gr_main + 0x2ac3118), (uint8_t **)&slot);
    {
        uint8_t *T = slot;
        uint8_t fl[2] = { 0, 0 };
        uint32_t n = (uint32_t)((A3_U64(T, 0x78) - A3_U64(T, 0x70)) >> 3);
        for (;;) {
            uint32_t i = __atomic_fetch_add((uint32_t *)(T + 0x140), 1, __ATOMIC_ACQ_REL);
            if (i >= n) break;
            fl[0] = i == 0; fl[1] = i == n - 1;
            uint8_t *l = A3_PTR(A3_PTR(T, 0x70), (uint64_t)i << 3);
            uint8_t *V = A3_PTR(T + ((uint64_t)A3_U32(T, 0xe8) << 5), 0xa8);
            GR_FN(0x2abd634, void (*)(void *, void *, uint32_t, void *))(l, V, i, fl);
        }
    }
    arc3sb_join(S);
    ARC3SB_LOCK(S + 0x118);
    A3_U8(S, 0x13c) = 1;
    ARC3SB_SIGNAL(S + 0x110);
    ARC3SB_UNLOCK(S + 0x118);

    // the device's frame counter + 1; its two syncs waited on (no timeout); the handles submitted to the queue (D->+0x60a0 vector of 32-byte entries, index S+0x18)
    D = A3_PTR(S, 0);
    A3_U64(D, 0x138) = A3_U64(D, 0x138) + 1;
    nvn_lag_site(1);   // (nvn_frame.c: at 60 these two waits are put off until this frame is submitted, not left out)
    if (A3_U8(D, 0x100) && A3_PTR(D, 0x108))
        NVNCALL(0x42f0fc0, nvnSyncWait, int32_t (*)(void *, uint64_t))(A3_PTR(D, 0x108), ~0ull);
    if (A3_U8(D, 0x110) && A3_PTR(D, 0x118))
        NVNCALL(0x42f0fc0, nvnSyncWait, int32_t (*)(void *, uint64_t))(A3_PTR(D, 0x118), ~0ull);
    nvn_lag_site(0);
    {
        uint8_t *V = A3_PTR(S + ((uint64_t)A3_U32(S, 0xe8) << 5), 0xa8);
        uint8_t *h = A3_PTR(V, 8), *he = A3_PTR(V, 0x10);
        if (h != he && A3_U8(S, 0x10)) {
            uint8_t *qv = A3_PTR(A3_PTR(V, 0), 0x60a0);
            uint64_t qi = A3_U64(S, 0x18);
            uint8_t *qb = A3_PTR(qv, 0), *qe = A3_PTR(qv, 8);
            void *q = qi < (uint64_t)((int64_t)(qe - qb) >> 5) ? (void *)A3_PTR(qb, qi << 5) : NULL;
            NVNCALL(0x42f01f8, nvnQueueSubmitCommands, void (*)(void *, int32_t, const void *))(q, (int32_t)((uint64_t)(he - h) >> 3), h);
        }
    }
    GR_FN(0x2aa2d6c, void (*)(void *))(A3_PTR(S, 0));
    nvn_lag_finish();   // (the frame before is done: the next one may be written over it from here)
    __atomic_store_n((uint32_t *)(S + 0x140), 0, __ATOMIC_RELEASE);
    ARC3SB_LOCK(S + 0x118);
    A3_U32(S, 0x138) = A3_U32(S, 0x138) - 1;
    ARC3SB_SIGNAL(S + 0x110);
    ARC3SB_UNLOCK(S + 0x118);
}

// ======== group td ========

// ---- group td: the graphics device's teardown (main+0x2a7cd2c) and the present / display setup (main+0x2aa24c4) ----

// the end of a free-deferral scope, as inlined (its start is main+0x2acbe58(scope, 0), out of line): the thread's count tp+0x38d480 decremented (plain load / store);
//   at zero main+0x2acc320() (the deferred frees run) and the word tp+0x38d484 = 0
static void arc3td_scope_end(void) {
    uint8_t *tp = arc3_tls_block();
    int32_t n = A3_I32(tp, 0x38d480) - 1; A3_I32(tp, 0x38d480) = n;
    if (n != 0) return;
    GR_FN(0x2acc320, void (*)(void))();
    tp = arc3_tls_block(); A3_U32(tp, 0x38d484) = 0;
}
// an owned member {object, allocator, size, align} at this+m, as the teardown releases it: taken and cleared; inside a deferral scope (a 0x18-byte stack object):
//   the destructor (light: also nn::os::FinalizeLightEvent(obj+0x74) (PLT main+0x32a4610) first, and the destructor gets obj+8), then the allocator free
static void arc3td_release(uint8_t *self, uint32_t m, uint32_t dtor, int light) {
    uint8_t *p = A3_PTR(self, m); A3_U64(self, m) = 0;
    if (!p) return;
    uint64_t scope[3];
    GR_FN(0x2acbe58, void (*)(void *, void *))(scope, NULL);
    if (light) { GR_FN(0x32a4610, void (*)(void *))(p + 0x74); GR_FN(dtor, void (*)(void *))(p + 8); }
    else GR_FN(dtor, void (*)(void *))(p);
    arc3_free(A3_PTR(self, m + 8), p, A3_U64(self, m + 0x10), A3_U64(self, m + 0x18));
    arc3td_scope_end();
}

// main+0x2a7cd2c (one function: its body ends with RET at main+0x2a7d8b8, then the out-of-line deferred-free calls and TLS-block initialisations, each branching
//   back, up to main+0x2a7e26c; the next function starts at main+0x2a7e270). The graphics device's teardown (this: the GF device object, its NVNdevice at +0x10):
//   the sampler pool (this[0x6160]+0xb0) and texture pool (this[0x6140]+0xb0) finalized; the owned members at +0x60a0..+0x61a0 (0x20 apart) destroyed and freed;
//   the members at +0x61c0..+0x6280 released with their deleters (fn(this+m+8, obj)); the singleton *(main+0x42ef788, through the GOT entry main+0x4288100)'s
//   member +0x10 likewise (main+0x2a8cb8c(g+0x18, obj)); nvnDeviceFinalize(this+0x10); then for each window entry (0x20 bytes, the vector this[0x6030]..this[0x6038],
//   its window object at +0): when win+0x180 is set, nvnWindowFinalize(win) and nn::vi::DestroyLayer(win[0x188]) (PLT main+0x32a4fb0). Returns 1
int arc3_device_teardown(uint8_t *self) {
    NVNCALL(0x42f03f0, nvnSamplerPoolFinalize, void (*)(void *))(A3_PTR(self, 0x6160) + 0xb0);
    NVNCALL(0x42f03b0, nvnTexturePoolFinalize, void (*)(void *))(A3_PTR(self, 0x6140) + 0xb0);
    arc3td_release(self, 0x60a0, 0x2a9bf94, 0);
    arc3td_release(self, 0x60c0, 0x2a9dd50, 1);
    arc3td_release(self, 0x60e0, 0x2a9dacc, 0);
    arc3td_release(self, 0x6100, 0x2a9fe0c, 1);
    arc3td_release(self, 0x6120, 0x2aa0c64, 0);
    arc3td_release(self, 0x6140, 0x2a95410, 0);
    arc3td_release(self, 0x6160, 0x2a99c54, 0);
    arc3td_release(self, 0x6180, 0x2a885a4, 0);
    arc3td_release(self, 0x61a0, 0x2a8871c, 0);
    static const uint32_t del[7][2] = { { 0x61c0, 0x2a88894 }, { 0x61e0, 0x2a88e38 }, { 0x6200, 0x2a893dc }, { 0x6220, 0x2a89980 }, { 0x6240, 0x2a89f24 },
                                        { 0x6260, 0x2a8a4c8 }, { 0x6280, 0x2a8aa6c } };
    for (int i = 0; i < 7; i++) {
        uint8_t *o = A3_PTR(self, del[i][0]); A3_U64(self, del[i][0]) = 0;
        if (o) GR_FN(del[i][1], void (*)(void *, void *))(self + del[i][0] + 8, o);
    }
    uint8_t *g = A3_PTR(A3_PTR(A3_GV(0x4288100), 0), 0);
    uint8_t *o = A3_PTR(g, 0x10); A3_U64(g, 0x10) = 0;
    if (o) GR_FN(0x2a8cb8c, void (*)(void *, void *))(g + 0x18, o);
    NVNCALL(0x42f0050, nvnDeviceFinalize, void (*)(void *))(self + 0x10);
    uint8_t *e = A3_PTR(self, 0x6030), *end = A3_PTR(self, 0x6038);
    for (; e != end; e += 0x20) {
        uint8_t *w = A3_PTR(e, 0);
        if (!A3_U64(w, 0x180)) continue;
        NVNCALL(0x42f0288, nvnWindowFinalize, void (*)(void *))(w);
        GR_FN(0x32a4fb0, void (*)(void *))(A3_PTR(w, 0x188));
    }
    return 1;
}

// a C++ object returned through x8 (the caller's result slot, of which the game reads the first word): declared larger than 16 bytes so the call passes x8
typedef struct { uint64_t w[3]; } arc3td_sret;
// a 16-byte value returned in x0 / x1 ({bool ok (low byte), pointer})
typedef struct { uint64_t a, b; } arc3td_pair;

// main+0x2aa24c4 (a prologue after the 0xe7ffdefe padding words at main+0x2aa24bc / +0x2aa24c0; RET at main+0x2aa29e4, its out-of-line tails up to main+0x2aa2a74,
//   the next function at main+0x2aa2a78). The given start main+0x2aa193c is a different function (a constructor, no NVN calls; it ends at main+0x2aa24b0, then the
//   8-byte this-adjusting thunk main+0x2aa24b4); this is the range's NVN user. The present / display setup (this: a GF display object, this[0x58] the device
//   object (D), this[8] an allocator; desc: its settings): main+0x2a8c2a8(D); a 0x50-byte description to this->vt[0x40] (a refcounted object, kept at +0xd8);
//   +0x120.. sizes from desc; when desc+0x2f: +0xe8 = 1, the object's two ring entries (main+0x2ac0470(0 / 1, obj+0x58)) to main+0x2a7e270(D, this+0xe8, entries, 2),
//   two main+0x2a9d2b4 acquisitions from D[0x60c0] (the first's sync to nvnWindowAcquireTexture on the window entry this[0xec] (its index to win+0x190 and
//   this+0x130), the second kept at +0x110), the swap settings (nvnDeviceGetInteger 0x52 / 0x55 / 0x5c, overridden by desc+0x4c.. when 1 or more) to main+0x2a9c10c
//   (kept at +0xf0) and nvnWindowSetPresentInterval(win, desc[0x48] + 1); then main+0x2ac128c(this[0x98], this+0xf0), the "Final" object (this->vt[0x28], kept at
//   +0xe0), main+0x2aae22c on its +0x80 object, and a new 0x38-byte object (this[8]'s allocator, under its scope) with this->vt[0x30]'s result, to main+0x2aa2a78(this+0xb8)
void arc3_present_setup(uint8_t *self, uint8_t *desc) {
    uint64_t loc[10];                       // sp+8..sp+0x58: the descriptions passed to the virtual functions (reused, as the game does)
    uint64_t s58[4];                        // sp+0x58..sp+0x78: results, the acquisition argument, the swap settings
    uint64_t s78[3];                        // sp+0x78: the second acquisition argument
    uint8_t *lb = (uint8_t *)loc;
    GR_FN(0x2a8c2a8, void (*)(void *))(A3_PTR(self, 0x58));
    loc[0] = A3_U64(desc, 0x38); loc[1] = A3_U64(desc, 0x40); loc[2] = 0; loc[3] = 0; loc[4] = 1; loc[5] = 2;
    A3_U32(lb, 0x30) = A3_U32(desc, 0x30);
    A3_U32(lb, 0x34) = 2; A3_U32(lb, 0x38) = 3; A3_U32(lb, 0x3c) = 4; A3_U32(lb, 0x40) = 5; A3_U32(lb, 0x44) = 0;
    A3_U32(lb, 0x48) = 9; A3_U32(lb, 0x4c) = 2;
    s58[0] = A3_VFN(self, 0x40, arc3td_sret (*)(void *, void *, int32_t, int32_t, void *))(self, loc, 2, 0, NULL).w[0];
    uint8_t *old = A3_PTR(self, 0xd8); A3_U64(self, 0xd8) = 0;
    arc3_drop(old);
    A3_U64(self, 0xd8) = s58[0];
    A3_U64(self, 0x120) = 0;
    A3_U32(self, 0x128) = (uint32_t)A3_U64(desc, 0x38);
    A3_U32(self, 0x12c) = (uint32_t)A3_U64(desc, 0x40);
    if (A3_U8(desc, 0x2f)) {
        uint8_t *obj = (uint8_t *)(uintptr_t)s58[0];
        A3_U64(self, 0xe8) = 1;             // (a 64-bit store: the flag byte +0xe8 = 1, the window index +0xec = 0)
        memcpy(lb, GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))(0, obj + 0x58), 16);
        memcpy(lb + 0x10, GR_FN(0x2ac0470, uint8_t *(*)(int64_t, const uint8_t *))(1, A3_PTR(self, 0xd8) + 0x58), 16);
        GR_FN(0x2a7e270, void (*)(void *, void *, void *, int32_t))(A3_PTR(self, 0x58), self + 0xe8, lb, 2);
        uint8_t *d = A3_PTR(self, 0x58);
        s58[0] = A3_U64(d, 8); s58[1] = A3_U64(d, 0x6098); s58[2] = (uint64_t)(uintptr_t)(d + 0x10);
        arc3td_pair r = GR_FN(0x2a9d2b4, arc3td_pair (*)(void *, void *, void *))(A3_PTR(d, 0x60c0), s58, NULL);
        d = A3_PTR(self, 0x58);
        uint32_t idx = 0;
        A3_U64(self, 0x100) = r.a; A3_U64(self, 0x108) = r.b;
        if ((uint8_t)r.a && A3_U8(self, 0xe8)) {
            uint8_t *w = A3_PTR(A3_PTR(d, 0x6030), (uint64_t)A3_U32(self, 0xec) << 5);
            NVNCALL(0x42f0298, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(w, (void *)(uintptr_t)r.b, (int32_t *)s58);
            idx = (uint32_t)s58[0];
            A3_U32(w, 0x190) = idx;
            d = A3_PTR(self, 0x58);
        }
        A3_U32(self, 0x130) = idx;
        s58[0] = A3_U64(d, 8); s58[1] = A3_U64(d, 0x6098); s58[2] = (uint64_t)(uintptr_t)(d + 0x10);
        r = GR_FN(0x2a9d2b4, arc3td_pair (*)(void *, void *, void *))(A3_PTR(d, 0x60c0), s58, NULL);
        A3_U64(self, 0x110) = r.a; A3_U64(self, 0x118) = r.b;
        if (r.b && (uint8_t)r.a) A3_U16((uint8_t *)(uintptr_t)r.b, 0x40) = 1;
        // the swap settings at sp+0x58: {int 0x52, int 0x55, int 0x5c, int 0, int64 count, u8 1}
        uint8_t *dev = A3_PTR(self, 0x58) + 0x10, *cfg = (uint8_t *)s58;
        A3_U64(cfg, 0x10) = 0; A3_U32(cfg, 0xc) = 0; A3_U8(cfg, 0x18) = 1;
        NVNCALL(0x42f0068, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, 0x52, (int32_t *)cfg);
        NVNCALL(0x42f0068, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, 0x55, (int32_t *)(cfg + 4));
        NVNCALL(0x42f0068, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, 0x5c, (int32_t *)(cfg + 8));
        if (A3_I32(desc, 0x4c) >= 1) A3_I32(cfg, 0) = A3_I32(desc, 0x4c);
        if (A3_I32(desc, 0x50) >= 1) A3_I32(cfg, 4) = A3_I32(desc, 0x50);
        if (A3_I32(desc, 0x54) >= 1) A3_I32(cfg, 8) = A3_I32(desc, 0x54);
        if (A3_I32(desc, 0x58) >= 1) A3_U64(cfg, 0x10) = (uint64_t)(int64_t)A3_I32(desc, 0x58);
        d = A3_PTR(self, 0x58);
        s78[0] = A3_U64(d, 8); s78[1] = A3_U64(d, 0x6098); s78[2] = (uint64_t)(uintptr_t)(d + 0x10);
        r = GR_FN(0x2a9c10c, arc3td_pair (*)(void *, void *, void *))(A3_PTR(d, 0x60a0), s78, cfg);
        uint8_t flag = A3_U8(self, 0xe8);
        A3_U64(self, 0xf0) = r.a; A3_U64(self, 0xf8) = r.b;
        if (flag) {
            int32_t ival = A3_I32(desc, 0x48) + 1;
            uint8_t *w = A3_PTR(A3_PTR(A3_PTR(self, 0x58), 0x6030), (uint64_t)A3_U32(self, 0xec) << 5);
            NVNCALL(0x42f02b0, nvnWindowSetPresentInterval, void (*)(void *, int32_t))(w, ival);
        }
    }
    GR_FN(0x2ac128c, void (*)(void *, void *))(A3_PTR(self, 0x98), self + 0xf0);
    // {hash 0x0408068162787a77, "Final" (main+0x385b3ef), length 5, 0} to this->vt[0x28]
    loc[0] = 0x0408068162787a77ull; loc[1] = (uint64_t)(uintptr_t)A3_GV(0x385b3ef); loc[2] = 5; loc[3] = 0;
    s58[0] = A3_VFN(self, 0x28, arc3td_sret (*)(void *, void *))(self, loc).w[0];
    uint8_t *old2 = A3_PTR(self, 0xe0); A3_U64(self, 0xe0) = 0;
    arc3_drop(old2);
    uint64_t res = s58[0]; s58[0] = 0; A3_U64(self, 0xe0) = res;
    uint8_t *x = (uint8_t *)(uintptr_t)loc[3];
    if (x) A3_VFN(x, 0x20, void (*)(void *))(x);
    uint8_t *f = A3_PTR(self, 0xe0);
    if (A3_U32(f, 0x19c) != 0x7ffffffe) {
        A3_U32(f, 0x19c) = 0x7ffffffe;
        A3_U8(A3_PTR(A3_PTR(f, 0x58), 0x78), 0xa8) = 1;
        f = A3_PTR(self, 0xe0);
    }
    uint8_t *sub = A3_PTR(f, 0x80);
    if (sub) arc3_ref(sub);
    lb[0] = 0;
    GR_FN(0x2aae22c, void (*)(void *, int32_t, void *, int32_t, void *))(sub, 0, self + 0xd8, -1, lb);
    uint8_t *alloc = A3_PTR(self, 8);
    uint8_t *p = A3_VFN(alloc, 0x10, uint8_t *(*)(void *, uint64_t, uint64_t))(alloc, 0x38, 8);
    uint64_t sz = 0, al = 0;
    if (p) {
        uint8_t *s = arc3_scope_push(alloc);
        A3_U64(p, 0) = A3_U64(self, 0x58);
        A3_U64(p, 0x10) = 0; A3_U64(p, 0x18) = 0; A3_U64(p, 0x30) = 0; A3_U64(p, 0x20) = 0; A3_U64(p, 0x28) = 0;
        A3_U32(p, 8) = 0x10;
        A3_U32(lb, 0x10) = 0; loc[0] = 0x20; loc[1] = 0x10;
        s58[0] = A3_VFN(self, 0x30, arc3td_sret (*)(void *, void *, int32_t, int32_t, void *))(self, loc, 2, 0, NULL).w[0];
        uint8_t *o = A3_PTR(p, 0x10); A3_U64(p, 0x10) = 0;
        arc3_drop(o);
        A3_U64(p, 0x10) = s58[0]; A3_U64(p, 0x18) = 0; A3_U64(p, 0x28) = 0;
        arc3_scope_pop(s);
        sz = 0x38; al = 8;
    } else alloc = NULL;
    GR_FN(0x2aa2a78, void (*)(void *, void *))(self + 0xb8, p);
    A3_U64(self, 0xc0) = (uint64_t)(uintptr_t)alloc; A3_U64(self, 0xc8) = sz; A3_U64(self, 0xd0) = al;
    arc3_drop(sub);
}

// ======== group gx ========
// ---------- group gx: the SDK's nn::gfx 11.4 NVN backend (CommandBufferImpl<NvnApi>: the NVNcommandBuffer at +0xb0, its flag byte +1; main+0x7774a8..0x7783f8) and the
//   game's own users of the SDK's NVN pointers (main+0x131ee4, +0x14138c, +0x1418b0). nn::gfx calls NVN through the SDK's pointer variables (GOT main+0x4272b70.. /
//   +0x42784a8.. -> variable main+0x42a5ce8..; filled by main+0x778570 nvnLoadCProcs): NVNCALL(<variable>, ...). Typed gr commands only where one has NVN's exact
//   meaning (draws, dispatch, vertex buffer / state, uniform / storage buffer, texture, program, rasterizer discard, viewports, scissors, depth range, line width,
//   the clear of the bound depth-stencil target, scissor 0). The nn::gfx conversions are called as they are (pure functions): main+0x77c008 the primitive,
//   +0x77c05c the index format, +0x77c07c a GpuAddress {u64; u64} to an NVN buffer address (returns its first word), +0x77c018 the shader stage, +0x77c028 the
//   stage bits. Read from the instructions (Ghidra arceus_main.elf, address = main + 0x100000) ----------
#define ARC3GX_CB(o) (*(void **)((uint8_t *)(o) + 0xb0))
// the SDK's NVN pointer variables (main offsets; sdk_ptrs.txt)
enum {
    ARC3GX_DISPATCH = 0x42a69d0, ARC3GX_DRAW_ARRAYS = 0x42a6968, ARC3GX_DRAW_ARRAYS_INST = 0x42a6980, ARC3GX_DRAW_ELEM_BV = 0x42a6978, ARC3GX_DRAW_ELEM_INST = 0x42a6988,
    ARC3GX_POLY = 0x42a6898, ARC3GX_POLY_OFFSET = 0x42a6a80, ARC3GX_MS = 0x42a6890, ARC3GX_SAMPLE_MASK = 0x42a6a90, ARC3GX_DEPTH_CLAMP = 0x42a6aa0,
    ARC3GX_RAST_DISCARD = 0x42a6a98, ARC3GX_CONSERVATIVE = 0x42a6aa8, ARC3GX_BLEND = 0x42a6878, ARC3GX_CHMASK = 0x42a6880, ARC3GX_COLOR = 0x42a6888,
    ARC3GX_BLEND_COLOR = 0x42a6a68, ARC3GX_DS = 0x42a68a0, ARC3GX_ST_VMASK = 0x42a6a50, ARC3GX_ST_WMASK = 0x42a6a58, ARC3GX_ST_REF = 0x42a6a60,
    ARC3GX_DEPTH_BOUNDS = 0x42a6a10, ARC3GX_VATTR = 0x42a68a8, ARC3GX_VSTREAM = 0x42a68b0, ARC3GX_BIND_PROGRAM = 0x42a68b8, ARC3GX_SET_RT = 0x42a6b30,
    ARC3GX_BIND_VBUF = 0x42a68c0, ARC3GX_DEPTH_RANGE = 0x42a6a08, ARC3GX_VIEWPORTS = 0x42a69e8, ARC3GX_SCISSORS = 0x42a6a00, ARC3GX_DEPTH_RANGES = 0x42a6a18,
    ARC3GX_SCISSOR = 0x42a69f8, ARC3GX_TEX_TARGET = 0x42a6368, ARC3GX_TEX_WIDTH = 0x42a6370, ARC3GX_TEX_HEIGHT = 0x42a6378, ARC3GX_TEX_DEPTH = 0x42a6380,
    ARC3GX_VIEW_DEFAULTS = 0x42a62c0, ARC3GX_VIEW_LEVELS = 0x42a62c8, ARC3GX_VIEW_GET_LEVELS = 0x42a62f8, ARC3GX_VIEW_GET_TARGET = 0x42a6320,
    ARC3GX_VIEW_GET_LAYERS = 0x42a6300, ARC3GX_COPY_T2T = 0x42a6ad0, ARC3GX_CLEAR_TEX = 0x42a6ae8, ARC3GX_CLEAR_DS = 0x42a69c8, ARC3GX_DOWNSAMPLE = 0x42a6b48,
    ARC3GX_BARRIER = 0x42a6b68, ARC3GX_LINE_WIDTH = 0x42a6a78, ARC3GX_TEX_HANDLE = 0x42a5d38, ARC3GX_BIND_TEX = 0x42a6900, ARC3GX_BIND_UBO = 0x42a68d0,
    ARC3GX_BIND_SSBO = 0x42a68f0, ARC3GX_ALPHA_REF = 0x42a6a88, ARC3GX_ALPHA_TEST = 0x42a65f8,
};
static uint32_t arc3gx_prim(int32_t p) { return GR_FN(0x77c008, uint32_t (*)(int32_t))(p); }
static uint32_t arc3gx_itype(int32_t f) { return GR_FN(0x77c05c, uint32_t (*)(int32_t))(f); }
static uint64_t arc3gx_addr(const uint64_t *ga) { return GR_FN(0x77c07c, uint64_t (*)(uint64_t, uint64_t))(ga[0], ga[1]); }
static uint32_t arc3gx_stage(int32_t s) { return GR_FN(0x77c018, uint32_t (*)(int32_t))(s); }
typedef void (*arc3gx_bind_t)(void *, const void *);
typedef uint32_t (*arc3gx_tex_u32_t)(const void *);
typedef void (*arc3gx_view_levels_t)(void *, int32_t, int32_t);
typedef void (*arc3gx_copy_t)(void *, const void *, const void *, const void *, const void *, const void *, const void *, int32_t);
// fcvtzs (float to int32, rounding toward zero; saturating, NaN 0)
static int32_t arc3gx_cvt(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// main+0x7774a8 Dispatch(x, y, z) (a leaf: ADRP first, after the RET at +0x7774a4)
void arc3_gfx_dispatch(uint8_t *o, uint32_t x, uint32_t y, uint32_t z) {
    void *cb = ARC3GX_CB(o); grc_dispatch *g = gr_nvn_put(cb, GRC_DISPATCH, sizeof *g);
    if (g) *g = (grc_dispatch){ (int32_t)x, (int32_t)y, (int32_t)z };
    else NVNCALL(ARC3GX_DISPATCH, nvnCommandBufferDispatchCompute, void (*)(void *, uint32_t, uint32_t, uint32_t))(cb, x, y, z);
}
// main+0x7774bc Draw(primitive, vertex count, first vertex): DrawArrays(prim, first, count)
void arc3_gfx_draw(uint8_t *o, int32_t prim, int32_t count, int32_t first) {
    void *cb = ARC3GX_CB(o); uint32_t p = arc3gx_prim(prim); grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) *g = (grc_draw){ (int32_t)p, count, first, 1, 0 };
    else NVNCALL(ARC3GX_DRAW_ARRAYS, nvnCommandBufferDrawArrays, void (*)(void *, uint32_t, int32_t, int32_t))(cb, p, first, count);
}
// main+0x77750c Draw(primitive, vertex count, first vertex, instance count, base instance): DrawArraysInstanced(prim, first, count, base instance, instances)
void arc3_gfx_draw_instanced(uint8_t *o, int32_t prim, int32_t count, int32_t first, int32_t inst, int32_t base_inst) {
    void *cb = ARC3GX_CB(o); uint32_t p = arc3gx_prim(prim); grc_draw *g = gr_nvn_put(cb, GRC_DRAW, sizeof *g);
    if (g) *g = (grc_draw){ (int32_t)p, count, first, inst, base_inst };
    else NVNCALL(ARC3GX_DRAW_ARRAYS_INST, nvnCommandBufferDrawArraysInstanced, void (*)(void *, uint32_t, int32_t, int32_t, int32_t, int32_t))(cb, p, first, count, base_inst, inst);
}
// main+0x777574 DrawIndexed(primitive, index format, index buffer GpuAddress *, index count, base vertex): DrawElementsBaseVertex(prim, type, count, address, base vertex)
void arc3_gfx_draw_indexed(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex) {
    void *cb = ARC3GX_CB(o); uint32_t p = arc3gx_prim(prim), t = arc3gx_itype(fmt); uint64_t a = arc3gx_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, 1, 0, a };
    else NVNCALL(ARC3GX_DRAW_ELEM_BV, nvnCommandBufferDrawElementsBaseVertex, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t))(cb, p, t, count, a, base_vertex);
}
// main+0x7775f4 DrawIndexed(primitive, index format, index buffer, index count, base vertex, instance count, base instance): DrawElementsInstanced(prim, type, count,
//   address, base vertex, base instance, instances)
void arc3_gfx_draw_indexed_instanced(uint8_t *o, int32_t prim, int32_t fmt, const uint64_t *ga, int32_t count, int32_t base_vertex, int32_t inst, int32_t base_inst) {
    void *cb = ARC3GX_CB(o); uint32_t p = arc3gx_prim(prim), t = arc3gx_itype(fmt); uint64_t a = arc3gx_addr(ga);
    grc_draw_indexed *g = gr_nvn_put(cb, GRC_DRAW_INDEXED, sizeof *g);
    if (g) *g = (grc_draw_indexed){ (int32_t)p, (int32_t)t, count, base_vertex, inst, base_inst, a };
    else NVNCALL(ARC3GX_DRAW_ELEM_INST, nvnCommandBufferDrawElementsInstanced, void (*)(void *, uint32_t, uint32_t, int32_t, uint64_t, int32_t, int32_t, int32_t))(cb, p, t, count, a, base_vertex, base_inst, inst);
}
// main+0x77768c SetRasterizerState(rs): BindPolygonState(+0), SetPolygonOffsetClamp(+0x28 factor, +0x20 units, +0x24 clamp), BindMultisampleState(+4),
//   SetSampleMask(+0x1c) when +0x2d bit 0, SetDepthClamp(!(+0x2d bit 1)), SetRasterizerDiscard(!(+0x2d bit 2)), SetConservativeRasterEnable(+0x2d bit 3) when the
//   command buffer's +1 bit 1 (each reads +0x2d anew)
void arc3_gfx_set_rasterizer(uint8_t *o, const uint8_t *rs) {
    NVNCALL(ARC3GX_POLY, nvnCommandBufferBindPolygonState, arc3gx_bind_t)(ARC3GX_CB(o), rs);
    NVNCALL(ARC3GX_POLY_OFFSET, nvnCommandBufferSetPolygonOffsetClamp, void (*)(void *, float, float, float))(ARC3GX_CB(o), A3_F32(rs, 0x28), A3_F32(rs, 0x20), A3_F32(rs, 0x24));
    NVNCALL(ARC3GX_MS, nvnCommandBufferBindMultisampleState, arc3gx_bind_t)(ARC3GX_CB(o), rs + 4);
    if (rs[0x2d] & 1) NVNCALL(ARC3GX_SAMPLE_MASK, nvnCommandBufferSetSampleMask, void (*)(void *, uint32_t))(ARC3GX_CB(o), A3_U32(rs, 0x1c));
    NVNCALL(ARC3GX_DEPTH_CLAMP, nvnCommandBufferSetDepthClamp, void (*)(void *, uint32_t))(ARC3GX_CB(o), ~((uint32_t)rs[0x2d] >> 1) & 1);
    uint32_t discard = ~((uint32_t)rs[0x2d] >> 2) & 1; void *cb = ARC3GX_CB(o);
    grc_rast_discard *g = gr_nvn_put(cb, GRC_RAST_DISCARD, sizeof *g);
    if (g) g->on = (int32_t)discard;
    else NVNCALL(ARC3GX_RAST_DISCARD, nvnCommandBufferSetRasterizerDiscard, void (*)(void *, uint32_t))(cb, discard);
    if (o[1] & 2) NVNCALL(ARC3GX_CONSERVATIVE, nvnCommandBufferSetConservativeRasterEnable, void (*)(void *, uint32_t))(ARC3GX_CB(o), (rs[0x2d] >> 3) & 1);
}
// main+0x777788 SetBlendState(bs): BindBlendState for each of the +0x25 (byte) states at *(+0) (8 bytes each), BindChannelMaskState(+0xc), BindColorState(+8),
//   SetBlendColor(+0x10)
void arc3_gfx_set_blend(uint8_t *o, const uint8_t *bs) {
    uint64_t n = bs[0x25];
    if (n) { const uint8_t *b = A3_PTR(bs, 0); for (; n; n--, b += 8) NVNCALL(ARC3GX_BLEND, nvnCommandBufferBindBlendState, arc3gx_bind_t)(ARC3GX_CB(o), b); }
    NVNCALL(ARC3GX_CHMASK, nvnCommandBufferBindChannelMaskState, arc3gx_bind_t)(ARC3GX_CB(o), bs + 0xc);
    NVNCALL(ARC3GX_COLOR, nvnCommandBufferBindColorState, arc3gx_bind_t)(ARC3GX_CB(o), bs + 8);
    NVNCALL(ARC3GX_BLEND_COLOR, nvnCommandBufferSetBlendColor, arc3gx_bind_t)(ARC3GX_CB(o), bs + 0x10);
}
// main+0x77782c SetDepthStencilState(ds): BindDepthStencilState(+0), SetStencilValueMask(both, +8), SetStencilMask(both, +0xc), SetStencilRef(back, +0x10),
//   SetStencilRef(front, +0x14), SetDepthBounds(off, 0, 1) unless +0x1a bit 3
void arc3_gfx_set_depth_stencil(uint8_t *o, const uint8_t *ds) {
    NVNCALL(ARC3GX_DS, nvnCommandBufferBindDepthStencilState, arc3gx_bind_t)(ARC3GX_CB(o), ds);
    NVNCALL(ARC3GX_ST_VMASK, nvnCommandBufferSetStencilValueMask, void (*)(void *, uint32_t, uint32_t))(ARC3GX_CB(o), 3, A3_U32(ds, 8));
    NVNCALL(ARC3GX_ST_WMASK, nvnCommandBufferSetStencilMask, void (*)(void *, uint32_t, uint32_t))(ARC3GX_CB(o), 3, A3_U32(ds, 0xc));
    NVNCALL(ARC3GX_ST_REF, nvnCommandBufferSetStencilRef, void (*)(void *, uint32_t, uint32_t))(ARC3GX_CB(o), 2, A3_U32(ds, 0x10));
    NVNCALL(ARC3GX_ST_REF, nvnCommandBufferSetStencilRef, void (*)(void *, uint32_t, uint32_t))(ARC3GX_CB(o), 1, A3_U32(ds, 0x14));
    if (!(ds[0x1a] & 8)) NVNCALL(ARC3GX_DEPTH_BOUNDS, nvnCommandBufferSetDepthBounds, void (*)(void *, uint32_t, float, float))(ARC3GX_CB(o), 0, 0.0f, 1.0f);
}
// main+0x777904 SetVertexState(vs): BindVertexAttribState(+8 count, +0x18 the NVNvertexAttribStates), then BindVertexStreamState(+4 count, +0x10 the streams)
void arc3_gfx_set_vertex_state(uint8_t *o, const uint8_t *vs) {
    for (int k = 0; k < 2; k++) {
        int32_t n = A3_I32(vs, k ? 4 : 8); const void *st = A3_PTR(vs, k ? 0x10 : 0x18); void *cb = ARC3GX_CB(o);
        void *g = n >= 0 && n <= 16 ? gr_nvn_put(cb, k ? GRC_VERTEX_STREAMS : GRC_VERTEX_ATTRIBS, 8 + (uint32_t)n * (k ? 8 : 4)) : NULL;
        if (g) { ((int32_t *)g)[0] = 0; ((int32_t *)g)[1] = n; memcpy((uint8_t *)g + 8, st, (size_t)n * (k ? 8 : 4)); }
        else if (k) NVNCALL(ARC3GX_VSTREAM, nvnCommandBufferBindVertexStreamState, void (*)(void *, int32_t, const void *))(cb, n, st);
        else NVNCALL(ARC3GX_VATTR, nvnCommandBufferBindVertexAttribState, void (*)(void *, int32_t, const void *))(cb, n, st);
    }
}
// main+0x777958 SetShader(shader, stage bits): NULL: BindProgram(NULL, bits converted); else the shader's NVNprogram (+8) for its own stages (+4) unless its flag
//   byte +1 bit 0 asks for the stages given (converted)
void arc3_gfx_set_shader(uint8_t *o, const uint8_t *sh, int32_t bits) {
    const void *prog = NULL; uint32_t stages;
    if (sh && !(sh[1] & 1)) { prog = A3_PTR(sh, 8); stages = A3_U32(sh, 4); }
    else { if (sh) prog = A3_PTR(sh, 8); stages = GR_FN(0x77c028, uint32_t (*)(int32_t))(bits); }
    void *cb = ARC3GX_CB(o); grc_program *g = gr_nvn_put(cb, GRC_PROGRAM, sizeof *g);
    if (g) { g->prog = prog; g->stages = (int32_t)stages; }
    else NVNCALL(ARC3GX_BIND_PROGRAM, nvnCommandBufferBindProgram, void (*)(void *, const void *, uint32_t))(cb, prog, stages);
}
// main+0x7779b0 SetRenderTargets(n, ColorTargetView *[n], DepthStencilView *): NVNtexture * (+8) and NVNtextureView * (+0x10) of each non-NULL colour view (the
//   others NULL; arrays of 8 on the stack), the depth view's pair or NULLs; SetRenderTargets(n, textures, views, depth texture, depth view)
void arc3_gfx_set_render_targets(uint8_t *o, int32_t n, const uint8_t *const *cv, const uint8_t *dv) {
    const void *tex[8] = { 0 }, *view[8] = { 0 };
    for (int32_t i = 0; i < n && i < 8; i++) if (cv[i]) { tex[i] = A3_PTR(cv[i], 8); view[i] = A3_PTR(cv[i], 0x10); }   // (the game writes n entries: 8 at most)
    const void *dt = dv ? A3_PTR(dv, 8) : NULL, *dw = dv ? A3_PTR(dv, 0x10) : NULL;
    NVNCALL(ARC3GX_SET_RT, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, const void *const *, const void *const *, const void *, const void *))(ARC3GX_CB(o), n, tex, view, dt, dw);
}
// main+0x777a64 SetVertexBuffer(slot, GpuAddress *, stride, size): BindVertexBuffer(slot, address, size) (the stride is the vertex state's)
void arc3_gfx_set_vertex_buffer(uint8_t *o, int32_t slot, const uint64_t *ga, uint64_t stride, uint64_t size) {
    (void)stride; void *cb = ARC3GX_CB(o); uint64_t a = arc3gx_addr(ga);
    grc_vbuf *g = slot >= 0 && slot < 16 ? gr_nvn_put(cb, GRC_VERTEX_BUFFER, sizeof *g) : NULL;
    if (g) *g = (grc_vbuf){ slot, 0, a, size };
    else NVNCALL(ARC3GX_BIND_VBUF, nvnCommandBufferBindVertexBuffer, void (*)(void *, int32_t, uint64_t, uint64_t))(cb, slot, a, size);
}
// NVN's SetViewports / SetScissors (first, n, {x, y, w, h}[n]) as gr's commands when they fit
static void arc3gx_viewports(void *cb, int32_t first, int32_t n, const float *v) {
    grc_viewports_xywh *g = first >= 0 && n >= 0 && first + n <= 16 ? gr_nvn_put(cb, GRC_VIEWPORTS_XYWH, sizeof *g) : NULL;
    if (g) { memset(g, 0, sizeof *g); g->first = first; g->n = n; for (int32_t i = 0; i < n; i++) memcpy(g->v[i], v + 4 * i, 16); return; }
    NVNCALL(ARC3GX_VIEWPORTS, nvnCommandBufferSetViewports, void (*)(void *, int32_t, int32_t, const float *))(cb, first, n, v);
}
static void arc3gx_scissors(void *cb, int32_t first, int32_t n, const int32_t *r) {
    grc_scissors *g = first >= 0 && n >= 0 && first + n <= 16 ? gr_nvn_put(cb, GRC_SCISSORS, sizeof *g) : NULL;
    if (g) { g->first = first; g->n = n; memcpy(g->r, r, 16 * (size_t)n); return; }
    NVNCALL(ARC3GX_SCISSORS, nvnCommandBufferSetScissors, void (*)(void *, int32_t, int32_t, const int32_t *))(cb, first, n, r);
}
static void arc3gx_depth_ranges(void *cb, int32_t first, int32_t n, const float *r) {   // (gr's depth range command is index 0 only: NVN's call)
    NVNCALL(ARC3GX_DEPTH_RANGES, nvnCommandBufferSetDepthRanges, void (*)(void *, int32_t, int32_t, const float *))(cb, first, n, r);
}
// main+0x777ab4 SetViewportScissorState(st): SetDepthRange(+0x20, +0x28 doubles as floats), SetViewports(0, 1, +0x10), SetScissors(0, 1, +0x30); then for a count
//   +8 of 2 or more, m = count - 1 from the array *(+0): SetViewports(1, m, a), SetDepthRanges(1, m, a + 16 m), SetScissors(1, m, a + 24 m)
void arc3_gfx_set_viewport_scissor(uint8_t *o, const uint8_t *st) {
    float dn = (float)*(const double *)(st + 0x20), df = (float)*(const double *)(st + 0x28);
    void *cb = ARC3GX_CB(o); grc_depth_range *g = gr_nvn_put(cb, GRC_DEPTH_RANGE, sizeof *g);
    if (g) { g->n = dn; g->f = df; }
    else NVNCALL(ARC3GX_DEPTH_RANGE, nvnCommandBufferSetDepthRange, void (*)(void *, float, float))(cb, dn, df);
    arc3gx_viewports(ARC3GX_CB(o), 0, 1, (const float *)(st + 0x10));
    arc3gx_scissors(ARC3GX_CB(o), 0, 1, (const int32_t *)(st + 0x30));
    int32_t n = A3_I32(st, 8);
    if (n < 2) return;
    int32_t m = n - 1; const uint8_t *a = A3_PTR(st, 0), *dr = a + 16 * (int64_t)m, *sc = dr + 8 * (int64_t)m;
    arc3gx_viewports(ARC3GX_CB(o), 1, m, (const float *)a);
    arc3gx_depth_ranges(ARC3GX_CB(o), 1, m, (const float *)dr);
    arc3gx_scissors(ARC3GX_CB(o), 1, m, (const int32_t *)sc);
}
// main+0x777bbc CopyImage(dst texture, dst TextureCopyRegion *, src texture, src TextureCopyRegion *, flags): each region {x, y, z, w, h, d, u16 mip at +0x18,
//   +0x1c base layer, +0x20 layer count} becomes an NVNcopyRegion by its texture's target (TextureGetTarget of the NVNtexture +8): 2D arrays (4, 6) take z / d
//   from the layers (d at least 1), 1D arrays (3) y / h; each texture's view: defaults, levels (mip, 1). CopyTextureToTexture(src, src view, src region, dst,
//   dst view, dst region, flags bit 0)
static void arc3gx_copy_region(int32_t r[6], const uint8_t *g, uint32_t t) {
    int32_t y = A3_I32(g, 4), z, h = A3_I32(g, 0x10), d;
    if (t == 6 || t == 4) { int32_t c = A3_I32(g, 0x20); z = A3_I32(g, 0x1c); d = c > 1 ? c : 1; }
    else { z = A3_I32(g, 8); d = A3_I32(g, 0x14); if (t == 3) { int32_t c = A3_I32(g, 0x20); y = A3_I32(g, 0x1c); h = c > 1 ? c : 1; } }
    r[0] = A3_I32(g, 0); r[1] = y; r[2] = z; r[3] = A3_I32(g, 0xc); r[4] = h; r[5] = d;
}
void arc3_gfx_copy_image(uint8_t *o, const uint8_t *dst, const uint8_t *drg, const uint8_t *src, const uint8_t *srg, uint32_t flags) {
    int32_t dr[6], sr[6]; uint64_t dview[5], sview[5];   // (NVNtextureView: 40 bytes on the game's stack)
    uint32_t t = NVNCALL(ARC3GX_TEX_TARGET, nvnTextureGetTarget, arc3gx_tex_u32_t)(A3_PTR(dst, 8));
    arc3gx_copy_region(dr, drg, t);
    t = NVNCALL(ARC3GX_TEX_TARGET, nvnTextureGetTarget, arc3gx_tex_u32_t)(A3_PTR(src, 8));
    arc3gx_copy_region(sr, srg, t);
    NVNCALL(ARC3GX_VIEW_DEFAULTS, nvnTextureViewSetDefaults, void (*)(void *))(dview);
    NVNCALL(ARC3GX_VIEW_LEVELS, nvnTextureViewSetLevels, arc3gx_view_levels_t)(dview, A3_U16(drg, 0x18), 1);
    NVNCALL(ARC3GX_VIEW_DEFAULTS, nvnTextureViewSetDefaults, void (*)(void *))(sview);
    NVNCALL(ARC3GX_VIEW_LEVELS, nvnTextureViewSetLevels, arc3gx_view_levels_t)(sview, A3_U16(srg, 0x18), 1);
    NVNCALL(ARC3GX_COPY_T2T, nvnCommandBufferCopyTextureToTexture, arc3gx_copy_t)(ARC3GX_CB(o), A3_PTR(src, 8), sview, sr, A3_PTR(dst, 8), dview, dr, (int32_t)(flags & 1));
}
// main+0x777d98 ClearColor(ColorTargetView *, const float rgba[4], const int range[2] or NULL): the view's NVNtexture (+8) and NVNtextureView (+0x10). With a view:
//   its base level, target and (when its layers are set) layer count; else the texture's target. The region {0, 0, 0, max(width >> base, 1), height, depth}: height
//   max(height >> base, 1) unless the target is 1D (0) or 1D array (3), depth max(depth >> base, 1) for 3D (2) (the view's layer count instead when set). A range:
//   1D array y, h; 2D array (4, 6) z, d. Else with the view's layers set: 1D array h, 2D array d = the layer count. ClearTexture(texture, view, region, rgba, 0xf)
void arc3_gfx_clear_color(uint8_t *o, const uint8_t *cv, const float *rgba, const int32_t *range) {
    const void *tex = A3_PTR(cv, 8), *view = A3_PTR(cv, 0x10);
    int32_t r[6] = { 0, 0, 0, 0, 0, 0 }, base = 0, nlev = 0, minl = 0, nl = 0; uint32_t target = 0; int lay;
    if (view) {
        NVNCALL(ARC3GX_VIEW_GET_LEVELS, nvnTextureViewGetLevels, uint8_t (*)(const void *, int32_t *, int32_t *))(view, &base, &nlev);
        NVNCALL(ARC3GX_VIEW_GET_TARGET, nvnTextureViewGetTarget, uint8_t (*)(const void *, uint32_t *))(view, &target);
        lay = NVNCALL(ARC3GX_VIEW_GET_LAYERS, nvnTextureViewGetLayers, uint8_t (*)(const void *, int32_t *, int32_t *))(view, &minl, &nl) == 1;
    } else {
        target = NVNCALL(ARC3GX_TEX_TARGET, nvnTextureGetTarget, arc3gx_tex_u32_t)(tex); lay = 0;
    }
    int32_t w = (int32_t)NVNCALL(ARC3GX_TEX_WIDTH, nvnTextureGetWidth, arc3gx_tex_u32_t)(tex);
    int32_t h = (int32_t)NVNCALL(ARC3GX_TEX_HEIGHT, nvnTextureGetHeight, arc3gx_tex_u32_t)(tex);
    r[4] = h;
    int32_t d = (int32_t)NVNCALL(ARC3GX_TEX_DEPTH, nvnTextureGetDepth, arc3gx_tex_u32_t)(tex);
    int32_t v = w >> (base & 31); r[3] = v > 1 ? v : 1;
    r[5] = d;
    if (target != 0 && target != 3) {
        v = h >> (base & 31); r[4] = v > 1 ? v : 1;
        if (target == 2) { v = d >> (base & 31); r[5] = v > 1 ? v : 1; if (lay) r[5] = nl; }
    }
    if (range) {
        if (target == 3) { r[1] = range[0]; r[4] = range[1]; }
        else if ((target | 2) == 6) { r[2] = range[0]; r[5] = range[1]; }
    } else if (lay) {
        if (target == 3) r[4] = nl;
        else if ((target | 2) == 6) r[5] = nl;
    }
    (void)nlev; (void)minl;
    NVNCALL(ARC3GX_CLEAR_TEX, nvnCommandBufferClearTexture, void (*)(void *, const void *, const void *, const int32_t *, const float *, int32_t))(ARC3GX_CB(o), tex, view, r, rgba, 0xf);
}
// main+0x777fa4 ClearDepthStencil(DepthStencilView *, depth, stencil, mode): SetScissor(0, 0, 0x7fffffff, 0x7fffffff), SetRenderTargets(0, NULL, NULL, the view's
//   NVNtexture +8, NVNtextureView +0x10), then ClearDepthStencil: mode 1 depth (mask 1, stencil mask 0), 2 stencil (depth mask 0, stencil mask -1), 3 both; any
//   other: nn::detail::UnexpectedDefaultImpl("", "", 0) (main+0x32a2fd0, noreturn)
void arc3_gfx_clear_depth_stencil(uint8_t *o, const uint8_t *dv, float depth, int32_t stencil, int32_t mode) {
    void *cb = ARC3GX_CB(o); grc_scissor *s = gr_nvn_put(cb, GRC_SCISSOR, sizeof *s);
    if (s) *s = (grc_scissor){ 0, 0, 0x7fffffff, 0x7fffffff };
    else NVNCALL(ARC3GX_SCISSOR, nvnCommandBufferSetScissor, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(cb, 0, 0, 0x7fffffff, 0x7fffffff);
    NVNCALL(ARC3GX_SET_RT, nvnCommandBufferSetRenderTargets, void (*)(void *, int32_t, const void *, const void *, const void *, const void *))(ARC3GX_CB(o), 0, NULL, NULL, A3_PTR(dv, 8), A3_PTR(dv, 0x10));
    int32_t dm, sm;
    if (mode == 3) { dm = 1; sm = -1; }
    else if (mode == 2) { dm = 0; sm = -1; }
    else if (mode == 1) { dm = 1; sm = 0; }
    else { GR_FN(0x32a2fd0, void (*)(const char *, const char *, int32_t))((const char *)A3_GV(0x3896322), (const char *)A3_GV(0x3896322), 0); __builtin_unreachable(); }
    cb = ARC3GX_CB(o); grc_clear_bound_ds *g = gr_nvn_put(cb, GRC_CLEAR_BOUND_DS, sizeof *g);
    if (g) *g = (grc_clear_bound_ds){ depth, dm, stencil, sm };
    else NVNCALL(ARC3GX_CLEAR_DS, nvnCommandBufferClearDepthStencil, void (*)(void *, float, int32_t, int32_t, int32_t))(cb, depth, dm, stencil, sm);
}
// main+0x7780c0 Resolve(dst texture, a2, a3, src texture) (a leaf: ADRP first, after the BL to the noreturn main+0x32a2fd0): Downsample(src NVNtexture +8,
//   dst NVNtexture +8); the second and third arguments are not read
void arc3_gfx_resolve(uint8_t *o, const uint8_t *dst, uint64_t a2, uint64_t a3, const uint8_t *src) {
    (void)a2; (void)a3;
    NVNCALL(ARC3GX_DOWNSAMPLE, nvnCommandBufferDownsample, void (*)(void *, const void *, const void *))(ARC3GX_CB(o), A3_PTR(src, 8), A3_PTR(dst, 8));
}
// main+0x7780e0 FlushMemory(gpu access bits) (a leaf without a prologue: MOV first, after the BR at +0x7780dc): any of 0x49c0: Barrier(1)
void arc3_gfx_flush_memory(uint8_t *o, uint32_t bits) {
    if (bits & 0x49c0) NVNCALL(ARC3GX_BARRIER, nvnCommandBufferBarrier, void (*)(void *, int32_t))(ARC3GX_CB(o), 1);
}
// main+0x778108 InvalidateMemory(gpu access bits) (a leaf without a prologue: MOV first, after the RET at +0x778104): barrier bits (bits >> 6) & 0x48, bit 4 for any of
//   0x4020, bit 5 for any of 0x2050; Barrier(those) when any
void arc3_gfx_invalidate_memory(uint8_t *o, uint32_t bits) {
    uint32_t b = ((bits >> 6) & 0x48) | ((bits & 0x4020) ? 0x10u : 0) | ((bits & 0x2050) ? 0x20u : 0);
    if (b) NVNCALL(ARC3GX_BARRIER, nvnCommandBufferBarrier, void (*)(void *, int32_t))(ARC3GX_CB(o), (int32_t)b);
}
// main+0x77814c SetLineWidth(width) (a leaf: ADRP first, after the RET at +0x778148)
void arc3_gfx_set_line_width(uint8_t *o, float w) {
    void *cb = ARC3GX_CB(o); grc_line_width *g = gr_nvn_put(cb, GRC_LINE_WIDTH, sizeof *g);
    if (g) g->w = w;
    else NVNCALL(ARC3GX_LINE_WIDTH, nvnCommandBufferSetLineWidth, void (*)(void *, float))(cb, w);
}
// main+0x778160 SetViewports(first, n, ViewportStateInfo[n]: x, y, w, h, min / max depth, 0x30 bytes each): copied to {x, y, w, h}[n] and {min, max}[n] (16 each on
//   the stack), SetViewports(first, n, ...), SetDepthRanges(first, n, ...)
void arc3_gfx_set_viewports(uint8_t *o, int32_t first, int32_t n, const uint8_t *v) {
    float xywh[16 * 4], dr[16 * 2];
    for (int32_t i = 0; i < n && i < 16; i++) { memcpy(xywh + 4 * i, v + 0x30 * (size_t)i, 16); memcpy(dr + 2 * i, v + 0x30 * (size_t)i + 0x10, 8); }   // (the game copies n: 16 at most)
    arc3gx_viewports(ARC3GX_CB(o), first, n, xywh);
    arc3gx_depth_ranges(ARC3GX_CB(o), first, n, dr);
}
// main+0x778230 SetScissors(first, n, ScissorStateInfo[n]: x, y, w, h, 0x20 bytes each): copied to {x, y, w, h}[n] (16 on the stack), SetScissors(first, n, ...)
void arc3_gfx_set_scissors(uint8_t *o, int32_t first, int32_t n, const uint8_t *s) {
    int32_t r[16 * 4];
    for (int32_t i = 0; i < n && i < 16; i++) memcpy(r + 4 * i, s + 0x20 * (size_t)i, 16);   // (the game copies n: 16 at most)
    arc3gx_scissors(ARC3GX_CB(o), first, n, r);
}
// main+0x7782ac SetTexture(slot, stage, texture descriptor slot *, sampler descriptor slot *): the handle from the device (**(o+8): its NVNdevice), BindTexture(stage, slot, handle)
void arc3_gfx_set_texture(uint8_t *o, int32_t slot, int32_t stage, const uint32_t *tex, const uint32_t *smp) {
    uint64_t h = NVNCALL(ARC3GX_TEX_HANDLE, nvnDeviceGetTextureHandle, uint64_t (*)(void *, uint32_t, uint32_t))(A3_PTR(A3_PTR(o, 8), 0), *tex, *smp);
    void *cb = ARC3GX_CB(o); uint32_t st = arc3gx_stage(stage);
    grc_tex *g = gr_nvn_put(cb, GRC_TEXTURE, sizeof *g);
    if (g) *g = (grc_tex){ slot, (int32_t)st, h };
    else NVNCALL(ARC3GX_BIND_TEX, nvnCommandBufferBindTexture, void (*)(void *, uint32_t, int32_t, uint64_t))(cb, st, slot, h);
}
// main+0x778324 / +0x778390 SetConstantBuffer / SetUnorderedAccessBuffer(slot, stage, GpuAddress *, size): BindUniform / StorageBuffer(stage, slot, address, size)
void arc3_gfx_set_constant_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) {
    void *cb = ARC3GX_CB(o); uint32_t st = arc3gx_stage(stage); uint64_t a = arc3gx_addr(ga);
    grc_buf *g = gr_nvn_put(cb, GRC_CONSTANT_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, size };
    else NVNCALL(ARC3GX_BIND_UBO, nvnCommandBufferBindUniformBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, size);
}
void arc3_gfx_set_storage_buffer(uint8_t *o, int32_t slot, int32_t stage, const uint64_t *ga, uint64_t size) {
    void *cb = ARC3GX_CB(o); uint32_t st = arc3gx_stage(stage); uint64_t a = arc3gx_addr(ga);
    grc_buf *g = gr_nvn_put(cb, GRC_STORAGE_BUFFER, sizeof *g);
    if (g) *g = (grc_buf){ slot, (int32_t)st, a, size };
    else NVNCALL(ARC3GX_BIND_SSBO, nvnCommandBufferBindStorageBuffer, void (*)(void *, uint32_t, int32_t, uint64_t, uint64_t))(cb, st, slot, a, size);
}

// ---------- The game's own users ----------
// main+0x131ee4 (o, a, cmd): a screen copy into the texture *(*(o+0x20)+0x18) from a's texture *(a+0xd8). A TextureSubresource (main+0x776e30: u16 mip 0, u32 layer 0)
//   and two TextureCopyRegions (main+0x776e3c: {0, 0, 0, 1, 1, 1, mip 0, base 0, count 1}). The source point: p = *(o+0x38), its matrix *(p+0x18) rows +0x70 / +0x80
//   (x, y of M (p+0x30, +0x34, +0x38, 1): mul, two fused adds, the translation), size p+0x50 / +0x54 (floats to int). a: +0xe0 / +0xe4 its width / height W, H, flags
//   +0x18e (bit 3: through main+0x777bbc, else NVN directly), +0x100 / +0x104 offset, +0x108 / +0x10c scale (both 0: none). The rectangle x0 = W/2 - w/2 + X,
//   y0 = H/2 - Y - h/2, clipped to W x H; nothing when empty
void arc3_gfx_screen_copy(uint8_t *o, uint8_t *a, uint8_t *cmd) {
    int32_t W = A3_I32(a, 0xe0), H = A3_I32(a, 0xe4);
    uint32_t sub[2] = { 0, 0 }, rg1[9], rg2[9];
    GR_FN(0x776e30, void (*)(void *))(sub);
    memset(rg1, 0, sizeof rg1); memset(rg2, 0, sizeof rg2);
    GR_FN(0x776e3c, void (*)(void *))(rg1);
    GR_FN(0x776e3c, void (*)(void *))(rg2);
    const uint8_t *p = A3_PTR(o, 0x38), *m = A3_PTR(p, 0x18);
    float px = A3_F32(p, 0x30), py = A3_F32(p, 0x34), pz = A3_F32(p, 0x38), r[2];
    for (int i = 0; i < 2; i++) {
        const uint8_t *row = m + 0x70 + 0x10 * i;
        float t = A3_F32(row, 0) * px;
        t = __builtin_fmaf(A3_F32(row, 4), py, t);
        t = __builtin_fmaf(A3_F32(row, 8), pz, t);
        r[i] = A3_F32(row, 0xc) + t;
    }
    int32_t w = arc3gx_cvt(A3_F32(p, 0x50)), h = arc3gx_cvt(A3_F32(p, 0x54));
    int32_t x0 = W / 2 - w / 2 + arc3gx_cvt(r[0]);
    int32_t y0 = H / 2 - arc3gx_cvt(r[1]) - h / 2;
    int32_t xs = x0 < 0 ? 0 : x0, ys = y0 < 0 ? 0 : y0;
    int32_t cw0 = (x0 < 0 ? x0 : 0) + w, ch0 = (y0 < 0 ? y0 : 0) + h;
    int32_t cw = cw0 + (W < cw0 + xs ? W - (cw0 + xs) : 0);
    int32_t ch = ch0 + (H < ch0 + ys ? H - (ch0 + ys) : 0);
    if (!(ys < H && xs < W && cw + xs >= 1 && ch + ys >= 1)) return;
    uint8_t fl = a[0x18e];
    float sx = A3_F32(a, 0x108), sy = A3_F32(a, 0x10c);
    int32_t ty = (fl & 8) ? H - (ch + ys) : ys;
    int32_t rx, ry, rw, rh;
    if (sx == 0.0f && sy == 0.0f) { rx = xs; ry = H - ch - ty; rw = cw; rh = ch; }
    else {
        float fx = sx / (float)W, fy = sy / (float)H, t;
        t = fx * (float)xs; t = t + A3_F32(a, 0x100); rx = arc3gx_cvt(t);
        int32_t yy = H - ch - ty;
        t = fy * (float)yy; t = t + A3_F32(a, 0x104); ry = arc3gx_cvt(t);
        t = fx * (float)cw; rw = arc3gx_cvt(t);
        t = fy * (float)ch; rh = arc3gx_cvt(t);
    }
    rg1[0] = (uint32_t)rx; rg1[1] = (uint32_t)ry; rg1[3] = (uint32_t)rw; rg1[4] = (uint32_t)rh;
    int32_t dx = x0 < 0 ? -x0 : 0, dy = y0 < 0 ? -y0 : 0;
    uint8_t *dst = A3_PTR(A3_PTR(o, 0x20), 0x18), *src = A3_PTR(a, 0xd8);
    if (fl & 8) {
        rg2[0] = (uint32_t)dx; rg2[1] = (uint32_t)dy; rg2[3] = (uint32_t)cw; rg2[4] = (uint32_t)ch;
        GR_FN(0x777bbc, void (*)(uint8_t *, uint8_t *, void *, uint8_t *, void *, uint32_t))(cmd, dst, rg2, src, rg1, 0);
        return;
    }
    // NVN directly: the source region {x, y, z, w, h, 1} from rg1; the destination {dx, y, z, cw, ch, 1} with (by the SOURCE texture's target, as the game reads it)
    //   1D array (3): y = the subresource's layer, z = 0; 2D array (4, 6): y = dy, z = the layer; else y = dy, z = 0. Views: levels (rg1's mip, 1) / (the
    //   subresource's mip, 1). CopyTextureToTexture(src, src view, src region, dst, dst view, dst region, 8)
    uint32_t t = NVNCALL(ARC3GX_TEX_TARGET, nvnTextureGetTarget, arc3gx_tex_u32_t)(A3_PTR(src, 8));
    int32_t sr[6] = { (int32_t)rg1[0], (int32_t)rg1[1], (int32_t)rg1[2], (int32_t)rg1[3], (int32_t)rg1[4], 1 }, dr[6];
    dr[0] = dx;
    if (t == 3) { dr[1] = (int32_t)sub[1]; dr[2] = 0; }
    else { dr[1] = dy; dr[2] = (t | 2) == 6 ? (int32_t)sub[1] : 0; }
    dr[3] = cw; dr[4] = ch; dr[5] = 1;
    uint64_t sview[5], dview[5];   // (NVNtextureView: 40 bytes on the game's stack)
    NVNCALL(ARC3GX_VIEW_DEFAULTS, nvnTextureViewSetDefaults, void (*)(void *))(sview);
    NVNCALL(ARC3GX_VIEW_LEVELS, nvnTextureViewSetLevels, arc3gx_view_levels_t)(sview, (uint16_t)rg1[6], 1);
    NVNCALL(ARC3GX_VIEW_DEFAULTS, nvnTextureViewSetDefaults, void (*)(void *))(dview);
    NVNCALL(ARC3GX_VIEW_LEVELS, nvnTextureViewSetLevels, arc3gx_view_levels_t)(dview, (uint16_t)sub[0], 1);
    NVNCALL(ARC3GX_COPY_T2T, nvnCommandBufferCopyTextureToTexture, arc3gx_copy_t)(ARC3GX_CB(cmd), A3_PTR(src, 8), sview, sr, A3_PTR(dst, 8), dview, dr, 8);
}
// the alpha test of main+0x14138c / +0x1418b0 (obj: +0x10 flags (bit 9: alpha test), +0x18 a table of 0x14-byte entries {u8 function; float ref}, chosen by the
//   flags ((f << 4) & 0x30) + (f & 0x30) + ((f >> 2) & 3) x 0x14; +0x40 the nn::gfx BlendState): ColorStateSetAlphaTest(its NVNcolorState +8, main+0x37881c0[the
//   function]), SetAlphaRef(ref), the blend state set (main+0x777788), ColorStateSetAlphaTest(+8, 8 (always)). Without bit 9 only the blend state set
static void arc3gx_alpha_blend(const uint8_t *obj, uint8_t *cmd) {
    uint32_t f = A3_U32(obj, 0x10);
    if (!(f & 0x200)) { GR_FN(0x777788, void (*)(uint8_t *, const uint8_t *))(cmd, A3_PTR(obj, 0x40)); return; }
    const uint8_t *e = A3_PTR(obj, 0x18) + (((f << 4) & 0x30) + (f & 0x30) + ((f >> 2) & 3) * 0x14);
    NVNCALL(ARC3GX_ALPHA_TEST, nvnColorStateSetAlphaTest, void (*)(void *, uint32_t))(A3_PTR(obj, 0x40) + 8, A3_U32(A3_GV(0x37881c0), 4 * (uint32_t)e[0]));
    NVNCALL(ARC3GX_ALPHA_REF, nvnCommandBufferSetAlphaRef, void (*)(void *, float))(ARC3GX_CB(cmd), A3_F32(e, 4));
    GR_FN(0x777788, void (*)(uint8_t *, const uint8_t *))(cmd, A3_PTR(obj, 0x40));
    NVNCALL(ARC3GX_ALPHA_TEST, nvnColorStateSetAlphaTest, void (*)(void *, uint32_t))(A3_PTR(obj, 0x40) + 8, 8);
}
// main+0x14138c (obj, cmd, ctx): the alpha test / blend state as above; then constant buffers through main+0x778324: slot *(*(obj+0x20)+0x18)[u16 obj+0x4a], stage 0,
//   address {e[0] + u32 obj+0x30, e[1]} (e: the 16-byte entry *(*(ctx+0xc8)+0x10) + 16 x (s32)*(*(ctx+0xc8)+0x30)), size (u32 *(obj+0x38)) + 0x230 or 0x230 without
//   it; and when obj+0x38 is set with its +0xc non-zero: slot *(*(obj+0x20)+0x20)[u16 obj+0x4a], stage 3, address {e[0] + its +0xc, e[1]}, size its +8. Then
//   main+0x14161c(obj, cmd, ctx)
void arc3_gfx_alpha_draw_setup(uint8_t *obj, uint8_t *cmd, uint8_t *ctx) {
    arc3gx_alpha_blend(obj, cmd);
    typedef void (*cbuf_t)(uint8_t *, int32_t, int32_t, const uint64_t *, uint64_t);
    uint64_t ga[2];
    const uint8_t *t = A3_PTR(ctx, 0xc8), *e = A3_PTR(t, 0x10) + 16 * (int64_t)A3_I32(t, 0x30);
    ga[0] = A3_U64(e, 0) + A3_U32(obj, 0x30); ga[1] = A3_U64(e, 8);
    const uint8_t *x = A3_PTR(obj, 0x38);
    uint64_t size = x ? (uint64_t)A3_U32(x, 0) + 0x230 : 0x230;
    GR_FN(0x778324, cbuf_t)(cmd, A3_I32(A3_PTR(A3_PTR(obj, 0x20), 0x18), 4 * (uint32_t)A3_U16(obj, 0x4a)), 0, ga, size);
    x = A3_PTR(obj, 0x38);
    if (x && A3_U32(x, 0xc)) {
        t = A3_PTR(ctx, 0xc8); e = A3_PTR(t, 0x10) + 16 * (int64_t)A3_I32(t, 0x30);
        ga[0] = A3_U64(e, 0) + A3_U32(x, 0xc); ga[1] = A3_U64(e, 8);
        GR_FN(0x778324, cbuf_t)(cmd, A3_I32(A3_PTR(A3_PTR(obj, 0x20), 0x20), 4 * (uint32_t)A3_U16(obj, 0x4a)), 3, ga, (uint64_t)A3_U32(x, 8));
    }
    GR_FN(0x14161c, void (*)(uint8_t *, uint8_t *, uint8_t *))(obj, cmd, ctx);
}
// main+0x1418b0 (obj, cmd): the alpha test / blend state only (without bit 9 a tail call of main+0x777788)
void arc3_gfx_alpha_blend(uint8_t *obj, uint8_t *cmd) { arc3gx_alpha_blend(obj, cmd); }
