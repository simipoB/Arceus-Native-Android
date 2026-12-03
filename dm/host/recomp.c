// Static recompilation bridge: a game's code recompiled ahead of time from the player's own dump (D:\recomp\nsp2recomp.sh on the PC: ExeFS -> LAS Recomp's
// lifter (MIT) -> C -> lib<game>.so for Android ARM64, with D:\recomp\rt\rtshim.c inside it) runs beside the game's native code. Hybrid: the engine loads the
// game's modules as before, but at the addresses the library was lifted for (main 0x2000000000, sdk 0x2008000000, subsdkN 0x2010000000 + N * 0x8000000;
// loader.c recomp_base), so the code's data pointers are the library's; then each function named in DM_RECOMP_FNS has its native entry replaced by a jump to
// its recompiled C version (recomp_entry.S _recomp_enter), and once in C, calls to other recompiled functions stay in C. Code that is not recompiled (or
// one of the host's HLE functions) is called through recomp_call_native, system calls go to svc_thread with the Cpu's registers (the gate's own layout).
// The point: the game's functions become C we can replace, starting with its renderer (Silicon Studio's draw context) -> our Vulkan renderer.
//   DM_RECOMP=<library>     the recompiled game library (Android: a name in the APK's lib dir, or a path an app may dlopen); unset: off
//   DM_RECOMP_FNS=<list>    functions to switch to their recompiled version: m+<hex> / s+<hex> / s0+<hex> / s1+<hex> (module offset) or an absolute 0x<addr>
#include "dm.h"
#include <dlfcn.h>
#include <stddef.h>
#include <sys/mman.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
uint64_t recomp_base(const char *name);   // loader.c

typedef struct __attribute__((aligned(16))) RecompCpu {   // LAS Recomp's runtime/cpu.h layout (the lifted code's), checked below
    uint64_t x[32]; uint64_t sp, pc, nzcv, tpidr, tpidrro, excl_addr, excl_val; void *thread; uint64_t fpcr, fpsr, excl_val2;
    uint8_t _pad[512 - 344]; __uint128_t v[32];
} RecompCpu;
_Static_assert(offsetof(RecompCpu, sp) == 256 && offsetof(RecompCpu, pc) == 264 && offsetof(RecompCpu, nzcv) == 272 && offsetof(RecompCpu, tpidr) == 280 &&
               offsetof(RecompCpu, tpidrro) == 288 && offsetof(RecompCpu, v) == 512 && sizeof(RecompCpu) == 1024, "Cpu layout");
typedef void (*RecompFn)(RecompCpu *);
typedef struct RecompApi {
    uint32_t version, size;
    void (*call_native)(RecompCpu *c, uint64_t addr);
    void (*svc)(RecompCpu *c, uint32_t imm, uint64_t pc);
    uint64_t (*ticks)(void);
    void (*fatal)(const char *what, uint64_t pc, uint64_t imm) __attribute__((noreturn));
    void *(*gr_fn)(uint64_t addr);   // (version 2) the game renderer's function for the game's function at addr, or NULL
} RecompApi;

