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
} RecompApi;

int svc_thread(int num, uint64_t *regs);   // hle_thread.c
void *dm_slot_get(int slot);              // loader.c
extern void recomp_enter(void);           // recomp_entry.S
extern void recomp_call_native_raw(RecompCpu *c, uint64_t addr);

static RecompFn (*g_lookup)(uint64_t);
static uint64_t *g_stats;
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
    fn(&c);
    if (c.sp != sp0) { static int said; if (!said++) LOG("[RED] recomp: a recompiled function returned with sp %#llx, entered with %#llx", (unsigned long long)c.sp, (unsigned long long)sp0); }
    memcpy(fr, c.x, 31 * 8); memcpy((uint8_t *)fr + 256, c.v, 512); fr[96] = c.nzcv;
    if (c.tpidr != tp) dm_slot_set(DM_SLOT_KTLS, (void *)(uintptr_t)c.tpidr);
}
static void api_svc(RecompCpu *c, uint32_t imm, uint64_t pc) { (void)pc; svc_thread((int)imm, c->x); }
static uint64_t api_ticks(void) { return guest_ns() * 12 / 625; }   // (19.2 MHz, as the mrs cntpct gate)
__attribute__((noreturn)) static void api_fatal(const char *what, uint64_t pc, uint64_t imm) { die("recomp: %s at %#llx (%#llx)", what, (unsigned long long)pc, (unsigned long long)imm); }

// ---------- switching a function: its native entry -> a thunk (x16 = the C function) -> recomp_enter
static uint32_t *g_thunks; static int g_nthunk; enum { NTHUNK = 65536 };   // (32 bytes each)
static int patch_entry(uint64_t addr, RecompFn fn) {
    if (!g_thunks) { g_thunks = mmap(NULL, NTHUNK * 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (g_thunks == MAP_FAILED) die("recomp: thunks"); }
    if (g_nthunk >= NTHUNK) return 0;
    uint32_t *t = g_thunks + g_nthunk++ * 8;
    t[0] = 0x58000090;   // ldr x16, +16   (the C function)
    t[1] = 0x580000b1;   // ldr x17, +20   (recomp_enter)
    t[2] = 0xd61f0220;   // br x17
    t[3] = 0xd503201f;   // nop
    *(uint64_t *)(t + 4) = (uint64_t)(uintptr_t)fn; *(uint64_t *)(t + 6) = (uint64_t)(uintptr_t)recomp_enter;
    uint32_t e[4] = { 0x58000051, 0xd61f0220 };   // ldr x17, +8 ; br x17 ; .quad thunk
    uint64_t ta = (uint64_t)(uintptr_t)t; memcpy(e + 2, &ta, 8);
    uintptr_t pg = (uintptr_t)addr & ~(uintptr_t)16383, end = ((uintptr_t)addr + 16 + 16383) & ~(uintptr_t)16383;
    if (mprotect((void *)pg, end - pg, PROT_READ | PROT_WRITE)) return 0;
    memcpy((void *)(uintptr_t)addr, e, 16);
    mprotect((void *)pg, end - pg, PROT_READ | PROT_EXEC); __builtin___clear_cache((char *)(uintptr_t)addr, (char *)(uintptr_t)addr + 16);
    return 1;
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
    uint64_t recomp_base(const char *name);   // loader.c
    for (int i = 0; i < g_nmod; i++) { uint64_t want = recomp_base(g_mod[i].name);
        if (want && (uint64_t)(uintptr_t)g_mod[i].base != want) { LOG("[RED] recomp: %s is at %p, not %#llx where the library was lifted for: not used", g_mod[i].name, (void *)g_mod[i].base, (unsigned long long)want); return; } }
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) { LOG("[RED] recomp: %s not loaded: %s (the game runs natively)", lib, dlerror()); return; }
    int (*bind)(const RecompApi *) = (int (*)(const RecompApi *))dlsym(h, "recomp_bind"); g_lookup = (RecompFn (*)(uint64_t))dlsym(h, "recomp_lookup");
    g_stats = (uint64_t *)dlsym(h, "recomp_stats");
    static const RecompApi api = { 1, sizeof(RecompApi), call_native, api_svc, api_ticks, api_fatal };
    int nt = bind && g_lookup ? bind(&api) : -1;
    if (nt <= 0) { LOG("[RED] recomp: %s has no usable tables (%d)", lib, nt); return; }
    g_recomp_on = 1;
    int n = 0, bad = 0;
    const char *fl = getenv("DM_RECOMP_FNS");
    if (fl) { char *l = strdup(fl), *sv = NULL;
        for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
            uint64_t a = parse_addr(tok); RecompFn fn = a ? g_lookup(a) : NULL;
            if (fn && patch_entry(a, fn)) n++; else { bad++; LOG("[RED] recomp: %s (%#llx) not switched: %s", tok, (unsigned long long)a, fn ? "entry not writable" : "no recompiled function there"); } }
        free(l); }
    LOG("recomp: %s loaded (%d modules' tables), %d functions switched to their recompiled C%s", lib, nt, n, bad ? ", some not (above)" : "");
}
void recomp_log_stats(void) { if (g_stats) LOG("recomp: indirect-call cache misses %llu, calls into native code %llu", (unsigned long long)g_stats[2], (unsigned long long)g_stats[3]); }
