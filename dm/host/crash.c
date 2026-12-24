#include <TargetConditionals.h>
// Crash state: prints the faulting address, pc, lr (converted to module-relative offsets) and the registers; dispatches page fault hooks.
// Only signal handling itself lives here: diagnostic features (probes / UI messages / sampling) are in diag.c, and this file does not depend on them (the graphics unit tests link only this file).
#include "dm.h"
#include <signal.h>
#include <dlfcn.h>
#include <sys/ucontext.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/uio.h>   // process_vm_readv (fault kind without ESR)
#endif
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <stdatomic.h>
#include <time.h>
#include "crash_line.h"   // the first line of a crash record and the handler's reads that cannot fault

static _Atomic uint64_t g_watch_last_ns;
static _Atomic uint64_t g_watch_count;
static _Atomic uint32_t g_watch_tick;
static _Atomic int g_watch_pregame = 1;
static _Atomic int g_watch_stage_idx;
static char g_watch_stage[2][256] = {"startup", "startup"};
static unsigned g_watch_stall;
static void (*g_dump_hook)(void);
static void (*g_wait_dump)(void);

static uint64_t watch_now_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t crash_watch_progress_count(void) { return atomic_load(&g_watch_count); }
void crash_watch_progress(uint32_t tick, const char *stage) {
    int next = 1 - atomic_load(&g_watch_stage_idx);
    if (stage && *stage) snprintf(g_watch_stage[next], sizeof g_watch_stage[next], "%s", stage);
    atomic_store(&g_watch_tick, tick);
    atomic_store(&g_watch_stage_idx, next);
    atomic_fetch_add(&g_watch_count, 1);
    atomic_store(&g_watch_last_ns, watch_now_ns());
}
void crash_watch_frame(void) { if (atomic_load(&g_watch_pregame)) crash_watch_progress(0, "present frame"); }
void crash_watch_pregame_done(void) { atomic_store(&g_watch_pregame, 0); }
void crash_watch_pregame_again(void) { atomic_store(&g_watch_pregame, 1); }   // Back from a run to the front end: count progress by presented frames again (diag.c)
void crash_dump_now(const char *why);
static void *watchdog_main(void *arg) {
    (void)arg;
    for (;;) {
        usleep(250000);
        // Read the last progress time first, then read now: reading in the opposite order, if the game thread happens to record progress between the two reads, last is newer than now and now − last underflows as unsigned into "no progress since second 18446744073",
        // which is misjudged on the spot as a hang and exits (accept inv_drag_out, local load 11, the watchdog thread was switched out between the two reads). Reading this way gives last ≤ now; and if the clock ever wraps around it is not judged either
        uint64_t last = atomic_load(&g_watch_last_ns), now = watch_now_ns();
        if (last > now) continue;
        // Second-scale stall (progress has stopped for more than 1 second but has not yet reached the kill threshold): do not exit, dump what each thread is waiting on. When hitting a case of "only one frame every 2 seconds", the 15-second threshold cannot catch it and the log has nothing on what it is waiting for.
        // Dump only after entering a run; at most 3 dumps per process, at least 10 seconds between two dumps (the loading screen and the pause menu also stop ticks, do not let them flood the log)
        { static int dumps; static uint64_t last_dump, dumped_for;
          if (g_watch_stall && !atomic_load(&g_watch_pregame) && atomic_load(&g_watch_tick) > 0 && now - last >= 1000000000ull && now - last < (uint64_t)g_watch_stall * 1000000000ull
              && dumps < 3 && dumped_for != last && (!last_dump || now - last_dump >= 10000000000ull)) { dumps++; last_dump = now; dumped_for = last; crash_dump_now("progress stalled for over 1 second"); } }
        if (g_watch_stall && now - last >= (uint64_t)g_watch_stall * 1000000000ull) {
            uint64_t sec = (now - last) / 1000000000ull;
            int idx = atomic_load(&g_watch_stage_idx);
            LOG("[RED] watchdog: no progress since second %llu, stuck at tick %u / stage %s", (unsigned long long)sec,
                atomic_load(&g_watch_tick), g_watch_stage[idx]);
            if (g_dump_hook) g_dump_hook();
            if (g_wait_dump) g_wait_dump();   // State of all blocking wait points on the graphics side (registered when nvn_mtl.m initializes)
#if TARGET_OS_OSX
            { const char *d = getenv("DM_WATCH_SAMPLE");   // Mac diagnostics: when stuck, sample itself for 1 second and write the thread stacks to this path
              if (d) { char c[1200]; snprintf(c, sizeof c, "/usr/bin/sample %d 1 -f '%s' >/dev/null 2>&1", (int)getpid(), d); if (system(c)) LOG("watchdog: sampling failed"); else LOG("watchdog: thread stacks written to %s", d); } }
#endif
            _exit(128 + SIGALRM);
        }
    }
    return NULL;
}
void crash_off(const char *tag, uint64_t a) {   // Also used by diag.c
#define off crash_off

    module_t *m = module_of((void *)a);
    Dl_info di;
    if (m) fprintf(stderr, " %s%s%s+%#llx", tag, *tag ? "=" : "", m->name, a - (uint64_t)m->base);
    else if (dladdr((void *)a, &di) && di.dli_sname) fprintf(stderr, " %s%s%s+%#lx", tag, *tag ? "=" : "", di.dli_sname, (unsigned long)(a - (uint64_t)di.dli_saddr));
    else if (dladdr((void *)a, &di) && di.dli_fname && di.dli_fbase) {   // a stripped library (a GPU driver): its file name and the offset into it
        const char *b = strrchr(di.dli_fname, '/'); fprintf(stderr, " %s%s%s+%#lx", tag, *tag ? "=" : "", b ? b + 1 : di.dli_fname, (unsigned long)(a - (uint64_t)di.dli_fbase)); }
    else fprintf(stderr, " %s%s%#llx", tag, *tag ? "=" : "", a);
}
// The crash record's first line: written before anything in the handler that could fault again or wait (dladdr and the linker's lock, stdio's lock, the dumps).
// crash_line.h makes it with a fixed buffer and one write()
static void crash_first_line(int sig, siginfo_t *si, ucontext_t *uc) {
    char b[768];
    size_t n = crash_line_format(b, sizeof b, sig, (uint64_t)(uintptr_t)si->si_addr, (uint64_t)DM_UC_SS(uc).__pc, (uint64_t)DM_UC_SS(uc).__lr, (uint64_t)DM_UC_SS(uc).__sp);
    if (write(2, b, n) < 0) {}
}
// Frame pointer backtrace: x29 chain [fp]=previous frame's fp, [fp+8]=return address; only 8-byte aligned, monotonically increasing frames are walked, each read without
// faulting (crash_line.h frame_walk: code built without frame pointers, a GPU driver, leaves anything in x29)
void dm_backtrace(uint64_t fp) {
    uint64_t ra[32]; int n = frame_walk(fp, ra, 32);
    fprintf(stderr, "[dm] bt:");
    for (int i = 0; i < n; i++) off("", ra[i]);
    fputc('\n', stderr);
}
// ---------- Page fault hooks (write-protect dirty page tracking) ----------
// Called in registration order before on_crash prints the crash state; returning 1 = handled (return directly and re-execute the faulting instruction); the crash path is taken only when all return 0.
// Hooks run in signal handler context: only table lookups / atomic operations / mprotect are allowed, no memory allocation and no locking.
#define MAX_FAULT_HOOK 4
static int (*g_fault_hook[MAX_FAULT_HOOK])(void *addr, int is_write, void *uc);
static void (*g_write_prep[MAX_FAULT_HOOK])(void *addr, size_t len);
static int g_nfault_hook, g_nwrite_prep;
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) {
    if (g_nfault_hook >= MAX_FAULT_HOOK) die("too many page fault hooks");
    g_fault_hook[g_nfault_hook++] = fn;
}
static void (*g_res_report)(uint32_t tick, const char *why);   // Resource count callback (registered by the graphics layer, called by diag.c per tick / event)
void dm_res_report_register(void (*fn)(uint32_t tick, const char *why)) { g_res_report = fn; }
void (*dm_res_report_cb(void))(uint32_t, const char *) { return g_res_report; }
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) {
    if (g_nwrite_prep >= MAX_FAULT_HOOK) die("too many host pre-write hooks");
    g_write_prep[g_nwrite_prep++] = fn;
}
// Called before the host itself writes guest memory (read() straight into a guest buffer, etc.): for a system call a write-protected page does not trigger a page fault but returns EFAULT
void dm_guest_write_prepare(void *addr, size_t len) { for (int i = 0; i < g_nwrite_prep; i++) g_write_prep[i](addr, len); }