// ---------- the game renderer in the recompiled code. The lifted C of each function in gr's table (gen.py --gr <list from dm/gfx/gr/gr_recomp_list.py>)
//   asks here once which host function replaces it and from then on calls it directly: the game's C calls the renderer, no NVN on the way. The answer
//   is gr's own selection (gr_hook_table: the DM_GR stage, DM_GR_OFF), the one the loader applied to the native code; nothing when it applied none.
typedef struct { uint64_t off; int64_t sword_d; uint32_t check; void *fn; const char *name; } recomp_gr_hook;
__attribute__((weak)) const recomp_gr_hook *gr_hook_table(int *n, int game);
__attribute__((weak)) extern uint8_t *g_gr_main;
__attribute__((weak)) extern int g_gr_game;
static struct { uint64_t addr; void *fn; } *g_grmap; static int g_ngr;
static pthread_once_t g_gr_once = PTHREAD_ONCE_INIT;
static int gr_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void gr_map_build(void) {
    if (!gr_hook_table || !&g_gr_main || !g_gr_main) { LOG("recomp: the game renderer is not applied: the recompiled code runs the game's own graphics code"); return; }
    int n = 0; const recomp_gr_hook *t = gr_hook_table(&n, g_gr_game);
    if (!t || n <= 0) return;
    g_grmap = calloc((size_t)n, sizeof *g_grmap); if (!g_grmap) return;
    for (int i = 0; i < n; i++) { g_grmap[i].addr = (uint64_t)(uintptr_t)g_gr_main + t[i].off + (g_gr_game == 2 ? (uint64_t)t[i].sword_d : 0); g_grmap[i].fn = t[i].fn; }
    qsort(g_grmap, (size_t)n, sizeof *g_grmap, gr_cmp); g_ngr = n;
    LOG("recomp: the game renderer: %d of the game's graphics functions call the host's from their C", n);
}
static void *api_gr_fn(uint64_t addr) {
    pthread_once(&g_gr_once, gr_map_build);
    int lo = 0, hi = g_ngr;
    while (lo < hi) { int mid = (lo + hi) / 2; if (g_grmap[mid].addr < addr) lo = mid + 1; else hi = mid; }
    return lo < g_ngr && g_grmap[lo].addr == addr ? g_grmap[lo].fn : NULL;
}

int svc_thread(int num, uint64_t *regs);   // hle_thread.c
void *dm_slot_get(int slot);              // loader.c
extern void recomp_enter(void);           // recomp_entry.S
extern void recomp_call_native_raw(RecompCpu *c, uint64_t addr);

static RecompFn (*g_lookup)(uint64_t);
static uint64_t *g_stats, *g_fpcr_traps; static int g_lib_v2;
int g_recomp_on;

// ---------- stacks: each thread's C side runs on a recompiled-code stack of its own; while that code is inside a native call, a nested entry continues below
static __thread uintptr_t t_top, t_inuse;   // (the stack's top; where it is in use down to, 0 when not inside a native call)
enum { RSTACK = 4 << 20 };
uintptr_t recomp_host_stack(uintptr_t sp) {
    (void)sp;
    if (t_inuse) return (t_inuse - 256) & ~(uintptr_t)15;
    if (!t_top) { uint8_t *s = mmap(NULL, RSTACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (s == MAP_FAILED) die("recomp: stack");
        mprotect(s, 16384, PROT_NONE); t_top = (uintptr_t)(s + RSTACK); }   // (a guard page at the bottom)
    return t_top;
}
static void call_native(RecompCpu *c, uint64_t addr) {
    uintptr_t prev = t_inuse; t_inuse = (uintptr_t)__builtin_frame_address(0) - 1024;
    recomp_call_native_raw(c, addr);
    t_inuse = prev;
}
// a switched function's entry (recomp_entry.S): the frame holds the caller's registers, sp above it = the guest's stack
void recomp_run(uint64_t *fr, RecompFn fn) {
    RecompCpu c; memset(&c, 0, offsetof(RecompCpu, v));
    memcpy(c.x, fr, 31 * 8); memcpy(c.v, (uint8_t *)fr + 256, 512);
    c.sp = (uint64_t)(uintptr_t)fr + 816; c.nzcv = fr[96]; c.fpsr = fr[97]; c.fpcr = fr[98];
    c.tpidr = (uint64_t)(uintptr_t)dm_slot_get(DM_SLOT_KTLS); c.tpidrro = (uint64_t)(uintptr_t)dm_slot_get(DM_SLOT_KTLR);
    uint64_t tp = c.tpidr, sp0 = c.sp;
    { uint64_t f; __asm__ volatile("mrs %0, fpcr" : "=r"(f));   // (trap enables already on in the native FPCR: cleared for the C, said once; the Switch's CPU has none)
      if (f & 0x9f00ull) { static int said; if (!said++) LOG("[RED] recomp: the native FPCR had floating-point traps on (%#llx) entering the C: cleared", (unsigned long long)f);
                           f &= ~0x9f00ull; __asm__ volatile("msr fpcr, %0" :: "r"(f)); } }
    fn(&c);
    if (c.sp != sp0) { static int said; if (!said++) LOG("[RED] recomp: a recompiled function returned with sp %#llx, entered with %#llx", (unsigned long long)c.sp, (unsigned long long)sp0); }
    memcpy(fr, c.x, 31 * 8); memcpy((uint8_t *)fr + 256, c.v, 512); fr[96] = c.nzcv;
    if (c.tpidr != tp) dm_slot_set(DM_SLOT_KTLS, (void *)(uintptr_t)c.tpidr);
}
// every system call as the gate takes it (hle.c gate_dispatch): the thread context noted, svc_dispatch (svc_thread alone has only the thread and sync calls:
//   the S25+ aborted in nn::os QueryMemoryInfo, svcGetInfo unanswered, 2026-12-03), the registers in and out in c->x
uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr); void thr_svc_enter(uint64_t *regs, uint64_t pc, uint32_t num); void thr_svc_leave(void);
static void api_svc(RecompCpu *c, uint32_t imm, uint64_t pc) { thr_svc_enter(c->x, pc, imm); svc_dispatch((int)imm, c->x, pc); thr_svc_leave(); }
static uint64_t api_ticks(void) { return guest_ns() * 12 / 625; }   // (19.2 MHz, as the mrs cntpct gate)
__attribute__((noreturn)) static void api_fatal(const char *what, uint64_t pc, uint64_t imm) { die("recomp: %s at %#llx (%#llx)", what, (unsigned long long)pc, (unsigned long long)imm); }

