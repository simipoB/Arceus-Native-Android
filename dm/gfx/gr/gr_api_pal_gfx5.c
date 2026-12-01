// The game renderer for Scarlet / Violet 4.0.0, part six: the two frame loops (the render thread's frame job main+0xccfe14 and the main loop main+0x2b79f60) and
//   Game Freak's blend-state / texture-view caches (main+0x14b28b8 / +0x1664ce4). Every address is a MAIN offset; Violet's words are the same (checked: each
//   function, whole).
//
// The frame loops are translated instruction by instruction, mechanically (scratchpad palk_lift.py over capstone; every instruction is one C statement with its
//   address and text in the comment, every branch target a label, every branch checked to stay inside the function): a register file X[0..31] / VQ[0..31] / NZCV,
//   the function's own stack frame in a local array (its addresses are real: the game functions they call read and write it), loads and stores as the
//   instructions have them (acquire / release where LDAR / STLR), the exclusive pairs (LDXR / LDAXR / LDXP / LDAXP with STXR / STLXR / STXP / STLXP) as a monitor of
//   (address, size, value) whose store is a compare-and-swap of the value the load saw (a lost race reports failure and the game's own loop retries, as on the
//   hardware), CLREX clearing it; the fused FMLA per lane with fmaf. Calls (BL / BLR) go through a small trampoline that loads X0..X8 and Q0..Q7 from the
//   register file, calls, and stores X0 / X1 / Q0..Q3 back: the game's helpers, std::function bodies, mutexes and condition variables are called as the game calls
//   them. The four NVN calls (WindowSetCrop, SyncWait x 2, WindowAcquireTexture; WindowSetPresentInterval) call NVNCALL's target with the same registers instead of
//   the pointer the game loaded from its direct table.
#include "gr.h"
#include <string.h>

#if defined(__aarch64__)
typedef union { uint8_t b[16]; float f[4]; double d[2]; uint32_t u32[4]; uint64_t u64[2]; } pk_v;
typedef struct { uint64_t a, b; } palk_ret;
typedef struct __attribute__((aligned(16))) { uint64_t x[9]; uint64_t pad; pk_v q[8]; } pk_frame;   // x0..x8, q0..q7 in; x0, x1, q0..q3 back
void palk_tramp(pk_frame *f, const void *fn);
__asm__(".text\n.p2align 2\n.globl palk_tramp\n.type palk_tramp, %function\npalk_tramp:\n"
        "  stp x29, x30, [sp, #-32]!\n  mov x29, sp\n  str x19, [sp, #16]\n  mov x19, x0\n  mov x16, x1\n"
        "  ldp q0, q1, [x19, #80]\n  ldp q2, q3, [x19, #112]\n  ldp q4, q5, [x19, #144]\n  ldp q6, q7, [x19, #176]\n"
        "  ldp x0, x1, [x19, #0]\n  ldp x2, x3, [x19, #16]\n  ldp x4, x5, [x19, #32]\n  ldp x6, x7, [x19, #48]\n  ldr x8, [x19, #64]\n"
        "  blr x16\n"
        "  stp x0, x1, [x19, #0]\n  stp q0, q1, [x19, #80]\n  stp q2, q3, [x19, #112]\n"
        "  ldr x19, [sp, #16]\n  ldp x29, x30, [sp], #32\n  ret\n.size palk_tramp, .-palk_tramp\n");
