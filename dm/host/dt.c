#if defined(__ANDROID__) && defined(__aarch64__)
#include "dt.h"
#include <sys/mman.h>
static int64_t sx(uint64_t v, int b) { return (int64_t)(v << (64 - b)) >> (64 - b); }
static int near26(int64_t d) { return d >= -(1ll << 27) && d < (1ll << 27); }
static uint32_t b_to(uint64_t at, uint64_t to) { return 0x14000000u | (uint32_t)((int64_t)(to - at) >> 2 & 0x3ffffff); }
static void adrp_add(uint32_t *o, unsigned rd, uint64_t at, uint64_t v, int add) {
    int64_t d = (int64_t)(v >> 12) - (int64_t)(at >> 12);
    o[0] = 0x90000000u | rd | (uint32_t)(d & 3) << 29 | (uint32_t)(d >> 2 & 0x7ffff) << 5;
    if (add) o[1] = 0x91000000u | rd | rd << 5 | (uint32_t)(v & 0xfff) << 10;
}
static void flush(void *p, size_t n) {
    uint64_t ctr; __asm__("mrs %0, ctr_el0" : "=r"(ctr)); uint64_t d = 4u << (ctr >> 16 & 15), i = 4u << (ctr & 15), a = (uint64_t)p, e = a + n;
    for (uint64_t q = a & ~(d - 1); q < e; q += d) __asm__ volatile("dc cvau, %0" :: "r"(q));
    __asm__ volatile("dsb ish");
    for (uint64_t q = a & ~(i - 1); q < e; q += i) __asm__ volatile("ic ivau, %0" :: "r"(q));
    __asm__ volatile("dsb ish\nisb");
}
int dt_move(uint32_t w, uint64_t from, uint32_t *o, int inside) {
    uint64_t at = (uint64_t)o, next = from + 4; int n = 0;
#define TO(to) do { if (!near26((int64_t)((to) - (at + 4 * (uint64_t)n)))) return 0; o[n] = b_to(at + 4 * (uint64_t)n, (to)); n++; } while (0)
    if ((w & 0x1f000000u) == 0x10000000u) {                                   // ADR, ADRP
        int64_t im = sx((w >> 5 & 0x7ffff) << 2 | (w >> 29 & 3), 21); unsigned rd = w & 31;
        if (rd != 31) { if (w >> 31) { adrp_add(o, rd, at, (from & ~0xfffull) + (uint64_t)(im << 12), 0); n = 1; } else { adrp_add(o, rd, at, from + (uint64_t)im, 1); n = 2; } }
        TO(next); return n; }
    if ((w & 0x7c000000u) == 0x14000000u) {                                   // B, BL (which returns straight to the game: its return address stays the game's own)
        uint64_t t = from + (uint64_t)(sx(w & 0x3ffffff, 26) * 4);
        if (w >> 31) { adrp_add(o, 30, at, next, 1); n = 2; }
        TO(t); return n; }
    int cond = (w & 0xff000000u) == 0x54000000u, cb = (w & 0x7e000000u) == 0x34000000u, tb = (w & 0x7e000000u) == 0x36000000u;
    if (cond || cb || tb) {                                                   // B.cond, BC.cond, CBZ, CBNZ, TBZ, TBNZ: over the way on, to a branch with the full reach
        uint64_t t = from + (uint64_t)((tb ? sx(w >> 5 & 0x3fff, 14) : sx(w >> 5 & 0x7ffff, 19)) * 4);
        o[n++] = (w & ~((tb ? 0x3fffu : 0x7ffffu) << 5)) | 2u << 5;
        TO(next); TO(t); return n; }
    if ((w & 0x3b000000u) == 0x18000000u) {                                   // LDR, LDRSW, PRFM from beside the code
        uint64_t v = from + (uint64_t)(sx(w >> 5 & 0x7ffff, 19) * 4); unsigned rt = w & 31, op = w >> 30, fp = w >> 26 & 1, s = fp || rt == 31 ? 16 : rt;
        if (fp && op == 3) return 0;
        if (fp && inside) return 0;                                           // (x16 is free only where a function starts)
        if (fp || (op != 3 && rt != 31)) { adrp_add(o, s, at, v, 1); n = 2;
            static const uint32_t G[3] = { 0xb9400000u, 0xf9400000u, 0xb9800000u }, V[3] = { 0xbd400000u, 0xfd400000u, 0x3dc00000u };
            o[n++] = (fp ? V[op] : G[op]) | rt | s << 5; }
        TO(next); return n; }
    o[n++] = w; TO(next); return n;
}
int dt_open(dt_area *a, uint8_t *code, uint64_t len) {
    enum { CAP = 256 << 10 }; const uint64_t reach = (128ull << 20) - CAP, base = (uint64_t)code; a->p = 0; a->cap = a->used = 0;
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
    for (int side = 0; side < 2; side++) for (uint64_t k = 0; ; k++) {          // below the code, then above it: every word of the code within a branch
        uint64_t at = side ? ((base + len + 0x3fff) & ~0x3fffull) + k * (1u << 20) : base - CAP - k * (1u << 20);
        if (side ? at + CAP - base > reach : base + len - at > reach) break;
        void *p = mmap((void *)at, CAP, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)at) { a->p = p; a->cap = CAP; return 1; }
        if (p != MAP_FAILED) munmap(p, CAP); }
    return 0;
}
int dt_seal(dt_area *a) { return a->p && !mprotect(a->p, a->cap, PROT_READ | PROT_EXEC); }
static uint32_t *room(dt_area *a, uint32_t words) {
    uint32_t at = (a->used + 15) & ~15u; if (at + words * 4 > a->cap) return 0;
    a->used = at + words * 4; return (uint32_t *)(a->p + at);
}
static int put(void *at, const uint32_t *island) {
    if (!near26((int64_t)((uint64_t)island - (uint64_t)at))) return DT_FAR;
    *(uint32_t *)at = b_to((uint64_t)at, (uint64_t)island); flush(at, 4); return DT_OK;
}
static void quad(uint32_t *o, uint64_t v) { o[0] = (uint32_t)v; o[1] = (uint32_t)(v >> 32); }
int dt_replace(dt_area *a, void *fn, const void *ours, void **orig) {
    uint32_t keep = a->used, *i = room(a, 4 + 4); if (!i) return DT_FULL;
    if (!near26((int64_t)((uint64_t)i - (uint64_t)fn)) || !dt_move(*(uint32_t *)fn, (uint64_t)fn, i + 4, 0)) { int far = !near26((int64_t)((uint64_t)i - (uint64_t)fn)); a->used = keep; return far ? DT_FAR : DT_WORD; }
    i[0] = 0x58000050u; i[1] = 0xd61f0200u; quad(i + 2, (uint64_t)ours);       // LDR X16, #8 / BR X16 / ours
    flush(i, 32); if (orig) *orig = i + 4;
    return put(fn, i);
}
extern void dt_ctx_common(void); extern void dt_checked_entry(void);
int dt_probe(dt_area *a, void *at, dt_cb cb, void *user) {
    uint32_t *w = at;
    for (int k = 1; k <= 16; k++) { uint32_t p = w[-k]; if ((p & 0x3f000000u) != 0x08000000u || p >> 23 & 1) continue;   // (LDXR .. STXR: a store of ours between them would make it fail for ever)
        if (p >> 22 & 1) return DT_EXCLUSIVE; break; }
    uint32_t keep = a->used, *i = room(a, 24); if (!i) return DT_FULL;
    uint32_t k = 0; uint64_t d = (uint64_t)(i + 16);
    i[k++] = 0xa9be47f0u;                        // STP X16, X17, [SP, #-32]!
    i[k++] = 0xf9000bfeu;                        // STR X30, [SP, #16]
    i[k] = 0x10000010u | (uint32_t)((d - (uint64_t)(i + k)) >> 2) << 5; k++;   // ADR X16, the four values below
    i[k++] = 0xf9400211u;                        // LDR X17, [X16]
    i[k++] = 0xd63f0220u;                        // BLR X17
    i[k++] = 0xf9400bfeu;                        // LDR X30, [SP, #16]
    i[k++] = 0xa8c247f0u;                        // LDP X16, X17, [SP], #32
    int n = near26((int64_t)((uint64_t)i - (uint64_t)at)) ? dt_move(*w, (uint64_t)at, i + k, 1) : -1; if (n <= 0) { a->used = keep; return n ? DT_FAR : DT_WORD; }
    quad(i + 16, (uint64_t)dt_ctx_common); quad(i + 18, (uint64_t)cb); quad(i + 20, (uint64_t)user); quad(i + 22, (uint64_t)at);
    flush(i, 96); return put(at, i);
}
int dt_check(dt_area *a, void *fn, dt_rec *r) {
    uint32_t keep = a->used, *i = room(a, 8 + 4); if (!i) return DT_FULL;
    if (!near26((int64_t)((uint64_t)i - (uint64_t)fn))) { a->used = keep; return DT_FAR; }
    if (!dt_move(*(uint32_t *)fn, (uint64_t)fn, i + 8, 0)) { a->used = keep; return DT_WORD; }
    i[0] = 0x58000090u; i[1] = 0x580000b1u; i[2] = 0xd61f0220u; i[3] = 0xd503201fu;   // LDR X16, #16 / LDR X17, #20 / BR X17
    quad(i + 4, (uint64_t)r); quad(i + 6, (uint64_t)dt_checked_entry); flush(i, 48); r->orig = i + 8;
    return put(fn, i);
}
// ---------- a call compared. The copies and the way back from a crash live in a slot of ours, not on the game's stack, which can be small
typedef struct { uint64_t sp, owner; uint32_t taken, on; } guard;
enum { SLOTS = 4, COPY = 32768 };
static struct { guard g; uint8_t was[COPY], mine[COPY]; } S[SLOTS];
int dt_call(void *fn, dt_ctx *c, guard *g, uint64_t stack);                   // 0, or 1: it crashed
extern char dt_trip[];
__attribute__((weak)) void dt_bad(const dt_rec *r) { (void)r; }
int dt_fault(uint64_t *pc, uint64_t *sp, uint64_t *x0) {
    uint64_t me = (uint64_t)__builtin_thread_pointer(); guard *in = 0;
    for (int i = 0; i < SLOTS; i++) if (S[i].g.on && S[i].g.owner == me && (!in || S[i].g.sp < in->sp)) in = &S[i].g;   // (the innermost: the lowest on the stack)
    if (!in) return 0;
    in->on = 0; *pc = (uint64_t)dt_trip; *x0 = in->sp; *sp = in->sp; return 1;
}
static void cp(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) { d[i] = s[i]; __asm__("" ::: "memory"); } }
static int64_t differ(const uint8_t *a, const uint8_t *b, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return i; return -1; }
__attribute__((used)) void dt_run_check(dt_rec *r, dt_ctx *c) {
    dt_span sp[8]; int n = r->spans ? r->spans(c, sp, 8) : 0, k = -1; uint32_t all = 0;
    for (int i = 0; i < n; i++) all += sp[i].n;
    if (n >= 0 && all <= COPY) for (int i = 0; i < SLOTS && k < 0; i++) if (!__atomic_exchange_n(&S[i].g.taken, 1, __ATOMIC_ACQUIRE)) k = i;
    if (k < 0) { dt_call(r->orig, c, 0, r->stack); return; }                   // (nothing free to test with: the game's)
    uint32_t o = 0; for (int i = 0; i < n; i++) { cp(S[k].was + o, sp[i].p, sp[i].n); o += sp[i].n; }
    dt_ctx m; cp((uint8_t *)&m, (uint8_t *)c, sizeof m);
    guard *g = &S[k].g; g->owner = (uint64_t)__builtin_thread_pointer();
    int bad = dt_call(r->ours, &m, g, r->stack) ? DT_CRASH : DT_GOOD; uint32_t where = 0;
    o = 0; for (int i = 0; i < n; i++) { cp(S[k].mine + o, sp[i].p, sp[i].n); cp(sp[i].p, S[k].was + o, sp[i].n); o += sp[i].n; }
    dt_call(r->orig, c, 0, r->stack);
    if (!bad) { o = 0; for (int i = 0; i < n && !bad; i++) { int64_t d = differ(S[k].mine + o, sp[i].p, sp[i].n); if (d >= 0) { bad = DT_DIFF_MEM; where = o + (uint32_t)d; } o += sp[i].n; } }
    if (!bad && (differ((uint8_t *)&m.x[0], (uint8_t *)&c->x[0], r->ret_x) >= 0 || differ((uint8_t *)&m.q[0], (uint8_t *)&c->q[0], r->ret_q) >= 0)) bad = DT_DIFF_RET;
    __atomic_store_n(&g->taken, 0, __ATOMIC_RELEASE); __atomic_fetch_add(&r->checked, 1, __ATOMIC_RELAXED);
    if (bad && __atomic_exchange_n(&r->state, DT_GAME, __ATOMIC_ACQ_REL) == DT_CHECK) { r->bad = (uint32_t)bad; r->bad_at = where; dt_bad(r); }
}
_Static_assert(offsetof(dt_ctx, sp) == 0xf8 && offsetof(dt_ctx, nzcv) == 0x100 && offsetof(dt_ctx, q) == 0x110 && sizeof(dt_ctx) == 0x310, "dt.S");
_Static_assert(offsetof(dt_rec, calls) == 8 && offsetof(dt_rec, ours) == 0x10 && offsetof(dt_rec, orig) == 0x18 && offsetof(guard, on) == 20, "dt.S");
#endif