// ---------- switching a function: its native entry -> a thunk (x16 = the C function) -> recomp_enter
static uint32_t *g_thunks; static int g_nthunk; enum { NTHUNK = 1 << 19 };   // (32 bytes each; DM_RECOMP_FNS=all needs one per function; pages are touched as used)
static uint32_t *thunk_new(uint32_t w0, uint32_t w1, uint32_t w2, uint64_t q0, uint64_t q1) {
    if (!g_thunks) { g_thunks = mmap(NULL, (size_t)NTHUNK * 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (g_thunks == MAP_FAILED) die("recomp: thunks"); }
    if (g_nthunk >= NTHUNK) return NULL;
    uint32_t *t = g_thunks + g_nthunk++ * 8;
    t[0] = w0; t[1] = w1; t[2] = w2; t[3] = 0xd503201f;   // (nop)
    memcpy(t + 4, &q0, 8); memcpy(t + 6, &q1, 8);
    return t;
}
// native entry -> C: x16 = the C function, then recomp_enter (the gate-style frame)
static uint32_t *thunk_to_c(RecompFn fn) {
    return thunk_new(0x58000090, 0x580000b1, 0xd61f0220,   // ldr x16, +16 (the C function); ldr x17, +20 (recomp_enter); br x17
                     (uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)recomp_enter); }
static void entry_words(uint32_t e[4], const void *to) { uint64_t a = (uint64_t)(uintptr_t)to; e[0] = 0x58000051; e[1] = 0xd61f0220; memcpy(e + 2, &a, 8); }   // ldr x17, +8 ; br x17 ; .quad to
static void flush_threads_icache(void *a, size_t n) { __builtin___clear_cache((char *)a, (char *)a + n); }
// the thunks are written while their pages are read + write; once all are made (recomp_init's end) the used pages become read + execute (the S25+ ran the
//   first one from a read + write page: SIGSEGV at the thunk, 2026-12-03)
static void thunks_seal(void) {
    if (!g_thunks || !g_nthunk) return;
    size_t ps = (size_t)sysconf(_SC_PAGESIZE), n = ((size_t)g_nthunk * 32 + ps - 1) & ~(ps - 1);
    flush_threads_icache(g_thunks, (size_t)g_nthunk * 32);
    if (mprotect(g_thunks, n, PROT_READ | PROT_EXEC)) die("recomp: the thunks could not be made executable (%s)", strerror(errno));
}
static int patch_entry(uint64_t addr, RecompFn fn) {
    uint32_t *t = thunk_to_c(fn); if (!t) return 0;
    uint32_t e[4]; entry_words(e, t);
    uintptr_t pg = (uintptr_t)addr & ~(uintptr_t)16383, end = ((uintptr_t)addr + 16 + 16383) & ~(uintptr_t)16383;
    if (mprotect((void *)pg, end - pg, PROT_READ | PROT_WRITE)) return 0;
    memcpy((void *)(uintptr_t)addr, e, 16);
    mprotect((void *)pg, end - pg, PROT_READ | PROT_EXEC); flush_threads_icache((void *)(uintptr_t)addr, 16);
    return 1;
}

// ---------- DM_RECOMP_FNS=all: the whole module runs as its C. Every recompiled function of main (all+sdk: every module) whose native code is as the dump
//   has it gets its native entry sent to its C, so whatever enters the game's code (its threads, the host's callbacks) runs C from there on, and the C calls
//   the C (and the game renderer, gen.py --gr). A function the mods or the builtin patches changed (loader.c's snapshot from before them), or that the host
//   rewrites while the game runs (the live 60 fps word), stays native as patched, and its C entry (patchable_function_entry: 5 nops) jumps to a bounce that
//   calls the native code instead, so the C's direct calls reach the patched code too. Functions under 16 bytes keep their native entry (no room: a jump
//   there could run into the next function) and are run as C when C calls them (their code is unchanged)
const uint8_t *recomp_snapshot(const module_t *m); void recomp_snapshots_free(void); const uint8_t *recomp_live_site(void); int mod_page_open(const module_t *m, uint64_t pg);
static void recomp_bounce(RecompCpu *c, uint64_t addr) { call_native(c, addr); }   // (a C entry's bounce: x0 = the Cpu, x1 = the native function; returns as that C function)
static uint32_t *thunk_bounce(uint64_t native) {
    return thunk_new(0x58000081, 0x580000b0, 0xd61f0200,   // ldr x1, +16 (the native function); ldr x16, +20 (recomp_bounce); br x16
                     native, (uint64_t)(uintptr_t)recomp_bounce); }
static uintptr_t g_anon[256]; static int g_nanon;   // (pages already swapped)
static int page_anon(uintptr_t pg, uintptr_t ps) {
    for (int i = 0; i < g_nanon; i++) if (g_anon[i] == pg) return 1;
    if (g_nanon >= 256) return 0;
    void *tmp = malloc(ps); if (!tmp) return 0;
    memcpy(tmp, (void *)pg, ps);
    void *a = mmap((void *)pg, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (a != (void *)pg) die("recomp: a library page could not be replaced");
    memcpy(a, tmp, ps); free(tmp);
    if (mprotect(a, ps, PROT_READ | PROT_EXEC)) die("recomp: a library page could not be made executable");
    g_anon[g_nanon++] = pg; return 1;
}
static int c_entry_bounce(RecompFn fn, uint64_t native) {   // (the C function's 5 nops -> ldr x16 / br x16 / .quad bounce: 16 of their 20 bytes)
    const uint32_t *p = (const uint32_t *)(uintptr_t)fn;
    for (int i = 0; i < 4; i++) if (p[i] != 0xd503201f) return 0;   // (not the lifter's nops: leave it)
    uint32_t *t = thunk_bounce(native); if (!t) return 0;
    uint32_t e[4] = { 0x58000050, 0xd61f0200 }; uint64_t a = (uint64_t)(uintptr_t)t; memcpy(e + 2, &a, 8);
    // (the library's code is mapped from its file, and Android refuses to make a written file page executable again (SELinux execmod): each page written
    //   becomes an anonymous copy of itself first, which it allows, as for the game's own code)
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE), pg = (uintptr_t)fn & ~(ps - 1), end = ((uintptr_t)fn + 16 + ps - 1) & ~(ps - 1);
    for (uintptr_t q = pg; q < end; q += ps) if (!page_anon(q, ps)) return 0;
    if (mprotect((void *)pg, end - pg, PROT_READ | PROT_WRITE)) return 0;
    memcpy((void *)(uintptr_t)fn, e, 16);
    if (mprotect((void *)pg, end - pg, PROT_READ | PROT_EXEC)) die("recomp: a C entry's page could not be made executable again");
    flush_threads_icache((void *)(uintptr_t)fn, 16);
    return 1;
}
static int gr_has(uint64_t addr) {
    int lo = 0, hi = g_ngr;
    while (lo < hi) { int mid = (lo + hi) / 2; if (g_grmap[mid].addr < addr) lo = mid + 1; else hi = mid; }
    return lo < g_ngr && g_grmap[lo].addr == addr;
}
static void switch_all(void *h, int nt, int with_sdk) {
    int (*tab)(int, const uint64_t **, const RecompFn **, uint64_t *) = (int (*)(int, const uint64_t **, const RecompFn **, uint64_t *))dlsym(h, "recomp_table");
    if (!tab) { LOG("[RED] recomp: DM_RECOMP_FNS=all: the library has no recomp_table (rebuild it with the current rtshim.c)"); return; }
    pthread_once(&g_gr_once, gr_map_build);
    const uint8_t *live = recomp_live_site();
    uint64_t (*keep)(uint64_t) = (uint64_t (*)(uint64_t))dlsym(h, "recomp_keep_native");   // (functions whose C the library says must not run here: guest setjmp)
    for (int i = 0; i < g_nmod; i++) {
        module_t *m = &g_mod[i];
        if (!recomp_base(m->name) || (!with_sdk && strcmp(m->name, "main"))) continue;
        const uint8_t *snap = recomp_snapshot(m);
        if (!snap) { LOG("[RED] recomp: %s: no snapshot of its code from before the patches (loader.c recomp_snap): not switched", m->name); continue; }
        const uint64_t *A = NULL; const RecompFn *F = NULL; uint64_t n = 0; uint64_t lo = (uint64_t)(uintptr_t)m->base, hi = lo + m->text_end;
        for (int t = 0; t < nt && !n; t++) if (tab(t, &A, &F, &n) && n && !(A[0] >= lo && A[0] < hi)) n = 0;
        if (!n) { LOG("[RED] recomp: %s: no table of the library's is this module's", m->name); continue; }
        uint64_t rx = (m->text_end + 0x3FFF) & ~0x3FFFull;
        if (mprotect(m->base, rx, PROT_READ | PROT_WRITE)) { LOG("[RED] recomp: %s: code not writable (%s)", m->name, strerror(errno)); continue; }
        int sw = 0, kept = 0, gr = 0, small = 0, full = 0, cb = 0, sj = 0;
        for (uint64_t k = 0; k < n; k++) {
            uint64_t a = A[k], end = k + 1 < n ? A[k + 1] : hi, off = a - lo;
            if (a < lo || end > hi || end <= a) continue;
            const uint8_t *nat = m->base + off, *org = snap + off; size_t len = (size_t)(end - a);
            int same = !memcmp(nat, org, len), is_gr = 0;
            if (!same && g_lib_v2 && len > 16 && gr_has(a) && !memcmp(nat + 16, org + 16, len - 16)) same = is_gr = 1;   // (gr's entry hook only: the C calls gr itself)
            if (same && live && live >= nat && live < nat + len) same = 0;
            if (same && keep && keep(a)) { same = 0; sj++; }
            if (!same) { kept++; if (c_entry_bounce(F[k], a)) cb++; continue; }
            if (len < 16) { small++; continue; }
            uint32_t *t = thunk_to_c(F[k]); if (!t) { full++; continue; }
            uint32_t e[4]; entry_words(e, t); memcpy(m->base + off, e, 16); sw++; gr += is_gr;
        }
        mprotect(m->base, rx, PROT_READ | PROT_EXEC);
        for (uint64_t pg = 0; pg < rx; pg += 0x4000) if (mod_page_open(m, pg)) mprotect(m->base + pg, 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC);   // (as mod_pages_open left them)
        flush_threads_icache(m->base, rx);
        LOG("recomp: %s runs as C: %d functions switched (%d of them the game renderer's), %d stay native (%d changed by mods / patches, %d with a setjmp; %d C entries "
            "bounce to them), %d under 16 bytes keep their native entry%s", m->name, sw, gr, kept, kept - sj, sj, cb, small, full ? ", thunks ran out for some" : "");
    }
    recomp_snapshots_free();
}
static uint64_t parse_addr(const char *s) {
    const char *p = strchr(s, '+'); uint64_t off = strtoull(p ? p + 1 : s, NULL, 16);
    if (!p) return off;
    const char *want = !strncmp(s, "m+", 2) ? "main" : !strncmp(s, "s+", 2) ? "sdk" : !strncmp(s, "s0+", 3) ? "subsdk0" : !strncmp(s, "s1+", 3) ? "subsdk1" : !strncmp(s, "s2+", 3) ? "subsdk2" : NULL;
    for (int i = 0; want && i < g_nmod; i++) if (!strcmp(g_mod[i].name, want)) return (uint64_t)(uintptr_t)g_mod[i].base + off;
    return 0;
}

// after the modules are mapped, before any of their code runs (loader.c)
void recomp_init(void) {
    const char *lib = getenv("DM_RECOMP"); if (!lib || !*lib) return;
    for (int i = 0; i < g_nmod; i++) { uint64_t want = recomp_base(g_mod[i].name);
        if (want && (uint64_t)(uintptr_t)g_mod[i].base != want) { LOG("[RED] recomp: %s is at %p, not %#llx where the library was lifted for: not used", g_mod[i].name, (void *)g_mod[i].base, (unsigned long long)want); return; } }
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) { LOG("[RED] recomp: %s not loaded: %s (the game runs natively)", lib, dlerror()); return; }
    int (*bind)(const RecompApi *) = (int (*)(const RecompApi *))dlsym(h, "recomp_bind"); g_lookup = (RecompFn (*)(uint64_t))dlsym(h, "recomp_lookup");
    g_stats = (uint64_t *)dlsym(h, "recomp_stats"); g_fpcr_traps = (uint64_t *)dlsym(h, "recomp_fpcr_traps");
    static const RecompApi api = { 2, sizeof(RecompApi), call_native, api_svc, api_ticks, api_fatal, api_gr_fn };
    static const RecompApi api1 = { 1, offsetof(RecompApi, gr_fn), call_native, api_svc, api_ticks, api_fatal, NULL };
    int nt = bind && g_lookup ? bind(&api) : -1;
    if (nt > 0) g_lib_v2 = 1;
    else if (bind && g_lookup && (nt = bind(&api1)) > 0) LOG("recomp: %s is an older library (no game renderer calls in its C)", lib);   // (it refuses version 2)
    if (nt <= 0) { LOG("[RED] recomp: %s has no usable tables (%d)", lib, nt); return; }
    g_recomp_on = 1;
    int n = 0, bad = 0;
    const char *fl = getenv("DM_RECOMP_FNS");
    if (fl && !strncmp(fl, "all", 3)) { switch_all(h, nt, !strcmp(fl, "all+sdk")); fl = NULL; }
    else recomp_snapshots_free();
    if (fl) { char *l = strdup(fl), *sv = NULL;
        for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
            uint64_t a = parse_addr(tok); RecompFn fn = a ? g_lookup(a) : NULL;
            if (fn && patch_entry(a, fn)) n++; else { bad++; LOG("[RED] recomp: %s (%#llx) not switched: %s", tok, (unsigned long long)a, fn ? "entry not writable" : "no recompiled function there"); } }
        free(l); }
    thunks_seal();
    LOG("recomp: %s loaded (%d modules' tables), %d functions switched to their recompiled C%s", lib, nt, n, bad ? ", some not (above)" : "");
}
void recomp_log_stats(void) {
    if (g_fpcr_traps && *g_fpcr_traps) LOG("recomp: the game asked for floating-point traps (FPCR %#llx); left off, as on the Switch", (unsigned long long)*g_fpcr_traps);
    if (g_stats) LOG("recomp: indirect-call cache misses %llu, calls into native code %llu, into the game renderer %llu", (unsigned long long)g_stats[2],
                     (unsigned long long)g_stats[3], g_lib_v2 ? (unsigned long long)g_stats[4] : 0ull); }