static void pk_call(uint64_t *X, pk_v *VQ, const void *fn) {
    pk_frame f; memcpy(f.x, X, 9 * 8); f.pad = 0; memcpy(f.q, VQ, sizeof f.q);
    palk_tramp(&f, fn);
    X[0] = f.x[0]; X[1] = f.x[1]; memcpy(VQ, f.q, 4 * sizeof(pk_v));
}
#define PK_CALL(off) pk_call(X, VQ, (const void *)(g_gr_main + (off)))
#define PK_CALLP(p) pk_call(X, VQ, (const void *)(p))
#define PK_NVN(slot, name) ((const void *)NVNCALL(slot, name, void (*)(void)))
#define VS(n) (VQ[n].f[0])
#define VD(n) (VQ[n].d[0])
#define VF(n, l) (VQ[n].f[l])
#define VI64(n) (VQ[n].u64[0])
#define VI32(n) (VQ[n].u32[0])
static inline __attribute__((unused)) void pk_vclear(pk_v *v, int keep) { memset(v->b + keep, 0, 16 - keep); }
static inline __attribute__((unused)) void pk_flags_sub64(int *N, int *Z, int *C, int *V, uint64_t a, uint64_t b) {
    uint64_t r = a - b; *N = (int)(r >> 63); *Z = r == 0; *C = a >= b; *V = (int)((((a ^ b) & (a ^ r)) >> 63) & 1);
}
static inline __attribute__((unused)) void pk_flags_sub32(int *N, int *Z, int *C, int *V, uint64_t a64, uint64_t b64) {
    uint32_t a = (uint32_t)a64, b = (uint32_t)b64, r = a - b; *N = (int)(r >> 31); *Z = r == 0; *C = a >= b; *V = (int)((((a ^ b) & (a ^ r)) >> 31) & 1);
}
static inline __attribute__((unused)) void pk_flags_add64(int *N, int *Z, int *C, int *V, uint64_t a, uint64_t b) {
    uint64_t r = a + b; *N = (int)(r >> 63); *Z = r == 0; *C = r < a; *V = (int)(((~(a ^ b) & (a ^ r)) >> 63) & 1);
}
static inline __attribute__((unused)) void pk_flags_add32(int *N, int *Z, int *C, int *V, uint64_t a64, uint64_t b64) {
    uint32_t a = (uint32_t)a64, b = (uint32_t)b64, r = a + b; *N = (int)(r >> 31); *Z = r == 0; *C = r < a; *V = (int)(((~(a ^ b) & (a ^ r)) >> 31) & 1);
}
static inline __attribute__((unused)) void pk_flags_logic64(int *N, int *Z, int *C, int *V, uint64_t r) { *N = (int)(r >> 63); *Z = r == 0; *C = 0; *V = 0; }
static inline __attribute__((unused)) void pk_flags_logic32(int *N, int *Z, int *C, int *V, uint64_t r) { *N = (int)((uint32_t)r >> 31); *Z = (uint32_t)r == 0; *C = 0; *V = 0; }
static inline __attribute__((unused)) void pk_fcmp(int *N, int *Z, int *C, int *V, double a, double b) {
    if (a != a || b != b) { *N = 0; *Z = 0; *C = 1; *V = 1; } else if (a < b) { *N = 1; *Z = 0; *C = 0; *V = 0; }
    else if (a == b) { *N = 0; *Z = 1; *C = 1; *V = 0; } else { *N = 0; *Z = 0; *C = 1; *V = 0; }
}
static inline __attribute__((unused)) uint64_t pk_ror64(uint64_t x, uint64_t n) { n &= 63; return n ? (x >> n) | (x << (64 - n)) : x; }
static inline __attribute__((unused)) uint64_t pk_ror32(uint64_t x64, uint64_t n) { uint32_t x = (uint32_t)x64; n &= 31; return n ? (uint32_t)((x >> n) | (x << (32 - n))) : x; }
static inline __attribute__((unused)) uint64_t pk_fcvtzu64_32(float f) { if (!(f > 0.0f)) return 0; if (f >= 18446744073709551616.0f) return ~0ull; return (uint64_t)f; }
static inline __attribute__((unused)) uint64_t pk_fcvtzu32_32(float f) { if (!(f > 0.0f)) return 0; if (f >= 4294967296.0f) return 0xffffffffu; return (uint32_t)f; }
static inline __attribute__((unused)) unsigned __int128 pk_ld8(void *p) { return __atomic_load_n((uint8_t *)p, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) unsigned __int128 pk_ld16(void *p) { return __atomic_load_n((uint16_t *)p, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) unsigned __int128 pk_ld32(void *p) { return __atomic_load_n((uint32_t *)p, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) unsigned __int128 pk_ld64(void *p) { return __atomic_load_n((uint64_t *)p, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) unsigned __int128 pk_ld128(void *p) { unsigned __int128 e = 0; __atomic_compare_exchange_n((unsigned __int128 *)p, &e, e, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE); return e; }
static inline __attribute__((unused)) int pk_cas8(void *p, unsigned __int128 e, uint64_t v) { uint8_t x = (uint8_t)e; return __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) int pk_cas16(void *p, unsigned __int128 e, uint64_t v) { uint16_t x = (uint16_t)e; return __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) int pk_cas32(void *p, unsigned __int128 e, uint64_t v) { uint32_t x = (uint32_t)e; return __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) int pk_cas64(void *p, unsigned __int128 e, uint64_t v) { uint64_t x = (uint64_t)e; return __atomic_compare_exchange_n((uint64_t *)p, &x, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static inline __attribute__((unused)) int pk_cas128(void *p, unsigned __int128 e, unsigned __int128 v) { return __atomic_compare_exchange_n((unsigned __int128 *)p, &e, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
#define PK_PROLOGUE(a0, a1) \
    uint64_t X[32]; pk_v VQ[32]; int N = 0, Z = 0, C = 0, V = 0; uint64_t MON_A = 0; int MON_S = 0; unsigned __int128 MON_V = 0; \
    uint8_t pk_stack[0x1000] __attribute__((aligned(16))); uint64_t SP = (uint64_t)(uintptr_t)(pk_stack + sizeof pk_stack); \
    memset(X, 0, sizeof X); memset(VQ, 0, sizeof VQ); X[0] = (a0); X[1] = (a1); (void)N; (void)Z; (void)C; (void)V; (void)MON_A; (void)MON_S; (void)MON_V

// main+0xccfe14: the render thread's frame job (o: +0 the presenter; the frame's stage signals, the jobs (std::function), the window crop, the sync waits, the
//   submit / fence / present (main+0xcd1a74 / +0xcd1c54 / +0xcd268c: host code), the next acquire, the timer readback): the whole function, translated
palk_ret palk_frame_job(uint64_t a0, uint64_t a1) {
    PK_PROLOGUE(a0, a1);
    SP = (uint64_t)(SP - 0x130ull);   // ccfe14 sub sp, sp, #0x130
    { uint64_t pk_a = (SP + (uint64_t)(208)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[29]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[30]; }   // ccfe18 stp x29, x30, [sp, #0xd0]
    X[29] = (uint64_t)(SP + 0xd0ull);   // ccfe1c add x29, sp, #0xd0
    { uint64_t pk_a = (SP + (uint64_t)(224)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[27]; }   // ccfe20 stp x28, x27, [sp, #0xe0]
    { uint64_t pk_a = (SP + (uint64_t)(240)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[26]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // ccfe24 stp x26, x25, [sp, #0xf0]
    { uint64_t pk_a = (SP + (uint64_t)(256)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[23]; }   // ccfe28 stp x24, x23, [sp, #0x100]
    { uint64_t pk_a = (SP + (uint64_t)(272)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[22]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[21]; }   // ccfe2c stp x22, x21, [sp, #0x110]
    { uint64_t pk_a = (SP + (uint64_t)(288)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[20]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[19]; }   // ccfe30 stp x20, x19, [sp, #0x120]
    X[28] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // ccfe34 ldr x28, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // ccfe38 ldr x8, [x28]
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(192)));   // ccfe3c ldrb w9, [x8, #0xc0]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_ccfe78;   // ccfe40 cbz w9, #0xccfe78
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(48)));   // ccfe44 ldr x9, [x8, #0x30]
    X[4] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(260)));   // ccfe48 ldr w4, [x8, #0x104]
    X[1] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(248)));   // ccfe4c ldr w1, [x8, #0xf8]
    { uint64_t pk_a = (X[8] + (uint64_t)(252)); X[2] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(pk_a + 0)); X[3] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(pk_a + 4)); }   // ccfe50 ldp w2, w3, [x8, #0xfc]
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(196)));   // ccfe54 ldr w8, [x8, #0xc4]
    X[8] = (uint64_t)(X[8] << 5);   // ccfe58 lsl x8, x8, #5
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(24624)));   // ccfe5c ldr x9, [x9, #0x6030]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(X[8])));   // ccfe60 ldr x0, [x9, x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e0000));   // ccfe64 adrp x8, #0x46e0000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3432)));   // ccfe68 ldr x8, [x8, #0xd68]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // ccfe6c ldr x8, [x8]
    PK_CALLP(PK_NVN(0x475cc88, nvnWindowSetCrop));   // ccfe70 blr x8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // ccfe74 ldr x8, [x28]
    L_ccfe78: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(80)));   // ccfe78 ldr x0, [x8, #0x50]
    PK_CALL(0xcd1e38);   // ccfe7c bl #0xcd1e38
    X[8] = (uint64_t)(X[28] + 0x140ull);   // ccfe80 add x8, x28, #0x140
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // ccfe84 stlr wzr, [x8]
    X[8] = (uint64_t)(SP + 0x40ull);   // ccfe88 add x8, sp, #0x40
    X[27] = (uint64_t)(X[28] + 0x120ull);   // ccfe8c add x27, x28, #0x120
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)) = (uint64_t)X[28];   // ccfe90 str x28, [sp, #0x38]
    X[19] = (uint64_t)(X[8] + 0x20ull);   // ccfe94 add x19, x8, #0x20
    L_ccfe98: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // ccfe98 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // ccfe9c add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // ccfea0 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_ccfe98;   // ccfea4 cbnz w9, #0xccfe98
    X[25] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(224)));   // ccfea8 ldr x25, [x28, #0xe0]
    X[20] = (uint64_t)(X[25] + 0x3d0ull);   // ccfeac add x20, x25, #0x3d0
    X[0] = (uint64_t)(X[20]);   // ccfeb0 mov x0, x20
    PK_CALL(0x343c340);   // ccfeb4 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // ccfeb8 add x8, sp, #0x38
    X[22] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb6b000));   // ccfebc adrp x22, #0xb6b000
    X[22] = (uint64_t)(X[22] + 0x9c0ull);   // ccfec0 add x22, x22, #0x9c0
    X[23] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // ccfec4 adrp x23, #0x2aae000
    X[23] = (uint64_t)(X[23] + 0xfd8ull);   // ccfec8 add x23, x23, #0xfd8
    X[24] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // ccfecc adrp x24, #0x2aae000
    X[24] = (uint64_t)(X[24] + 0xfdcull);   // ccfed0 add x24, x24, #0xfdc
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // ccfed4 stp x28, x8, [sp, #0x60]
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // ccfed8 adrp x21, #0x2aae000
    X[21] = (uint64_t)(X[21] + 0xfe8ull);   // ccfedc add x21, x21, #0xfe8
    X[0] = (uint64_t)(X[25] + 0x360ull);   // ccfee0 add x0, x25, #0x360
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[22]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[23]; }   // ccfee4 stp x22, x23, [sp, #0x40]
    X[1] = (uint64_t)(SP + 0x40ull);   // ccfee8 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[21]; }   // ccfeec stp x24, x21, [sp, #0x50]
    PK_CALL(0xcd17e4);   // ccfef0 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // ccfef4 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_ccff0c;   // ccfef8 cbz x8, #0xccff0c
    X[0] = (uint64_t)(X[19]);   // ccfefc mov x0, x19
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // ccff00 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // ccff04 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // ccff08 blr x8
    L_ccff0c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(936)));   // ccff0c ldr x8, [x25, #0x3a8]
    X[9] = (uint64_t)(X[25] + 0x3f8ull);   // ccff10 add x9, x25, #0x3f8
    X[0] = (uint64_t)(X[25] + 0x3f0ull);   // ccff14 add x0, x25, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // ccff18 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // ccff1c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // ccff20 mov x0, x20
    PK_CALL(0x343c360);   // ccff24 bl #0x343c360
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(1024)));   // ccff28 ldr x26, [x25, #0x400]
    X[25] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(1032)));   // ccff2c ldr x25, [x25, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[25]);   // ccff30 cmp x26, x25
    if (!Z) goto L_cd04d0;   // ccff34 b.ne #0xcd04d0
    L_ccff38: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // ccff38 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // ccff3c add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // ccff40 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_ccff38;   // ccff44 cbnz w9, #0xccff38
    X[25] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(232)));   // ccff48 ldr x25, [x28, #0xe8]
    X[20] = (uint64_t)(X[25] + 0x3d0ull);   // ccff4c add x20, x25, #0x3d0
    X[0] = (uint64_t)(X[20]);   // ccff50 mov x0, x20
    PK_CALL(0x343c340);   // ccff54 bl #0x343c340
    X[0] = (uint64_t)(X[25] + 0x360ull);   // ccff58 add x0, x25, #0x360
    X[8] = (uint64_t)(SP + 0x38ull);   // ccff5c add x8, sp, #0x38
    X[1] = (uint64_t)(SP + 0x40ull);   // ccff60 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // ccff64 stp x28, x8, [sp, #0x60]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[22]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[23]; }   // ccff68 stp x22, x23, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[21]; }   // ccff6c stp x24, x21, [sp, #0x50]
    PK_CALL(0xcd17e4);   // ccff70 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // ccff74 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_ccff8c;   // ccff78 cbz x8, #0xccff8c
    X[0] = (uint64_t)(X[19]);   // ccff7c mov x0, x19
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // ccff80 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // ccff84 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // ccff88 blr x8
    L_ccff8c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(936)));   // ccff8c ldr x8, [x25, #0x3a8]
    X[9] = (uint64_t)(X[25] + 0x3f8ull);   // ccff90 add x9, x25, #0x3f8
    X[0] = (uint64_t)(X[25] + 0x3f0ull);   // ccff94 add x0, x25, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // ccff98 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // ccff9c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // ccffa0 mov x0, x20
    PK_CALL(0x343c360);   // ccffa4 bl #0x343c360
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(1024)));   // ccffa8 ldr x21, [x25, #0x400]
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[25] + (uint64_t)(1032)));   // ccffac ldr x20, [x25, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[20]);   // ccffb0 cmp x21, x20
    if (!Z) goto L_cd0594;   // ccffb4 b.ne #0xcd0594
    L_ccffb8: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // ccffb8 ldr x8, [sp, #0x38]
    X[21] = (uint64_t)(X[8] + 0x140ull);   // ccffbc add x21, x8, #0x140
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // ccffc0 ldr x9, [x8]
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(80)));   // ccffc4 ldr x19, [x9, #0x50]
    { uint64_t pk_a = (X[19] + (uint64_t)(120)); X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // ccffc8 ldp x10, x9, [x19, #0x78]
    X[9] = (uint64_t)(X[9] - X[10]);   // ccffcc sub x9, x9, x10
    X[20] = (uint64_t)(X[9] >> 3);   // ccffd0 lsr x20, x9, #3
    L_ccffd4: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // ccffd4 ldaxr w8, [x21]
    X[10] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0xaull));   // ccffd8 add w10, w8, #0xa
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[10]) : 1; MON_S = 0; X[11] = (uint64_t)(uint32_t)(pk_st); }   // ccffdc stlxr w11, w10, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[11] != 0) goto L_ccffd4;   // ccffe0 cbnz w11, #0xccffd4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[20]);   // ccffe4 cmp w8, w20
    if (C) goto L_cd00e0;   // ccffe8 b.hs #0xcd00e0
    memset(&VQ[7], 0, 16);   // ccffec movi v7.2d, #0000000000000000
    X[22] = (uint64_t)((X[9] >> 3) & 0xffffffffull);   // ccfff0 ubfx x22, x9, #3, #0x20
    L_ccfff4: pk_flags_add32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0xbull);   // ccfff4 cmn w8, #0xb
    if ((C && !Z)) goto L_cd00c8;   // ccfff8 b.hi #0xcd00c8
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[20]);   // ccfffc cmp w8, w20
    if (C) goto L_cd00c8;   // cd0000 b.hs #0xcd00c8
    X[23] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0xaull));   // cd0004 add w23, w8, #0xa
    X[24] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[8]);   // cd0008 mov w24, w8
    L_cd000c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(120)));   // cd000c ldr x8, [x19, #0x78]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[24] << 3))));   // cd0010 ldr x1, [x8, x24, lsl #3]
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[1] + (uint64_t)(648)));   // cd0014 ldrb w8, [x1, #0x288]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0040;   // cd0018 cbz w8, #0xcd0040
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(488)));   // cd001c ldr x8, [x1, #0x1e8]
    if (X[8] != 0) goto L_cd0064;   // cd0020 cbnz x8, #0xcd0064
    L_cd0024: X[2] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(152)));   // cd0024 ldr x2, [x1, #0x98]
    if (X[2] == 0) goto L_cd004c;   // cd0028 cbz x2, #0xcd004c
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(48)));   // cd002c ldr x8, [x1, #0x30]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(112)));   // cd0030 ldr x0, [x8, #0x70]
    PK_CALL(0xb6bb48);   // cd0034 bl #0xb6bb48
    memset(&VQ[7], 0, 16);   // cd0038 movi v7.2d, #0000000000000000
    goto L_cd004c;   // cd003c b #0xcd004c
    L_cd0040: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(160)));   // cd0040 ldr x8, [x1, #0xa0]
    *(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(152)) = (uint64_t)0ull;   // cd0044 str xzr, [x1, #0x98]
    *(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(168)) = (uint64_t)X[8];   // cd0048 str x8, [x1, #0xa8]
    L_cd004c: X[24] = (uint64_t)(X[24] + 0x1ull);   // cd004c add x24, x24, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[24], X[23]);   // cd0050 cmp x24, x23
    if (C) goto L_cd00c8;   // cd0054 b.hs #0xcd00c8
    pk_flags_sub64(&N, &Z, &C, &V, X[24], X[22]);   // cd0058 cmp x24, x22
    if (!C) goto L_cd000c;   // cd005c b.lo #0xcd000c
    goto L_cd00c8;   // cd0060 b #0xcd00c8
    L_cd0064: X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(384)));   // cd0064 ldrb w9, [x8, #0x180]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_cd0024;   // cd0068 cbz w9, #0xcd0024
    { uint64_t pk_a = (X[8] + (uint64_t)(64)); memcpy(&VQ[0], (const void *)(uintptr_t)(pk_a + 0), 16); memset((uint8_t *)&VQ[0] + 16, 0, 0); memcpy(&VQ[1], (const void *)(uintptr_t)(pk_a + 16), 16); memset((uint8_t *)&VQ[1] + 16, 0, 0); }   // cd006c ldp q0, q1, [x8, #0x40]
    X[9] = (uint64_t)(0ull);   // cd0070 mov x9, xzr
    { uint64_t pk_a = (X[8] + (uint64_t)(96)); memcpy(&VQ[2], (const void *)(uintptr_t)(pk_a + 0), 16); memset((uint8_t *)&VQ[2] + 16, 0, 0); memcpy(&VQ[3], (const void *)(uintptr_t)(pk_a + 16), 16); memset((uint8_t *)&VQ[3] + 16, 0, 0); }   // cd0074 ldp q2, q3, [x8, #0x60]
    L_cd0078: X[10] = (uint64_t)(X[8] + X[9]);   // cd0078 add x10, x8, x9
    X[9] = (uint64_t)(X[9] + 0x10ull);   // cd007c add x9, x9, #0x10
    memcpy(&VQ[4], (const void *)(uintptr_t)(X[10] + (uint64_t)(192)), 16); memset((uint8_t *)&VQ[4] + 16, 0, 0);   // cd0080 ldr q4, [x10, #0xc0]
    { float pk_l[4] = { VF(0, 0) * VF(4, 0), VF(0, 1) * VF(4, 0), VF(0, 2) * VF(4, 0), VF(0, 3) * VF(4, 0) }; memcpy(&VQ[6], pk_l, 16); }   // cd0084 fmul v6.4s, v0.4s, v4.s[0]
    { float pk_l[4] = { __builtin_fmaf(VF(1, 0), VF(4, 1), VF(6, 0)), __builtin_fmaf(VF(1, 1), VF(4, 1), VF(6, 1)), __builtin_fmaf(VF(1, 2), VF(4, 1), VF(6, 2)), __builtin_fmaf(VF(1, 3), VF(4, 1), VF(6, 3)) }; memcpy(&VQ[6], pk_l, 16); }   // cd0088 fmla v6.4s, v1.4s, v4.s[1]
    { float pk_l[4] = { __builtin_fmaf(VF(2, 0), VF(4, 2), VF(6, 0)), __builtin_fmaf(VF(2, 1), VF(4, 2), VF(6, 1)), __builtin_fmaf(VF(2, 2), VF(4, 2), VF(6, 2)), __builtin_fmaf(VF(2, 3), VF(4, 2), VF(6, 3)) }; memcpy(&VQ[6], pk_l, 16); }   // cd008c fmla v6.4s, v2.4s, v4.s[2]
    { float pk_l[4] = { __builtin_fmaf(VF(7, 0), VF(3, 0), VF(6, 0)), __builtin_fmaf(VF(7, 1), VF(3, 1), VF(6, 1)), __builtin_fmaf(VF(7, 2), VF(3, 2), VF(6, 2)), __builtin_fmaf(VF(7, 3), VF(3, 3), VF(6, 3)) }; memcpy(&VQ[6], pk_l, 16); }   // cd0090 fmla v6.4s, v7.4s, v3.4s
    { float pk_x = VF(4, 3); float pk_l[4] = { pk_x, pk_x, pk_x, pk_x }; memcpy(&VQ[5], pk_l, 16); }   // cd0094 dup v5.4s, v4.s[3]
    { float pk_l[4] = { VF(3, 0) * VF(6, 0), VF(3, 1) * VF(6, 1), VF(3, 2) * VF(6, 2), VF(3, 3) * VF(6, 3) }; memcpy(&VQ[4], pk_l, 16); }   // cd0098 fmul v4.4s, v3.4s, v6.4s
    pk_flags_sub64(&N, &Z, &C, &V, X[9], 0x60ull);   // cd009c cmp x9, #0x60
    { float pk_l[4] = { VF(4, 0) + VF(4, 1), VF(4, 2) + VF(4, 3), VF(4, 0) + VF(4, 1), VF(4, 2) + VF(4, 3) }; memcpy(&VQ[4], pk_l, 16); }   // cd00a0 faddp v4.4s, v4.4s, v4.4s
    { uint8_t pk_c[32]; memcpy(pk_c, &VQ[4], 16); memcpy(pk_c + 16, &VQ[4], 16); memcpy(&VQ[4], pk_c + 4, 16); }   // cd00a4 ext v4.16b, v4.16b, v4.16b, #4
    { float pk_l[4] = { VF(4, 0) + VF(4, 1), VF(4, 2) + VF(4, 3), VF(4, 0) + VF(4, 1), VF(4, 2) + VF(4, 3) }; memcpy(&VQ[4], pk_l, 16); }   // cd00a8 faddp v4.4s, v4.4s, v4.4s
    { float pk_l[4] = { VF(5, 0) - VF(4, 0), VF(5, 1) - VF(4, 1), VF(5, 2) - VF(4, 2), VF(5, 3) - VF(4, 3) }; memcpy(&VQ[4], pk_l, 16); }   // cd00ac fsub v4.4s, v5.4s, v4.4s
    { float pk_x = VF(4, 0); VF(6, 3) = pk_x; }   // cd00b0 mov v6.s[3], v4.s[0]
    memcpy((void *)(uintptr_t)(X[10] + (uint64_t)(288)), &VQ[6], 16);   // cd00b4 str q6, [x10, #0x120]
    if (!Z) goto L_cd0078;   // cd00b8 b.ne #0xcd0078
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(488)));   // cd00bc ldr x8, [x1, #0x1e8]
    *(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(384)) = (uint8_t)0ull;   // cd00c0 strb wzr, [x8, #0x180]
    goto L_cd0024;   // cd00c4 b #0xcd0024
    L_cd00c8: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd00c8 ldaxr w8, [x21]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0xaull));   // cd00cc add w9, w8, #0xa
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd00d0 stlxr w10, w9, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd00c8;   // cd00d4 cbnz w10, #0xcd00c8
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[20]);   // cd00d8 cmp w8, w20
    if (!C) goto L_ccfff4;   // cd00dc b.lo #0xccfff4
    L_cd00e0: X[23] = (uint64_t)(X[28] + 0x100ull);   // cd00e0 add x23, x28, #0x100
    X[0] = (uint64_t)(X[23]);   // cd00e4 mov x0, x23
    PK_CALL(0x343c340);   // cd00e8 bl #0x343c340
    X[19] = (uint64_t)(X[28] + 0x120ull);   // cd00ec add x19, x28, #0x120
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[19] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd00f0 ldar w8, [x19]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd00f4 cmp w8, #1
    if (!Z) goto L_cd046c;   // cd00f8 b.ne #0xcd046c
    L_cd00fc: X[0] = (uint64_t)(X[23]);   // cd00fc mov x0, x23
    PK_CALL(0x343c360);   // cd0100 bl #0x343c360
    { uint64_t pk_a = (X[28] + (uint64_t)(32)); X[12] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0104 ldp x12, x8, [x28, #0x20]
    X[9] = (uint64_t)(X[8] - X[12]);   // cd0108 sub x9, x8, x12
    X[8] = (uint64_t)(X[9] >> 4);   // cd010c lsr x8, x9, #4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0110 cmp w8, #1
    if ((N != V)) goto L_cd0200;   // cd0114 b.lt #0xcd0200
    X[8] = (uint64_t)(uint32_t)(0ull);   // cd0118 mov w8, wzr
    X[10] = (uint64_t)((uint64_t)(((int64_t)(X[9] << 28)) >> 32));   // cd011c sbfx x10, x9, #4, #0x20
    X[9] = (uint64_t)(uint32_t)(0x18ull);   // cd0120 mov w9, #0x18
    L_cd0124: X[11] = (uint64_t)(X[10] - 0x1ull);   // cd0124 sub x11, x10, #1
    X[13] = (uint64_t)(X[11] << 4);   // cd0128 lsl x13, x11, #4
    X[13] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[12] + (uint64_t)(X[13])));   // cd012c ldr x13, [x12, x13]
    X[14] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[13] + (uint64_t)(648)));   // cd0130 ldrb w14, [x13, #0x288]
    if ((uint32_t)(uint64_t)(uint32_t)X[14] == 0) goto L_cd0158;   // cd0134 cbz w14, #0xcd0158
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[13] + (uint64_t)(88)));   // cd0138 ldr x15, [x13, #0x58]
    X[14] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[15] + (uint64_t)(576)));   // cd013c ldr w14, [x15, #0x240]
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[15] + (uint64_t)(520)));   // cd0140 ldr x15, [x15, #0x208]
    X[16] = (uint64_t)(X[14] * X[9]);   // cd0144 mul x16, x14, x9
    X[16] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[15] + (uint64_t)(X[16])));   // cd0148 ldrb w16, [x15, x16]
    if ((uint32_t)(uint64_t)(uint32_t)X[16] == 0) goto L_cd0720;   // cd014c cbz w16, #0xcd0720
    L_cd0150: X[13] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[13] + (uint64_t)(650)));   // cd0150 ldrb w13, [x13, #0x28a]
    if ((uint32_t)(uint64_t)(uint32_t)X[13] != 0) goto L_cd016c;   // cd0154 cbnz w13, #0xcd016c
    L_cd0158: pk_flags_sub64(&N, &Z, &C, &V, X[10], 0x2ull);   // cd0158 cmp x10, #2
    if ((N != V)) goto L_cd0200;   // cd015c b.lt #0xcd0200
    X[12] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(32)));   // cd0160 ldr x12, [x28, #0x20]
    X[10] = (uint64_t)(X[11]);   // cd0164 mov x10, x11
    goto L_cd0124;   // cd0168 b #0xcd0124
    L_cd016c: pk_flags_sub64(&N, &Z, &C, &V, X[11], ((uint64_t)(int64_t)(int32_t)(uint64_t)(uint32_t)X[8] << 0));   // cd016c cmp x11, w8, sxtw
    if ((Z || N != V)) goto L_cd01d8;   // cd0170 b.le #0xcd01d8
    X[14] = (uint64_t)((uint64_t)(int64_t)(int32_t)(uint64_t)(uint32_t)X[8]);   // cd0174 sxtw x14, w8
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0178 add w8, w8, #1
    X[13] = (uint64_t)(X[12] + (X[14] << 4));   // cd017c add x13, x12, x14, lsl #4
    L_cd0180: X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[13] + (uint64_t)(0)));   // cd0180 ldr x15, [x13]
    X[16] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[15] + (uint64_t)(648)));   // cd0184 ldrb w16, [x15, #0x288]
    if ((uint32_t)(uint64_t)(uint32_t)X[16] == 0) goto L_cd01e4;   // cd0188 cbz w16, #0xcd01e4
    X[17] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[15] + (uint64_t)(88)));   // cd018c ldr x17, [x15, #0x58]
    X[16] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[17] + (uint64_t)(576)));   // cd0190 ldr w16, [x17, #0x240]
    X[17] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[17] + (uint64_t)(520)));   // cd0194 ldr x17, [x17, #0x208]
    X[18] = (uint64_t)(X[16] * X[9]);   // cd0198 mul x18, x16, x9
    X[18] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[17] + (uint64_t)(X[18])));   // cd019c ldrb w18, [x17, x18]
    if ((uint32_t)(uint64_t)(uint32_t)X[18] == 0) goto L_cd0758;   // cd01a0 cbz w18, #0xcd0758
    L_cd01a4: X[15] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[15] + (uint64_t)(650)));   // cd01a4 ldrb w15, [x15, #0x28a]
    if ((uint32_t)(uint64_t)(uint32_t)X[15] != 0) goto L_cd01e4;   // cd01a8 cbnz w15, #0xcd01e4
    X[12] = (uint64_t)(X[12] + (X[11] << 4));   // cd01ac add x12, x12, x11, lsl #4
    { uint64_t pk_a = (X[12] + (uint64_t)(0)); X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd01b0 ldp x14, x15, [x12]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[14]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[15]; }   // cd01b4 stp x14, x15, [sp, #0x40]
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[13] + (uint64_t)(0)));   // cd01b8 ldr x14, [x13]
    X[15] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[13] + (uint64_t)(8)));   // cd01bc ldr w15, [x13, #8]
    *(uint32_t *)(uintptr_t)(X[12] + (uint64_t)(8)) = (uint32_t)(uint64_t)(uint32_t)X[15];   // cd01c0 str w15, [x12, #8]
    *(uint64_t *)(uintptr_t)(X[12] + (uint64_t)(0)) = (uint64_t)X[14];   // cd01c4 str x14, [x12]
    X[12] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(64)));   // cd01c8 ldr x12, [sp, #0x40]
    X[14] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd01cc ldr w14, [sp, #0x48]
    *(uint32_t *)(uintptr_t)(X[13] + (uint64_t)(8)) = (uint32_t)(uint64_t)(uint32_t)X[14];   // cd01d0 str w14, [x13, #8]
    *(uint64_t *)(uintptr_t)(X[13] + (uint64_t)(0)) = (uint64_t)X[12];   // cd01d4 str x12, [x13]
    L_cd01d8: pk_flags_sub64(&N, &Z, &C, &V, X[11], ((uint64_t)(int64_t)(int32_t)(uint64_t)(uint32_t)X[8] << 0));   // cd01d8 cmp x11, w8, sxtw
    if ((!Z && N == V)) goto L_cd0158;   // cd01dc b.gt #0xcd0158
    goto L_cd0200;   // cd01e0 b #0xcd0200
    L_cd01e4: X[14] = (uint64_t)(X[14] + 0x1ull);   // cd01e4 add x14, x14, #1
    X[13] = (uint64_t)(X[13] + 0x10ull);   // cd01e8 add x13, x13, #0x10
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd01ec add w8, w8, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[14], X[11]);   // cd01f0 cmp x14, x11
    if ((N != V)) goto L_cd0180;   // cd01f4 b.lt #0xcd0180
    X[8] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[11]);   // cd01f8 mov w8, w11
    goto L_cd01d8;   // cd01fc b #0xcd01d8
    L_cd0200: X[8] = (uint64_t)(X[28] + 0x140ull);   // cd0200 add x8, x28, #0x140
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd0204 stlr wzr, [x8]
    X[8] = (uint64_t)(SP + 0x40ull);   // cd0208 add x8, sp, #0x40
    X[20] = (uint64_t)(X[8] + 0x20ull);   // cd020c add x20, x8, #0x20
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)) = (uint64_t)X[28];   // cd0210 str x28, [sp, #0x38]
    L_cd0214: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0214 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0218 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd021c stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0214;   // cd0220 cbnz w9, #0xcd0214
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(224)));   // cd0224 ldr x19, [x28, #0xe0]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd0228 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd022c mov x0, x21
    PK_CALL(0x343c340);   // cd0230 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd0234 add x8, sp, #0x38
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb4f000));   // cd0238 adrp x9, #0xb4f000
    X[9] = (uint64_t)(X[9] + 0x724ull);   // cd023c add x9, x9, #0x724
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0240 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd0244 adrp x8, #0x2aae000
    X[8] = (uint64_t)(X[8] + 0xff4ull);   // cd0248 add x8, x8, #0xff4
    X[24] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd024c adrp x24, #0x2aae000
    X[24] = (uint64_t)(X[24] + 0xff8ull);   // cd0250 add x24, x24, #0xff8
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0254 adrp x25, #0x2aaf000
    X[25] = (uint64_t)(X[25] + 0x4ull);   // cd0258 add x25, x25, #4
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd025c add x0, x19, #0x360
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0260 stp x9, x8, [sp, #0x40]
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0264 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd0268 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd026c bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd0270 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0288;   // cd0274 cbz x8, #0xcd0288
    X[0] = (uint64_t)(X[20]);   // cd0278 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd027c stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0280 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0284 blr x8
    L_cd0288: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0288 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd028c add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0290 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0294 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0298 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd029c mov x0, x21
    PK_CALL(0x343c360);   // cd02a0 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd02a4 ldr x22, [x19, #0x400]
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)) = (uint64_t)X[23];   // cd02a8 str x23, [sp, #0x30]
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd02ac ldr x26, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[26]);   // cd02b0 cmp x22, x26
    if (!Z) goto L_cd0618;   // cd02b4 b.ne #0xcd0618
    L_cd02b8: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd02b8 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd02bc add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd02c0 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd02b8;   // cd02c4 cbnz w9, #0xcd02b8
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(232)));   // cd02c8 ldr x19, [x28, #0xe8]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd02cc add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd02d0 mov x0, x21
    PK_CALL(0x343c340);   // cd02d4 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd02d8 add x8, sp, #0x38
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd02dc add x0, x19, #0x360
    X[1] = (uint64_t)(SP + 0x40ull);   // cd02e0 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd02e4 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb4f000));   // cd02e8 adrp x8, #0xb4f000
    X[9] = (uint64_t)(X[8] + 0x724ull);   // cd02ec add x9, x8, #0x724
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd02f0 adrp x8, #0x2aae000
    X[8] = (uint64_t)(X[8] + 0xff4ull);   // cd02f4 add x8, x8, #0xff4
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd02f8 stp x9, x8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd02fc stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd0300 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd0304 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd031c;   // cd0308 cbz x8, #0xcd031c
    X[0] = (uint64_t)(X[20]);   // cd030c mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0310 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0314 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0318 blr x8
    L_cd031c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd031c ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0320 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0324 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0328 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd032c bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0330 mov x0, x21
    PK_CALL(0x343c360);   // cd0334 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0338 ldr x22, [x19, #0x400]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd033c ldr x21, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[21]);   // cd0340 cmp x22, x21
    if (!Z) goto L_cd069c;   // cd0344 b.ne #0xcd069c
    L_cd0348: X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // cd0348 ldr x20, [sp, #0x38]
    X[22] = (uint64_t)(X[20] + 0x140ull);   // cd034c add x22, x20, #0x140
    { uint64_t pk_a = (X[20] + (uint64_t)(32)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0350 ldp x9, x8, [x20, #0x20]
    X[9] = (uint64_t)(X[8] - X[9]);   // cd0354 sub x9, x8, x9
    X[21] = (uint64_t)(X[9] >> 4);   // cd0358 lsr x21, x9, #4
    L_cd035c: MON_A = (X[22] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd035c ldaxr w8, [x22]
    X[10] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x4ull));   // cd0360 add w10, w8, #4
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[22] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[10]) : 1; MON_S = 0; X[11] = (uint64_t)(uint32_t)(pk_st); }   // cd0364 stlxr w11, w10, [x22]
    if ((uint32_t)(uint64_t)(uint32_t)X[11] != 0) goto L_cd035c;   // cd0368 cbnz w11, #0xcd035c
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[21]);   // cd036c cmp w8, w21
    if (C) goto L_cd040c;   // cd0370 b.hs #0xcd040c
    X[23] = (uint64_t)((X[9] >> 4) & 0xffffffffull);   // cd0374 ubfx x23, x9, #4, #0x20
    X[24] = (uint64_t)(uint32_t)(0x18ull);   // cd0378 mov w24, #0x18
    L_cd037c: pk_flags_add32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x5ull);   // cd037c cmn w8, #5
    if ((C && !Z)) goto L_cd03f4;   // cd0380 b.hi #0xcd03f4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[21]);   // cd0384 cmp w8, w21
    if (C) goto L_cd03f4;   // cd0388 b.hs #0xcd03f4
    X[25] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x4ull));   // cd038c add w25, w8, #4
    X[8] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[8]);   // cd0390 mov w8, w8
    X[26] = (uint64_t)(X[8] + 0x1ull);   // cd0394 add x26, x8, #1
    X[19] = (uint64_t)(X[8] << 4);   // cd0398 lsl x19, x8, #4
    L_cd039c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(32)));   // cd039c ldr x8, [x20, #0x20]
    X[2] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(X[19])));   // cd03a0 ldr x2, [x8, x19]
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[2] + (uint64_t)(648)));   // cd03a4 ldrb w9, [x2, #0x288]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_cd03dc;   // cd03a8 cbz w9, #0xcd03dc
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[2] + (uint64_t)(88)));   // cd03ac ldr x10, [x2, #0x58]
    X[9] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[10] + (uint64_t)(576)));   // cd03b0 ldr w9, [x10, #0x240]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(520)));   // cd03b4 ldr x10, [x10, #0x208]
    X[11] = (uint64_t)(X[9] * X[24]);   // cd03b8 mul x11, x9, x24
    X[11] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[10] + (uint64_t)(X[11])));   // cd03bc ldrb w11, [x10, x11]
    if ((uint32_t)(uint64_t)(uint32_t)X[11] == 0) goto L_cd0740;   // cd03c0 cbz w11, #0xcd0740
    L_cd03c4: X[8] = (uint64_t)(X[8] + X[19]);   // cd03c4 add x8, x8, x19
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(8)));   // cd03c8 ldr w8, [x8, #8]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[2] + (uint64_t)(96)));   // cd03cc ldr x9, [x2, #0x60]
    X[0] = (uint64_t)(X[20]);   // cd03d0 mov x0, x20
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)((X[8] << 3))));   // cd03d4 ldr x1, [x9, x8, lsl #3]
    PK_CALL(0xb4f868);   // cd03d8 bl #0xb4f868
    L_cd03dc: pk_flags_sub64(&N, &Z, &C, &V, X[26], X[25]);   // cd03dc cmp x26, x25
    if (C) goto L_cd03f4;   // cd03e0 b.hs #0xcd03f4
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[23]);   // cd03e4 cmp x26, x23
    X[26] = (uint64_t)(X[26] + 0x1ull);   // cd03e8 add x26, x26, #1
    X[19] = (uint64_t)(X[19] + 0x10ull);   // cd03ec add x19, x19, #0x10
    if (!C) goto L_cd039c;   // cd03f0 b.lo #0xcd039c
    L_cd03f4: MON_A = (X[22] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd03f4 ldaxr w8, [x22]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x4ull));   // cd03f8 add w9, w8, #4
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[22] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd03fc stlxr w10, w9, [x22]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd03f4;   // cd0400 cbnz w10, #0xcd03f4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[21]);   // cd0404 cmp w8, w21
    if (!C) goto L_cd037c;   // cd0408 b.lo #0xcd037c
    L_cd040c: X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd040c ldr x19, [sp, #0x30]
    X[0] = (uint64_t)(X[19]);   // cd0410 mov x0, x19
    PK_CALL(0x343c340);   // cd0414 bl #0x343c340
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0418 ldar w8, [x27]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd041c cmp w8, #1
    if (!Z) goto L_cd049c;   // cd0420 b.ne #0xcd049c
    L_cd0424: X[0] = (uint64_t)(X[19]);   // cd0424 mov x0, x19
    PK_CALL(0x343c360);   // cd0428 bl #0x343c360
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(32)));   // cd042c ldr x8, [x28, #0x20]
    *(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(40)) = (uint64_t)X[8];   // cd0430 str x8, [x28, #0x28]
    X[10] = (uint64_t)(X[28]);   // cd0434 mov x10, x28
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(88))); X[10] = (uint64_t)((X[10] + (uint64_t)(88)));   // cd0438 ldr x8, [x10, #0x58]!
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // cd043c ldr x9, [x28]
    *(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(96)) = (uint64_t)X[8];   // cd0440 str x8, [x28, #0x60]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(80)));   // cd0444 ldr x9, [x9, #0x50]
    { uint64_t pk_a = (X[9] + (uint64_t)(120)); X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0448 ldp x22, x23, [x9, #0x78]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[23]);   // cd044c cmp x22, x23
    if (Z) goto L_cd0738;   // cd0450 b.eq #0xcd0738
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd0454 adrp x21, #0x4765000
    X[21] = (uint64_t)(X[21] + 0xa38ull);   // cd0458 add x21, x21, #0xa38
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)) = (uint64_t)X[10];   // cd045c str x10, [sp, #0x28]
    X[24] = (uint64_t)(uint32_t)(0x18ull);   // cd0460 mov w24, #0x18
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd0464 adrp x25, #0x4765000
    goto L_cd1394;   // cd0468 b #0xcd1394
    L_cd046c: X[20] = (uint64_t)(X[28] + 0xf0ull);   // cd046c add x20, x28, #0xf0
    X[0] = (uint64_t)(X[20]);   // cd0470 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd0474 mov x1, x23
    PK_CALL(0x343c390);   // cd0478 bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[19] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd047c ldar w8, [x19]
    L_cd0480: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0480 cmp w8, #1
    if (Z) goto L_cd00fc;   // cd0484 b.eq #0xcd00fc
    X[0] = (uint64_t)(X[20]);   // cd0488 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd048c mov x1, x23
    PK_CALL(0x343c390);   // cd0490 bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0494 ldar w8, [x27]
    goto L_cd0480;   // cd0498 b #0xcd0480
    L_cd049c: X[20] = (uint64_t)(X[28] + 0xf0ull);   // cd049c add x20, x28, #0xf0
    X[0] = (uint64_t)(X[20]);   // cd04a0 mov x0, x20
    X[1] = (uint64_t)(X[19]);   // cd04a4 mov x1, x19
    PK_CALL(0x343c390);   // cd04a8 bl #0x343c390
    X[8] = (uint64_t)(X[28] + 0x120ull);   // cd04ac add x8, x28, #0x120
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd04b0 ldar w8, [x8]
    L_cd04b4: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd04b4 cmp w8, #1
    if (Z) goto L_cd0424;   // cd04b8 b.eq #0xcd0424
    X[0] = (uint64_t)(X[20]);   // cd04bc mov x0, x20
    X[1] = (uint64_t)(X[19]);   // cd04c0 mov x1, x19
    PK_CALL(0x343c390);   // cd04c4 bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd04c8 ldar w8, [x27]
    goto L_cd04b4;   // cd04cc b #0xcd04b4
    L_cd04d0: *(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)) = (uint64_t)X[19];   // cd04d0 str x19, [sp, #0x30]
    X[21] = (uint64_t)(X[26]);   // cd04d4 mov x21, x26
    X[19] = (uint64_t)(X[24]);   // cd04d8 mov x19, x24
    X[24] = (uint64_t)(X[23]);   // cd04dc mov x24, x23
    X[23] = (uint64_t)(X[22]);   // cd04e0 mov x23, x22
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[21]); X[21] = (uint64_t)(X[21] + (uint64_t)(8));   // cd04e4 ldr x22, [x21], #8
    X[20] = (uint64_t)(X[22] + 0x3f0ull);   // cd04e8 add x20, x22, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd04ec mov x0, x20
    PK_CALL(0x343c340);   // cd04f0 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd04f4 add x0, x22, #0x410
    X[22] = (uint64_t)(X[23]);   // cd04f8 mov x22, x23
    X[23] = (uint64_t)(X[24]);   // cd04fc mov x23, x24
    X[24] = (uint64_t)(X[19]);   // cd0500 mov x24, x19
    PK_CALL(0x343c3a0);   // cd0504 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd0508 mov x0, x20
    PK_CALL(0x343c360);   // cd050c bl #0x343c360
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd0510 ldr x19, [sp, #0x30]
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[25]);   // cd0514 cmp x21, x25
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd0518 adrp x21, #0x2aae000
    X[21] = (uint64_t)(X[21] + 0xfe8ull);   // cd051c add x21, x21, #0xfe8
    if (Z) goto L_ccff38;   // cd0520 b.eq #0xccff38
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(8)));   // cd0524 ldr x21, [x26, #8]
    X[20] = (uint64_t)(X[21] + 0x3f0ull);   // cd0528 add x20, x21, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd052c mov x0, x20
    PK_CALL(0x343c340);   // cd0530 bl #0x343c340
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd0534 ldr x19, [sp, #0x30]
    X[0] = (uint64_t)(X[21] + 0x410ull);   // cd0538 add x0, x21, #0x410
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd053c adrp x21, #0x2aae000
    X[21] = (uint64_t)(X[21] + 0xfe8ull);   // cd0540 add x21, x21, #0xfe8
    PK_CALL(0x343c3a0);   // cd0544 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd0548 mov x0, x20
    PK_CALL(0x343c360);   // cd054c bl #0x343c360
    X[26] = (uint64_t)(X[26] + 0x10ull);   // cd0550 add x26, x26, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[25]);   // cd0554 cmp x26, x25
    if (Z) goto L_ccff38;   // cd0558 b.eq #0xccff38
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd055c ldr x19, [sp, #0x30]
    L_cd0560: X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)X[26]); X[26] = (uint64_t)(X[26] + (uint64_t)(8));   // cd0560 ldr x21, [x26], #8
    X[20] = (uint64_t)(X[21] + 0x3f0ull);   // cd0564 add x20, x21, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd0568 mov x0, x20
    PK_CALL(0x343c340);   // cd056c bl #0x343c340
    X[0] = (uint64_t)(X[21] + 0x410ull);   // cd0570 add x0, x21, #0x410
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aae000));   // cd0574 adrp x21, #0x2aae000
    X[21] = (uint64_t)(X[21] + 0xfe8ull);   // cd0578 add x21, x21, #0xfe8
    PK_CALL(0x343c3a0);   // cd057c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd0580 mov x0, x20
    PK_CALL(0x343c360);   // cd0584 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[25], X[26]);   // cd0588 cmp x25, x26
    if (Z) goto L_ccff38;   // cd058c b.eq #0xccff38
    goto L_cd0560;   // cd0590 b #0xcd0560
    L_cd0594: X[22] = (uint64_t)(X[21]);   // cd0594 mov x22, x21
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[22]); X[22] = (uint64_t)(X[22] + (uint64_t)(8));   // cd0598 ldr x23, [x22], #8
    X[19] = (uint64_t)(X[23] + 0x3f0ull);   // cd059c add x19, x23, #0x3f0
    X[0] = (uint64_t)(X[19]);   // cd05a0 mov x0, x19
    PK_CALL(0x343c340);   // cd05a4 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd05a8 add x0, x23, #0x410
    PK_CALL(0x343c3a0);   // cd05ac bl #0x343c3a0
    X[0] = (uint64_t)(X[19]);   // cd05b0 mov x0, x19
    PK_CALL(0x343c360);   // cd05b4 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[20]);   // cd05b8 cmp x22, x20
    if (Z) goto L_ccffb8;   // cd05bc b.eq #0xccffb8
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(8)));   // cd05c0 ldr x22, [x21, #8]
    X[19] = (uint64_t)(X[22] + 0x3f0ull);   // cd05c4 add x19, x22, #0x3f0
    X[0] = (uint64_t)(X[19]);   // cd05c8 mov x0, x19
    PK_CALL(0x343c340);   // cd05cc bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd05d0 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd05d4 bl #0x343c3a0
    X[0] = (uint64_t)(X[19]);   // cd05d8 mov x0, x19
    PK_CALL(0x343c360);   // cd05dc bl #0x343c360
    X[21] = (uint64_t)(X[21] + 0x10ull);   // cd05e0 add x21, x21, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[20]);   // cd05e4 cmp x21, x20
    if (Z) goto L_ccffb8;   // cd05e8 b.eq #0xccffb8
    L_cd05ec: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[21]); X[21] = (uint64_t)(X[21] + (uint64_t)(8));   // cd05ec ldr x22, [x21], #8
    X[19] = (uint64_t)(X[22] + 0x3f0ull);   // cd05f0 add x19, x22, #0x3f0
    X[0] = (uint64_t)(X[19]);   // cd05f4 mov x0, x19
    PK_CALL(0x343c340);   // cd05f8 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd05fc add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd0600 bl #0x343c3a0
    X[0] = (uint64_t)(X[19]);   // cd0604 mov x0, x19
    PK_CALL(0x343c360);   // cd0608 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[20], X[21]);   // cd060c cmp x20, x21
    if (Z) goto L_ccffb8;   // cd0610 b.eq #0xccffb8
    goto L_cd05ec;   // cd0614 b #0xcd05ec
    L_cd0618: X[19] = (uint64_t)(X[22]);   // cd0618 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd061c ldr x23, [x19], #8
    X[21] = (uint64_t)(X[23] + 0x3f0ull);   // cd0620 add x21, x23, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd0624 mov x0, x21
    PK_CALL(0x343c340);   // cd0628 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd062c add x0, x23, #0x410
    PK_CALL(0x343c3a0);   // cd0630 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0634 mov x0, x21
    PK_CALL(0x343c360);   // cd0638 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd063c cmp x19, x26
    if (Z) goto L_cd02b8;   // cd0640 b.eq #0xcd02b8
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd0644 ldr x19, [x22, #8]
    X[21] = (uint64_t)(X[19] + 0x3f0ull);   // cd0648 add x21, x19, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd064c mov x0, x21
    PK_CALL(0x343c340);   // cd0650 bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd0654 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd0658 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd065c mov x0, x21
    PK_CALL(0x343c360);   // cd0660 bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd0664 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd0668 cmp x19, x26
    if (Z) goto L_cd02b8;   // cd066c b.eq #0xcd02b8
    L_cd0670: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd0670 ldr x22, [x19], #8
    X[21] = (uint64_t)(X[22] + 0x3f0ull);   // cd0674 add x21, x22, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd0678 mov x0, x21
    PK_CALL(0x343c340);   // cd067c bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd0680 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd0684 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0688 mov x0, x21
    PK_CALL(0x343c360);   // cd068c bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[19]);   // cd0690 cmp x26, x19
    if (Z) goto L_cd02b8;   // cd0694 b.eq #0xcd02b8
    goto L_cd0670;   // cd0698 b #0xcd0670
    L_cd069c: X[19] = (uint64_t)(X[22]);   // cd069c mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd06a0 ldr x23, [x19], #8
    X[20] = (uint64_t)(X[23] + 0x3f0ull);   // cd06a4 add x20, x23, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd06a8 mov x0, x20
    PK_CALL(0x343c340);   // cd06ac bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd06b0 add x0, x23, #0x410
    PK_CALL(0x343c3a0);   // cd06b4 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd06b8 mov x0, x20
    PK_CALL(0x343c360);   // cd06bc bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd06c0 cmp x19, x21
    if (Z) goto L_cd0348;   // cd06c4 b.eq #0xcd0348
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd06c8 ldr x19, [x22, #8]
    X[20] = (uint64_t)(X[19] + 0x3f0ull);   // cd06cc add x20, x19, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd06d0 mov x0, x20
    PK_CALL(0x343c340);   // cd06d4 bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd06d8 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd06dc bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd06e0 mov x0, x20
    PK_CALL(0x343c360);   // cd06e4 bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd06e8 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd06ec cmp x19, x21
    if (Z) goto L_cd0348;   // cd06f0 b.eq #0xcd0348
    L_cd06f4: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd06f4 ldr x22, [x19], #8
    X[20] = (uint64_t)(X[22] + 0x3f0ull);   // cd06f8 add x20, x22, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd06fc mov x0, x20
    PK_CALL(0x343c340);   // cd0700 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd0704 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd0708 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd070c mov x0, x20
    PK_CALL(0x343c360);   // cd0710 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[19]);   // cd0714 cmp x21, x19
    if (Z) goto L_cd0348;   // cd0718 b.eq #0xcd0348
    goto L_cd06f4;   // cd071c b #0xcd06f4
    L_cd0720: X[14] = (uint64_t)(X[15] + X[14] * X[9]);   // cd0720 madd x14, x14, x9, x15
    X[14] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[14] + (uint64_t)(16)));   // cd0724 ldrb w14, [x14, #0x10]
    if ((uint32_t)(uint64_t)(uint32_t)X[14] != 0) goto L_cd0150;   // cd0728 cbnz w14, #0xcd0150
    X[14] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[13] + (uint64_t)(649)));   // cd072c ldrb w14, [x13, #0x289]
    if ((uint32_t)(uint64_t)(uint32_t)X[14] != 0) goto L_cd0150;   // cd0730 cbnz w14, #0xcd0150
    goto L_cd0158;   // cd0734 b #0xcd0158
    L_cd0738: X[9] = (uint64_t)(X[8]);   // cd0738 mov x9, x8
    goto L_cd0774;   // cd073c b #0xcd0774
    L_cd0740: X[9] = (uint64_t)(X[10] + X[9] * X[24]);   // cd0740 madd x9, x9, x24, x10
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[9] + (uint64_t)(16)));   // cd0744 ldrb w9, [x9, #0x10]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd03c4;   // cd0748 cbnz w9, #0xcd03c4
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[2] + (uint64_t)(649)));   // cd074c ldrb w9, [x2, #0x289]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_cd03dc;   // cd0750 cbz w9, #0xcd03dc
    goto L_cd03c4;   // cd0754 b #0xcd03c4
    L_cd0758: X[16] = (uint64_t)(X[17] + X[16] * X[9]);   // cd0758 madd x16, x16, x9, x17
    X[16] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[16] + (uint64_t)(16)));   // cd075c ldrb w16, [x16, #0x10]
    if ((uint32_t)(uint64_t)(uint32_t)X[16] != 0) goto L_cd01a4;   // cd0760 cbnz w16, #0xcd01a4
    X[16] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[15] + (uint64_t)(649)));   // cd0764 ldrb w16, [x15, #0x289]
    if ((uint32_t)(uint64_t)(uint32_t)X[16] != 0) goto L_cd01a4;   // cd0768 cbnz w16, #0xcd01a4
    goto L_cd01e4;   // cd076c b #0xcd01e4
    L_cd0770: { uint64_t pk_a = (X[28] + (uint64_t)(88)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0770 ldp x8, x9, [x28, #0x58]
    L_cd0774: X[10] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[28] + (uint64_t)(208)));   // cd0774 ldr w10, [x28, #0xd0]
    X[10] = (uint64_t)(uint32_t)((uint32_t)(~((uint64_t)(uint32_t)X[10])));   // cd0778 mvn w10, w10
    X[10] = (uint64_t)(X[10] & 0x1ull);   // cd077c and x10, x10, #1
    *(uint32_t *)(uintptr_t)(X[28] + (uint64_t)(208)) = (uint32_t)(uint64_t)(uint32_t)X[10];   // cd0780 str w10, [x28, #0xd0]
    X[10] = (uint64_t)(X[28] + (X[10] << 5));   // cd0784 add x10, x28, x10, lsl #5
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(144)));   // cd0788 ldr x10, [x10, #0x90]
    X[0] = (uint64_t)(X[10]);   // cd078c mov x0, x10
    X[8] = (uint64_t)(X[9] - X[8]);   // cd0790 sub x8, x9, x8
    X[8] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[8] >> 3));   // cd0794 asr x8, x8, #3
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(8))); X[0] = (uint64_t)((X[0] + (uint64_t)(8)));   // cd0798 ldr x9, [x0, #8]!
    X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(16)));   // cd079c ldr x11, [x10, #0x10]
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd07a0 ldr x23, [sp, #0x30]
    X[12] = (uint64_t)(X[11] - X[9]);   // cd07a4 sub x12, x11, x9
    X[11] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[12] >> 3));   // cd07a8 asr x11, x12, #3
    pk_flags_sub64(&N, &Z, &C, &V, X[8], ((uint64_t)((int64_t)X[12] >> 3)));   // cd07ac cmp x8, x12, asr #3
    if ((C && !Z)) goto L_cd137c;   // cd07b0 b.hi #0xcd137c
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[11]);   // cd07b4 cmp x8, x11
    if (!C) goto L_cd1370;   // cd07b8 b.lo #0xcd1370
    L_cd07bc: X[8] = (uint64_t)(X[28] + 0x140ull);   // cd07bc add x8, x28, #0x140
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd07c0 stlr wzr, [x8]
    X[8] = (uint64_t)(SP + 0x40ull);   // cd07c4 add x8, sp, #0x40
    X[20] = (uint64_t)(X[8] + 0x20ull);   // cd07c8 add x20, x8, #0x20
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)) = (uint64_t)X[28];   // cd07cc str x28, [sp, #0x38]
    L_cd07d0: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd07d0 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd07d4 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd07d8 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd07d0;   // cd07dc cbnz w9, #0xcd07d0
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(224)));   // cd07e0 ldr x19, [x28, #0xe0]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd07e4 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd07e8 mov x0, x21
    PK_CALL(0x343c340);   // cd07ec bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd07f0 add x8, sp, #0x38
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb6d000));   // cd07f4 adrp x9, #0xb6d000
    X[9] = (uint64_t)(X[9] + 0x424ull);   // cd07f8 add x9, x9, #0x424
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd07fc stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0800 adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x10ull);   // cd0804 add x8, x8, #0x10
    X[24] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0808 adrp x24, #0x2aaf000
    X[24] = (uint64_t)(X[24] + 0x14ull);   // cd080c add x24, x24, #0x14
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0810 adrp x25, #0x2aaf000
    X[25] = (uint64_t)(X[25] + 0x20ull);   // cd0814 add x25, x25, #0x20
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd0818 add x0, x19, #0x360
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd081c stp x9, x8, [sp, #0x40]
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0820 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd0824 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd0828 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd082c ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0844;   // cd0830 cbz x8, #0xcd0844
    X[0] = (uint64_t)(X[20]);   // cd0834 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0838 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd083c stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0840 blr x8
    L_cd0844: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0844 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0848 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd084c add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0850 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0854 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0858 mov x0, x21
    PK_CALL(0x343c360);   // cd085c bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0860 ldr x22, [x19, #0x400]
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd0864 ldr x26, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[26]);   // cd0868 cmp x22, x26
    if (!Z) goto L_cd1040;   // cd086c b.ne #0xcd1040
    L_cd0870: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0870 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0874 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0878 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0870;   // cd087c cbnz w9, #0xcd0870
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(232)));   // cd0880 ldr x19, [x28, #0xe8]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd0884 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd0888 mov x0, x21
    PK_CALL(0x343c340);   // cd088c bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd0890 add x8, sp, #0x38
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd0894 add x0, x19, #0x360
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0898 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd089c stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb6d000));   // cd08a0 adrp x8, #0xb6d000
    X[9] = (uint64_t)(X[8] + 0x424ull);   // cd08a4 add x9, x8, #0x424
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd08a8 adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x10ull);   // cd08ac add x8, x8, #0x10
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd08b0 stp x9, x8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd08b4 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd08b8 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd08bc ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd08d4;   // cd08c0 cbz x8, #0xcd08d4
    X[0] = (uint64_t)(X[20]);   // cd08c4 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd08c8 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd08cc stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd08d0 blr x8
    L_cd08d4: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd08d4 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd08d8 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd08dc add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd08e0 stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd08e4 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd08e8 mov x0, x21
    PK_CALL(0x343c360);   // cd08ec bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd08f0 ldr x22, [x19, #0x400]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd08f4 ldr x21, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[21]);   // cd08f8 cmp x22, x21
    if (!Z) goto L_cd10c8;   // cd08fc b.ne #0xcd10c8
    L_cd0900: X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // cd0900 ldr x19, [sp, #0x38]
    X[21] = (uint64_t)(X[19] + 0x140ull);   // cd0904 add x21, x19, #0x140
    { uint64_t pk_a = (X[19] + (uint64_t)(88)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0908 ldp x9, x8, [x19, #0x58]
    X[8] = (uint64_t)(X[8] - X[9]);   // cd090c sub x8, x8, x9
    X[20] = (uint64_t)(X[8] >> 3);   // cd0910 lsr x20, x8, #3
    L_cd0914: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0914 ldaxr w8, [x21]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0918 add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd091c stlxr w10, w9, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0914;   // cd0920 cbnz w10, #0xcd0914
    goto L_cd0944;   // cd0924 b #0xcd0944
    L_cd0928: X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(88)));   // cd0928 ldr x9, [x19, #0x58]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(((uint64_t)(uint32_t)(uint64_t)(uint32_t)X[8] << 3))));   // cd092c ldr x0, [x9, w8, uxtw #3]
    PK_CALL(0xb6d4c0);   // cd0930 bl #0xb6d4c0
    L_cd0934: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0934 ldaxr w8, [x21]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0938 add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd093c stlxr w10, w9, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0934;   // cd0940 cbnz w10, #0xcd0934
    L_cd0944: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[20]);   // cd0944 cmp w8, w20
    if (!C) goto L_cd0928;   // cd0948 b.lo #0xcd0928
    X[0] = (uint64_t)(X[23]);   // cd094c mov x0, x23
    PK_CALL(0x343c340);   // cd0950 bl #0x343c340
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0954 ldar w8, [x27]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0958 cmp w8, #1
    if (!Z) goto L_cd0fa4;   // cd095c b.ne #0xcd0fa4
    L_cd0960: X[0] = (uint64_t)(X[23]);   // cd0960 mov x0, x23
    PK_CALL(0x343c360);   // cd0964 bl #0x343c360
    X[8] = (uint64_t)(X[28] + 0x148ull);   // cd0968 add x8, x28, #0x148
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd096c stlr wzr, [x8]
    X[8] = (uint64_t)(X[28] + 0x144ull);   // cd0970 add x8, x28, #0x144
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd0974 stlr wzr, [x8]
    X[8] = (uint64_t)(SP + 0x40ull);   // cd0978 add x8, sp, #0x40
    X[9] = (uint64_t)(X[28] + 0x140ull);   // cd097c add x9, x28, #0x140
    __atomic_store_n((uint32_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd0980 stlr wzr, [x9]
    X[20] = (uint64_t)(X[8] + 0x20ull);   // cd0984 add x20, x8, #0x20
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)) = (uint64_t)X[28];   // cd0988 str x28, [sp, #0x38]
    L_cd098c: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd098c ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0990 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0994 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd098c;   // cd0998 cbnz w9, #0xcd098c
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(224)));   // cd099c ldr x19, [x28, #0xe0]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd09a0 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd09a4 mov x0, x21
    PK_CALL(0x343c340);   // cd09a8 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd09ac add x8, sp, #0x38
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb64000));   // cd09b0 adrp x9, #0xb64000
    X[9] = (uint64_t)(X[9] + 0xc10ull);   // cd09b4 add x9, x9, #0xc10
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd09b8 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd09bc adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x2cull);   // cd09c0 add x8, x8, #0x2c
    X[24] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd09c4 adrp x24, #0x2aaf000
    X[24] = (uint64_t)(X[24] + 0x30ull);   // cd09c8 add x24, x24, #0x30
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd09cc adrp x25, #0x2aaf000
    X[25] = (uint64_t)(X[25] + 0x3cull);   // cd09d0 add x25, x25, #0x3c
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd09d4 add x0, x19, #0x360
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd09d8 stp x9, x8, [sp, #0x40]
    X[1] = (uint64_t)(SP + 0x40ull);   // cd09dc add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd09e0 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd09e4 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd09e8 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0a00;   // cd09ec cbz x8, #0xcd0a00
    X[0] = (uint64_t)(X[20]);   // cd09f0 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd09f4 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd09f8 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd09fc blr x8
    L_cd0a00: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0a00 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0a04 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0a08 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0a0c stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0a10 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0a14 mov x0, x21
    PK_CALL(0x343c360);   // cd0a18 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0a1c ldr x22, [x19, #0x400]
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd0a20 ldr x26, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[26]);   // cd0a24 cmp x22, x26
    if (!Z) goto L_cd1150;   // cd0a28 b.ne #0xcd1150
    L_cd0a2c: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0a2c ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0a30 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0a34 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0a2c;   // cd0a38 cbnz w9, #0xcd0a2c
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(232)));   // cd0a3c ldr x19, [x28, #0xe8]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd0a40 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd0a44 mov x0, x21
    PK_CALL(0x343c340);   // cd0a48 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd0a4c add x8, sp, #0x38
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd0a50 add x0, x19, #0x360
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0a54 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0a58 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb64000));   // cd0a5c adrp x8, #0xb64000
    X[9] = (uint64_t)(X[8] + 0xc10ull);   // cd0a60 add x9, x8, #0xc10
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0a64 adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x2cull);   // cd0a68 add x8, x8, #0x2c
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0a6c stp x9, x8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd0a70 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd0a74 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd0a78 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0a90;   // cd0a7c cbz x8, #0xcd0a90
    X[0] = (uint64_t)(X[20]);   // cd0a80 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0a84 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0a88 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0a8c blr x8
    L_cd0a90: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0a90 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0a94 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0a98 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0a9c stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0aa0 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0aa4 mov x0, x21
    PK_CALL(0x343c360);   // cd0aa8 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0aac ldr x22, [x19, #0x400]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd0ab0 ldr x21, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[21]);   // cd0ab4 cmp x22, x21
    if (!Z) goto L_cd11d8;   // cd0ab8 b.ne #0xcd11d8
    L_cd0abc: X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // cd0abc ldr x20, [sp, #0x38]
    { uint64_t pk_a = (X[20] + (uint64_t)(88)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0ac0 ldp x9, x8, [x20, #0x58]
    X[8] = (uint64_t)(X[8] - X[9]);   // cd0ac4 sub x8, x8, x9
    X[21] = (uint64_t)(X[8] >> 3);   // cd0ac8 lsr x21, x8, #3
    X[8] = (uint64_t)(X[20] + 0x140ull);   // cd0acc add x8, x20, #0x140
    L_cd0ad0: MON_A = (X[8] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[10] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0ad0 ldaxr w10, [x8]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[10] + 0x1ull));   // cd0ad4 add w9, w10, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[8] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[11] = (uint64_t)(uint32_t)(pk_st); }   // cd0ad8 stlxr w11, w9, [x8]
    if ((uint32_t)(uint64_t)(uint32_t)X[11] != 0) goto L_cd0ad0;   // cd0adc cbnz w11, #0xcd0ad0
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[10], (uint64_t)(uint32_t)X[21]);   // cd0ae0 cmp w10, w21
    if (C) goto L_cd0bb4;   // cd0ae4 b.hs #0xcd0bb4
    X[9] = (uint64_t)(uint32_t)(0x18ull);   // cd0ae8 mov w9, #0x18
    L_cd0aec: X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(88)));   // cd0aec ldr x11, [x20, #0x58]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[11] + (uint64_t)(((uint64_t)(uint32_t)(uint64_t)(uint32_t)X[10] << 3))));   // cd0af0 ldr x10, [x11, w10, uxtw #3]
    { uint64_t pk_a = (X[10] + (uint64_t)(160)); X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0af4 ldp x14, x11, [x10, #0xa0]
    X[11] = (uint64_t)(X[11] - X[14]);   // cd0af8 sub x11, x11, x14
    X[11] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[11] >> 2));   // cd0afc asr x11, x11, #2
    pk_flags_sub64(&N, &Z, &C, &V, X[11], 0x7full);   // cd0b00 cmp x11, #0x7f
    X[12] = (uint64_t)(X[11] >> 1);   // cd0b04 lsr x12, x11, #1
    if ((C && !Z)) pk_flags_sub64(&N, &Z, &C, &V, X[12], 0x0ull); else { N = 0; Z = 1; C = 0; V = 0; }   // cd0b08 ccmp x12, #0, #4, hi
    if (!Z) goto L_cd0b2c;   // cd0b0c b.ne #0xcd0b2c
    L_cd0b10: MON_A = (X[8] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[10] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0b10 ldaxr w10, [x8]
    X[11] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[10] + 0x1ull));   // cd0b14 add w11, w10, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[8] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[11]) : 1; MON_S = 0; X[12] = (uint64_t)(uint32_t)(pk_st); }   // cd0b18 stlxr w12, w11, [x8]
    if ((uint32_t)(uint64_t)(uint32_t)X[12] != 0) goto L_cd0b10;   // cd0b1c cbnz w12, #0xcd0b10
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[10], (uint64_t)(uint32_t)X[21]);   // cd0b20 cmp w10, w21
    if (!C) goto L_cd0aec;   // cd0b24 b.lo #0xcd0aec
    goto L_cd0bb4;   // cd0b28 b #0xcd0bb4
    L_cd0b2c: X[11] = (uint64_t)(0ull);   // cd0b2c mov x11, xzr
    X[12] = (uint64_t)(X[12] - 0x1ull);   // cd0b30 sub x12, x12, #1
    X[13] = (uint64_t)(uint32_t)(0x8ull);   // cd0b34 mov w13, #8
    L_cd0b38: X[14] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[14] + (uint64_t)((X[11] << 2))));   // cd0b38 ldr w14, [x14, x11, lsl #2]
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(96)));   // cd0b3c ldr x15, [x10, #0x60]
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[15] + (uint64_t)((X[14] << 3))));   // cd0b40 ldr x14, [x15, x14, lsl #3]
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[14] + (uint64_t)(0)));   // cd0b44 ldr x15, [x14]
    X[14] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[15] + (uint64_t)(576)));   // cd0b48 ldr w14, [x15, #0x240]
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[15] + (uint64_t)(520)));   // cd0b4c ldr x15, [x15, #0x208]
    X[16] = (uint64_t)(X[14] * X[9]);   // cd0b50 mul x16, x14, x9
    X[16] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[15] + (uint64_t)(X[16])));   // cd0b54 ldrb w16, [x15, x16]
    if ((uint32_t)(uint64_t)(uint32_t)X[16] == 0) goto L_cd0b8c;   // cd0b58 cbz w16, #0xcd0b8c
    X[14] = (uint64_t)(X[15] + X[14] * X[9]);   // cd0b5c madd x14, x14, x9, x15
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[14] + (uint64_t)(8)));   // cd0b60 ldr x14, [x14, #8]
    if (X[14] == 0) goto L_cd0b6c;   // cd0b64 cbz x14, #0xcd0b6c
    L_cd0b68: X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[14] + (uint64_t)(160)));   // cd0b68 ldr x14, [x14, #0xa0]
    L_cd0b6c: X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(216)));   // cd0b6c ldr x15, [x10, #0xd8]
    pk_flags_sub64(&N, &Z, &C, &V, X[12], X[11]);   // cd0b70 cmp x12, x11
    *(uint64_t *)(uintptr_t)(X[15] + (uint64_t)(X[13])) = (uint64_t)X[14];   // cd0b74 str x14, [x15, x13]
    if (Z) goto L_cd0b10;   // cd0b78 b.eq #0xcd0b10
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(160)));   // cd0b7c ldr x14, [x10, #0xa0]
    X[11] = (uint64_t)(X[11] + 0x1ull);   // cd0b80 add x11, x11, #1
    X[13] = (uint64_t)(X[13] + 0x10ull);   // cd0b84 add x13, x13, #0x10
    goto L_cd0b38;   // cd0b88 b #0xcd0b38
    L_cd0b8c: X[14] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[10] + (uint64_t)(472)));   // cd0b8c ldr w14, [x10, #0x1d8]
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(416)));   // cd0b90 ldr x15, [x10, #0x1a0]
    X[14] = (uint64_t)(X[15] + X[14] * X[9]);   // cd0b94 madd x14, x14, x9, x15
    X[15] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[14] + (uint64_t)(0)));   // cd0b98 ldrb w15, [x14]
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[14] + (uint64_t)(8)));   // cd0b9c ldr x14, [x14, #8]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[15], 0x0ull);   // cd0ba0 cmp w15, #0
    if (!Z) pk_flags_sub64(&N, &Z, &C, &V, X[14], 0x0ull); else { N = 0; Z = 1; C = 0; V = 0; }   // cd0ba4 ccmp x14, #0, #4, ne
    if (!Z) goto L_cd0b68;   // cd0ba8 b.ne #0xcd0b68
    X[14] = (uint64_t)(0ull);   // cd0bac mov x14, xzr
    goto L_cd0b6c;   // cd0bb0 b #0xcd0b6c
    L_cd0bb4: X[19] = (uint64_t)(X[20] + 0x144ull);   // cd0bb4 add x19, x20, #0x144
    L_cd0bb8: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0bb8 ldaxr w8, [x19]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0bbc add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd0bc0 stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0bb8;   // cd0bc4 cbnz w10, #0xcd0bb8
    goto L_cd0be8;   // cd0bc8 b #0xcd0be8
    L_cd0bcc: X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(88)));   // cd0bcc ldr x9, [x20, #0x58]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(((uint64_t)(uint32_t)(uint64_t)(uint32_t)X[8] << 3))));   // cd0bd0 ldr x0, [x9, w8, uxtw #3]
    PK_CALL(0xb64dd0);   // cd0bd4 bl #0xb64dd0
    L_cd0bd8: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0bd8 ldaxr w8, [x19]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0bdc add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd0be0 stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0bd8;   // cd0be4 cbnz w10, #0xcd0bd8
    L_cd0be8: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[21]);   // cd0be8 cmp w8, w21
    if (!C) goto L_cd0bcc;   // cd0bec b.lo #0xcd0bcc
    X[19] = (uint64_t)(X[20] + 0x148ull);   // cd0bf0 add x19, x20, #0x148
    L_cd0bf4: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0bf4 ldaxr w8, [x19]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0bf8 add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd0bfc stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0bf4;   // cd0c00 cbnz w10, #0xcd0bf4
    goto L_cd0c24;   // cd0c04 b #0xcd0c24
    L_cd0c08: X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(88)));   // cd0c08 ldr x9, [x20, #0x58]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(((uint64_t)(uint32_t)(uint64_t)(uint32_t)X[8] << 3))));   // cd0c0c ldr x0, [x9, w8, uxtw #3]
    PK_CALL(0xb64f10);   // cd0c10 bl #0xb64f10
    L_cd0c14: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0c14 ldaxr w8, [x19]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0c18 add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd0c1c stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd0c14;   // cd0c20 cbnz w10, #0xcd0c14
    L_cd0c24: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], (uint64_t)(uint32_t)X[21]);   // cd0c24 cmp w8, w21
    if (!C) goto L_cd0c08;   // cd0c28 b.lo #0xcd0c08
    X[0] = (uint64_t)(X[23]);   // cd0c2c mov x0, x23
    PK_CALL(0x343c340);   // cd0c30 bl #0x343c340
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0c34 ldar w8, [x27]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0c38 cmp w8, #1
    if (!Z) goto L_cd0fd8;   // cd0c3c b.ne #0xcd0fd8
    L_cd0c40: X[0] = (uint64_t)(X[23]);   // cd0c40 mov x0, x23
    PK_CALL(0x343c360);   // cd0c44 bl #0x343c360
    X[8] = (uint64_t)(X[28] + 0x140ull);   // cd0c48 add x8, x28, #0x140
    __atomic_store_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint32_t)0ull, __ATOMIC_RELEASE);   // cd0c4c stlr wzr, [x8]
    X[8] = (uint64_t)(SP + 0x40ull);   // cd0c50 add x8, sp, #0x40
    X[20] = (uint64_t)(X[8] + 0x20ull);   // cd0c54 add x20, x8, #0x20
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)) = (uint64_t)X[28];   // cd0c58 str x28, [sp, #0x38]
    L_cd0c5c: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0c5c ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0c60 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0c64 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0c5c;   // cd0c68 cbnz w9, #0xcd0c5c
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(224)));   // cd0c6c ldr x19, [x28, #0xe0]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd0c70 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd0c74 mov x0, x21
    PK_CALL(0x343c340);   // cd0c78 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd0c7c add x8, sp, #0x38
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb60000));   // cd0c80 adrp x9, #0xb60000
    X[9] = (uint64_t)(X[9] + 0x284ull);   // cd0c84 add x9, x9, #0x284
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0c88 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0c8c adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x48ull);   // cd0c90 add x8, x8, #0x48
    X[24] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0c94 adrp x24, #0x2aaf000
    X[24] = (uint64_t)(X[24] + 0x4cull);   // cd0c98 add x24, x24, #0x4c
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0c9c adrp x25, #0x2aaf000
    X[25] = (uint64_t)(X[25] + 0x58ull);   // cd0ca0 add x25, x25, #0x58
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd0ca4 add x0, x19, #0x360
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0ca8 stp x9, x8, [sp, #0x40]
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0cac add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd0cb0 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd0cb4 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd0cb8 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0cd0;   // cd0cbc cbz x8, #0xcd0cd0
    X[0] = (uint64_t)(X[20]);   // cd0cc0 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0cc4 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0cc8 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0ccc blr x8
    L_cd0cd0: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0cd0 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0cd4 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0cd8 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0cdc stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0ce0 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0ce4 mov x0, x21
    PK_CALL(0x343c360);   // cd0ce8 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0cec ldr x22, [x19, #0x400]
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd0cf0 ldr x26, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[26]);   // cd0cf4 cmp x22, x26
    if (!Z) goto L_cd1260;   // cd0cf8 b.ne #0xcd1260
    L_cd0cfc: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0cfc ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd0d00 add w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0d04 stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0cfc;   // cd0d08 cbnz w9, #0xcd0cfc
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(232)));   // cd0d0c ldr x19, [x28, #0xe8]
    X[21] = (uint64_t)(X[19] + 0x3d0ull);   // cd0d10 add x21, x19, #0x3d0
    X[0] = (uint64_t)(X[21]);   // cd0d14 mov x0, x21
    PK_CALL(0x343c340);   // cd0d18 bl #0x343c340
    X[8] = (uint64_t)(SP + 0x38ull);   // cd0d1c add x8, sp, #0x38
    X[0] = (uint64_t)(X[19] + 0x360ull);   // cd0d20 add x0, x19, #0x360
    X[1] = (uint64_t)(SP + 0x40ull);   // cd0d24 add x1, sp, #0x40
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0d28 stp x28, x8, [sp, #0x60]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0xb60000));   // cd0d2c adrp x8, #0xb60000
    X[9] = (uint64_t)(X[8] + 0x284ull);   // cd0d30 add x9, x8, #0x284
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2aaf000));   // cd0d34 adrp x8, #0x2aaf000
    X[8] = (uint64_t)(X[8] + 0x48ull);   // cd0d38 add x8, x8, #0x48
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd0d3c stp x9, x8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // cd0d40 stp x24, x25, [sp, #0x50]
    PK_CALL(0xcd17e4);   // cd0d44 bl #0xcd17e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(72)));   // cd0d48 ldr x8, [sp, #0x48]
    if (X[8] == 0) goto L_cd0d60;   // cd0d4c cbz x8, #0xcd0d60
    X[0] = (uint64_t)(X[20]);   // cd0d50 mov x0, x20
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0d54 stp xzr, xzr, [sp, #0x50]
    { uint64_t pk_a = (SP + (uint64_t)(64)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // cd0d58 stp xzr, xzr, [sp, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd0d5c blr x8
    L_cd0d60: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(936)));   // cd0d60 ldr x8, [x19, #0x3a8]
    X[9] = (uint64_t)(X[19] + 0x3f8ull);   // cd0d64 add x9, x19, #0x3f8
    X[0] = (uint64_t)(X[19] + 0x3f0ull);   // cd0d68 add x0, x19, #0x3f0
    __atomic_store_n((uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)), (uint64_t)X[8], __ATOMIC_RELEASE);   // cd0d6c stlr x8, [x9]
    PK_CALL(0x343c3a0);   // cd0d70 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd0d74 mov x0, x21
    PK_CALL(0x343c360);   // cd0d78 bl #0x343c360
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1024)));   // cd0d7c ldr x22, [x19, #0x400]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(1032)));   // cd0d80 ldr x21, [x19, #0x408]
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[21]);   // cd0d84 cmp x22, x21
    if (!Z) goto L_cd12e8;   // cd0d88 b.ne #0xcd12e8
    L_cd0d8c: X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // cd0d8c ldr x20, [sp, #0x38]
    X[21] = (uint64_t)(X[20] + 0x140ull);   // cd0d90 add x21, x20, #0x140
    { uint64_t pk_a = (X[20] + (uint64_t)(88)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0d94 ldp x9, x8, [x20, #0x58]
    *(uint16_t *)(uintptr_t)(SP + (uint64_t)(64)) = (uint16_t)0ull;   // cd0d98 strh wzr, [sp, #0x40]
    X[8] = (uint64_t)(X[8] - X[9]);   // cd0d9c sub x8, x8, x9
    X[19] = (uint64_t)(X[8] >> 3);   // cd0da0 lsr x19, x8, #3
    L_cd0da4: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[2] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0da4 ldaxr w2, [x21]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[2] + 0x1ull));   // cd0da8 add w8, w2, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0dac stlxr w9, w8, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0da4;   // cd0db0 cbnz w9, #0xcd0da4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[2], (uint64_t)(uint32_t)X[19]);   // cd0db4 cmp w2, w19
    if (C) goto L_cd0e0c;   // cd0db8 b.hs #0xcd0e0c
    X[22] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[19] - 0x1ull));   // cd0dbc sub w22, w19, #1
    L_cd0dc0: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[2], 0x0ull);   // cd0dc0 cmp w2, #0
    X[8] = (uint64_t)(uint32_t)((Z) ? 1 : 0);   // cd0dc4 cset w8, eq
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[2], (uint64_t)(uint32_t)X[22]);   // cd0dc8 cmp w2, w22
    *(uint8_t *)(uintptr_t)(SP + (uint64_t)(64)) = (uint8_t)(uint64_t)(uint32_t)X[8];   // cd0dcc strb w8, [sp, #0x40]
    X[8] = (uint64_t)(uint32_t)((Z) ? 1 : 0);   // cd0dd0 cset w8, eq
    *(uint8_t *)(uintptr_t)(SP + (uint64_t)(65)) = (uint8_t)(uint64_t)(uint32_t)X[8];   // cd0dd4 strb w8, [sp, #0x41]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(88)));   // cd0dd8 ldr x8, [x20, #0x58]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(((uint64_t)(uint32_t)(uint64_t)(uint32_t)X[2] << 3))));   // cd0ddc ldr x0, [x8, w2, uxtw #3]
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[20] + (uint64_t)(208)));   // cd0de0 ldr w8, [x20, #0xd0]
    X[8] = (uint64_t)(X[20] + (X[8] << 5));   // cd0de4 add x8, x20, x8, lsl #5
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(144)));   // cd0de8 ldr x1, [x8, #0x90]
    X[3] = (uint64_t)(SP + 0x40ull);   // cd0dec add x3, sp, #0x40
    PK_CALL(0xb6035c);   // cd0df0 bl #0xb6035c
    L_cd0df4: MON_A = (X[21] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[2] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0df4 ldaxr w2, [x21]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[2] + 0x1ull));   // cd0df8 add w8, w2, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[21] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0dfc stlxr w9, w8, [x21]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0df4;   // cd0e00 cbnz w9, #0xcd0df4
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[2], (uint64_t)(uint32_t)X[19]);   // cd0e04 cmp w2, w19
    if (!C) goto L_cd0dc0;   // cd0e08 b.lo #0xcd0dc0
    L_cd0e0c: X[0] = (uint64_t)(X[23]);   // cd0e0c mov x0, x23
    PK_CALL(0x343c340);   // cd0e10 bl #0x343c340
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0e14 ldar w8, [x27]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0e18 cmp w8, #1
    if (!Z) goto L_cd100c;   // cd0e1c b.ne #0xcd100c
    L_cd0e20: X[0] = (uint64_t)(X[23]);   // cd0e20 mov x0, x23
    PK_CALL(0x343c360);   // cd0e24 bl #0x343c360
    X[0] = (uint64_t)(X[23]);   // cd0e28 mov x0, x23
    PK_CALL(0x343c340);   // cd0e2c bl #0x343c340
    X[20] = (uint64_t)(X[28] + 0xf8ull);   // cd0e30 add x20, x28, #0xf8
    X[8] = (uint64_t)(uint32_t)(0x1ull);   // cd0e34 mov w8, #1
    *(uint8_t *)(uintptr_t)(X[28] + (uint64_t)(292)) = (uint8_t)(uint64_t)(uint32_t)X[8];   // cd0e38 strb w8, [x28, #0x124]
    X[0] = (uint64_t)(X[20]);   // cd0e3c mov x0, x20
    PK_CALL(0x343c3a0);   // cd0e40 bl #0x343c3a0
    X[0] = (uint64_t)(X[23]);   // cd0e44 mov x0, x23
    PK_CALL(0x343c360);   // cd0e48 bl #0x343c360
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // cd0e4c ldr x8, [x28]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(272)));   // cd0e50 ldr x9, [x8, #0x110]
    X[9] = (uint64_t)(X[9] + 0x1ull);   // cd0e54 add x9, x9, #1
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(272)) = (uint64_t)X[9];   // cd0e58 str x9, [x8, #0x110]
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // cd0e5c ldr x19, [x28]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(272)));   // cd0e60 ldr x8, [x19, #0x110]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x2ull);   // cd0e64 cmp x8, #2
    if (!C) goto L_cd0eb4;   // cd0e68 b.lo #0xcd0eb4
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[19] + (uint64_t)(192)));   // cd0e6c ldrb w8, [x19, #0xc0]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0eb4;   // cd0e70 cbz w8, #0xcd0eb4
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e0000));   // cd0e74 adrp x21, #0x46e0000
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[19] + (uint64_t)(216)));   // cd0e78 ldrb w8, [x19, #0xd8]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(3440)));   // cd0e7c ldr x21, [x21, #0xd70]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0e98;   // cd0e80 cbz w8, #0xcd0e98
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(224)));   // cd0e84 ldr x0, [x19, #0xe0]
    if (X[0] == 0) goto L_cd0e98;   // cd0e88 cbz x0, #0xcd0e98
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(0)));   // cd0e8c ldr x8, [x21]
    X[1] = (uint64_t)(0xffffffffffffffffull);   // cd0e90 mov x1, #-1
    PK_CALLP(PK_NVN(0x475d9d0, nvnSyncWait));   // cd0e94 blr x8
    L_cd0e98: X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[19] + (uint64_t)(232)));   // cd0e98 ldrb w8, [x19, #0xe8]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0eb4;   // cd0e9c cbz w8, #0xcd0eb4
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(240)));   // cd0ea0 ldr x0, [x19, #0xf0]
    if (X[0] == 0) goto L_cd0eb4;   // cd0ea4 cbz x0, #0xcd0eb4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(0)));   // cd0ea8 ldr x8, [x21]
    X[1] = (uint64_t)(0xffffffffffffffffull);   // cd0eac mov x1, #-1
    PK_CALLP(PK_NVN(0x475d9d0, nvnSyncWait));   // cd0eb0 blr x8
    L_cd0eb4: X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[28] + (uint64_t)(208)));   // cd0eb4 ldr w8, [x28, #0xd0]
    X[8] = (uint64_t)(X[28] + (X[8] << 5));   // cd0eb8 add x8, x28, x8, lsl #5
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(144)));   // cd0ebc ldr x8, [x8, #0x90]
    { uint64_t pk_a = (X[8] + (uint64_t)(8)); X[3] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0ec0 ldp x3, x9, [x8, #8]
    pk_flags_sub64(&N, &Z, &C, &V, X[3], X[9]);   // cd0ec4 cmp x3, x9
    if (Z) goto L_cd0ee0;   // cd0ec8 b.eq #0xcd0ee0
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // cd0ecc ldr x0, [x8]
    X[1] = (uint64_t)(X[28] + 0x10ull);   // cd0ed0 add x1, x28, #0x10
    X[8] = (uint64_t)(X[9] - X[3]);   // cd0ed4 sub x8, x9, x3
    X[2] = (uint64_t)(X[8] >> 3);   // cd0ed8 lsr x2, x8, #3
    PK_CALL(0xcd1a74);   // cd0edc bl #0xcd1a74
    L_cd0ee0: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // cd0ee0 ldr x22, [x28]
    X[21] = (uint64_t)(X[22] + 0xc8ull);   // cd0ee4 add x21, x22, #0xc8
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(48)));   // cd0ee8 ldr x0, [x22, #0x30]
    X[2] = (uint64_t)(X[22] + 0xe8ull);   // cd0eec add x2, x22, #0xe8
    X[1] = (uint64_t)(X[21]);   // cd0ef0 mov x1, x21
    PK_CALL(0xcd1c54);   // cd0ef4 bl #0xcd1c54
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(48)));   // cd0ef8 ldr x0, [x22, #0x30]
    X[2] = (uint64_t)(X[22] + 0xc0ull);   // cd0efc add x2, x22, #0xc0
    X[1] = (uint64_t)(X[21]);   // cd0f00 mov x1, x21
    PK_CALL(0xcd268c);   // cd0f04 bl #0xcd268c
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[22] + (uint64_t)(192)));   // cd0f08 ldrb w8, [x22, #0xc0]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0f50;   // cd0f0c cbz w8, #0xcd0f50
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[22] + (uint64_t)(216)));   // cd0f10 ldrb w8, [x22, #0xd8]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd0f50;   // cd0f14 cbz w8, #0xcd0f50
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(48)));   // cd0f18 ldr x8, [x22, #0x30]
    X[2] = (uint64_t)(SP + 0x40ull);   // cd0f1c add x2, sp, #0x40
    X[9] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[22] + (uint64_t)(196)));   // cd0f20 ldr w9, [x22, #0xc4]
    X[9] = (uint64_t)(X[9] << 5);   // cd0f24 lsl x9, x9, #5
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24624)));   // cd0f28 ldr x8, [x8, #0x6030]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(224)));   // cd0f2c ldr x1, [x22, #0xe0]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(X[9])));   // cd0f30 ldr x21, [x8, x9]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e0000));   // cd0f34 adrp x8, #0x46e0000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3024)));   // cd0f38 ldr x8, [x8, #0xbd0]
    X[0] = (uint64_t)(X[21]);   // cd0f3c mov x0, x21
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // cd0f40 ldr x8, [x8]
    PK_CALLP(PK_NVN(0x475cc68, nvnWindowAcquireTexture));   // cd0f44 blr x8
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(SP + (uint64_t)(64)));   // cd0f48 ldr w8, [sp, #0x40]
    *(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(384)) = (uint32_t)(uint64_t)(uint32_t)X[8];   // cd0f4c str w8, [x21, #0x180]
    L_cd0f50: *(uint32_t *)(uintptr_t)(X[22] + (uint64_t)(264)) = (uint32_t)(uint64_t)(uint32_t)X[8];   // cd0f50 str w8, [x22, #0x108]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(0)));   // cd0f54 ldr x0, [x28]
    PK_CALL(0xcd197c);   // cd0f58 bl #0xcd197c
    X[0] = (uint64_t)(X[23]);   // cd0f5c mov x0, x23
    PK_CALL(0x343c340);   // cd0f60 bl #0x343c340
    L_cd0f64: MON_A = (X[27] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd0f64 ldaxr w8, [x27]
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] - 0x1ull));   // cd0f68 sub w8, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[27] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[8]) : 1; MON_S = 0; X[9] = (uint64_t)(uint32_t)(pk_st); }   // cd0f6c stlxr w9, w8, [x27]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd0f64;   // cd0f70 cbnz w9, #0xcd0f64
    X[0] = (uint64_t)(X[20]);   // cd0f74 mov x0, x20
    PK_CALL(0x343c3a0);   // cd0f78 bl #0x343c3a0
    X[0] = (uint64_t)(X[23]);   // cd0f7c mov x0, x23
    PK_CALL(0x343c360);   // cd0f80 bl #0x343c360
    { uint64_t pk_a = (SP + (uint64_t)(288)); X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f84 ldp x20, x19, [sp, #0x120]
    { uint64_t pk_a = (SP + (uint64_t)(272)); X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f88 ldp x22, x21, [sp, #0x110]
    { uint64_t pk_a = (SP + (uint64_t)(256)); X[24] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f8c ldp x24, x23, [sp, #0x100]
    { uint64_t pk_a = (SP + (uint64_t)(240)); X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[25] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f90 ldp x26, x25, [sp, #0xf0]
    { uint64_t pk_a = (SP + (uint64_t)(224)); X[28] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[27] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f94 ldp x28, x27, [sp, #0xe0]
    { uint64_t pk_a = (SP + (uint64_t)(208)); X[29] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[30] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd0f98 ldp x29, x30, [sp, #0xd0]
    SP = (uint64_t)(SP + 0x130ull);   // cd0f9c add sp, sp, #0x130
    return (palk_ret){ X[0], X[1] };   // cd0fa0 ret 
    L_cd0fa4: X[20] = (uint64_t)(X[28] + 0xf0ull);   // cd0fa4 add x20, x28, #0xf0
    X[0] = (uint64_t)(X[20]);   // cd0fa8 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd0fac mov x1, x23
    PK_CALL(0x343c390);   // cd0fb0 bl #0x343c390
    X[8] = (uint64_t)(X[28] + 0x120ull);   // cd0fb4 add x8, x28, #0x120
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0fb8 ldar w8, [x8]
    L_cd0fbc: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0fbc cmp w8, #1
    if (Z) goto L_cd0960;   // cd0fc0 b.eq #0xcd0960
    X[0] = (uint64_t)(X[20]);   // cd0fc4 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd0fc8 mov x1, x23
    PK_CALL(0x343c390);   // cd0fcc bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0fd0 ldar w8, [x27]
    goto L_cd0fbc;   // cd0fd4 b #0xcd0fbc
    L_cd0fd8: X[20] = (uint64_t)(X[28] + 0xf0ull);   // cd0fd8 add x20, x28, #0xf0
    X[0] = (uint64_t)(X[20]);   // cd0fdc mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd0fe0 mov x1, x23
    PK_CALL(0x343c390);   // cd0fe4 bl #0x343c390
    X[8] = (uint64_t)(X[28] + 0x120ull);   // cd0fe8 add x8, x28, #0x120
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd0fec ldar w8, [x8]
    L_cd0ff0: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd0ff0 cmp w8, #1
    if (Z) goto L_cd0c40;   // cd0ff4 b.eq #0xcd0c40
    X[0] = (uint64_t)(X[20]);   // cd0ff8 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd0ffc mov x1, x23
    PK_CALL(0x343c390);   // cd1000 bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1004 ldar w8, [x27]
    goto L_cd0ff0;   // cd1008 b #0xcd0ff0
    L_cd100c: X[20] = (uint64_t)(X[28] + 0xf0ull);   // cd100c add x20, x28, #0xf0
    X[0] = (uint64_t)(X[20]);   // cd1010 mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd1014 mov x1, x23
    PK_CALL(0x343c390);   // cd1018 bl #0x343c390
    X[8] = (uint64_t)(X[28] + 0x120ull);   // cd101c add x8, x28, #0x120
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1020 ldar w8, [x8]
    L_cd1024: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd1024 cmp w8, #1
    if (Z) goto L_cd0e20;   // cd1028 b.eq #0xcd0e20
    X[0] = (uint64_t)(X[20]);   // cd102c mov x0, x20
    X[1] = (uint64_t)(X[23]);   // cd1030 mov x1, x23
    PK_CALL(0x343c390);   // cd1034 bl #0x343c390
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint32_t *)(uintptr_t)(X[27] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1038 ldar w8, [x27]
    goto L_cd1024;   // cd103c b #0xcd1024
    L_cd1040: X[19] = (uint64_t)(X[22]);   // cd1040 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1044 ldr x23, [x19], #8
    X[21] = (uint64_t)(X[23] + 0x3f0ull);   // cd1048 add x21, x23, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd104c mov x0, x21
    PK_CALL(0x343c340);   // cd1050 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd1054 add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd1058 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd105c bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd1060 mov x0, x21
    PK_CALL(0x343c360);   // cd1064 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd1068 cmp x19, x26
    if (Z) goto L_cd0870;   // cd106c b.eq #0xcd0870
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd1070 ldr x19, [x22, #8]
    X[21] = (uint64_t)(X[19] + 0x3f0ull);   // cd1074 add x21, x19, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd1078 mov x0, x21
    PK_CALL(0x343c340);   // cd107c bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd1080 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd1084 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd1088 mov x0, x21
    PK_CALL(0x343c360);   // cd108c bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd1090 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd1094 cmp x19, x26
    if (Z) goto L_cd0870;   // cd1098 b.eq #0xcd0870
    L_cd109c: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd109c ldr x22, [x19], #8
    X[21] = (uint64_t)(X[22] + 0x3f0ull);   // cd10a0 add x21, x22, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd10a4 mov x0, x21
    PK_CALL(0x343c340);   // cd10a8 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd10ac add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd10b0 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd10b4 mov x0, x21
    PK_CALL(0x343c360);   // cd10b8 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[19]);   // cd10bc cmp x26, x19
    if (Z) goto L_cd0870;   // cd10c0 b.eq #0xcd0870
    goto L_cd109c;   // cd10c4 b #0xcd109c
    L_cd10c8: X[19] = (uint64_t)(X[22]);   // cd10c8 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd10cc ldr x23, [x19], #8
    X[20] = (uint64_t)(X[23] + 0x3f0ull);   // cd10d0 add x20, x23, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd10d4 mov x0, x20
    PK_CALL(0x343c340);   // cd10d8 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd10dc add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd10e0 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd10e4 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd10e8 mov x0, x20
    PK_CALL(0x343c360);   // cd10ec bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd10f0 cmp x19, x21
    if (Z) goto L_cd0900;   // cd10f4 b.eq #0xcd0900
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd10f8 ldr x19, [x22, #8]
    X[20] = (uint64_t)(X[19] + 0x3f0ull);   // cd10fc add x20, x19, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd1100 mov x0, x20
    PK_CALL(0x343c340);   // cd1104 bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd1108 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd110c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd1110 mov x0, x20
    PK_CALL(0x343c360);   // cd1114 bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd1118 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd111c cmp x19, x21
    if (Z) goto L_cd0900;   // cd1120 b.eq #0xcd0900
    L_cd1124: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1124 ldr x22, [x19], #8
    X[20] = (uint64_t)(X[22] + 0x3f0ull);   // cd1128 add x20, x22, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd112c mov x0, x20
    PK_CALL(0x343c340);   // cd1130 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd1134 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd1138 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd113c mov x0, x20
    PK_CALL(0x343c360);   // cd1140 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[19]);   // cd1144 cmp x21, x19
    if (Z) goto L_cd0900;   // cd1148 b.eq #0xcd0900
    goto L_cd1124;   // cd114c b #0xcd1124
    L_cd1150: X[19] = (uint64_t)(X[22]);   // cd1150 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1154 ldr x23, [x19], #8
    X[21] = (uint64_t)(X[23] + 0x3f0ull);   // cd1158 add x21, x23, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd115c mov x0, x21
    PK_CALL(0x343c340);   // cd1160 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd1164 add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd1168 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd116c bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd1170 mov x0, x21
    PK_CALL(0x343c360);   // cd1174 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd1178 cmp x19, x26
    if (Z) goto L_cd0a2c;   // cd117c b.eq #0xcd0a2c
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd1180 ldr x19, [x22, #8]
    X[21] = (uint64_t)(X[19] + 0x3f0ull);   // cd1184 add x21, x19, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd1188 mov x0, x21
    PK_CALL(0x343c340);   // cd118c bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd1190 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd1194 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd1198 mov x0, x21
    PK_CALL(0x343c360);   // cd119c bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd11a0 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd11a4 cmp x19, x26
    if (Z) goto L_cd0a2c;   // cd11a8 b.eq #0xcd0a2c
    L_cd11ac: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd11ac ldr x22, [x19], #8
    X[21] = (uint64_t)(X[22] + 0x3f0ull);   // cd11b0 add x21, x22, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd11b4 mov x0, x21
    PK_CALL(0x343c340);   // cd11b8 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd11bc add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd11c0 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd11c4 mov x0, x21
    PK_CALL(0x343c360);   // cd11c8 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[19]);   // cd11cc cmp x26, x19
    if (Z) goto L_cd0a2c;   // cd11d0 b.eq #0xcd0a2c
    goto L_cd11ac;   // cd11d4 b #0xcd11ac
    L_cd11d8: X[19] = (uint64_t)(X[22]);   // cd11d8 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd11dc ldr x23, [x19], #8
    X[20] = (uint64_t)(X[23] + 0x3f0ull);   // cd11e0 add x20, x23, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd11e4 mov x0, x20
    PK_CALL(0x343c340);   // cd11e8 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd11ec add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd11f0 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd11f4 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd11f8 mov x0, x20
    PK_CALL(0x343c360);   // cd11fc bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd1200 cmp x19, x21
    if (Z) goto L_cd0abc;   // cd1204 b.eq #0xcd0abc
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd1208 ldr x19, [x22, #8]
    X[20] = (uint64_t)(X[19] + 0x3f0ull);   // cd120c add x20, x19, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd1210 mov x0, x20
    PK_CALL(0x343c340);   // cd1214 bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd1218 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd121c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd1220 mov x0, x20
    PK_CALL(0x343c360);   // cd1224 bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd1228 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd122c cmp x19, x21
    if (Z) goto L_cd0abc;   // cd1230 b.eq #0xcd0abc
    L_cd1234: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1234 ldr x22, [x19], #8
    X[20] = (uint64_t)(X[22] + 0x3f0ull);   // cd1238 add x20, x22, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd123c mov x0, x20
    PK_CALL(0x343c340);   // cd1240 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd1244 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd1248 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd124c mov x0, x20
    PK_CALL(0x343c360);   // cd1250 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[19]);   // cd1254 cmp x21, x19
    if (Z) goto L_cd0abc;   // cd1258 b.eq #0xcd0abc
    goto L_cd1234;   // cd125c b #0xcd1234
    L_cd1260: X[19] = (uint64_t)(X[22]);   // cd1260 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1264 ldr x23, [x19], #8
    X[21] = (uint64_t)(X[23] + 0x3f0ull);   // cd1268 add x21, x23, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd126c mov x0, x21
    PK_CALL(0x343c340);   // cd1270 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd1274 add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd1278 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd127c bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd1280 mov x0, x21
    PK_CALL(0x343c360);   // cd1284 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd1288 cmp x19, x26
    if (Z) goto L_cd0cfc;   // cd128c b.eq #0xcd0cfc
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd1290 ldr x19, [x22, #8]
    X[21] = (uint64_t)(X[19] + 0x3f0ull);   // cd1294 add x21, x19, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd1298 mov x0, x21
    PK_CALL(0x343c340);   // cd129c bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd12a0 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd12a4 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd12a8 mov x0, x21
    PK_CALL(0x343c360);   // cd12ac bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd12b0 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd12b4 cmp x19, x26
    if (Z) goto L_cd0cfc;   // cd12b8 b.eq #0xcd0cfc
    L_cd12bc: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd12bc ldr x22, [x19], #8
    X[21] = (uint64_t)(X[22] + 0x3f0ull);   // cd12c0 add x21, x22, #0x3f0
    X[0] = (uint64_t)(X[21]);   // cd12c4 mov x0, x21
    PK_CALL(0x343c340);   // cd12c8 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd12cc add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd12d0 bl #0x343c3a0
    X[0] = (uint64_t)(X[21]);   // cd12d4 mov x0, x21
    PK_CALL(0x343c360);   // cd12d8 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[19]);   // cd12dc cmp x26, x19
    if (Z) goto L_cd0cfc;   // cd12e0 b.eq #0xcd0cfc
    goto L_cd12bc;   // cd12e4 b #0xcd12bc
    L_cd12e8: X[19] = (uint64_t)(X[22]);   // cd12e8 mov x19, x22
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd12ec ldr x23, [x19], #8
    X[20] = (uint64_t)(X[23] + 0x3f0ull);   // cd12f0 add x20, x23, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd12f4 mov x0, x20
    PK_CALL(0x343c340);   // cd12f8 bl #0x343c340
    X[0] = (uint64_t)(X[23] + 0x410ull);   // cd12fc add x0, x23, #0x410
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // cd1300 ldr x23, [sp, #0x30]
    PK_CALL(0x343c3a0);   // cd1304 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd1308 mov x0, x20
    PK_CALL(0x343c360);   // cd130c bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd1310 cmp x19, x21
    if (Z) goto L_cd0d8c;   // cd1314 b.eq #0xcd0d8c
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(8)));   // cd1318 ldr x19, [x22, #8]
    X[20] = (uint64_t)(X[19] + 0x3f0ull);   // cd131c add x20, x19, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd1320 mov x0, x20
    PK_CALL(0x343c340);   // cd1324 bl #0x343c340
    X[0] = (uint64_t)(X[19] + 0x410ull);   // cd1328 add x0, x19, #0x410
    PK_CALL(0x343c3a0);   // cd132c bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd1330 mov x0, x20
    PK_CALL(0x343c360);   // cd1334 bl #0x343c360
    X[19] = (uint64_t)(X[22] + 0x10ull);   // cd1338 add x19, x22, #0x10
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[21]);   // cd133c cmp x19, x21
    if (Z) goto L_cd0d8c;   // cd1340 b.eq #0xcd0d8c
    L_cd1344: X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)X[19]); X[19] = (uint64_t)(X[19] + (uint64_t)(8));   // cd1344 ldr x22, [x19], #8
    X[20] = (uint64_t)(X[22] + 0x3f0ull);   // cd1348 add x20, x22, #0x3f0
    X[0] = (uint64_t)(X[20]);   // cd134c mov x0, x20
    PK_CALL(0x343c340);   // cd1350 bl #0x343c340
    X[0] = (uint64_t)(X[22] + 0x410ull);   // cd1354 add x0, x22, #0x410
    PK_CALL(0x343c3a0);   // cd1358 bl #0x343c3a0
    X[0] = (uint64_t)(X[20]);   // cd135c mov x0, x20
    PK_CALL(0x343c360);   // cd1360 bl #0x343c360
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[19]);   // cd1364 cmp x21, x19
    if (Z) goto L_cd0d8c;   // cd1368 b.eq #0xcd0d8c
    goto L_cd1344;   // cd136c b #0xcd1344
    L_cd1370: X[8] = (uint64_t)(X[9] + (X[8] << 3));   // cd1370 add x8, x9, x8, lsl #3
    *(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(16)) = (uint64_t)X[8];   // cd1374 str x8, [x10, #0x10]
    goto L_cd07bc;   // cd1378 b #0xcd07bc
    L_cd137c: X[1] = (uint64_t)(X[8] - X[11]);   // cd137c sub x1, x8, x11
    PK_CALL(0xb6e61c);   // cd1380 bl #0xb6e61c
    goto L_cd07bc;   // cd1384 b #0xcd07bc
    L_cd1388: X[22] = (uint64_t)(X[22] + 0x8ull);   // cd1388 add x22, x22, #8
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[23]);   // cd138c cmp x22, x23
    if (Z) goto L_cd0770;   // cd1390 b.eq #0xcd0770
    L_cd1394: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(0)));   // cd1394 ldr x8, [x22]
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(648)));   // cd1398 ldrb w9, [x8, #0x288]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_cd1388;   // cd139c cbz w9, #0xcd1388
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(88)));   // cd13a0 ldr x26, [x8, #0x58]
    X[9] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[26] + (uint64_t)(576)));   // cd13a4 ldr w9, [x26, #0x240]
    X[11] = (uint64_t)(X[9] * X[24]);   // cd13a8 mul x11, x9, x24
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(520)));   // cd13ac ldr x10, [x26, #0x208]
    X[11] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[10] + (uint64_t)(X[11])));   // cd13b0 ldrb w11, [x10, x11]
    if ((uint32_t)(uint64_t)(uint32_t)X[11] == 0) goto L_cd1480;   // cd13b4 cbz w11, #0xcd1480
    L_cd13b8: if (X[26] == 0) goto L_cd1470;   // cd13b8 cbz x26, #0xcd1470
    X[19] = (uint64_t)(X[26] + 0x28ull);   // cd13bc add x19, x26, #0x28
    L_cd13c0: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd13c0 ldaxr w8, [x19]
    X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] + 0x1ull));   // cd13c4 add w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd13c8 stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd13c0;   // cd13cc cbnz w10, #0xcd13c0
    pk_flags_add32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd13d0 cmn w8, #1
    if (Z) goto L_cd16cc;   // cd13d4 b.eq #0xcd16cc
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(8)));   // cd13d8 ldr x1, [x28, #8]
    X[0] = (uint64_t)(X[26]);   // cd13dc mov x0, x26
    PK_CALL(0xb504ec);   // cd13e0 bl #0xb504ec
    L_cd13e4: MON_A = (X[19] + (uint64_t)(0)); MON_S = 32; MON_V = pk_ld32((void *)(uintptr_t)MON_A); X[8] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // cd13e4 ldaxr w8, [x19]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull); X[9] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] - 0x1ull));   // cd13e8 subs w9, w8, #1
    { uint64_t pk_st = (MON_S == 32 && MON_A == (X[19] + (uint64_t)(0))) ? !pk_cas32((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[9]) : 1; MON_S = 0; X[10] = (uint64_t)(uint32_t)(pk_st); }   // cd13ec stlxr w10, w9, [x19]
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_cd13e4;   // cd13f0 cbnz w10, #0xcd13e4
    if (Z) goto L_cd145c;   // cd13f4 b.eq #0xcd145c
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd16f8;   // cd13f8 cbz w8, #0xcd16f8
    L_cd13fc: { uint64_t pk_a = (X[28] + (uint64_t)(96)); X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd13fc ldp x20, x8, [x28, #0x60]
    pk_flags_sub64(&N, &Z, &C, &V, X[20], X[8]);   // cd1400 cmp x20, x8
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(0)));   // cd1404 ldr x26, [x22]
    if (C) goto L_cd1498;   // cd1408 b.hs #0xcd1498
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd140c ldr x19, [x28, #0x70]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[21] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1410 ldarb w8, [x21]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_cd1628;   // cd1414 tbz w8, #0, #0xcd1628
    L_cd1418: X[0] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[25] + (uint64_t)(2608)));   // cd1418 ldr w0, [x25, #0xa30]
    PK_CALL(0x343da20);   // cd141c bl #0x343da20
    if (X[0] == 0) goto L_cd16c4;   // cd1420 cbz x0, #0xcd16c4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd1424 ldr x8, [x0, #0x80]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x10ull);   // cd1428 cmp x8, #0x10
    if (C) goto L_cd16f4;   // cd142c b.hs #0xcd16f4
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)((X[8] << 3))) = (uint64_t)X[19];   // cd1430 str x19, [x0, x8, lsl #3]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd1434 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] + 0x1ull);   // cd1438 add x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd143c str x8, [x0, #0x80]
    *(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)) = (uint64_t)X[26];   // cd1440 str x26, [x20]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd1444 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] - 0x1ull);   // cd1448 sub x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd144c str x8, [x0, #0x80]
    L_cd1450: X[8] = (uint64_t)(X[20] + 0x8ull);   // cd1450 add x8, x20, #8
    *(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(96)) = (uint64_t)X[8];   // cd1454 str x8, [x28, #0x60]
    goto L_cd1388;   // cd1458 b #0xcd1388
    L_cd145c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(0)));   // cd145c ldr x8, [x26]
    X[0] = (uint64_t)(X[26]);   // cd1460 mov x0, x26
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(16)));   // cd1464 ldr x8, [x8, #0x10]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd1468 blr x8
    goto L_cd13fc;   // cd146c b #0xcd13fc
    L_cd1470: X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(8)));   // cd1470 ldr x1, [x28, #8]
    X[0] = (uint64_t)(0ull);   // cd1474 mov x0, xzr
    PK_CALL(0xb504ec);   // cd1478 bl #0xb504ec
    goto L_cd13fc;   // cd147c b #0xcd13fc
    L_cd1480: X[9] = (uint64_t)(X[10] + X[9] * X[24]);   // cd1480 madd x9, x9, x24, x10
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[9] + (uint64_t)(16)));   // cd1484 ldrb w9, [x9, #0x10]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_cd13b8;   // cd1488 cbnz w9, #0xcd13b8
    X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(649)));   // cd148c ldrb w8, [x8, #0x289]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] == 0) goto L_cd1388;   // cd1490 cbz w8, #0xcd1388
    goto L_cd13b8;   // cd1494 b #0xcd13b8
    L_cd1498: X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(88)));   // cd1498 ldr x10, [x28, #0x58]
    X[9] = (uint64_t)(X[20] - X[10]);   // cd149c sub x9, x20, x10
    X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(120)));   // cd14a0 ldr x11, [x28, #0x78]
    X[12] = (uint64_t)(0x7fffffffffffffffull);   // cd14a4 mov x12, #0x7fffffffffffffff
    pk_flags_sub64(&N, &Z, &C, &V, X[11], X[12]);   // cd14a8 cmp x11, x12
    X[19] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[9] >> 3));   // cd14ac asr x19, x9, #3
    X[9] = (uint64_t)(X[19] + 0x1ull);   // cd14b0 add x9, x19, #1
    X[11] = (uint64_t)((!C) ? X[11] : (X[12]));   // cd14b4 csel x11, x11, x12, lo
    pk_flags_sub64(&N, &Z, &C, &V, X[11], X[9]);   // cd14b8 cmp x11, x9
    if (!C) goto L_cd17c0;   // cd14bc b.lo #0xcd17c0
    X[8] = (uint64_t)(X[8] - X[10]);   // cd14c0 sub x8, x8, x10
    X[10] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[8] >> 3));   // cd14c4 asr x10, x8, #3
    X[8] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[8] >> 2));   // cd14c8 asr x8, x8, #2
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[9]);   // cd14cc cmp x8, x9
    X[8] = (uint64_t)((!C) ? X[9] : (X[8]));   // cd14d0 csel x8, x9, x8, lo
    pk_flags_sub64(&N, &Z, &C, &V, X[10], (X[11] >> 1));   // cd14d4 cmp x10, x11, lsr #1
    X[20] = (uint64_t)((!C) ? X[8] : (X[11]));   // cd14d8 csel x20, x8, x11, lo
    if (X[20] == 0) goto L_cd16a0;   // cd14dc cbz x20, #0xcd16a0
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd14e0 ldr x0, [x28, #0x70]
    X[1] = (uint64_t)(X[20] << 3);   // cd14e4 lsl x1, x20, #3
    X[2] = (uint64_t)(uint32_t)(0x8ull);   // cd14e8 mov w2, #8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // cd14ec ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(16)));   // cd14f0 ldr x8, [x8, #0x10]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd14f4 blr x8
    if (X[0] == 0) goto L_cd16a8;   // cd14f8 cbz x0, #0xcd16a8
    L_cd14fc: X[8] = (uint64_t)(X[0] + (X[19] << 3));   // cd14fc add x8, x0, x19, lsl #3
    { uint64_t pk_a = (SP + (uint64_t)(8)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[0]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd1500 stp x0, x8, [sp, #8]
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd1504 ldr x19, [x28, #0x70]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[21] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1508 ldarb w8, [x21]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_cd1770;   // cd150c tbz w8, #0, #0xcd1770
    L_cd1510: X[0] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[25] + (uint64_t)(2608)));   // cd1510 ldr w0, [x25, #0xa30]
    PK_CALL(0x343da20);   // cd1514 bl #0x343da20
    if (X[0] == 0) goto L_cd17d8;   // cd1518 cbz x0, #0xcd17d8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd151c ldr x8, [x0, #0x80]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x10ull);   // cd1520 cmp x8, #0x10
    if (C) goto L_cd16f4;   // cd1524 b.hs #0xcd16f4
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)((X[8] << 3))) = (uint64_t)X[19];   // cd1528 str x19, [x0, x8, lsl #3]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd152c ldr x8, [x0, #0x80]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // cd1530 ldr x10, [sp, #0x10]
    X[8] = (uint64_t)(X[8] + 0x1ull);   // cd1534 add x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd1538 str x8, [x0, #0x80]
    *(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(0)) = (uint64_t)X[26];   // cd153c str x26, [x10]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd1540 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] - 0x1ull);   // cd1544 sub x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd1548 str x8, [x0, #0x80]
    L_cd154c: { uint64_t pk_a = (X[28] + (uint64_t)(88)); X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // cd154c ldp x19, x26, [x28, #0x58]
    pk_flags_sub64(&N, &Z, &C, &V, X[26], X[19]);   // cd1550 cmp x26, x19
    if (Z) goto L_cd1670;   // cd1554 b.eq #0xcd1670
    X[11] = (uint64_t)(X[10]);   // cd1558 mov x11, x10
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(24)) = (uint64_t)X[19];   // cd155c str x19, [sp, #0x18]
    L_cd1560: *(uint64_t *)(uintptr_t)(SP + (uint64_t)(32)) = (uint64_t)X[11];   // cd1560 str x11, [sp, #0x20]
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd1564 ldr x19, [x28, #0x70]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[21] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // cd1568 ldarb w8, [x21]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_cd1720;   // cd156c tbz w8, #0, #0xcd1720
    L_cd1570: X[0] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[25] + (uint64_t)(2608)));   // cd1570 ldr w0, [x25, #0xa30]
    PK_CALL(0x343da20);   // cd1574 bl #0x343da20
    if (X[0] == 0) goto L_cd17c8;   // cd1578 cbz x0, #0xcd17c8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd157c ldr x8, [x0, #0x80]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x10ull);   // cd1580 cmp x8, #0x10
    X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(32)));   // cd1584 ldr x11, [sp, #0x20]
    if (C) goto L_cd16f4;   // cd1588 b.hs #0xcd16f4
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)((X[8] << 3))) = (uint64_t)X[19];   // cd158c str x19, [x0, x8, lsl #3]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd1590 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] + 0x1ull);   // cd1594 add x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd1598 str x8, [x0, #0x80]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(-8)));   // cd159c ldur x8, [x26, #-8]
    *(uint64_t *)(uintptr_t)(X[11] + (uint64_t)(-8)) = (uint64_t)X[8];   // cd15a0 stur x8, [x11, #-8]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // cd15a4 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] - 0x1ull);   // cd15a8 sub x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // cd15ac str x8, [x0, #0x80]
    L_cd15b0: X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(24)));   // cd15b0 ldr x19, [sp, #0x18]
    X[26] = (uint64_t)(X[26] - 0x8ull);   // cd15b4 sub x26, x26, #8
    X[11] = (uint64_t)(X[11] - 0x8ull);   // cd15b8 sub x11, x11, #8
    pk_flags_sub64(&N, &Z, &C, &V, X[19], X[26]);   // cd15bc cmp x19, x26
    if (!Z) goto L_cd1560;   // cd15c0 b.ne #0xcd1560
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)));   // cd15c4 ldr x8, [sp, #0x28]
    X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // cd15c8 ldr x19, [x8]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // cd15cc ldr x10, [sp, #0x10]
    L_cd15d0: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(8)));   // cd15d0 ldr x8, [sp, #8]
    X[9] = (uint64_t)(X[8] + (X[20] << 3));   // cd15d4 add x9, x8, x20, lsl #3
    X[8] = (uint64_t)(X[10] + 0x8ull);   // cd15d8 add x8, x10, #8
    { uint64_t pk_a = (X[28] + (uint64_t)(88)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[11]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // cd15dc stp x11, x8, [x28, #0x58]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(104)));   // cd15e0 ldr x8, [x28, #0x68]
    *(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(104)) = (uint64_t)X[9];   // cd15e4 str x9, [x28, #0x68]
    if (X[19] == 0) goto L_cd1388;   // cd15e8 cbz x19, #0xcd1388
    X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd15ec ldr x26, [x28, #0x70]
    X[20] = (uint64_t)(X[8] - X[19]);   // cd15f0 sub x20, x8, x19
    X[0] = (uint64_t)(X[26]);   // cd15f4 mov x0, x26
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(0)));   // cd15f8 ldr x8, [x26]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(248)));   // cd15fc ldr x8, [x8, #0xf8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd1600 blr x8
    if ((((uint64_t)(uint32_t)X[0] >> 0) & 1) != 0) goto L_cd1678;   // cd1604 tbnz w0, #0, #0xcd1678
    L_cd1608: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(0)));   // cd1608 ldr x8, [x26]
    X[0] = (uint64_t)(X[26]);   // cd160c mov x0, x26
    X[1] = (uint64_t)(X[19]);   // cd1610 mov x1, x19
    X[2] = (uint64_t)(X[20]);   // cd1614 mov x2, x20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // cd1618 ldr x8, [x8, #0x18]
    X[3] = (uint64_t)(uint32_t)(0x8ull);   // cd161c mov w3, #8
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd1620 blr x8
    goto L_cd1388;   // cd1624 b #0xcd1388
    L_cd1628: X[0] = (uint64_t)(X[21]);   // cd1628 mov x0, x21
    PK_CALL(0x343cf10);   // cd162c bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_cd1418;   // cd1630 cbz w0, #0xcd1418
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd1634 adrp x0, #0x4765000
    X[0] = (uint64_t)(X[0] + 0xa30ull);   // cd1638 add x0, x0, #0xa30
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x27bf000));   // cd163c adrp x1, #0x27bf000
    X[1] = (uint64_t)(X[1] + 0x190ull);   // cd1640 add x1, x1, #0x190
    PK_CALL(0xf538c0);   // cd1644 bl #0xf538c0
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d3000));   // cd1648 adrp x0, #0x46d3000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2304)));   // cd164c ldr x0, [x0, #0x900]
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd1650 adrp x1, #0x4765000
    X[1] = (uint64_t)(X[1] + 0xa30ull);   // cd1654 add x1, x1, #0xa30
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // cd1658 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // cd165c add x2, x2, #0
    PK_CALL(0x190);   // cd1660 bl #0x190
    X[0] = (uint64_t)(X[21]);   // cd1664 mov x0, x21
    PK_CALL(0x343cf20);   // cd1668 bl #0x343cf20
    goto L_cd1418;   // cd166c b #0xcd1418
    L_cd1670: X[11] = (uint64_t)(X[10]);   // cd1670 mov x11, x10
    goto L_cd15d0;   // cd1674 b #0xcd15d0
    L_cd1678: PK_CALL(0xb4e600);   // cd1678 bl #0xb4e600
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[0] + (uint64_t)(4808)));   // cd167c ldr w8, [x0, #0x12c8]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // cd1680 cmp w8, #1
    if ((N != V)) goto L_cd1608;   // cd1684 b.lt #0xcd1608
    X[0] = (uint64_t)(X[26]);   // cd1688 mov x0, x26
    X[1] = (uint64_t)(X[19]);   // cd168c mov x1, x19
    X[2] = (uint64_t)(X[20]);   // cd1690 mov x2, x20
    X[3] = (uint64_t)(uint32_t)(0x8ull);   // cd1694 mov w3, #8
    PK_CALL(0xb48fe8);   // cd1698 bl #0xb48fe8
    goto L_cd1388;   // cd169c b #0xcd1388
    L_cd16a0: X[0] = (uint64_t)(0ull);   // cd16a0 mov x0, xzr
    goto L_cd14fc;   // cd16a4 b #0xcd14fc
    L_cd16a8: *(uint64_t *)(uintptr_t)(SP + (uint64_t)(8)) = (uint64_t)X[0];   // cd16a8 str x0, [sp, #8]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[28] + (uint64_t)(112)));   // cd16ac ldr x0, [x28, #0x70]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // cd16b0 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(232)));   // cd16b4 ldr x8, [x8, #0xe8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // cd16b8 blr x8
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(8)));   // cd16bc ldr x0, [sp, #8]
    goto L_cd14fc;   // cd16c0 b #0xcd14fc
    L_cd16c4: *(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)) = (uint64_t)X[26];   // cd16c4 str x26, [x20]
    goto L_cd1450;   // cd16c8 b #0xcd1450
    L_cd16cc: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3ba5000));   // cd16cc adrp x0, #0x3ba5000
    X[0] = (uint64_t)(X[0] + 0x7aaull);   // cd16d0 add x0, x0, #0x7aa
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b62000));   // cd16d4 adrp x1, #0x3b62000
    X[1] = (uint64_t)(X[1] + 0xfb7ull);   // cd16d8 add x1, x1, #0xfb7
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3af6000));   // cd16dc adrp x2, #0x3af6000
    X[2] = (uint64_t)(X[2] + 0xf55ull);   // cd16e0 add x2, x2, #0xf55
    X[4] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3ba5000));   // cd16e4 adrp x4, #0x3ba5000
    X[4] = (uint64_t)(X[4] + 0x7b5ull);   // cd16e8 add x4, x4, #0x7b5
    X[3] = (uint64_t)(uint32_t)(0x53ull);   // cd16ec mov w3, #0x53
    PK_CALL(0x343e5c0);   // cd16f0 bl #0x343e5c0
    L_cd16f4: PK_CALL(0x343c640);   // cd16f4 bl #0x343c640
    L_cd16f8: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b62000));   // cd16f8 adrp x0, #0x3b62000
    X[0] = (uint64_t)(X[0] + 0xfd2ull);   // cd16fc add x0, x0, #0xfd2
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b4f000));   // cd1700 adrp x1, #0x3b4f000
    X[1] = (uint64_t)(X[1] + 0x8a8ull);   // cd1704 add x1, x1, #0x8a8
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3af6000));   // cd1708 adrp x2, #0x3af6000
    X[2] = (uint64_t)(X[2] + 0xf55ull);   // cd170c add x2, x2, #0xf55
    X[4] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b3a000));   // cd1710 adrp x4, #0x3b3a000
    X[4] = (uint64_t)(X[4] + 0xddaull);   // cd1714 add x4, x4, #0xdda
    X[3] = (uint64_t)(uint32_t)(0x58ull);   // cd1718 mov w3, #0x58
    PK_CALL(0x343e5c0);   // cd171c bl #0x343e5c0
    L_cd1720: X[0] = (uint64_t)(X[21]);   // cd1720 mov x0, x21
    PK_CALL(0x343cf10);   // cd1724 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_cd1570;   // cd1728 cbz w0, #0xcd1570
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(0)) = (uint64_t)X[20];   // cd172c str x20, [sp]
    X[20] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd1730 adrp x20, #0x4765000
    X[20] = (uint64_t)(X[20] + 0xa30ull);   // cd1734 add x20, x20, #0xa30
    X[0] = (uint64_t)(X[20]);   // cd1738 mov x0, x20
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x27bf000));   // cd173c adrp x1, #0x27bf000
    X[1] = (uint64_t)(X[1] + 0x190ull);   // cd1740 add x1, x1, #0x190
    PK_CALL(0xf538c0);   // cd1744 bl #0xf538c0
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d3000));   // cd1748 adrp x0, #0x46d3000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2304)));   // cd174c ldr x0, [x0, #0x900]
    X[1] = (uint64_t)(X[20]);   // cd1750 mov x1, x20
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(0)));   // cd1754 ldr x20, [sp]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // cd1758 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // cd175c add x2, x2, #0
    PK_CALL(0x190);   // cd1760 bl #0x190
    X[0] = (uint64_t)(X[21]);   // cd1764 mov x0, x21
    PK_CALL(0x343cf20);   // cd1768 bl #0x343cf20
    goto L_cd1570;   // cd176c b #0xcd1570
    L_cd1770: X[0] = (uint64_t)(X[21]);   // cd1770 mov x0, x21
    PK_CALL(0x343cf10);   // cd1774 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_cd1510;   // cd1778 cbz w0, #0xcd1510
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(0)) = (uint64_t)X[20];   // cd177c str x20, [sp]
    X[20] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // cd1780 adrp x20, #0x4765000
    X[20] = (uint64_t)(X[20] + 0xa30ull);   // cd1784 add x20, x20, #0xa30
    X[0] = (uint64_t)(X[20]);   // cd1788 mov x0, x20
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x27bf000));   // cd178c adrp x1, #0x27bf000
    X[1] = (uint64_t)(X[1] + 0x190ull);   // cd1790 add x1, x1, #0x190
    PK_CALL(0xf538c0);   // cd1794 bl #0xf538c0
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d3000));   // cd1798 adrp x0, #0x46d3000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2304)));   // cd179c ldr x0, [x0, #0x900]
    X[1] = (uint64_t)(X[20]);   // cd17a0 mov x1, x20
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(0)));   // cd17a4 ldr x20, [sp]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // cd17a8 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // cd17ac add x2, x2, #0
    PK_CALL(0x190);   // cd17b0 bl #0x190
    X[0] = (uint64_t)(X[21]);   // cd17b4 mov x0, x21
    PK_CALL(0x343cf20);   // cd17b8 bl #0x343cf20
    goto L_cd1510;   // cd17bc b #0xcd1510
    L_cd17c0: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)));   // cd17c0 ldr x0, [sp, #0x28]
    PK_CALL(0x343ce90);   // cd17c4 bl #0x343ce90
    L_cd17c8: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[26] + (uint64_t)(-8)));   // cd17c8 ldur x8, [x26, #-8]
    X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(32)));   // cd17cc ldr x11, [sp, #0x20]
    *(uint64_t *)(uintptr_t)(X[11] + (uint64_t)(-8)) = (uint64_t)X[8];   // cd17d0 stur x8, [x11, #-8]
    goto L_cd15b0;   // cd17d4 b #0xcd15b0
    L_cd17d8: X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // cd17d8 ldr x10, [sp, #0x10]
    *(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(0)) = (uint64_t)X[26];   // cd17dc str x26, [x10]
    goto L_cd154c;   // cd17e0 b #0xcd154c
    __builtin_unreachable();
}
// main+0x2b79f60: the main loop's frame step (the scene update jobs, the slot recycling, the present interval): the whole function, translated
palk_ret palk_main_loop(uint64_t a0, uint64_t a1) {
    PK_PROLOGUE(a0, a1);
    SP = (uint64_t)(SP - 0xb0ull);   // 2b79f60 sub sp, sp, #0xb0
    memcpy((void *)(uintptr_t)(SP + (uint64_t)(64)), &VQ[8], 8);   // 2b79f64 str d8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(80)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[29]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[30]; }   // 2b79f68 stp x29, x30, [sp, #0x50]
    X[29] = (uint64_t)(SP + 0x50ull);   // 2b79f6c add x29, sp, #0x50
    { uint64_t pk_a = (SP + (uint64_t)(96)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[28]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[27]; }   // 2b79f70 stp x28, x27, [sp, #0x60]
    { uint64_t pk_a = (SP + (uint64_t)(112)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[26]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[25]; }   // 2b79f74 stp x26, x25, [sp, #0x70]
    { uint64_t pk_a = (SP + (uint64_t)(128)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[24]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[23]; }   // 2b79f78 stp x24, x23, [sp, #0x80]
    { uint64_t pk_a = (SP + (uint64_t)(144)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[22]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[21]; }   // 2b79f7c stp x22, x21, [sp, #0x90]
    { uint64_t pk_a = (SP + (uint64_t)(160)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[20]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[19]; }   // 2b79f80 stp x20, x19, [sp, #0xa0]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b79f84 adrp x8, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(984)));   // 2b79f88 ldr x8, [x8, #0x3d8]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b79f8c ldarb w8, [x8]
    X[19] = (uint64_t)(X[0]);   // 2b79f90 mov x19, x0
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7abe4;   // 2b79f94 tbz w8, #0, #0x2b7abe4
    L_2b79f98: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b79f98 adrp x8, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(992)));   // 2b79f9c ldr x8, [x8, #0x3e0]
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b79fa0 ldr x20, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b79fa4 adrp x8, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(1064)));   // 2b79fa8 ldr x8, [x8, #0x428]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[20];   // 2b79fac str x20, [x8]
    { uint64_t pk_a = (X[20] + (uint64_t)(80)); X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b79fb0 ldp x21, x22, [x20, #0x50]
    pk_flags_sub64(&N, &Z, &C, &V, X[21], X[22]);   // 2b79fb4 cmp x21, x22
    if (Z) goto L_2b79fdc;   // 2b79fb8 b.eq #0x2b79fdc
    L_2b79fbc: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(40)));   // 2b79fbc ldr x8, [x20, #0x28]
    { uint64_t pk_a = (X[21] + (uint64_t)(8)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b79fc0 ldp x9, x1, [x21, #8]
    X[0] = (uint64_t)(X[8] + X[9]);   // 2b79fc4 add x0, x8, x9
    { uint64_t pk_a = (X[21] + (uint64_t)(24)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[2] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b79fc8 ldp x8, x2, [x21, #0x18]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b79fcc blr x8
    X[21] = (uint64_t)(X[21] + 0x28ull);   // 2b79fd0 add x21, x21, #0x28
    pk_flags_sub64(&N, &Z, &C, &V, X[22], X[21]);   // 2b79fd4 cmp x22, x21
    if (!Z) goto L_2b79fbc;   // 2b79fd8 b.ne #0x2b79fbc
    L_2b79fdc: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b79fdc adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3136)));   // 2b79fe0 ldr x8, [x8, #0xc40]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b79fe4 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ac20;   // 2b79fe8 tbz w8, #0, #0x2b7ac20
    L_2b79fec: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b79fec adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3144)));   // 2b79ff0 ldr x8, [x8, #0xc48]
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b79ff4 adrp x9, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b79ff8 ldr x8, [x8]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(3152)));   // 2b79ffc ldr x9, [x9, #0xc50]
    *(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)) = (uint64_t)X[8];   // 2b7a000 str x8, [x9]
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(864)));   // 2b7a004 ldr x20, [x8, #0x360]
    X[23] = (uint64_t)(X[20] + 0x10ull);   // 2b7a008 add x23, x20, #0x10
    PK_CALL(0x343c290);   // 2b7a00c bl #0x343c290
    X[21] = (uint64_t)(X[0]);   // 2b7a010 mov x21, x0
    L_2b7a014: MON_A = (X[23] + (uint64_t)(0)); MON_S = 128; MON_V = pk_ld128((void *)(uintptr_t)MON_A); X[8] = (uint64_t)((uint64_t)MON_V); X[9] = (uint64_t)((uint64_t)(MON_V >> 64));   // 2b7a014 ldaxp x8, x9, [x23]
    X[8] = (uint64_t)(X[8] | X[9]);   // 2b7a018 orr x8, x8, x9
    if (X[8] != 0) goto L_2b7a06c;   // 2b7a01c cbnz x8, #0x2b7a06c
    { uint64_t pk_st = (MON_S == 128 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas128((void *)(uintptr_t)MON_A, MON_V, ((unsigned __int128)0ull << 64) | X[21]) : 1; MON_S = 0; X[8] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a020 stxp w8, x21, xzr, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] != 0) goto L_2b7a014;   // 2b7a024 cbnz w8, #0x2b7a014
    L_2b7a028: X[1] = (uint64_t)(uint32_t)(0xaull);   // 2b7a028 mov w1, #0xa
    X[0] = (uint64_t)(X[20]);   // 2b7a02c mov x0, x20
    PK_CALL(0xc04214);   // 2b7a030 bl #0xc04214
    L_2b7a034: MON_A = (X[23] + (uint64_t)(0)); MON_S = 128; MON_V = pk_ld128((void *)(uintptr_t)MON_A); X[11] = (uint64_t)((uint64_t)MON_V); X[10] = (uint64_t)((uint64_t)(MON_V >> 64));   // 2b7a034 ldxp x11, x10, [x23]
    { uint64_t pk_st = (MON_S == 128 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas128((void *)(uintptr_t)MON_A, MON_V, ((unsigned __int128)X[10] << 64) | X[11]) : 1; MON_S = 0; X[8] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a038 stxp w8, x11, x10, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] != 0) goto L_2b7a034;   // 2b7a03c cbnz w8, #0x2b7a034
    goto L_2b7a04c;   // 2b7a040 b #0x2b7a04c
    L_2b7a044: { uint64_t pk_st = (MON_S == 128 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas128((void *)(uintptr_t)MON_A, MON_V, ((unsigned __int128)X[10] << 64) | 0ull) : 1; MON_S = 0; X[12] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a044 stlxp w12, xzr, x10, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[12] == 0) goto L_2b7a09c;   // 2b7a048 cbz w12, #0x2b7a09c
    L_2b7a04c: MON_A = (X[23] + (uint64_t)(0)); MON_S = 128; MON_V = pk_ld128((void *)(uintptr_t)MON_A); X[8] = (uint64_t)((uint64_t)MON_V); X[9] = (uint64_t)((uint64_t)(MON_V >> 64));   // 2b7a04c ldaxp x8, x9, [x23]
    X[12] = (uint64_t)(X[9] ^ X[10]);   // 2b7a050 eor x12, x9, x10
    X[13] = (uint64_t)(X[8] ^ X[11]);   // 2b7a054 eor x13, x8, x11
    X[12] = (uint64_t)(X[13] | X[12]);   // 2b7a058 orr x12, x13, x12
    if (X[12] == 0) goto L_2b7a044;   // 2b7a05c cbz x12, #0x2b7a044
    X[10] = (uint64_t)(uint32_t)(0ull);   // 2b7a060 mov w10, wzr
    MON_S = 0;   // 2b7a064 clrex 
    goto L_2b7a0a0;   // 2b7a068 b #0x2b7a0a0
    L_2b7a06c: X[22] = (uint64_t)(X[20] + 0x20ull);   // 2b7a06c add x22, x20, #0x20
    MON_S = 0;   // 2b7a070 clrex 
    L_2b7a074: X[0] = (uint64_t)(X[22]);   // 2b7a074 mov x0, x22
    PK_CALL(0x343e5d0);   // 2b7a078 bl #0x343e5d0
    L_2b7a07c: MON_A = (X[23] + (uint64_t)(0)); MON_S = 128; MON_V = pk_ld128((void *)(uintptr_t)MON_A); X[8] = (uint64_t)((uint64_t)MON_V); X[9] = (uint64_t)((uint64_t)(MON_V >> 64));   // 2b7a07c ldaxp x8, x9, [x23]
    X[8] = (uint64_t)(X[8] | X[9]);   // 2b7a080 orr x8, x8, x9
    if (X[8] != 0) goto L_2b7a094;   // 2b7a084 cbnz x8, #0x2b7a094
    { uint64_t pk_st = (MON_S == 128 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas128((void *)(uintptr_t)MON_A, MON_V, ((unsigned __int128)0ull << 64) | X[21]) : 1; MON_S = 0; X[8] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a088 stxp w8, x21, xzr, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] != 0) goto L_2b7a07c;   // 2b7a08c cbnz w8, #0x2b7a07c
    goto L_2b7a028;   // 2b7a090 b #0x2b7a028
    L_2b7a094: MON_S = 0;   // 2b7a094 clrex 
    goto L_2b7a074;   // 2b7a098 b #0x2b7a074
    L_2b7a09c: X[10] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a09c mov w10, #1
    L_2b7a0a0: if ((((uint64_t)(uint32_t)X[10] >> 0) & 1) == 0) goto L_2b7ae68;   // 2b7a0a0 tbz w10, #0, #0x2b7ae68
    L_2b7a0a4: X[0] = (uint64_t)(X[20] + 0x20ull);   // 2b7a0a4 add x0, x20, #0x20
    PK_CALL(0x343e5e0);   // 2b7a0a8 bl #0x343e5e0
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a0ac adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3160)));   // 2b7a0b0 ldr x8, [x8, #0xc58]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a0b4 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ac5c;   // 2b7a0b8 tbz w8, #0, #0x2b7ac5c
    L_2b7a0bc: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a0bc adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3168)));   // 2b7a0c0 ldr x8, [x8, #0xc60]
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a0c4 adrp x9, #0x46d8000
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(3176)));   // 2b7a0c8 ldr x9, [x9, #0xc68]
    X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a0cc ldr x22, [x8]
    *(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)) = (uint64_t)X[22];   // 2b7a0d0 str x22, [x9]
    X[23] = (uint64_t)(X[22] + 0x110ull);   // 2b7a0d4 add x23, x22, #0x110
    PK_CALL(0x343c290);   // 2b7a0d8 bl #0x343c290
    X[20] = (uint64_t)(X[0]);   // 2b7a0dc mov x20, x0
    L_2b7a0e0: MON_A = (X[23] + (uint64_t)(0)); MON_S = 64; MON_V = pk_ld64((void *)(uintptr_t)MON_A); X[8] = (uint64_t)((uint64_t)MON_V);   // 2b7a0e0 ldaxr x8, [x23]
    if (X[8] != 0) goto L_2b7a810;   // 2b7a0e4 cbnz x8, #0x2b7a810
    { uint64_t pk_st = (MON_S == 64 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas64((void *)(uintptr_t)MON_A, MON_V, X[20]) : 1; MON_S = 0; X[8] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a0e8 stxr w8, x20, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] != 0) goto L_2b7a0e0;   // 2b7a0ec cbnz w8, #0x2b7a0e0
    L_2b7a0f0: { uint64_t pk_a = (X[22] + (uint64_t)(216)); X[24] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a0f0 ldp x24, x26, [x22, #0xd8]
    pk_flags_sub64(&N, &Z, &C, &V, X[24], X[26]);   // 2b7a0f4 cmp x24, x26
    if (Z) goto L_2b7a648;   // 2b7a0f8 b.eq #0x2b7a648
    X[8] = (uint64_t)(SP + 0x18ull);   // 2b7a0fc add x8, sp, #0x18
    VS(8) = 0.5; pk_vclear(&VQ[8], 4);   // 2b7a100 fmov s8, #0.50000000
    X[9] = (uint64_t)(X[22] + 0xb0ull);   // 2b7a104 add x9, x22, #0xb0
    X[8] = (uint64_t)(X[8] + 0x8ull);   // 2b7a108 add x8, x8, #8
    X[20] = (uint64_t)(X[22] + 0x98ull);   // 2b7a10c add x20, x22, #0x98
    { uint64_t pk_a = (SP + (uint64_t)(8)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[8]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[9]; }   // 2b7a110 stp x8, x9, [sp, #8]
    X[8] = (uint64_t)(X[22] + 0x60ull);   // 2b7a114 add x8, x22, #0x60
    *(uint64_t *)(uintptr_t)(X[29] + (uint64_t)(-8)) = (uint64_t)X[8];   // 2b7a118 stur x8, [x29, #-8]
    L_2b7a11c: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[24] + (uint64_t)(0)));   // 2b7a11c ldr x8, [x24]
    X[28] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(72)));   // 2b7a120 ldr x28, [x8, #0x48]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(208)));   // 2b7a124 ldr x8, [x22, #0xd0]
    pk_flags_sub64(&N, &Z, &C, &V, X[28], X[8]);   // 2b7a128 cmp x28, x8
    if (C) goto L_2b7a2cc;   // 2b7a12c b.hs #0x2b7a2cc
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(104)));   // 2b7a130 ldr x8, [x22, #0x68]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[28]);   // 2b7a134 cmp x8, x28
    X[21] = (uint64_t)(X[28] >> 3);   // 2b7a138 lsr x21, x28, #3
    if ((!C || Z)) goto L_2b7a154;   // 2b7a13c b.ls #0x2b7a154
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(96)));   // 2b7a140 ldr x8, [x22, #0x60]
    X[9] = (uint64_t)(X[21] & 0x1ffffffffffffff8ull);   // 2b7a144 and x9, x21, #0x1ffffffffffffff8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(X[9])));   // 2b7a148 ldr x8, [x8, x9]
    X[8] = (uint64_t)(X[8] >> (X[28] & 63));   // 2b7a14c lsr x8, x8, x28
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) != 0) goto L_2b7a2cc;   // 2b7a150 tbnz w8, #0, #0x2b7a2cc
    L_2b7a154: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(40)));   // 2b7a154 ldr x8, [x22, #0x28]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[28] << 3))));   // 2b7a158 ldr x0, [x8, x28, lsl #3]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[28] << 3))) = (uint64_t)0ull;   // 2b7a15c str xzr, [x8, x28, lsl #3]
    if (X[0] == 0) goto L_2b7a188;   // 2b7a160 cbz x0, #0x2b7a188
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(48)));   // 2b7a164 ldr x8, [x0, #0x30]
    X[10] = (uint64_t)(X[8] + 0x1aull);   // 2b7a168 add x10, x8, #0x1a
    L_2b7a16c: MON_A = (X[10] + (uint64_t)(0)); MON_S = 16; MON_V = pk_ld16((void *)(uintptr_t)MON_A); X[9] = (uint64_t)(uint32_t)((uint64_t)MON_V);   // 2b7a16c ldaxrh w9, [x10]
    X[11] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[9] - 0x1ull));   // 2b7a170 sub w11, w9, #1
    { uint64_t pk_st = (MON_S == 16 && MON_A == (X[10] + (uint64_t)(0))) ? !pk_cas16((void *)(uintptr_t)MON_A, MON_V, (uint64_t)(uint32_t)X[11]) : 1; MON_S = 0; X[12] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a174 stlxrh w12, w11, [x10]
    if ((uint32_t)(uint64_t)(uint32_t)X[12] != 0) goto L_2b7a16c;   // 2b7a178 cbnz w12, #0x2b7a16c
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[9], 0x1ull);   // 2b7a17c cmp w9, #1
    if (Z) goto L_2b7a33c;   // 2b7a180 b.eq #0x2b7a33c
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_2b7aea4;   // 2b7a184 cbz w9, #0x2b7aea4
    L_2b7a188: { uint64_t pk_a = (X[22] + (uint64_t)(40)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a188 ldp x9, x8, [x22, #0x28]
    X[8] = (uint64_t)(X[8] - X[9]);   // 2b7a18c sub x8, x8, x9
    pk_flags_sub64(&N, &Z, &C, &V, X[28], ((uint64_t)((int64_t)X[8] >> 3)));   // 2b7a190 cmp x28, x8, asr #3
    if (C) goto L_2b7a2cc;   // 2b7a194 b.hs #0x2b7a2cc
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(104)));   // 2b7a198 ldr x8, [x22, #0x68]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[28]);   // 2b7a19c cmp x8, x28
    if ((!C || Z)) goto L_2b7a1b8;   // 2b7a1a0 b.ls #0x2b7a1b8
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(96)));   // 2b7a1a4 ldr x9, [x22, #0x60]
    X[10] = (uint64_t)(X[21] & 0x1ffffffffffffff8ull);   // 2b7a1a8 and x10, x21, #0x1ffffffffffffff8
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(X[10])));   // 2b7a1ac ldr x9, [x9, x10]
    X[9] = (uint64_t)(X[9] >> (X[28] & 63));   // 2b7a1b0 lsr x9, x9, x28
    if ((((uint64_t)(uint32_t)X[9] >> 0) & 1) != 0) goto L_2b7a2cc;   // 2b7a1b4 tbnz w9, #0, #0x2b7a2cc
    L_2b7a1b8: X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(208)));   // 2b7a1b8 ldr x9, [x22, #0xd0]
    X[9] = (uint64_t)(X[9] - 0x1ull);   // 2b7a1bc sub x9, x9, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[28]);   // 2b7a1c0 cmp x9, x28
    if (Z) goto L_2b7a2dc;   // 2b7a1c4 b.eq #0x2b7a2dc
    L_2b7a1c8: { uint64_t pk_a = (X[22] + (uint64_t)(152)); X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[27] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a1c8 ldp x8, x27, [x22, #0x98]
    pk_flags_sub64(&N, &Z, &C, &V, X[27], X[8]); X[9] = (uint64_t)(X[27] - X[8]);   // 2b7a1cc subs x9, x27, x8
    X[25] = (uint64_t)((uint64_t)((int64_t)(int64_t)X[9] >> 3));   // 2b7a1d0 asr x25, x9, #3
    if (Z) goto L_2b7a380;   // 2b7a1d4 b.eq #0x2b7a380
    pk_flags_sub64(&N, &Z, &C, &V, X[9], 0x8ull);   // 2b7a1d8 cmp x9, #8
    if (Z) goto L_2b7a350;   // 2b7a1dc b.eq #0x2b7a350
    X[27] = (uint64_t)(X[25] + 0x1ull);   // 2b7a1e0 add x27, x25, #1
    pk_flags_add64(&N, &Z, &C, &V, X[9], 0x8ull);   // 2b7a1e4 cmn x9, #8
    if (!Z) goto L_2b7a30c;   // 2b7a1e8 b.ne #0x2b7a30c
    X[9] = (uint64_t)(X[8] + (X[27] << 3));   // 2b7a1ec add x9, x8, x27, lsl #3
    *(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(160)) = (uint64_t)X[9];   // 2b7a1f0 str x9, [x22, #0xa0]
    L_2b7a1f4: X[9] = (uint64_t)(0ull);   // 2b7a1f4 mov x9, xzr
    X[10] = (uint64_t)(X[25]);   // 2b7a1f8 mov x10, x25
    X[11] = (uint64_t)(X[25]);   // 2b7a1fc mov x11, x25
    L_2b7a200: { float pk_t = (float)X[11]; memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 4); }   // 2b7a200 ucvtf s0, x11
    { float pk_t = VS(0) * VS(8); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 4); }   // 2b7a204 fmul s0, s0, s8
    X[11] = (uint64_t)(pk_fcvtzu64_32(VS(0)));   // 2b7a208 fcvtzu x11, s0
    X[12] = (uint64_t)(X[9] + X[11]);   // 2b7a20c add x12, x9, x11
    X[13] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[12] << 3))));   // 2b7a210 ldr x13, [x8, x12, lsl #3]
    X[14] = (uint64_t)(X[10] - X[12]);   // 2b7a214 sub x14, x10, x12
    pk_flags_sub64(&N, &Z, &C, &V, X[13], X[28]);   // 2b7a218 cmp x13, x28
    X[11] = (uint64_t)(((C && !Z)) ? X[14] : (X[11]));   // 2b7a21c csel x11, x14, x11, hi
    X[10] = (uint64_t)(((C && !Z)) ? X[10] : (X[12]));   // 2b7a220 csel x10, x10, x12, hi
    X[9] = (uint64_t)(((C && !Z)) ? X[12] : (X[9]));   // 2b7a224 csel x9, x12, x9, hi
    pk_flags_sub64(&N, &Z, &C, &V, X[11], 0x2ull);   // 2b7a228 cmp x11, #2
    if ((C && !Z)) goto L_2b7a200;   // 2b7a22c b.hi #0x2b7a200
    pk_flags_sub64(&N, &Z, &C, &V, X[10], X[9]);   // 2b7a230 cmp x10, x9
    if (C) pk_flags_sub64(&N, &Z, &C, &V, X[10], X[25]); else { N = 0; Z = 0; C = 1; V = 0; }   // 2b7a234 ccmp x10, x25, #2, hs
    if (C) goto L_2b7a264;   // 2b7a238 b.hs #0x2b7a264
    L_2b7a23c: X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[10] << 3))));   // 2b7a23c ldr x11, [x8, x10, lsl #3]
    pk_flags_sub64(&N, &Z, &C, &V, X[11], X[28]);   // 2b7a240 cmp x11, x28
    if ((C && !Z)) goto L_2b7a260;   // 2b7a244 b.hi #0x2b7a260
    X[10] = (uint64_t)(X[10] - 0x1ull);   // 2b7a248 sub x10, x10, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[10], X[9]);   // 2b7a24c cmp x10, x9
    if (!C) goto L_2b7a264;   // 2b7a250 b.lo #0x2b7a264
    pk_flags_sub64(&N, &Z, &C, &V, X[10], X[25]);   // 2b7a254 cmp x10, x25
    if (!C) goto L_2b7a23c;   // 2b7a258 b.lo #0x2b7a23c
    goto L_2b7a264;   // 2b7a25c b #0x2b7a264
    L_2b7a260: X[10] = (uint64_t)(X[10] + 0x1ull);   // 2b7a260 add x10, x10, #1
    L_2b7a264: pk_flags_sub64(&N, &Z, &C, &V, X[10], X[25]);   // 2b7a264 cmp x10, x25
    if (Z) goto L_2b7a298;   // 2b7a268 b.eq #0x2b7a298
    if ((!C || Z)) pk_flags_sub64(&N, &Z, &C, &V, X[10], X[9]); else { N = 0; Z = 0; C = 0; V = 0; }   // 2b7a26c ccmp x10, x9, #0, ls
    X[23] = (uint64_t)((!C) ? X[9] : (X[10]));   // 2b7a270 csel x23, x9, x10, lo
    X[9] = (uint64_t)(X[23] + 0x1ull);   // 2b7a274 add x9, x23, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[27]);   // 2b7a278 cmp x9, x27
    if (C) goto L_2b7a294;   // 2b7a27c b.hs #0x2b7a294
    X[0] = (uint64_t)(X[8] + (X[9] << 3));   // 2b7a280 add x0, x8, x9, lsl #3
    X[1] = (uint64_t)(X[8] + (X[23] << 3));   // 2b7a284 add x1, x8, x23, lsl #3
    X[8] = (uint64_t)(X[25] - X[23]);   // 2b7a288 sub x8, x25, x23
    X[2] = (uint64_t)(X[8] << 3);   // 2b7a28c lsl x2, x8, #3
    PK_CALL(0x343c230);   // 2b7a290 bl #0x343c230
    L_2b7a294: X[25] = (uint64_t)(X[23]);   // 2b7a294 mov x25, x23
    L_2b7a298: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)));   // 2b7a298 ldr x8, [x20]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)((X[25] << 3))) = (uint64_t)X[28];   // 2b7a29c str x28, [x8, x25, lsl #3]
    L_2b7a2a0: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(104)));   // 2b7a2a0 ldr x8, [x22, #0x68]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[28]);   // 2b7a2a4 cmp x8, x28
    if ((!C || Z)) goto L_2b7a328;   // 2b7a2a8 b.ls #0x2b7a328
    L_2b7a2ac: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[29] + (uint64_t)(-8)));   // 2b7a2ac ldur x8, [x29, #-8]
    X[9] = (uint64_t)(X[21] & 0x1ffffffffffffff8ull);   // 2b7a2b0 and x9, x21, #0x1ffffffffffffff8
    X[10] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a2b4 mov w10, #1
    X[10] = (uint64_t)(X[10] << (X[28] & 63));   // 2b7a2b8 lsl x10, x10, x28
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a2bc ldr x8, [x8]
    X[11] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(X[9])));   // 2b7a2c0 ldr x11, [x8, x9]
    X[10] = (uint64_t)(X[11] | X[10]);   // 2b7a2c4 orr x10, x11, x10
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(X[9])) = (uint64_t)X[10];   // 2b7a2c8 str x10, [x8, x9]
    L_2b7a2cc: X[24] = (uint64_t)(X[24] + 0x8ull);   // 2b7a2cc add x24, x24, #8
    pk_flags_sub64(&N, &Z, &C, &V, X[24], X[26]);   // 2b7a2d0 cmp x24, x26
    if (!Z) goto L_2b7a11c;   // 2b7a2d4 b.ne #0x2b7a11c
    goto L_2b7a644;   // 2b7a2d8 b #0x2b7a644
    L_2b7a2dc: *(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(208)) = (uint64_t)X[9];   // 2b7a2dc str x9, [x22, #0xd0]
    if (X[9] == 0) goto L_2b7a1c8;   // 2b7a2e0 cbz x9, #0x2b7a1c8
    X[9] = (uint64_t)(X[9] - 0x1ull);   // 2b7a2e4 sub x9, x9, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[9]);   // 2b7a2e8 cmp x8, x9
    if ((!C || Z)) goto L_2b7a1c8;   // 2b7a2ec b.ls #0x2b7a1c8
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(96)));   // 2b7a2f0 ldr x10, [x22, #0x60]
    X[11] = (uint64_t)(X[9] >> 3);   // 2b7a2f4 lsr x11, x9, #3
    X[11] = (uint64_t)(X[11] & 0x1ffffffffffffff8ull);   // 2b7a2f8 and x11, x11, #0x1ffffffffffffff8
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[10] + (uint64_t)(X[11])));   // 2b7a2fc ldr x10, [x10, x11]
    X[10] = (uint64_t)(X[10] >> (X[9] & 63));   // 2b7a300 lsr x10, x10, x9
    if ((((uint64_t)(uint32_t)X[10] >> 0) & 1) != 0) goto L_2b7a2dc;   // 2b7a304 tbnz w10, #0, #0x2b7a2dc
    goto L_2b7a1c8;   // 2b7a308 b #0x2b7a1c8
    L_2b7a30c: X[0] = (uint64_t)(X[20]);   // 2b7a30c mov x0, x20
    X[1] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a310 mov w1, #1
    PK_CALL(0xb6e61c);   // 2b7a314 bl #0xb6e61c
    pk_flags_sub64(&N, &Z, &C, &V, X[25], 0x3ull);   // 2b7a318 cmp x25, #3
    if (!C) goto L_2b7a298;   // 2b7a31c b.lo #0x2b7a298
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)));   // 2b7a320 ldr x8, [x20]
    goto L_2b7a1f4;   // 2b7a324 b #0x2b7a1f4
    L_2b7a328: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[29] + (uint64_t)(-8)));   // 2b7a328 ldur x0, [x29, #-8]
    X[1] = (uint64_t)(X[28] + 0x1ull);   // 2b7a32c add x1, x28, #1
    X[2] = (uint64_t)(uint32_t)(0ull);   // 2b7a330 mov w2, wzr
    PK_CALL(0xc7684c);   // 2b7a334 bl #0xc7684c
    goto L_2b7a2ac;   // 2b7a338 b #0x2b7a2ac
    L_2b7a33c: *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(16)) = (uint64_t)0ull;   // 2b7a33c str xzr, [x8, #0x10]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a340 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(80)));   // 2b7a344 ldr x8, [x8, #0x50]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a348 blr x8
    goto L_2b7a188;   // 2b7a34c b #0x2b7a188
    L_2b7a350: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a350 ldr x8, [x8]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[28]);   // 2b7a354 cmp x8, x28
    if ((C && !Z)) goto L_2b7a380;   // 2b7a358 b.hi #0x2b7a380
    X[0] = (uint64_t)(X[20]);   // 2b7a35c mov x0, x20
    X[1] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a360 mov w1, #1
    PK_CALL(0xb6e61c);   // 2b7a364 bl #0xb6e61c
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)));   // 2b7a368 ldr x8, [x20]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a36c ldr x9, [x8]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(8)) = (uint64_t)X[9];   // 2b7a370 str x9, [x8, #8]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[20] + (uint64_t)(0)));   // 2b7a374 ldr x8, [x20]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[28];   // 2b7a378 str x28, [x8]
    goto L_2b7a2a0;   // 2b7a37c b #0x2b7a2a0
    L_2b7a380: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(168)));   // 2b7a380 ldr x8, [x22, #0xa8]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[27]);   // 2b7a384 cmp x8, x27
    if (!Z) goto L_2b7a4e4;   // 2b7a388 b.ne #0x2b7a4e4
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(184)));   // 2b7a38c ldr x8, [x22, #0xb8]
    X[10] = (uint64_t)(0x7fffffffffffffffull);   // 2b7a390 mov x10, #0x7fffffffffffffff
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[10]);   // 2b7a394 cmp x8, x10
    X[8] = (uint64_t)((!C) ? X[8] : (X[10]));   // 2b7a398 csel x8, x8, x10, lo
    pk_flags_sub64(&N, &Z, &C, &V, X[8], X[25]);   // 2b7a39c cmp x8, x25
    if ((!C || Z)) goto L_2b7aecc;   // 2b7a3a0 b.ls #0x2b7aecc
    X[9] = (uint64_t)(X[9] >> 2);   // 2b7a3a4 lsr x9, x9, #2
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[25]);   // 2b7a3a8 cmp x9, x25
    X[9] = (uint64_t)(((C && !Z)) ? X[9] : (X[25] + 1));   // 2b7a3ac csinc x9, x9, x25, hi
    pk_flags_sub64(&N, &Z, &C, &V, X[25], (X[8] >> 1));   // 2b7a3b0 cmp x25, x8, lsr #1
    X[27] = (uint64_t)((!C) ? X[9] : (X[8]));   // 2b7a3b4 csel x27, x9, x8, lo
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // 2b7a3b8 ldr x8, [sp, #0x10]
    { uint64_t pk_a = (SP + (uint64_t)(48)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)0ull; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // 2b7a3bc stp xzr, x8, [sp, #0x30]
    if (X[27] == 0) goto L_2b7a56c;   // 2b7a3c0 cbz x27, #0x2b7a56c
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a3c4 ldr x0, [x8]
    X[1] = (uint64_t)(X[27] << 3);   // 2b7a3c8 lsl x1, x27, #3
    X[2] = (uint64_t)(uint32_t)(0x8ull);   // 2b7a3cc mov w2, #8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a3d0 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(16)));   // 2b7a3d4 ldr x8, [x8, #0x10]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a3d8 blr x8
    if (X[0] == 0) goto L_2b7a574;   // 2b7a3dc cbz x0, #0x2b7a574
    L_2b7a3e0: X[23] = (uint64_t)(X[0] + (X[25] << 3));   // 2b7a3e0 add x23, x0, x25, lsl #3
    { uint64_t pk_a = (SP + (uint64_t)(24)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[0]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[23]; }   // 2b7a3e4 stp x0, x23, [sp, #0x18]
    X[8] = (uint64_t)(X[0] + (X[27] << 3));   // 2b7a3e8 add x8, x0, x27, lsl #3
    { uint64_t pk_a = (SP + (uint64_t)(40)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[23]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // 2b7a3ec stp x23, x8, [sp, #0x28]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // 2b7a3f0 ldr x8, [sp, #0x10]
    X[27] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a3f4 ldr x27, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a3f8 adrp x8, #0x4765000
    X[8] = (uint64_t)(X[8] + 0xa38ull);   // 2b7a3fc add x8, x8, #0xa38
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a400 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7a594;   // 2b7a404 tbz w8, #0, #0x2b7a594
    L_2b7a408: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a408 adrp x8, #0x4765000
    X[0] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(2608)));   // 2b7a40c ldr w0, [x8, #0xa30]
    PK_CALL(0x343da20);   // 2b7a410 bl #0x343da20
    if (X[0] == 0) goto L_2b7a634;   // 2b7a414 cbz x0, #0x2b7a634
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a418 ldr x8, [x0, #0x80]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x10ull);   // 2b7a41c cmp x8, #0x10
    if (C) goto L_2b7aed4;   // 2b7a420 b.hs #0x2b7aed4
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)((X[8] << 3))) = (uint64_t)X[27];   // 2b7a424 str x27, [x0, x8, lsl #3]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a428 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] + 0x1ull);   // 2b7a42c add x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // 2b7a430 str x8, [x0, #0x80]
    *(uint64_t *)(uintptr_t)(X[23] + (uint64_t)(0)) = (uint64_t)X[28];   // 2b7a434 str x28, [x23]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a438 ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] - 0x1ull);   // 2b7a43c sub x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // 2b7a440 str x8, [x0, #0x80]
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)));   // 2b7a444 ldr x23, [sp, #0x28]
    L_2b7a448: X[8] = (uint64_t)(X[23] + 0x8ull);   // 2b7a448 add x8, x23, #8
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)) = (uint64_t)X[8];   // 2b7a44c str x8, [sp, #0x28]
    { uint64_t pk_a = (SP + (uint64_t)(8)); X[3] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a450 ldp x3, x0, [sp, #8]
    { uint64_t pk_a = (X[22] + (uint64_t)(152)); X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[2] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a454 ldp x1, x2, [x22, #0x98]
    PK_CALL(0x27b0fd4);   // 2b7a458 bl #0x27b0fd4
    { uint64_t pk_a = (X[22] + (uint64_t)(152)); X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7a45c ldp x23, x9, [x22, #0x98]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(32)));   // 2b7a460 ldr x10, [sp, #0x20]
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(32)) = (uint64_t)X[23];   // 2b7a464 str x23, [sp, #0x20]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)));   // 2b7a468 ldr x8, [sp, #0x28]
    { uint64_t pk_a = (X[22] + (uint64_t)(152)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[10]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // 2b7a46c stp x10, x8, [x22, #0x98]
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(48)));   // 2b7a470 ldr x10, [sp, #0x30]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(168)));   // 2b7a474 ldr x8, [x22, #0xa8]
    *(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(168)) = (uint64_t)X[10];   // 2b7a478 str x10, [x22, #0xa8]
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[23]); X[10] = (uint64_t)(X[9] - X[23]);   // 2b7a47c subs x10, x9, x23
    { uint64_t pk_a = (SP + (uint64_t)(40)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[9]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)X[8]; }   // 2b7a480 stp x9, x8, [sp, #0x28]
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(24)) = (uint64_t)X[23];   // 2b7a484 str x23, [sp, #0x18]
    if (Z) goto L_2b7a4a0;   // 2b7a488 b.eq #0x2b7a4a0
    X[10] = (uint64_t)(X[10] - 0x8ull);   // 2b7a48c sub x10, x10, #8
    X[11] = (uint64_t)(0xffffffffffffffffull);   // 2b7a490 mov x11, #-1
    X[10] = (uint64_t)(X[11] ^ (X[10] >> 3));   // 2b7a494 eor x10, x11, x10, lsr #3
    X[9] = (uint64_t)(X[9] + (X[10] << 3));   // 2b7a498 add x9, x9, x10, lsl #3
    *(uint64_t *)(uintptr_t)(SP + (uint64_t)(40)) = (uint64_t)X[9];   // 2b7a49c str x9, [sp, #0x28]
    L_2b7a4a0: if (X[23] == 0) goto L_2b7a2a0;   // 2b7a4a0 cbz x23, #0x2b7a2a0
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(56)));   // 2b7a4a4 ldr x9, [sp, #0x38]
    X[25] = (uint64_t)(X[8] - X[23]);   // 2b7a4a8 sub x25, x8, x23
    X[27] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)));   // 2b7a4ac ldr x27, [x9]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[27] + (uint64_t)(0)));   // 2b7a4b0 ldr x8, [x27]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(248)));   // 2b7a4b4 ldr x8, [x8, #0xf8]
    X[0] = (uint64_t)(X[27]);   // 2b7a4b8 mov x0, x27
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a4bc blr x8
    if ((((uint64_t)(uint32_t)X[0] >> 0) & 1) != 0) goto L_2b7a544;   // 2b7a4c0 tbnz w0, #0, #0x2b7a544
    L_2b7a4c4: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[27] + (uint64_t)(0)));   // 2b7a4c4 ldr x8, [x27]
    X[0] = (uint64_t)(X[27]);   // 2b7a4c8 mov x0, x27
    X[1] = (uint64_t)(X[23]);   // 2b7a4cc mov x1, x23
    X[2] = (uint64_t)(X[25]);   // 2b7a4d0 mov x2, x25
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // 2b7a4d4 ldr x8, [x8, #0x18]
    X[3] = (uint64_t)(uint32_t)(0x8ull);   // 2b7a4d8 mov w3, #8
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a4dc blr x8
    goto L_2b7a2a0;   // 2b7a4e0 b #0x2b7a2a0
    L_2b7a4e4: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // 2b7a4e4 ldr x8, [sp, #0x10]
    X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a4e8 ldr x23, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a4ec adrp x8, #0x4765000
    X[8] = (uint64_t)(X[8] + 0xa38ull);   // 2b7a4f0 add x8, x8, #0xa38
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a4f4 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7a5e4;   // 2b7a4f8 tbz w8, #0, #0x2b7a5e4
    L_2b7a4fc: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a4fc adrp x8, #0x4765000
    X[0] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(2608)));   // 2b7a500 ldr w0, [x8, #0xa30]
    PK_CALL(0x343da20);   // 2b7a504 bl #0x343da20
    if (X[0] == 0) goto L_2b7a63c;   // 2b7a508 cbz x0, #0x2b7a63c
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a50c ldr x8, [x0, #0x80]
    pk_flags_sub64(&N, &Z, &C, &V, X[8], 0x10ull);   // 2b7a510 cmp x8, #0x10
    if (C) goto L_2b7aed4;   // 2b7a514 b.hs #0x2b7aed4
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)((X[8] << 3))) = (uint64_t)X[23];   // 2b7a518 str x23, [x0, x8, lsl #3]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a51c ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] + 0x1ull);   // 2b7a520 add x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // 2b7a524 str x8, [x0, #0x80]
    *(uint64_t *)(uintptr_t)(X[27] + (uint64_t)(0)) = (uint64_t)X[28];   // 2b7a528 str x28, [x27]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)));   // 2b7a52c ldr x8, [x0, #0x80]
    X[8] = (uint64_t)(X[8] - 0x1ull);   // 2b7a530 sub x8, x8, #1
    *(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(128)) = (uint64_t)X[8];   // 2b7a534 str x8, [x0, #0x80]
    L_2b7a538: X[8] = (uint64_t)(X[27] + 0x8ull);   // 2b7a538 add x8, x27, #8
    *(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(160)) = (uint64_t)X[8];   // 2b7a53c str x8, [x22, #0xa0]
    goto L_2b7a2a0;   // 2b7a540 b #0x2b7a2a0
    L_2b7a544: PK_CALL(0xb4e600);   // 2b7a544 bl #0xb4e600
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[0] + (uint64_t)(4808)));   // 2b7a548 ldr w8, [x0, #0x12c8]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // 2b7a54c cmp w8, #1
    if ((N != V)) goto L_2b7a4c4;   // 2b7a550 b.lt #0x2b7a4c4
    X[0] = (uint64_t)(X[27]);   // 2b7a554 mov x0, x27
    X[1] = (uint64_t)(X[23]);   // 2b7a558 mov x1, x23
    X[2] = (uint64_t)(X[25]);   // 2b7a55c mov x2, x25
    X[3] = (uint64_t)(uint32_t)(0x8ull);   // 2b7a560 mov w3, #8
    PK_CALL(0xb48fe8);   // 2b7a564 bl #0xb48fe8
    goto L_2b7a2a0;   // 2b7a568 b #0x2b7a2a0
    L_2b7a56c: X[0] = (uint64_t)(0ull);   // 2b7a56c mov x0, xzr
    goto L_2b7a3e0;   // 2b7a570 b #0x2b7a3e0
    L_2b7a574: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(16)));   // 2b7a574 ldr x8, [sp, #0x10]
    X[23] = (uint64_t)(X[0]);   // 2b7a578 mov x23, x0
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a57c ldr x0, [x8]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a580 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(232)));   // 2b7a584 ldr x8, [x8, #0xe8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a588 blr x8
    X[0] = (uint64_t)(X[23]);   // 2b7a58c mov x0, x23
    goto L_2b7a3e0;   // 2b7a590 b #0x2b7a3e0
    L_2b7a594: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a594 adrp x0, #0x4765000
    X[0] = (uint64_t)(X[0] + 0xa38ull);   // 2b7a598 add x0, x0, #0xa38
    PK_CALL(0x343cf10);   // 2b7a59c bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a408;   // 2b7a5a0 cbz w0, #0x2b7a408
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a5a4 adrp x25, #0x4765000
    X[25] = (uint64_t)(X[25] + 0xa30ull);   // 2b7a5a8 add x25, x25, #0xa30
    X[0] = (uint64_t)(X[25]);   // 2b7a5ac mov x0, x25
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x27bf000));   // 2b7a5b0 adrp x1, #0x27bf000
    X[1] = (uint64_t)(X[1] + 0x190ull);   // 2b7a5b4 add x1, x1, #0x190
    PK_CALL(0xf538c0);   // 2b7a5b8 bl #0xf538c0
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d3000));   // 2b7a5bc adrp x0, #0x46d3000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2304)));   // 2b7a5c0 ldr x0, [x0, #0x900]
    X[1] = (uint64_t)(X[25]);   // 2b7a5c4 mov x1, x25
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7a5c8 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7a5cc add x2, x2, #0
    PK_CALL(0x190);   // 2b7a5d0 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a5d4 adrp x0, #0x4765000
    X[0] = (uint64_t)(X[0] + 0xa38ull);   // 2b7a5d8 add x0, x0, #0xa38
    PK_CALL(0x343cf20);   // 2b7a5dc bl #0x343cf20
    goto L_2b7a408;   // 2b7a5e0 b #0x2b7a408
    L_2b7a5e4: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a5e4 adrp x0, #0x4765000
    X[0] = (uint64_t)(X[0] + 0xa38ull);   // 2b7a5e8 add x0, x0, #0xa38
    PK_CALL(0x343cf10);   // 2b7a5ec bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a4fc;   // 2b7a5f0 cbz w0, #0x2b7a4fc
    X[25] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a5f4 adrp x25, #0x4765000
    X[25] = (uint64_t)(X[25] + 0xa30ull);   // 2b7a5f8 add x25, x25, #0xa30
    X[0] = (uint64_t)(X[25]);   // 2b7a5fc mov x0, x25
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x27bf000));   // 2b7a600 adrp x1, #0x27bf000
    X[1] = (uint64_t)(X[1] + 0x190ull);   // 2b7a604 add x1, x1, #0x190
    PK_CALL(0xf538c0);   // 2b7a608 bl #0xf538c0
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d3000));   // 2b7a60c adrp x0, #0x46d3000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2304)));   // 2b7a610 ldr x0, [x0, #0x900]
    X[1] = (uint64_t)(X[25]);   // 2b7a614 mov x1, x25
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7a618 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7a61c add x2, x2, #0
    PK_CALL(0x190);   // 2b7a620 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4765000));   // 2b7a624 adrp x0, #0x4765000
    X[0] = (uint64_t)(X[0] + 0xa38ull);   // 2b7a628 add x0, x0, #0xa38
    PK_CALL(0x343cf20);   // 2b7a62c bl #0x343cf20
    goto L_2b7a4fc;   // 2b7a630 b #0x2b7a4fc
    L_2b7a634: *(uint64_t *)(uintptr_t)(X[23] + (uint64_t)(0)) = (uint64_t)X[28];   // 2b7a634 str x28, [x23]
    goto L_2b7a448;   // 2b7a638 b #0x2b7a448
    L_2b7a63c: *(uint64_t *)(uintptr_t)(X[27] + (uint64_t)(0)) = (uint64_t)X[28];   // 2b7a63c str x28, [x27]
    goto L_2b7a538;   // 2b7a640 b #0x2b7a538
    L_2b7a644: X[24] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(216)));   // 2b7a644 ldr x24, [x22, #0xd8]
    L_2b7a648: X[8] = (uint64_t)(X[22] + 0x110ull);   // 2b7a648 add x8, x22, #0x110
    X[0] = (uint64_t)(X[22] + 0x118ull);   // 2b7a64c add x0, x22, #0x118
    *(uint64_t *)(uintptr_t)(X[22] + (uint64_t)(224)) = (uint64_t)X[24];   // 2b7a650 str x24, [x22, #0xe0]
    __atomic_store_n((uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)), (uint64_t)0ull, __ATOMIC_RELEASE);   // 2b7a654 stlr xzr, [x8]
    PK_CALL(0x343e5e0);   // 2b7a658 bl #0x343e5e0
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7a65c adrp x8, #0x46dc000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2824)));   // 2b7a660 ldr x8, [x8, #0xb08]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a664 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ac98;   // 2b7a668 tbz w8, #0, #0x2b7ac98
    L_2b7a66c: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7a66c adrp x8, #0x46dc000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2832)));   // 2b7a670 ldr x8, [x8, #0xb10]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a674 ldr x0, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7a678 adrp x8, #0x46dc000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2840)));   // 2b7a67c ldr x8, [x8, #0xb18]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[0];   // 2b7a680 str x0, [x8]
    PK_CALL(0xfbbe68);   // 2b7a684 bl #0xfbbe68
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7a688 adrp x8, #0x46dd000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(744)));   // 2b7a68c ldr x8, [x8, #0x2e8]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a690 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7acd4;   // 2b7a694 tbz w8, #0, #0x2b7acd4
    L_2b7a698: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7a698 adrp x8, #0x46dd000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(752)));   // 2b7a69c ldr x8, [x8, #0x2f0]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a6a0 ldr x0, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7a6a4 adrp x8, #0x46dd000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(760)));   // 2b7a6a8 ldr x8, [x8, #0x2f8]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[0];   // 2b7a6ac str x0, [x8]
    PK_CALL(0x2b7fc1c);   // 2b7a6b0 bl #0x2b7fc1c
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7a6b4 adrp x8, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(1024)));   // 2b7a6b8 ldr x8, [x8, #0x400]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a6bc ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ad10;   // 2b7a6c0 tbz w8, #0, #0x2b7ad10
    L_2b7a6c4: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7a6c4 adrp x8, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(1032)));   // 2b7a6c8 ldr x8, [x8, #0x408]
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7a6cc adrp x9, #0x46e2000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a6d0 ldr x8, [x8]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(1072)));   // 2b7a6d4 ldr x9, [x9, #0x430]
    *(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)) = (uint64_t)X[8];   // 2b7a6d8 str x8, [x9]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(136)));   // 2b7a6dc ldr x9, [x8, #0x88]
    X[0] = (uint64_t)(X[8] + 0x28ull);   // 2b7a6e0 add x0, x8, #0x28
    X[9] = (uint64_t)(X[0] + X[9]);   // 2b7a6e4 add x9, x0, x9
    X[1] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[9] + (uint64_t)(30)));   // 2b7a6e8 ldrb w1, [x9, #0x1e]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[1], 0x3ull);   // 2b7a6ec cmp w1, #3
    if (C) goto L_2b7ab9c;   // 2b7a6f0 b.hs #0x2b7ab9c
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(68)));   // 2b7a6f4 ldrb w9, [x8, #0x44]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[1], (uint64_t)(uint32_t)X[9]);   // 2b7a6f8 cmp w1, w9
    if (!Z) goto L_2b7abd8;   // 2b7a6fc b.ne #0x2b7abd8
    L_2b7a700: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a700 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(640)));   // 2b7a704 ldr x8, [x8, #0x280]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a708 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ad4c;   // 2b7a70c tbz w8, #0, #0x2b7ad4c
    L_2b7a710: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a710 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(648)));   // 2b7a714 ldr x8, [x8, #0x288]
    X[9] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a718 adrp x9, #0x46d8000
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(656)));   // 2b7a71c ldr x9, [x9, #0x290]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a720 ldr x8, [x8]
    *(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(0)) = (uint64_t)X[8];   // 2b7a724 str x8, [x9]
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(57)));   // 2b7a728 ldrb w9, [x8, #0x39]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] != 0) goto L_2b7a748;   // 2b7a72c cbnz w9, #0x2b7a748
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(512)));   // 2b7a730 ldr x8, [x8, #0x200]
    X[1] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a734 mov w1, #1
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(96)));   // 2b7a738 ldr x0, [x8, #0x60]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a73c ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(64)));   // 2b7a740 ldr x8, [x8, #0x40]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a744 blr x8
    L_2b7a748: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a748 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2672)));   // 2b7a74c ldr x8, [x8, #0xa70]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a750 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ad88;   // 2b7a754 tbz w8, #0, #0x2b7ad88
    L_2b7a758: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a758 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2680)));   // 2b7a75c ldr x8, [x8, #0xa78]
    X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a760 ldr x20, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a764 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2688)));   // 2b7a768 ldr x8, [x8, #0xa80]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[20];   // 2b7a76c str x20, [x8]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a770 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a774 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a778 ldr x8, [x8]
    X[1] = (uint64_t)(uint32_t)(0ull);   // 2b7a77c mov w1, wzr
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a780 blr x8
    memcpy(&VQ[0], (const void *)(uintptr_t)(X[0] + (uint64_t)(8)), 8); memset((uint8_t *)&VQ[0] + 8, 0, 8);   // 2b7a784 ldr d0, [x0, #8]
    X[8] = (uint64_t)(0xcd6500000000ull);   // 2b7a788 mov x8, #0xcd6500000000
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 48)) | ((uint64_t)0x41cd << 48));   // 2b7a78c movk x8, #0x41cd, lsl #48
    memset(&VQ[1], 0, 16); memcpy(&VQ[1], &X[8], 8);   // 2b7a790 fmov d1, x8
    { double pk_t = (double)(int64_t)VI64(0); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 8); }   // 2b7a794 scvtf d0, d0
    { double pk_t = VD(0) / VD(1); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 8); }   // 2b7a798 fdiv d0, d0, d1
    { float pk_t = (float)VD(0); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 4); }   // 2b7a79c fcvt s0, d0
    X[0] = (uint64_t)(X[20]);   // 2b7a7a0 mov x0, x20
    PK_CALL(0xc9cdfc);   // 2b7a7a4 bl #0xc9cdfc
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x475a000));   // 2b7a7a8 adrp x8, #0x475a000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(160)));   // 2b7a7ac ldr x8, [x8, #0xa0]
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(112)));   // 2b7a7b0 ldr x9, [x8, #0x70]
    memcpy(&VQ[0], (const void *)(uintptr_t)(X[9] + (uint64_t)(344)), 8); memset((uint8_t *)&VQ[0] + 8, 0, 8);   // 2b7a7b4 ldr d0, [x9, #0x158]
    memcpy(&VQ[1], (const void *)(uintptr_t)(X[8] + (uint64_t)(304)), 8); memset((uint8_t *)&VQ[1] + 8, 0, 8);   // 2b7a7b8 ldr d1, [x8, #0x130]
    X[10] = (uint64_t)(X[9] + 0x150ull);   // 2b7a7bc add x10, x9, #0x150
    { double pk_t = (double)(int64_t)VI64(1); memset(&VQ[1], 0, 16); memcpy(&VQ[1], &pk_t, 8); }   // 2b7a7c0 scvtf d1, d1
    X[9] = (uint64_t)(X[8] + 0x128ull);   // 2b7a7c4 add x9, x8, #0x128
    { double pk_t = (double)(int64_t)VI64(0); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 8); }   // 2b7a7c8 scvtf d0, d0
    pk_fcmp(&N, &Z, &C, &V, (double)VD(0), (double)VD(1));   // 2b7a7cc fcmp d0, d1
    X[21] = (uint64_t)(((!Z && N == V)) ? X[10] : (X[9]));   // 2b7a7d0 csel x21, x10, x9, gt
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(8)));   // 2b7a7d4 ldr x9, [x21, #8]
    X[10] = (uint64_t)(uint32_t)(0x40abull);   // 2b7a7d8 mov w10, #0x40ab
    X[10] = (uint64_t)(uint32_t)(((uint64_t)(uint32_t)X[10] & ~(0xffffull << 16)) | ((uint64_t)0x3f9 << 16));   // 2b7a7dc movk w10, #0x3f9, lsl #16
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[10]);   // 2b7a7e0 cmp x9, x10
    if ((!Z && N == V)) goto L_2b7ab94;   // 2b7a7e4 b.gt #0x2b7ab94
    X[10] = (uint64_t)(uint32_t)(0xf080ull);   // 2b7a7e8 mov w10, #0xf080
    X[10] = (uint64_t)(uint32_t)(((uint64_t)(uint32_t)X[10] & ~(0xffffull << 16)) | ((uint64_t)0x2fa << 16));   // 2b7a7ec movk w10, #0x2fa, lsl #16
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[10]);   // 2b7a7f0 cmp x9, x10
    if ((!Z && N == V)) goto L_2b7a850;   // 2b7a7f4 b.gt #0x2b7a850
    X[10] = (uint64_t)(uint32_t)(0xa056ull);   // 2b7a7f8 mov w10, #0xa056
    X[10] = (uint64_t)(uint32_t)(((uint64_t)(uint32_t)X[10] & ~(0xffffull << 16)) | ((uint64_t)0x1fc << 16));   // 2b7a7fc movk w10, #0x1fc, lsl #16
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[10]);   // 2b7a800 cmp x9, x10
    if ((Z || N != V)) goto L_2b7a83c;   // 2b7a804 b.le #0x2b7a83c
    X[9] = (uint64_t)(uint32_t)(0x2ull);   // 2b7a808 mov w9, #2
    goto L_2b7a854;   // 2b7a80c b #0x2b7a854
    L_2b7a810: X[21] = (uint64_t)(X[22] + 0x118ull);   // 2b7a810 add x21, x22, #0x118
    MON_S = 0;   // 2b7a814 clrex 
    L_2b7a818: X[0] = (uint64_t)(X[21]);   // 2b7a818 mov x0, x21
    PK_CALL(0x343e5d0);   // 2b7a81c bl #0x343e5d0
    L_2b7a820: MON_A = (X[23] + (uint64_t)(0)); MON_S = 64; MON_V = pk_ld64((void *)(uintptr_t)MON_A); X[8] = (uint64_t)((uint64_t)MON_V);   // 2b7a820 ldaxr x8, [x23]
    if (X[8] != 0) goto L_2b7a834;   // 2b7a824 cbnz x8, #0x2b7a834
    { uint64_t pk_st = (MON_S == 64 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas64((void *)(uintptr_t)MON_A, MON_V, X[20]) : 1; MON_S = 0; X[8] = (uint64_t)(uint32_t)(pk_st); }   // 2b7a828 stxr w8, x20, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[8] != 0) goto L_2b7a820;   // 2b7a82c cbnz w8, #0x2b7a820
    goto L_2b7a0f0;   // 2b7a830 b #0x2b7a0f0
    L_2b7a834: MON_S = 0;   // 2b7a834 clrex 
    goto L_2b7a818;   // 2b7a838 b #0x2b7a818
    L_2b7a83c: X[10] = (uint64_t)(uint32_t)(0x502bull);   // 2b7a83c mov w10, #0x502b
    X[10] = (uint64_t)(uint32_t)(((uint64_t)(uint32_t)X[10] & ~(0xffffull << 16)) | ((uint64_t)0xfe << 16));   // 2b7a840 movk w10, #0xfe, lsl #16
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[10]);   // 2b7a844 cmp x9, x10
    X[9] = (uint64_t)(uint32_t)(((!Z && N == V)) ? 1 : 0);   // 2b7a848 cset w9, gt
    goto L_2b7a854;   // 2b7a84c b #0x2b7a854
    L_2b7a850: X[9] = (uint64_t)(uint32_t)(0x3ull);   // 2b7a850 mov w9, #3
    L_2b7a854: X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(48)));   // 2b7a854 ldr x10, [x19, #0x30]
    X[20] = (uint64_t)(uint32_t)((uint64_t)(int64_t)*(int8_t *)(uintptr_t)(X[10] + (uint64_t)(32)));   // 2b7a858 ldrsb w20, [x10, #0x20]
    X[10] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[10] + (uint64_t)(33)));   // 2b7a85c ldrb w10, [x10, #0x21]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[10], 0x0ull);   // 2b7a860 cmp w10, #0
    X[22] = (uint64_t)(uint32_t)((uint32_t)((Z) ? (uint64_t)(uint32_t)X[20] : ((uint64_t)(uint32_t)X[9])));   // 2b7a864 csel w22, w20, w9, eq
    X[9] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(192)));   // 2b7a868 ldrb w9, [x8, #0xc0]
    if ((uint32_t)(uint64_t)(uint32_t)X[9] == 0) goto L_2b7a8a0;   // 2b7a86c cbz w9, #0x2b7a8a0
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(48)));   // 2b7a870 ldr x9, [x8, #0x30]
    X[1] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[20] + 0x1ull));   // 2b7a874 add w1, w20, #1
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[8] + (uint64_t)(196)));   // 2b7a878 ldr w8, [x8, #0xc4]
    X[8] = (uint64_t)(X[8] << 5);   // 2b7a87c lsl x8, x8, #5
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(24624)));   // 2b7a880 ldr x9, [x9, #0x6030]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)(X[8])));   // 2b7a884 ldr x0, [x9, x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e0000));   // 2b7a888 adrp x8, #0x46e0000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3032)));   // 2b7a88c ldr x8, [x8, #0xbd8]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a890 ldr x8, [x8]
    PK_CALLP(PK_NVN(0x475cc80, nvnWindowSetPresentInterval));   // 2b7a894 blr x8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(48)));   // 2b7a898 ldr x8, [x19, #0x30]
    X[10] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(33)));   // 2b7a89c ldrb w10, [x8, #0x21]
    L_2b7a8a0: pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[22], (uint64_t)(uint32_t)X[20]);   // 2b7a8a0 cmp w22, w20
    X[20] = (uint64_t)(uint32_t)((uint32_t)(((N != V)) ? (uint64_t)(uint32_t)X[20] : ((uint64_t)(uint32_t)X[22])));   // 2b7a8a4 csel w20, w20, w22, lt
    if ((uint32_t)(uint64_t)(uint32_t)X[10] != 0) goto L_2b7aba8;   // 2b7a8a8 cbnz w10, #0x2b7aba8
    L_2b7a8ac: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a8ac adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2136)));   // 2b7a8b0 ldr x8, [x8, #0x858]
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a8b4 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7adc4;   // 2b7a8b8 tbz w8, #0, #0x2b7adc4
    L_2b7a8bc: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a8bc adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2144)));   // 2b7a8c0 ldr x8, [x8, #0x860]
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7a8c4 ldr x21, [x8]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7a8c8 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2152)));   // 2b7a8cc ldr x8, [x8, #0x868]
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)) = (uint64_t)X[21];   // 2b7a8d0 str x21, [x8]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a8d4 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a8d8 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // 2b7a8dc ldr x8, [x8, #0x18]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a8e0 blr x8
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[0], 0x1ull);   // 2b7a8e4 cmp w0, #1
    if ((N != V)) goto L_2b7a9c0;   // 2b7a8e8 b.lt #0x2b7a9c0
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a8ec ldr x0, [x19, #0x248]
    X[1] = (uint64_t)(uint32_t)(0ull);   // 2b7a8f0 mov w1, wzr
    X[2] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[20]);   // 2b7a8f4 mov w2, w20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a8f8 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(8)));   // 2b7a8fc ldr x8, [x8, #8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a900 blr x8
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a904 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a908 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // 2b7a90c ldr x8, [x8, #0x18]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a910 blr x8
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[0], 0x2ull);   // 2b7a914 cmp w0, #2
    if ((N != V)) goto L_2b7a9c0;   // 2b7a918 b.lt #0x2b7a9c0
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a91c ldr x0, [x19, #0x248]
    X[1] = (uint64_t)(uint32_t)(0x1ull);   // 2b7a920 mov w1, #1
    X[2] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[20]);   // 2b7a924 mov w2, w20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a928 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(8)));   // 2b7a92c ldr x8, [x8, #8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a930 blr x8
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a934 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a938 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // 2b7a93c ldr x8, [x8, #0x18]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a940 blr x8
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[0], 0x3ull);   // 2b7a944 cmp w0, #3
    if ((N != V)) goto L_2b7a9c0;   // 2b7a948 b.lt #0x2b7a9c0
    X[22] = (uint64_t)(0ull);   // 2b7a94c mov x22, xzr
    X[23] = (uint64_t)(0x100000000ull);   // 2b7a950 mov x23, #0x100000000
    L_2b7a954: X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(96)));   // 2b7a954 ldr x9, [x21, #0x60]
    X[8] = (uint64_t)(X[22] + X[23]);   // 2b7a958 add x8, x22, x23
    X[10] = (uint64_t)((X[8] >> 6) & 0x3ffffffull);   // 2b7a95c ubfx x10, x8, #6, #0x1a
    X[9] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[9] + (uint64_t)((X[10] << 3))));   // 2b7a960 ldr x9, [x9, x10, lsl #3]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a964 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(X[9] >> (X[8] & 63));   // 2b7a968 lsr x8, x9, x8
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) != 0) goto L_2b7a9a8;   // 2b7a96c tbnz w8, #0, #0x2b7a9a8
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a970 ldr x8, [x0]
    X[1] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[22] + 0x2ull));   // 2b7a974 add w1, w22, #2
    X[2] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[20]);   // 2b7a978 mov w2, w20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(8)));   // 2b7a97c ldr x8, [x8, #8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a980 blr x8
    L_2b7a984: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a984 ldr x0, [x19, #0x248]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a988 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(24)));   // 2b7a98c ldr x8, [x8, #0x18]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a990 blr x8
    X[8] = (uint64_t)(X[22] + 0x3ull);   // 2b7a994 add x8, x22, #3
    X[22] = (uint64_t)(X[22] + 0x1ull);   // 2b7a998 add x22, x22, #1
    pk_flags_sub64(&N, &Z, &C, &V, X[8], ((uint64_t)(int64_t)(int32_t)(uint64_t)(uint32_t)X[0] << 0));   // 2b7a99c cmp x8, w0, sxtw
    if ((N != V)) goto L_2b7a954;   // 2b7a9a0 b.lt #0x2b7a954
    goto L_2b7a9c0;   // 2b7a9a4 b #0x2b7a9c0
    L_2b7a9a8: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7a9a8 ldr x8, [x0]
    X[1] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[22] + 0x2ull));   // 2b7a9ac add w1, w22, #2
    X[2] = (uint64_t)(0ull);   // 2b7a9b0 mov x2, xzr
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(16)));   // 2b7a9b4 ldr x8, [x8, #0x10]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7a9b8 blr x8
    goto L_2b7a984;   // 2b7a9bc b #0x2b7a984
    L_2b7a9c0: X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(584)));   // 2b7a9c0 ldr x8, [x19, #0x248]
    { uint64_t pk_a = (SP + (uint64_t)(24)); *(uint64_t *)(uintptr_t)(pk_a + 0) = (uint64_t)X[8]; *(uint64_t *)(uintptr_t)(pk_a + 8) = (uint64_t)0ull; }   // 2b7a9c4 stp x8, xzr, [sp, #0x18]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7a9c8 adrp x8, #0x4763000
    X[8] = (uint64_t)(X[8] + 0x8a8ull);   // 2b7a9cc add x8, x8, #0x8a8
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7a9d0 ldarb w8, [x8]
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ae00;   // 2b7a9d4 tbz w8, #0, #0x2b7ae00
    L_2b7a9d8: X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7a9d8 adrp x8, #0x4763000
    X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2200)));   // 2b7a9dc ldr x21, [x8, #0x898]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7a9e0 adrp x8, #0x4763000
    *(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(2304)) = (uint64_t)X[21];   // 2b7a9e4 str x21, [x8, #0x900]
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(48)));   // 2b7a9e8 ldr w8, [x21, #0x30]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x1ull);   // 2b7a9ec cmp w8, #1
    if ((N != V)) goto L_2b7aab0;   // 2b7a9f0 b.lt #0x2b7aab0
    X[24] = (uint64_t)(0xac11ull);   // 2b7a9f4 mov x24, #0xac11
    X[24] = (uint64_t)((X[24] & ~(0xffffull << 16)) | ((uint64_t)0xcda3 << 16));   // 2b7a9f8 movk x24, #0xcda3, lsl #16
    X[20] = (uint64_t)(0ull);   // 2b7a9fc mov x20, xzr
    X[22] = (uint64_t)(uint32_t)(0x1ull);   // 2b7aa00 mov w22, #1
    X[23] = (uint64_t)(uint32_t)(0x3dull);   // 2b7aa04 mov w23, #0x3d
    X[24] = (uint64_t)((X[24] & ~(0xffffull << 32)) | ((uint64_t)0x14fb << 32));   // 2b7aa08 movk x24, #0x14fb, lsl #32
    X[24] = (uint64_t)((X[24] & ~(0xffffull << 48)) | ((uint64_t)0xc97 << 48));   // 2b7aa0c movk x24, #0xc97, lsl #48
    L_2b7aa10: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(SP + (uint64_t)(24)));   // 2b7aa10 ldr x0, [sp, #0x18]
    X[1] = (uint64_t)(uint32_t)((uint64_t)(uint32_t)X[20]);   // 2b7aa14 mov w1, w20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7aa18 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7aa1c ldr x8, [x8]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7aa20 blr x8
    X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(40)));   // 2b7aa24 ldr w8, [x21, #0x28]
    X[9] = (uint64_t)(X[8] + X[20] * X[23]);   // 2b7aa28 madd x9, x20, x23, x8
    X[10] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(56)));   // 2b7aa2c ldr x10, [x21, #0x38]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(8)));   // 2b7aa30 ldr x8, [x0, #8]
    *(uint64_t *)(uintptr_t)(X[10] + (uint64_t)((X[9] << 3))) = (uint64_t)X[8];   // 2b7aa34 str x8, [x10, x9, lsl #3]
    X[9] = (uint64_t)(X[22]);   // 2b7aa38 mov x9, x22
    X[10] = (uint64_t)(uint32_t)(0x1ull);   // 2b7aa3c mov w10, #1
    X[11] = (uint64_t)(uint32_t)(0x70ull);   // 2b7aa40 mov w11, #0x70
    L_2b7aa44: X[13] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(40)));   // 2b7aa44 ldr w13, [x21, #0x28]
    X[14] = (uint64_t)(X[10] + X[13]);   // 2b7aa48 add x14, x10, x13
    X[15] = (uint64_t)((uint64_t)(((unsigned __int128)X[14] * X[24]) >> 64));   // 2b7aa4c umulh x15, x14, x24
    X[12] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(X[11])));   // 2b7aa50 ldr x12, [x21, x11]
    X[12] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[12] + (uint64_t)(8)));   // 2b7aa54 ldr x12, [x12, #8]
    X[12] = (uint64_t)(X[12] + (X[20] << 4));   // 2b7aa58 add x12, x12, x20, lsl #4
    X[11] = (uint64_t)(X[11] + 0x20ull);   // 2b7aa5c add x11, x11, #0x20
    pk_flags_sub64(&N, &Z, &C, &V, X[11], 0x7f0ull);   // 2b7aa60 cmp x11, #0x7f0
    X[14] = (uint64_t)(X[14] - X[15]);   // 2b7aa64 sub x14, x14, x15
    X[14] = (uint64_t)(X[15] + (X[14] >> 1));   // 2b7aa68 add x14, x15, x14, lsr #1
    X[15] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[12] + (uint64_t)(8)));   // 2b7aa6c ldr x15, [x12, #8]
    X[14] = (uint64_t)(X[14] >> 5);   // 2b7aa70 lsr x14, x14, #5
    X[13] = (uint64_t)(X[13] - X[14] * X[23]);   // 2b7aa74 msub x13, x14, x23, x13
    X[14] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(56)));   // 2b7aa78 ldr x14, [x21, #0x38]
    X[13] = (uint64_t)(X[9] + X[13]);   // 2b7aa7c add x13, x9, x13
    X[9] = (uint64_t)(X[9] + 0x1ull);   // 2b7aa80 add x9, x9, #1
    X[10] = (uint64_t)(X[10] + 0x1ull);   // 2b7aa84 add x10, x10, #1
    X[13] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[14] + (uint64_t)((X[13] << 3))));   // 2b7aa88 ldr x13, [x14, x13, lsl #3]
    X[14] = (uint64_t)(X[15] + X[8]);   // 2b7aa8c add x14, x15, x8
    X[13] = (uint64_t)(X[14] - X[13]);   // 2b7aa90 sub x13, x14, x13
    *(uint64_t *)(uintptr_t)(X[12] + (uint64_t)(8)) = (uint64_t)X[13];   // 2b7aa94 str x13, [x12, #8]
    if (!Z) goto L_2b7aa44;   // 2b7aa98 b.ne #0x2b7aa44
    X[8] = (uint64_t)((uint64_t)(int64_t)*(int32_t *)(uintptr_t)(X[21] + (uint64_t)(48)));   // 2b7aa9c ldrsw x8, [x21, #0x30]
    X[20] = (uint64_t)(X[20] + 0x1ull);   // 2b7aaa0 add x20, x20, #1
    X[22] = (uint64_t)(X[22] + 0x3dull);   // 2b7aaa4 add x22, x22, #0x3d
    pk_flags_sub64(&N, &Z, &C, &V, X[20], X[8]);   // 2b7aaa8 cmp x20, x8
    if ((N != V)) goto L_2b7aa10;   // 2b7aaac b.lt #0x2b7aa10
    L_2b7aab0: X[8] = (uint64_t)(uint32_t)(*(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(40)));   // 2b7aab0 ldr w8, [x21, #0x28]
    X[9] = (uint64_t)(0xac11ull);   // 2b7aab4 mov x9, #0xac11
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 16)) | ((uint64_t)0xcda3 << 16));   // 2b7aab8 movk x9, #0xcda3, lsl #16
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 32)) | ((uint64_t)0x14fb << 32));   // 2b7aabc movk x9, #0x14fb, lsl #32
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 48)) | ((uint64_t)0xc97 << 48));   // 2b7aac0 movk x9, #0xc97, lsl #48
    X[8] = (uint64_t)(X[8] + 0x3cull);   // 2b7aac4 add x8, x8, #0x3c
    X[9] = (uint64_t)((uint64_t)(((unsigned __int128)X[8] * X[9]) >> 64));   // 2b7aac8 umulh x9, x8, x9
    X[10] = (uint64_t)(X[8] - X[9]);   // 2b7aacc sub x10, x8, x9
    X[9] = (uint64_t)(X[9] + (X[10] >> 1));   // 2b7aad0 add x9, x9, x10, lsr #1
    X[10] = (uint64_t)(uint32_t)(0x3dull);   // 2b7aad4 mov w10, #0x3d
    X[9] = (uint64_t)(X[9] >> 5);   // 2b7aad8 lsr x9, x9, #5
    X[8] = (uint64_t)(uint32_t)((uint32_t)((uint64_t)(uint32_t)X[8] - (uint64_t)(uint32_t)X[9] * (uint64_t)(uint32_t)X[10]));   // 2b7aadc msub w8, w9, w10, w8
    *(uint32_t *)(uintptr_t)(X[21] + (uint64_t)(40)) = (uint32_t)(uint64_t)(uint32_t)X[8];   // 2b7aae0 str w8, [x21, #0x28]
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7aae4 adrp x8, #0x46d8000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(3480)));   // 2b7aae8 ldr x8, [x8, #0xd98]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7aaec ldr x0, [x8]
    X[1] = (uint64_t)(SP + 0x18ull);   // 2b7aaf0 add x1, sp, #0x18
    PK_CALL(0xb47454);   // 2b7aaf4 bl #0xb47454
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(632)));   // 2b7aaf8 ldr x8, [x19, #0x278]
    X[9] = (uint64_t)(0xd6dull);   // 2b7aafc mov x9, #0xd6d
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 16)) | ((uint64_t)0xe7e1 << 16));   // 2b7ab00 movk x9, #0xe7e1, lsl #16
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 32)) | ((uint64_t)0x8f21 << 32));   // 2b7ab04 movk x9, #0x8f21, lsl #32
    X[9] = (uint64_t)((X[9] & ~(0xffffull << 48)) | ((uint64_t)0x32f << 48));   // 2b7ab08 movk x9, #0x32f, lsl #48
    X[8] = (uint64_t)(X[8] + 0x1ull);   // 2b7ab0c add x8, x8, #1
    X[9] = (uint64_t)(X[8] * X[9]);   // 2b7ab10 mul x9, x8, x9
    X[9] = (uint64_t)(pk_ror64(X[9], 3));   // 2b7ab14 ror x9, x9, #3
    *(uint64_t *)(uintptr_t)(X[19] + (uint64_t)(632)) = (uint64_t)X[8];   // 2b7ab18 str x8, [x19, #0x278]
    X[8] = (uint64_t)(0x4b8cull);   // 2b7ab1c mov x8, #0x4b8c
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 16)) | ((uint64_t)0x96a4 << 16));   // 2b7ab20 movk x8, #0x96a4, lsl #16
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 32)) | ((uint64_t)0x4822 << 32));   // 2b7ab24 movk x8, #0x4822, lsl #32
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 48)) | ((uint64_t)0x7 << 48));   // 2b7ab28 movk x8, #7, lsl #48
    pk_flags_sub64(&N, &Z, &C, &V, X[9], X[8]);   // 2b7ab2c cmp x9, x8
    if ((C && !Z)) goto L_2b7ab64;   // 2b7ab30 b.hi #0x2b7ab64
    PK_CALL(0x2a29020);   // 2b7ab34 bl #0x2a29020
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4759000));   // 2b7ab38 adrp x8, #0x4759000
    X[8] = (uint64_t)(X[8] + 0x438ull);   // 2b7ab3c add x8, x8, #0x438
    X[8] = (uint64_t)(uint32_t)(__atomic_load_n((uint8_t *)(uintptr_t)(X[8] + (uint64_t)(0)), __ATOMIC_ACQUIRE));   // 2b7ab40 ldarb w8, [x8]
    X[20] = (uint64_t)(X[0]);   // 2b7ab44 mov x20, x0
    X[21] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4759000));   // 2b7ab48 adrp x21, #0x4759000
    if ((((uint64_t)(uint32_t)X[8] >> 0) & 1) == 0) goto L_2b7ae3c;   // 2b7ab4c tbz w8, #0, #0x2b7ae3c
    L_2b7ab50: X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(1072)));   // 2b7ab50 ldr x0, [x21, #0x430]
    X[1] = (uint64_t)(X[20]);   // 2b7ab54 mov x1, x20
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(0)));   // 2b7ab58 ldr x8, [x0]
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(80)));   // 2b7ab5c ldr x8, [x8, #0x50]
    PK_CALLP((void *)(uintptr_t)X[8]);   // 2b7ab60 blr x8
    L_2b7ab64: X[8] = (uint64_t)(uint32_t)(*(uint8_t *)(uintptr_t)(X[19] + (uint64_t)(592)));   // 2b7ab64 ldrb w8, [x19, #0x250]
    pk_flags_sub32(&N, &Z, &C, &V, (uint64_t)(uint32_t)X[8], 0x0ull);   // 2b7ab68 cmp w8, #0
    memcpy(&VQ[8], (const void *)(uintptr_t)(SP + (uint64_t)(64)), 8); memset((uint8_t *)&VQ[8] + 8, 0, 8);   // 2b7ab6c ldr d8, [sp, #0x40]
    { uint64_t pk_a = (SP + (uint64_t)(160)); X[20] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[19] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab70 ldp x20, x19, [sp, #0xa0]
    X[0] = (uint64_t)(uint32_t)((Z) ? 1 : 0);   // 2b7ab74 cset w0, eq
    { uint64_t pk_a = (SP + (uint64_t)(144)); X[22] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[21] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab78 ldp x22, x21, [sp, #0x90]
    { uint64_t pk_a = (SP + (uint64_t)(128)); X[24] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[23] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab7c ldp x24, x23, [sp, #0x80]
    { uint64_t pk_a = (SP + (uint64_t)(112)); X[26] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[25] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab80 ldp x26, x25, [sp, #0x70]
    { uint64_t pk_a = (SP + (uint64_t)(96)); X[28] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[27] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab84 ldp x28, x27, [sp, #0x60]
    { uint64_t pk_a = (SP + (uint64_t)(80)); X[29] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 0)); X[30] = (uint64_t)(*(uint64_t *)(uintptr_t)(pk_a + 8)); }   // 2b7ab88 ldp x29, x30, [sp, #0x50]
    SP = (uint64_t)(SP + 0xb0ull);   // 2b7ab8c add sp, sp, #0xb0
    return (palk_ret){ X[0], X[1] };   // 2b7ab90 ret 
    L_2b7ab94: X[9] = (uint64_t)(uint32_t)(0x4ull);   // 2b7ab94 mov w9, #4
    goto L_2b7a854;   // 2b7ab98 b #0x2b7a854
    L_2b7ab9c: if (!Z) goto L_2b7a700;   // 2b7ab9c b.ne #0x2b7a700
    PK_CALL(0x27b4930);   // 2b7aba0 bl #0x27b4930
    goto L_2b7a700;   // 2b7aba4 b #0x2b7a700
    L_2b7aba8: memcpy(&VQ[0], (const void *)(uintptr_t)(X[21] + (uint64_t)(8)), 8); memset((uint8_t *)&VQ[0] + 8, 0, 8);   // 2b7aba8 ldr d0, [x21, #8]
    X[8] = (uint64_t)(0x54000000ull);   // 2b7abac mov x8, #0x54000000
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 32)) | ((uint64_t)0xde43 << 32));   // 2b7abb0 movk x8, #0xde43, lsl #32
    X[8] = (uint64_t)((X[8] & ~(0xffffull << 48)) | ((uint64_t)0x4193 << 48));   // 2b7abb4 movk x8, #0x4193, lsl #48
    memset(&VQ[1], 0, 16); memcpy(&VQ[1], &X[8], 8);   // 2b7abb8 fmov d1, x8
    { double pk_t = (double)(int64_t)VI64(0); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 8); }   // 2b7abbc scvtf d0, d0
    { double pk_t = VD(0) / VD(1); memset(&VQ[0], 0, 16); memcpy(&VQ[0], &pk_t, 8); }   // 2b7abc0 fdiv d0, d0, d1
    VD(1) = 1.0; pk_vclear(&VQ[1], 8);   // 2b7abc4 fmov d1, #1.00000000
    pk_fcmp(&N, &Z, &C, &V, (double)VD(0), (double)VD(1));   // 2b7abc8 fcmp d0, d1
    if ((Z || N != V)) goto L_2b7a8ac;   // 2b7abcc b.le #0x2b7a8ac
    X[20] = (uint64_t)(uint32_t)(0x4ull);   // 2b7abd0 mov w20, #4
    goto L_2b7a8ac;   // 2b7abd4 b #0x2b7a8ac
    L_2b7abd8: *(uint8_t *)(uintptr_t)(X[8] + (uint64_t)(68)) = (uint8_t)(uint64_t)(uint32_t)X[1];   // 2b7abd8 strb w1, [x8, #0x44]
    PK_CALL(0x27b47f8);   // 2b7abdc bl #0x27b47f8
    goto L_2b7a700;   // 2b7abe0 b #0x2b7a700
    L_2b7abe4: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7abe4 adrp x0, #0x46e2000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(984)));   // 2b7abe8 ldr x0, [x0, #0x3d8]
    PK_CALL(0x343cf10);   // 2b7abec bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b79f98;   // 2b7abf0 cbz w0, #0x2b79f98
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7abf4 adrp x1, #0x46e2000
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(992)));   // 2b7abf8 ldr x1, [x1, #0x3e0]
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2b7b000));   // 2b7abfc adrp x0, #0x2b7b000
    X[0] = (uint64_t)(X[0] + 0x8bcull);   // 2b7ac00 add x0, x0, #0x8bc
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ac04 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ac08 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ac0c bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7ac10 adrp x0, #0x46e2000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(984)));   // 2b7ac14 ldr x0, [x0, #0x3d8]
    PK_CALL(0x343cf20);   // 2b7ac18 bl #0x343cf20
    goto L_2b79f98;   // 2b7ac1c b #0x2b79f98
    L_2b7ac20: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac20 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3136)));   // 2b7ac24 ldr x0, [x0, #0xc40]
    PK_CALL(0x343cf10);   // 2b7ac28 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b79fec;   // 2b7ac2c cbz w0, #0x2b79fec
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac30 adrp x0, #0x46d8000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac34 adrp x1, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3728)));   // 2b7ac38 ldr x0, [x0, #0xe90]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(3144)));   // 2b7ac3c ldr x1, [x1, #0xc48]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ac40 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ac44 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ac48 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac4c adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3136)));   // 2b7ac50 ldr x0, [x0, #0xc40]
    PK_CALL(0x343cf20);   // 2b7ac54 bl #0x343cf20
    goto L_2b79fec;   // 2b7ac58 b #0x2b79fec
    L_2b7ac5c: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac5c adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3160)));   // 2b7ac60 ldr x0, [x0, #0xc58]
    PK_CALL(0x343cf10);   // 2b7ac64 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a0bc;   // 2b7ac68 cbz w0, #0x2b7a0bc
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d9000));   // 2b7ac6c adrp x0, #0x46d9000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac70 adrp x1, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(872)));   // 2b7ac74 ldr x0, [x0, #0x368]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(3168)));   // 2b7ac78 ldr x1, [x1, #0xc60]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ac7c adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ac80 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ac84 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ac88 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3160)));   // 2b7ac8c ldr x0, [x0, #0xc58]
    PK_CALL(0x343cf20);   // 2b7ac90 bl #0x343cf20
    goto L_2b7a0bc;   // 2b7ac94 b #0x2b7a0bc
    L_2b7ac98: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7ac98 adrp x0, #0x46dc000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2824)));   // 2b7ac9c ldr x0, [x0, #0xb08]
    PK_CALL(0x343cf10);   // 2b7aca0 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a66c;   // 2b7aca4 cbz w0, #0x2b7a66c
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7aca8 adrp x0, #0x46dc000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7acac adrp x1, #0x46dc000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2968)));   // 2b7acb0 ldr x0, [x0, #0xb98]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(2832)));   // 2b7acb4 ldr x1, [x1, #0xb10]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7acb8 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7acbc add x2, x2, #0
    PK_CALL(0x190);   // 2b7acc0 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dc000));   // 2b7acc4 adrp x0, #0x46dc000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2824)));   // 2b7acc8 ldr x0, [x0, #0xb08]
    PK_CALL(0x343cf20);   // 2b7accc bl #0x343cf20
    goto L_2b7a66c;   // 2b7acd0 b #0x2b7a66c
    L_2b7acd4: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7acd4 adrp x0, #0x46dd000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(744)));   // 2b7acd8 ldr x0, [x0, #0x2e8]
    PK_CALL(0x343cf10);   // 2b7acdc bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a698;   // 2b7ace0 cbz w0, #0x2b7a698
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7ace4 adrp x0, #0x46dd000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7ace8 adrp x1, #0x46dd000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2504)));   // 2b7acec ldr x0, [x0, #0x9c8]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(752)));   // 2b7acf0 ldr x1, [x1, #0x2f0]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7acf4 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7acf8 add x2, x2, #0
    PK_CALL(0x190);   // 2b7acfc bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7ad00 adrp x0, #0x46dd000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(744)));   // 2b7ad04 ldr x0, [x0, #0x2e8]
    PK_CALL(0x343cf20);   // 2b7ad08 bl #0x343cf20
    goto L_2b7a698;   // 2b7ad0c b #0x2b7a698
    L_2b7ad10: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7ad10 adrp x0, #0x46e2000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(1024)));   // 2b7ad14 ldr x0, [x0, #0x400]
    PK_CALL(0x343cf10);   // 2b7ad18 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a6c4;   // 2b7ad1c cbz w0, #0x2b7a6c4
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7ad20 adrp x1, #0x46e2000
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(1032)));   // 2b7ad24 ldr x1, [x1, #0x408]
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2b7b000));   // 2b7ad28 adrp x0, #0x2b7b000
    X[0] = (uint64_t)(X[0] + 0x564ull);   // 2b7ad2c add x0, x0, #0x564
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ad30 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ad34 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ad38 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46e2000));   // 2b7ad3c adrp x0, #0x46e2000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(1024)));   // 2b7ad40 ldr x0, [x0, #0x400]
    PK_CALL(0x343cf20);   // 2b7ad44 bl #0x343cf20
    goto L_2b7a6c4;   // 2b7ad48 b #0x2b7a6c4
    L_2b7ad4c: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad4c adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(640)));   // 2b7ad50 ldr x0, [x0, #0x280]
    PK_CALL(0x343cf10);   // 2b7ad54 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a710;   // 2b7ad58 cbz w0, #0x2b7a710
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad5c adrp x0, #0x46d8000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad60 adrp x1, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2472)));   // 2b7ad64 ldr x0, [x0, #0x9a8]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(648)));   // 2b7ad68 ldr x1, [x1, #0x288]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ad6c adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ad70 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ad74 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad78 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(640)));   // 2b7ad7c ldr x0, [x0, #0x280]
    PK_CALL(0x343cf20);   // 2b7ad80 bl #0x343cf20
    goto L_2b7a710;   // 2b7ad84 b #0x2b7a710
    L_2b7ad88: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad88 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2672)));   // 2b7ad8c ldr x0, [x0, #0xa70]
    PK_CALL(0x343cf10);   // 2b7ad90 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a758;   // 2b7ad94 cbz w0, #0x2b7a758
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7ad98 adrp x0, #0x46dd000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7ad9c adrp x1, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(3184)));   // 2b7ada0 ldr x0, [x0, #0xc70]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(2680)));   // 2b7ada4 ldr x1, [x1, #0xa78]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ada8 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7adac add x2, x2, #0
    PK_CALL(0x190);   // 2b7adb0 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7adb4 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2672)));   // 2b7adb8 ldr x0, [x0, #0xa70]
    PK_CALL(0x343cf20);   // 2b7adbc bl #0x343cf20
    goto L_2b7a758;   // 2b7adc0 b #0x2b7a758
    L_2b7adc4: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7adc4 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2136)));   // 2b7adc8 ldr x0, [x0, #0x858]
    PK_CALL(0x343cf10);   // 2b7adcc bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a8bc;   // 2b7add0 cbz w0, #0x2b7a8bc
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46dd000));   // 2b7add4 adrp x0, #0x46dd000
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7add8 adrp x1, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(1536)));   // 2b7addc ldr x0, [x0, #0x600]
    X[1] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[1] + (uint64_t)(2144)));   // 2b7ade0 ldr x1, [x1, #0x860]
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ade4 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ade8 add x2, x2, #0
    PK_CALL(0x190);   // 2b7adec bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d8000));   // 2b7adf0 adrp x0, #0x46d8000
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[0] + (uint64_t)(2136)));   // 2b7adf4 ldr x0, [x0, #0x858]
    PK_CALL(0x343cf20);   // 2b7adf8 bl #0x343cf20
    goto L_2b7a8bc;   // 2b7adfc b #0x2b7a8bc
    L_2b7ae00: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7ae00 adrp x0, #0x4763000
    X[0] = (uint64_t)(X[0] + 0x8a8ull);   // 2b7ae04 add x0, x0, #0x8a8
    PK_CALL(0x343cf10);   // 2b7ae08 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7a9d8;   // 2b7ae0c cbz w0, #0x2b7a9d8
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x2b7b000));   // 2b7ae10 adrp x0, #0x2b7b000
    X[0] = (uint64_t)(X[0] + 0x5ecull);   // 2b7ae14 add x0, x0, #0x5ec
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7ae18 adrp x1, #0x4763000
    X[1] = (uint64_t)(X[1] + 0x898ull);   // 2b7ae1c add x1, x1, #0x898
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4383000));   // 2b7ae20 adrp x2, #0x4383000
    X[2] = (uint64_t)(X[2] + 0x0ull);   // 2b7ae24 add x2, x2, #0
    PK_CALL(0x190);   // 2b7ae28 bl #0x190
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4763000));   // 2b7ae2c adrp x0, #0x4763000
    X[0] = (uint64_t)(X[0] + 0x8a8ull);   // 2b7ae30 add x0, x0, #0x8a8
    PK_CALL(0x343cf20);   // 2b7ae34 bl #0x343cf20
    goto L_2b7a9d8;   // 2b7ae38 b #0x2b7a9d8
    L_2b7ae3c: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4759000));   // 2b7ae3c adrp x0, #0x4759000
    X[0] = (uint64_t)(X[0] + 0x438ull);   // 2b7ae40 add x0, x0, #0x438
    PK_CALL(0x343cf10);   // 2b7ae44 bl #0x343cf10
    if ((uint32_t)(uint64_t)(uint32_t)X[0] == 0) goto L_2b7ab50;   // 2b7ae48 cbz w0, #0x2b7ab50
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4759000));   // 2b7ae4c adrp x8, #0x4759000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(1048)));   // 2b7ae50 ldr x8, [x8, #0x418]
    X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x4759000));   // 2b7ae54 adrp x0, #0x4759000
    X[0] = (uint64_t)(X[0] + 0x438ull);   // 2b7ae58 add x0, x0, #0x438
    *(uint64_t *)(uintptr_t)(X[21] + (uint64_t)(1072)) = (uint64_t)X[8];   // 2b7ae5c str x8, [x21, #0x430]
    PK_CALL(0x343cf20);   // 2b7ae60 bl #0x343cf20
    goto L_2b7ab50;   // 2b7ae64 b #0x2b7ab50
    L_2b7ae68: MON_A = (X[23] + (uint64_t)(0)); MON_S = 128; MON_V = pk_ld128((void *)(uintptr_t)MON_A); X[11] = (uint64_t)((uint64_t)MON_V); X[10] = (uint64_t)((uint64_t)(MON_V >> 64));   // 2b7ae68 ldaxp x11, x10, [x23]
    X[12] = (uint64_t)(X[10] ^ X[9]);   // 2b7ae6c eor x12, x10, x9
    X[13] = (uint64_t)(X[11] ^ X[8]);   // 2b7ae70 eor x13, x11, x8
    X[12] = (uint64_t)(X[13] | X[12]);   // 2b7ae74 orr x12, x13, x12
    if (X[12] != 0) goto L_2b7ae8c;   // 2b7ae78 cbnz x12, #0x2b7ae8c
    { uint64_t pk_st = (MON_S == 128 && MON_A == (X[23] + (uint64_t)(0))) ? !pk_cas128((void *)(uintptr_t)MON_A, MON_V, ((unsigned __int128)X[9] << 64) | 0ull) : 1; MON_S = 0; X[12] = (uint64_t)(uint32_t)(pk_st); }   // 2b7ae7c stlxp w12, xzr, x9, [x23]
    if ((uint32_t)(uint64_t)(uint32_t)X[12] != 0) goto L_2b7ae68;   // 2b7ae80 cbnz w12, #0x2b7ae68
    X[12] = (uint64_t)(uint32_t)(0x1ull);   // 2b7ae84 mov w12, #1
    goto L_2b7ae94;   // 2b7ae88 b #0x2b7ae94
    L_2b7ae8c: X[12] = (uint64_t)(uint32_t)(0ull);   // 2b7ae8c mov w12, wzr
    MON_S = 0;   // 2b7ae90 clrex 
    L_2b7ae94: X[8] = (uint64_t)(X[11]);   // 2b7ae94 mov x8, x11
    X[9] = (uint64_t)(X[10]);   // 2b7ae98 mov x9, x10
    if ((uint32_t)(uint64_t)(uint32_t)X[12] != 0) goto L_2b7a0a4;   // 2b7ae9c cbnz w12, #0x2b7a0a4
    goto L_2b7ae68;   // 2b7aea0 b #0x2b7ae68
    L_2b7aea4: X[0] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b8a000));   // 2b7aea4 adrp x0, #0x3b8a000
    X[0] = (uint64_t)(X[0] + 0x947ull);   // 2b7aea8 add x0, x0, #0x947
    X[1] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b02000));   // 2b7aeac adrp x1, #0x3b02000
    X[1] = (uint64_t)(X[1] + 0xe3aull);   // 2b7aeb0 add x1, x1, #0xe3a
    X[2] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3ad5000));   // 2b7aeb4 adrp x2, #0x3ad5000
    X[2] = (uint64_t)(X[2] + 0x6c9ull);   // 2b7aeb8 add x2, x2, #0x6c9
    X[4] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x3b3a000));   // 2b7aebc adrp x4, #0x3b3a000
    X[4] = (uint64_t)(X[4] + 0xddaull);   // 2b7aec0 add x4, x4, #0xdda
    X[3] = (uint64_t)(uint32_t)(0x60ull);   // 2b7aec4 mov w3, #0x60
    PK_CALL(0x343e5c0);   // 2b7aec8 bl #0x343e5c0
    L_2b7aecc: X[0] = (uint64_t)(X[20]);   // 2b7aecc mov x0, x20
    PK_CALL(0x343ce90);   // 2b7aed0 bl #0x343ce90
    L_2b7aed4: PK_CALL(0x343c640);   // 2b7aed4 bl #0x343c640
    X[8] = (uint64_t)((uint64_t)(uintptr_t)(g_gr_main + 0x46d4000));   // 2b7aed8 adrp x8, #0x46d4000
    X[8] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(568)));   // 2b7aedc ldr x8, [x8, #0x238]
    X[0] = (uint64_t)(*(uint64_t *)(uintptr_t)(X[8] + (uint64_t)(0)));   // 2b7aee0 ldr x0, [x8]
    return (palk_ret){ X[0], X[1] };   // 2b7aee4 ret 
    __builtin_unreachable();
}