// The diagnostics module (the probes in diag.c) and the thread state dump (hle_thread.c) each register themselves here: a unit test that links only this file does not depend on them
static int (*g_trap_hook)(ucontext_t *uc);
void crash_set_trap_hook(int (*fn)(ucontext_t *uc)) { g_trap_hook = fn; }
void crash_set_dump_hook(void (*fn)(void)) { g_dump_hook = fn; }
void crash_set_wait_dump(void (*fn)(void)) { g_wait_dump = fn; }
// Dump the current state on demand (without exiting): the iOS app has no no-progress watchdog, so when the smoke test fails it sends dump through DM_LOG_PORT to trigger this -- what each guest thread is waiting on + the graphics-side wait points, the same thing the watchdog prints
void crash_dump_now(const char *why) { fprintf(stderr, "[dm] state dump (%s): tick %u / stage %s\n", why, atomic_load(&g_watch_tick), g_watch_stage[atomic_load(&g_watch_stage_idx)]); if (g_dump_hook) g_dump_hook(); if (g_wait_dump) g_wait_dump(); }
// Only the first crashing thread prints its state: when several threads crash at once (Unity's job threads often do), the dumps used to interleave and the process hung in the dump without exiting.
// Later threads stop in pause() until the process exits; the first thread re-entering (crashing again while printing, or the SIGALRM of the 15 s safety below) exits at once.
static _Atomic uintptr_t g_crash_owner;
static void crash_gate(int sig) {
    uintptr_t me = (uintptr_t)pthread_self(), none = 0;
    if (atomic_compare_exchange_strong(&g_crash_owner, &none, me)) { alarm(15); return; }
    if (none == me) _exit(128 + sig);
    for (;;) pause();
}
__attribute__((weak)) int dm_crypto_emu(ucontext_t *uc);
__attribute__((weak)) int dm_lse_emu(ucontext_t *uc);   // crypto_emu.c: LSE swaps on ARMv8.0 CPUs (#33)   // crypto_emu.c (Linux / Android on ARM64)
__attribute__((weak)) void dm_crash_log_copy(void);   // android_main.c: the log copied to Download/ now (its copy there is refreshed every 5 s: a crash's record was missing from it, #57); open / read / write only
__attribute__((weak)) void gr_crash_note(void);   // gr_vk.c (DM_GR=2): the last draws recorded, for a crash in the driver
__attribute__((weak)) void dm_crash_note(int in_game);   // android_main.c: "this run crashed" for the next start (boot_state), and whether the pc was in the game's own code; only write() inside
#ifdef __ANDROID__
// Android's own crash report after ours: the handler that was there before crash_install (bionic's debuggerd handler, handed over by ART's libsigchain) runs once
//   our record is written, so the system writes its tombstone (every thread's backtrace, registers, memory maps) and the run counts as a native crash. Before,
//   the handler ended the run with _exit(139): Android saw a plain exit (ApplicationExitInfo "exit self", status 139) and kept no tombstone for the debug report
//   (DebugBundle.java) to collect. DM_CRASH_CHAIN=0 in env.txt: the old _exit only
static struct sigaction g_prev_sa[NSIG]; static unsigned char g_prev_ok[NSIG]; static int g_chain = 1;
static void on_crash(int sig, siginfo_t *si, void *uc_);
// 1: the earlier handler ran and the caller returns from the signal handler. The debuggerd handler writes the tombstone and puts back the default action, so
//   returning runs the faulting instruction again, which now ends the process the default way (a signal the kernel did not raise is sent again by that handler).
//   Should neither happen, crash_gate's 15 s alarm still ends the run (on_crash again → _exit)
static int crash_chain(int sig, siginfo_t *si, void *uc) {
    if (!g_chain || sig <= 0 || sig >= NSIG || sig == SIGALRM || !g_prev_ok[sig]) return 0;
    struct sigaction *o = &g_prev_sa[sig];
    if (o->sa_flags & SA_SIGINFO) { if (!o->sa_sigaction || o->sa_sigaction == on_crash) return 0; o->sa_sigaction(sig, si, uc); }
    else { if (o->sa_handler == SIG_DFL || o->sa_handler == SIG_IGN || !o->sa_handler) return 0; o->sa_handler(sig); }
    return 1;
}
#endif
static void on_crash(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    if (sig == SIGTRAP && g_trap_hook && g_trap_hook(uc)) return;
    if (sig == SIGILL && dm_crypto_emu && dm_crypto_emu(uc)) return;
    if (sig == SIGILL && dm_lse_emu && dm_lse_emu(uc)) return;   // an LSE swap the rewriter wrote, on a CPU without LSE: done as an atomic exchange, crypto_emu.c   // an ARMv8 crypto instruction the CPU lacks (the emulator's ARM translation): done in software, crypto_emu.c
    if (sig == SIGSEGV || sig == SIGBUS) {
        int is_write = (int)((DM_UC_ESR(uc) >> 6) & 1);   // The WnR bit of ESR
#ifdef __linux__
        if (!dm_uc_rec(uc, ESR_MAGIC)) {   // no ESR record (the Android Emulator's ARM translation): a fault on a page the kernel reads is a write
            uint8_t b; struct iovec l = { &b, 1 }, r = { si->si_addr, 1 };
            is_write = process_vm_readv(getpid(), &l, 1, &r, 1, 0) == 1 ? 1 : -1;   // -1: unknown (device memory the kernel will not read for us): hooks decide by their own pages
        }
#endif
        for (int i = 0; i < g_nfault_hook; i++) if (g_fault_hook[i](si->si_addr, is_write, uc)) return;
        // a function of ours under comparison with the game's (dt.h dt_check, test runs) crashed: that call goes back to the game's. After every hook above: a page fault of the renderer's is not a crash
        { extern int dt_fault(uint64_t *pc, uint64_t *sp, uint64_t *x0) __attribute__((weak)); uint64_t pc = (uint64_t)DM_UC_SS(uc).__pc, sp = (uint64_t)DM_UC_SS(uc).__sp, x0 = (uint64_t)DM_UC_SS(uc).__x[0];
          if (dt_fault && dt_fault(&pc, &sp, &x0)) { DM_UC_SS(uc).__pc = pc; DM_UC_SS(uc).__sp = sp; DM_UC_SS(uc).__x[0] = x0; return; } }
    }
    crash_gate(sig);
    if (dm_crash_note) dm_crash_note(module_of((void *)DM_UC_SS(uc).__pc) != NULL);
    { extern void dm_cheats_crash_note(void) __attribute__((weak)); if (dm_cheats_crash_note) dm_cheats_crash_note(); }   // (cheats.c: a cheat was on, the next start switches them off)
    crash_first_line(sig, si, uc);
    if (dm_crash_log_copy) dm_crash_log_copy();   // (that line into the copy a player finds at once, in case the record below cannot finish)
    if (gr_crash_note) gr_crash_note();
    // The stderr lock may be held by another thread (stuck or suspended): the fprintf below would hang with it, the time limit's SIGALRM could not end the run, and the log would get nothing.
    // If it still cannot be taken after 1 s, write a single line with write() (pc / lr as module offsets) and exit. When this thread itself holds the lock, ftrylockfile still succeeds (file locks are recursive), unaffected
    for (int i = 0; ftrylockfile(stderr); i++) {
        if (i < 100) { usleep(10000); continue; }
        char b[256]; int n = snprintf(b, sizeof b, "[dm] CRASH sig=%d (stderr held for 1 s, no dump)", sig);
        uint64_t at[2] = {DM_UC_SS(uc).__pc, DM_UC_SS(uc).__lr};
        for (int k = 0; k < 2; k++) { module_t *m = module_of((void *)at[k]);
            n += m ? snprintf(b + n, sizeof b - n, " %s=%s+%#llx", k ? "lr" : "pc", m->name, at[k] - (uint64_t)m->base) : snprintf(b + n, sizeof b - n, " %s=%#llx", k ? "lr" : "pc", at[k]); }
        n += snprintf(b + n, sizeof b - n, "\n");
        if (write(2, b, (size_t)n) < 0) {}
        if (dm_crash_log_copy) dm_crash_log_copy();
#ifdef __ANDROID__
        if (crash_chain(sig, si, uc)) return;
#endif
        _exit(128 + sig);
    }
    funlockfile(stderr);
    fprintf(stderr, "[dm] CRASH sig=%d", sig);
    off("addr", (uint64_t)si->si_addr); off("pc", DM_UC_SS(uc).__pc); off("lr", DM_UC_SS(uc).__lr);
    fprintf(stderr, " sp=%#llx\n", DM_UC_SS(uc).__sp);
#ifdef __linux__
    if (sig == SIGSEGV || sig == SIGBUS) {   // the mappings around the faulting address (code / permissions / file), from /proc/self/maps
        FILE *mf = fopen("/proc/self/maps", "r"); char ln[300]; uintptr_t fa = (uintptr_t)si->si_addr;
        while (mf && fgets(ln, sizeof ln, mf)) { unsigned long s0, e0; if (sscanf(ln, "%lx-%lx", &s0, &e0) == 2 && e0 + 0x400000 > fa && s0 < fa + 0x400000) fprintf(stderr, "[dm]   map %s", ln); }
        if (mf) fclose(mf);
        fprintf(stderr, "[dm]   si_code %d\n", si->si_code);
    }
#endif
    for (int i = 0; i < 29; i++) fprintf(stderr, "x%d=%#llx%s", i, DM_UC_SS(uc).__x[i], i % 6 == 5 ? "\n" : " ");
    fprintf(stderr, "\n");
    // What the registers point at: the first six words of each readable target (read with vm_read_overwrite, which fails instead of faulting); a word inside a module prints as a module offset, so an object's vtable names its class
    for (int i = 0; i < 29; i++) {
        uint64_t a = DM_UC_SS(uc).__x[i], w[6]; vm_size_t got = 0;
        if (a < 0x100000000ull || (a & 7) || vm_read_overwrite(mach_task_self(), (vm_address_t)a, sizeof w, (vm_address_t)w, &got) != KERN_SUCCESS || got != sizeof w) continue;
        fprintf(stderr, "[dm] *x%d:", i);
        for (int k = 0; k < 6; k++) off("", w[k]);
        // a word that points at a printable NUL-terminated string (4+ characters) also prints it as "text": an allocator's name pointer names its heap
        //   (Arceus crash main+0x2b94314: *x0[2] is the gfl heap's name). Read without faulting, at most 47 bytes, never past the 4 KB page when the
        //   page after it is not readable; no allocation
        for (int k = 0; k < 6; k++) {
            if (w[k] < 0x100000000ull) continue;   // (a module's own read-only strings count too)
            char s[48]; size_t n = sizeof s - 1, pg = 0x1000 - (size_t)(w[k] & 0xfff);
            if (!rd_safe(w[k], s, n)) { if (pg >= n || !rd_safe(w[k], s, pg)) continue; n = pg; }
            size_t L = 0; while (L < n && s[L] >= 0x20 && s[L] < 0x7f && s[L] != '"') L++;
            if (L >= 4 && L < n && !s[L]) fprintf(stderr, " [%d]\"%.*s\"", k, (int)L, s);
        }
        fputc('\n', stderr);
        // one level further: a word that points at an object whose first word is in a module (its vtable). The heap a game loader allocates from sits at
        //   [loader + 8] (Dynamax crash #211: alloc(size, 16) at main+0x5dd7b8 came back null): its vtable tells which allocator ran dry
        int said = 0;
        for (int k = 0; k < 6; k++) { uint64_t v[1]; vm_size_t g2 = 0;
            if (w[k] < 0x100000000ull || (w[k] & 7) || module_of((void *)w[k])) continue;
            if (vm_read_overwrite(mach_task_self(), (vm_address_t)w[k], sizeof v, (vm_address_t)v, &g2) != KERN_SUCCESS || g2 != sizeof v || !module_of((void *)v[0])) continue;
            if (!said++) fprintf(stderr, "[dm] *x%d's objects:", i);
            fprintf(stderr, " [%d]", k); off("", v[0]); }
        if (said) fputc('\n', stderr);
    }
    { extern void dm_fs_crash_files(void) __attribute__((weak)); if (dm_fs_crash_files) dm_fs_crash_files(); }
    { extern void nr_crash_pipeline_note(void) __attribute__((weak)); if (nr_crash_pipeline_note) nr_crash_pipeline_note(); }   // (nr_shader.c: a pipeline the driver crashed making is left out next time)   // (hle_fs.c: which file this thread had last)
    dm_backtrace(DM_UC_SS(uc).__fp);
    // Stack scan: when the frame chain is broken (a return address was overwritten, pc = lr lands on garbage) the backtrace prints nothing; scan 512 words up from sp and list everything that resolves to a module / host symbol (nearest callers first)
    {   uint64_t sp = DM_UC_SS(uc).__sp, w[32];   // The frame just popped (when a return address was overwritten, the bad value and the leftovers of whatever overwrote it sit below sp)
        fprintf(stderr, "[dm] fp=%#llx  0x100 bytes below sp:", (unsigned long long)DM_UC_SS(uc).__fp);
        if (sp && !(sp & 7) && rd_safe(sp - sizeof w, w, sizeof w)) for (int i = 0; i < 32; i++) fprintf(stderr, "%s%llx", i % 4 ? " " : "\n[dm]   ", (unsigned long long)w[i]);
        fputc('\n', stderr); }
    {   uint64_t sp = DM_UC_SS(uc).__sp; int n = 0;
        fprintf(stderr, "[dm] stack scan sp=%#llx:", (unsigned long long)sp);
        // 32 words at a time from 0x100 bytes below sp, each read without faulting: the scan ends where the thread's stack does (a short driver thread's stack ended
        //   within the 4 KB this scans)
        for (int c = -1; c < 16 && n < 24 && sp && !(sp & 7); c++) {
            uint64_t w[32]; if (!rd_safe(sp + (uint64_t)((int64_t)c * (int64_t)sizeof w), w, sizeof w)) { if (c < 0) continue; break; }
            for (int k = 0; k < 32 && n < 24; k++) {
                int i = c * 32 + k; uint64_t v = w[k]; Dl_info di;
                if (v < 0x100000000ull || (v & 3)) continue;
                int mod = -1; for (int j = 0; j < g_nmod; j++) { uint64_t b = (uint64_t)(uintptr_t)g_mod[j].base; if (v >= b && v < b + g_mod[j].size) mod = j; }
                if (mod >= 0) { fprintf(stderr, " [%+d]%s+%#llx", i * 8, g_mod[mod].name, (unsigned long long)(v - (uint64_t)(uintptr_t)g_mod[mod].base)); n++; }
                else if (dladdr((void *)v, &di) && di.dli_sname && di.dli_fname && strstr(di.dli_fname, "dmhost")) { fprintf(stderr, " [%+d]%s+%#llx", i * 8, di.dli_sname, (unsigned long long)(v - (uint64_t)di.dli_saddr)); n++; }
            }
        }
        fputc('\n', stderr); }
    if (g_dump_hook) g_dump_hook();
    { extern void nvn_vk_crumbs_dump(const char *why) __attribute__((weak)); if (nvn_vk_crumbs_dump) nvn_vk_crumbs_dump("CPU crash"); }   // (vk_crumbs.h: the GPU work in flight; a driver crash in a submit names it)
    fflush(stderr); if (dm_crash_log_copy) dm_crash_log_copy();   // (the crash record into the copy a player finds: android_main.c)
#ifdef __ANDROID__
    if (crash_chain(sig, si, uc)) return;
#endif
    _exit(128 + sig);
}
// The signal alternate stack is per thread: every guest thread must call this when it starts running (only then can the crash state be printed on the alternate stack on a stack overflow)
// The alternate stack is released when the thread exits: the pthread key destructor is called at thread exit (disable the alternate stack first, then free). The game frequently starts short-lived threads, and without releasing each one leaks 64 KiB.
static pthread_key_t g_altstack_key;
static pthread_once_t g_altstack_once = PTHREAD_ONCE_INIT;
static void altstack_free(void *p) { stack_t off = {.ss_flags = SS_DISABLE}; sigaltstack(&off, 0); free(p); }
static void altstack_key_init(void) { if (pthread_key_create(&g_altstack_key, altstack_free)) die("altstack key"); }
void crash_thread_init(void) {
    pthread_once(&g_altstack_once, altstack_key_init);
    if (pthread_getspecific(g_altstack_key)) return;                 // Repeated calls on the same thread do not allocate again
    stack_t ss = {.ss_sp = malloc(65536), .ss_size = 65536}; sigaltstack(&ss, 0);
    pthread_setspecific(g_altstack_key, ss.ss_sp);
}
void crash_install(void) {
    crash_thread_init();
    struct sigaction sa = {.sa_sigaction = on_crash, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaction(SIGALRM, &sa, 0);
    // Both watchdogs are turned on only when a test explicitly sets DM_WATCH / DM_WATCH_STALL: the product (the player launches from the desktop, no environment variables) turns on neither.
    // Found by reading the code: iOS main.m did setenv DM_WATCH=30 by default → the player's launch was killed by SIGALRM at 30 s; the no-progress watchdog defaulted to 15 s → the pause menu (ticks stopped) was killed at 15 s
    const char *watch = getenv("DM_WATCH"), *stall = getenv("DM_WATCH_STALL");
    if (watch) alarm(atoi(watch));
    if (watch || stall) {
        g_watch_stall = stall && atoi(stall) > 0 ? (unsigned)atoi(stall) : 15;
        atomic_store(&g_watch_last_ns, watch_now_ns());
        pthread_t th; if (pthread_create(&th, NULL, watchdog_main, NULL)) die("watchdog thread");
        pthread_detach(th);
    }
#ifdef __ANDROID__
    { const char *e = getenv("DM_CRASH_CHAIN"); g_chain = !(e && *e == '0'); }
    { int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGTRAP };
      for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) { struct sigaction o; memset(&o, 0, sizeof o);
          if (sigaction(sigs[i], &sa, &o)) continue;
          if ((o.sa_flags & SA_SIGINFO) && o.sa_sigaction == on_crash) continue;   // (installed twice: the handler from before the first time stays the one chained to)
          g_prev_sa[sigs[i]] = o; g_prev_ok[sigs[i]] = 1; } }
#else
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); sigaction(SIGTRAP, &sa, 0);
#endif
}