// ======================================================================= the blend-state and texture-view caches ===============================================
// Written out by hand from the instructions (their libc++ vector growth too). The game's helpers as the game inlines them:
#define U8(p, o) (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define VT(o, i) ((*(void *const *const *)(o))[(i)])
typedef void (*pkv_t)(void *); typedef void (*pkvi_t)(void *, int32_t);
typedef struct { uint64_t a, b; } palk_pair;
static uint8_t *palk_alloc_stack(void) {   // the thread's allocator stack (TLS slot main+0x4765a30, made once behind guard +0x4765a38)
    uint8_t *g = (uint8_t *)(g_gr_main + 0x4765a38), *slot = (uint8_t *)(g_gr_main + 0x4765a30);
    if (!(__atomic_load_n(g, __ATOMIC_ACQUIRE) & 1) && GR_FN(0x343cf10, int32_t (*)(void *))(g)) {
        GR_FN(0xf538c0, void (*)(void *, const void *))(slot, (const void *)(g_gr_main + 0x27bf190));
        GR_FN(0x190, void (*)(void *, void *, void *))(*(void **)(void *)(g_gr_main + 0x46d3900), slot, (void *)(g_gr_main + 0x4383000));
        GR_FN(0x343cf20, void (*)(void *))(g);
    }
    return GR_FN(0x343da20, uint8_t *(*)(uint32_t))(U32(slot, 0));
}
__attribute__((noreturn)) static void palk_abort(void) { GR_FN(0x343c640, void (*)(void))(); __builtin_unreachable(); }
static void palk_push_on(uint8_t *st, void *a) { uint64_t n = U64(st, 0x80); if (n >= 16) palk_abort(); ((void **)st)[n] = a; U64(st, 0x80) = U64(st, 0x80) + 1; }
static void palk_pop(uint8_t *st) { U64(st, 0x80) = U64(st, 0x80) - 1; }
static void palk_free(void *alloc, void *p, uint64_t size, uint64_t align) {
    if ((((uint32_t (*)(void *))VT(alloc, 0xf8 / 8))(alloc) & 1) && *(const int32_t *)(GR_FN(0xb4e600, uint8_t *(*)(void))() + 0x12c8) >= 1) {
        GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align); return; }
    ((void (*)(void *, void *, uint64_t, uint64_t))VT(alloc, 3))(alloc, p, size, align);
}
typedef unsigned __int128 palk_u128;
static void *palk_self(void) { return GR_FN(0x343c290, void *(*)(void))(); }
static palk_u128 palk_ld128(void *p) { palk_u128 e = 0; __atomic_compare_exchange_n((palk_u128 *)p, &e, e, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); return e; }
static void palk_rlock(uint8_t *b) {   // {owner; readers} at b, waiters on b + 0x10
    void *self = palk_self(); palk_u128 *p = (palk_u128 *)(void *)b; palk_u128 v = palk_ld128(p);
    for (;;) {
        uint64_t own = (uint64_t)v, n = (uint64_t)(v >> 64);
        if (own && own != (uint64_t)(uintptr_t)self) { GR_FN(0x343e5d0, pkv_t)(b + 0x10); v = palk_ld128(p); continue; }
        if (__atomic_compare_exchange_n(p, &v, (palk_u128)own | ((palk_u128)(n + 1) << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
}
static void palk_runlock(uint8_t *b) {
    palk_u128 *p = (palk_u128 *)(void *)b; palk_u128 v = palk_ld128(p);
    for (;;) if (__atomic_compare_exchange_n(p, &v, (palk_u128)(uint64_t)v | ((palk_u128)((uint64_t)(v >> 64) - 1) << 64), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    GR_FN(0x343e5e0, pkv_t)(b + 0x10);
}
static void palk_xlock(uint8_t *b) {
    palk_u128 *p = (palk_u128 *)(void *)b; void *self = palk_self();
    for (;;) { palk_u128 z = 0; if (__atomic_compare_exchange_n(p, &z, (palk_u128)(uint64_t)(uintptr_t)self, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return; GR_FN(0x343e5d0, pkv_t)(b + 0x10); }
}
static void palk_xunlock(uint8_t *b) {
    palk_u128 *p = (palk_u128 *)(void *)b; palk_u128 v = palk_ld128(p);
    for (;;) if (__atomic_compare_exchange_n(p, &v, (palk_u128)((uint64_t)(v >> 64)) << 64, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) break;
    GR_FN(0x343e5e0, pkv_t)(b + 0x10);
}
// the cache's vector of 32-byte owners {object, allocator, size, alignment} at T+0 (begin, end, capacity; +0x18 its allocator, +0x20 its max size): push_back of U
//   (moved), growing as libc++ does (capacity max(2 x old, needed), the max size's cap; length error main+0x343ce90; a failed allocation the allocator's +0xe8
//   virtual), every move under the vector's allocator on the allocator stack when there is a stack, the old elements destroyed (del(element + 8, object)) back to
//   front and the old storage freed
static void palk_vec_move(uint8_t *dst, uint64_t *src) { U64(dst, 0) = src[0]; src[0] = 0; U64(dst, 8) = src[1]; U64(dst, 0x10) = src[2]; U64(dst, 0x18) = src[3]; }
static void palk_vec_push(uint8_t *T, uint64_t *U, uint64_t del) {
    uint8_t *end = PTR(T, 8);
    if (end < PTR(T, 0x10)) {
        void *va = PTR(T, 0x18); uint8_t *st = palk_alloc_stack();
        if (st) palk_push_on(st, va);
        palk_vec_move(end, U);
        if (st) palk_pop(st);
        PTR(T, 8) = end + 0x20;
        return;
    }
    uint8_t *ob = PTR(T, 0); uint64_t size = (uint64_t)((int64_t)(end - ob) >> 5), need = size + 1;
    uint64_t maxs = U64(T, 0x20) < 0x7fffffffffffffffull ? U64(T, 0x20) : 0x7fffffffffffffffull;
    if (maxs < need) { GR_FN(0x343ce90, pkv_t)(T); __builtin_unreachable(); }
    uint64_t capn = (uint64_t)((int64_t)(PTR(T, 0x10) - ob) >> 5), dbl = (uint64_t)((int64_t)(PTR(T, 0x10) - ob) >> 4);
    uint64_t grow = dbl < need ? need : dbl, ncap = capn < (maxs >> 1) ? grow : maxs;
    uint8_t *nb = NULL;
    if (ncap) {
        void *va = PTR(T, 0x18);
        nb = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(va, 2))(va, ncap << 5, 8);
        if (!nb) ((void (*)(void *))VT(PTR(T, 0x18), 0xe8 / 8))(PTR(T, 0x18));
    }
    uint8_t *slot = nb + (size << 5);
    { void *va = PTR(T, 0x18); uint8_t *st = palk_alloc_stack(); if (st) palk_push_on(st, va); palk_vec_move(slot, U); if (st) palk_pop(st); }
    uint8_t *b0 = PTR(T, 0), *e0 = PTR(T, 8), *d = slot;
    if (e0 != b0) {
        for (uint8_t *s = e0; ; ) {
            void *va = PTR(T, 0x18); uint8_t *st = palk_alloc_stack();
            if (st) palk_push_on(st, va);
            s -= 0x20; d -= 0x20; palk_vec_move(d, (uint64_t *)(void *)s);
            if (st) palk_pop(st);
            if (s == b0) break;
        }
        b0 = PTR(T, 0); e0 = PTR(T, 8);
    } else { b0 = e0; }
    PTR(T, 0) = d; PTR(T, 8) = slot + 0x20;
    uint8_t *ocap = PTR(T, 0x10); PTR(T, 0x10) = nb + (ncap << 5);
    for (uint8_t *p = e0; p != b0; ) { p -= 0x20; void *o = PTR(p, 0); PTR(p, 0) = NULL; if (o) GR_FN(del, void (*)(void *, void *))(p + 8, o); }
    if (b0) palk_free(PTR(T, 0x18), b0, (uint64_t)(ocap - b0), 8);
}
// the owner U's leftover released (del(&U.b, object))
static void palk_owner_done(uint64_t *U, uint64_t del) { void *o = (void *)(uintptr_t)U[0]; U[0] = 0; if (o) GR_FN(del, void (*)(void *, void *))(&U[1], o); }

// main+0x14b28b8: a blend state for d {+0 target, +4 / +0xc / +0x10 / +0x18 src colour / dst colour / src alpha / dst alpha, +8 / +0x14 colour / alpha equation} from
//   the cache T (entries' +0 the NVNblendState): an equal one under the shared lock (target, func, equation) gives {1, its index}; else a new one (0x10 bytes from
//   *ctx on the allocator stack, defaults, +9 = 1) set and pushed under the exclusive lock: {1, its index}; deleter main+0x14b4178
palk_pair palk_blend_cache(uint8_t *T, void *const *ctx, const uint8_t *d) {
    palk_rlock(T + 0x40);
    uint32_t idx = 0; int found = 0;
    for (uint8_t *e = PTR(T, 0), *end = PTR(T, 8); e != end; e += 0x20, idx++) {
        void *s = PTR(e, 0);
        if (NVNCALL(0x475d2d0, nvnBlendStateGetBlendTarget, int32_t (*)(const void *))(s) != I32(d, 0)) continue;
        int32_t sc = 0, dc = 0, sa = 0, da = 0;
        NVNCALL(0x475d2d8, nvnBlendStateGetBlendFunc, void (*)(const void *, int32_t *, int32_t *, int32_t *, int32_t *))(s, &sc, &dc, &sa, &da);
        if (I32(d, 4) != sc || I32(d, 0xc) != dc || I32(d, 0x10) != sa || I32(d, 0x18) != da) continue;
        int32_t ce = 0, ae = 0;
        NVNCALL(0x475d2e0, nvnBlendStateGetBlendEquation, void (*)(const void *, int32_t *, int32_t *))(s, &ce, &ae);
        if (I32(d, 8) != ce || I32(d, 0x14) != ae) continue;
        found = 1; break;
    }
    palk_runlock(T + 0x40);
    if (found) return (palk_pair){ 1, idx };
    void *a = ctx[0]; uint64_t U[4] = { 0, 0, 0, 0 };
    uint8_t *s = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(a, 2))(a, 0x10, 8);
    if (s) {
        uint8_t *st = palk_alloc_stack(); palk_push_on(st, a);
        NVNCALL(0x475d290, nvnBlendStateSetDefaults, pkv_t)(s);
        U8(s, 9) = 1; U[0] = (uint64_t)(uintptr_t)s; U[1] = (uint64_t)(uintptr_t)a; U[2] = 0x10; U[3] = 8;
        palk_pop(st);
    }
    NVNCALL(0x475d298, nvnBlendStateSetBlendTarget, pkvi_t)(s, I32(d, 0));
    NVNCALL(0x475d2a0, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(s, I32(d, 4), I32(d, 0xc), I32(d, 0x10), I32(d, 0x18));
    NVNCALL(0x475d2a8, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(s, I32(d, 8), I32(d, 0x14));
    palk_xlock(T + 0x40);
    palk_vec_push(T, U, 0x14b4178);
    uint64_t n = (uint64_t)((int64_t)(PTR(T, 8) - PTR(T, 0)) >> 5) - 1;
    palk_xunlock(T + 0x40);
    palk_owner_done(U, 0x14b4178);
    return (palk_pair){ 1, n };
}
// the NVN texture target of Game Freak's dimension (+0x28) and array flag (+0x2c) (the game's jump tables main+0x3c68600 / +0x3c68612)
static int32_t palk_view_target(int32_t dim, int32_t arr) {
    if (dim == 2) return arr != 0 ? 5 : 1;
    switch ((uint32_t)dim) { case 0: return 0; case 1: return 3; case 3: return arr == 0 ? 4 : 6; case 4: return 2; case 5: return 8; case 6: return 9; case 7: return 7;
        case 8: return 10; default: return 1; }
}
// main+0x1664ce4: a texture view for d {+0 / +4 base level / levels, +8 / +0xc min layer / layers, +0x10 format, +0x14..+0x20 swizzle, +0x24 depth-stencil mode,
//   +0x28 dimension, +0x2c array flag} from the cache T (entries' +0 the NVNtextureView): an equal one under the shared lock (levels, layers, format, mode, target,
//   swizzle r / g / b, and the alpha against d+0x1c as the game compares it) gives {1, its index}; else a new one (0x18 bytes, defaults, +0x11 = 1) set and pushed:
//   {1, its index}; deleter main+0x2650e40
palk_pair palk_view_cache(uint8_t *T, void *const *ctx, const uint8_t *d) {
    palk_rlock(T + 0x40);
    uint32_t idx = 0; int found = 0;
    for (uint8_t *e = PTR(T, 0), *end = PTR(T, 8); e != end; e += 0x20, idx++) {
        void *v = PTR(e, 0); int32_t a = 0, b = 0, c = 0, x = 0;
        typedef uint32_t (*g2_t)(const void *, int32_t *, int32_t *); typedef uint32_t (*g1_t)(const void *, int32_t *);
        NVNCALL(0x475d020, nvnTextureViewGetLevels, g2_t)(v, &a, &b);
        if (I32(d, 0) != a || I32(d, 4) != b) continue;
        NVNCALL(0x475d028, nvnTextureViewGetLayers, g2_t)(v, &a, &b);
        if (I32(d, 8) != a || I32(d, 0xc) != b) continue;
        NVNCALL(0x475d030, nvnTextureViewGetFormat, g1_t)(v, &a);
        if (I32(d, 0x10) != a) continue;
        NVNCALL(0x475d040, nvnTextureViewGetDepthStencilMode, g1_t)(v, &a);
        if (I32(d, 0x24) != a) continue;
        NVNCALL(0x475d048, nvnTextureViewGetTarget, g1_t)(v, &a);
        if (palk_view_target(I32(d, 0x28), I32(d, 0x2c)) != a) continue;
        NVNCALL(0x475d038, nvnTextureViewGetSwizzle, uint32_t (*)(const void *, int32_t *, int32_t *, int32_t *, int32_t *))(v, &a, &b, &c, &x);
        if (I32(d, 0x14) != a || I32(d, 0x18) != b || I32(d, 0x1c) != c || I32(d, 0x1c) != x) continue;
        found = 1; break;
    }
    palk_runlock(T + 0x40);
    if (found) return (palk_pair){ 1, idx };
    void *al = ctx[0]; uint64_t U[4] = { 0, 0, 0, 0 };
    uint8_t *v = ((uint8_t *(*)(void *, uint64_t, uint64_t))VT(al, 2))(al, 0x18, 8);
    if (v) {
        uint8_t *st = palk_alloc_stack(); palk_push_on(st, al);
        NVNCALL(0x475cfe8, nvnTextureViewSetDefaults, pkv_t)(v);
        U8(v, 0x11) = 1; U[0] = (uint64_t)(uintptr_t)v; U[1] = (uint64_t)(uintptr_t)al; U[2] = 0x18; U[3] = 8;
        palk_pop(st);
    }
    typedef void (*s2_t)(void *, int32_t, int32_t);
    NVNCALL(0x475cff0, nvnTextureViewSetLevels, s2_t)(v, I32(d, 0), I32(d, 4));
    NVNCALL(0x475cff8, nvnTextureViewSetLayers, s2_t)(v, I32(d, 8), I32(d, 0xc));
    NVNCALL(0x475d000, nvnTextureViewSetFormat, pkvi_t)(v, I32(d, 0x10));
    NVNCALL(0x475d010, nvnTextureViewSetDepthStencilMode, pkvi_t)(v, I32(d, 0x24));
    NVNCALL(0x475d018, nvnTextureViewSetTarget, pkvi_t)(v, palk_view_target(I32(d, 0x28), I32(d, 0x2c)));
    NVNCALL(0x475d008, nvnTextureViewSetSwizzle, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(v, I32(d, 0x14), I32(d, 0x18), I32(d, 0x1c), I32(d, 0x20));
    palk_xlock(T + 0x40);
    palk_vec_push(T, U, 0x2650e40);
    uint64_t n = (uint64_t)((int64_t)(PTR(T, 8) - PTR(T, 0)) >> 5) - 1;
    palk_xunlock(T + 0x40);
    palk_owner_done(U, 0x2650e40);
    return (palk_pair){ 1, n };
}
#endif
