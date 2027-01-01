// The frame driver: what both renderers share between the game's NVN calls and the screen. The game's sync waits and fences, queue submission
//   (the replay on the game's thread or its own, nvn_rq.h), the suspend gate, the window (acquire, present interval) and the present with its pacing,
//   frame step, fps lock and resolution ticks, the timing rows and summaries, and the loading-screen detector. Moved out of hle_nvn.c whole (no second
//   copy of the pacing): the NVN layer registers these as before (the swnvn section, nvn_impl.h NVN), and the game renderer (dm/gfx/gr, DM_GR=2) finds
//   the ones it calls in its own table (the grnvn section, NVN_FRAME below), so it reaches no hle_nvn.c function
#include "../../host/hle.h"
#include "nvn_protos.h"
#include "nvn_count.h"
#include "nvn_tex.h"
#include "nvn_mtl.h"
#include "nvn_pace.h"
#include "nvn_work.h"   // a frame's work for the hint and the guard (perf-1124 G2')
static _Atomic uint64_t t_sync_ns, t_acq_ns;   // the game's sync waits and acquire sleeps on any thread, never reset (nvn_work_own: taken out of the presenting thread's frame).
//   Per process, not per thread (12-08): Sword / Shield acquire on one thread and present on another, so a per-thread count left the acquire sleep in the frame's work (~26 ms)
#include "nvn_fstep.h"
#include "../native/vsync_period.h"   // (vp_tick_hz)
#include "../../host/front.h"
#include "nvn_dirty.h"
#include "vk_quirks.h"   // (Q_NVN_ASYNC: rq_on asks nvn_vk.c's table)
#include <mach/mach_time.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <TargetConditionals.h>
#include <unistd.h>
#include <sys/mman.h>
#include <errno.h>
#if TARGET_OS_OSX
#define DM_MEM_CAP_DEFAULT_GB 24
#else
#define DM_MEM_CAP_DEFAULT_GB 0
#endif
#include <pthread/qos.h>
#include <sys/resource.h>
#include <mach/thread_policy.h>
#include <assert.h>
#include <stdatomic.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>

#include "nvn_impl.h"
#include "nvn_obj.h"
#include "golden_rec.h"
#include "nvn_frame.h"

#define CTX(t) ((const tex_t *)(t))
__attribute__((weak)) int gr_nvn_submit(int n, const uint64_t *h);   // (the game renderer, DM_GR=2: its submissions, gr_rec.c)
// (from hle_nvn.c's submit counters, with the submit path)
static _Atomic uint64_t g_sub_wall_ns, g_sub_cpu_ns, g_sub_instr;   // Wall clock / this thread's CPU time / this thread's retired instruction count for submit (excluding present) (taken away per frame)
static _Atomic uint64_t g_cum_sub_instr, g_cum_sub_cpu_ns;   // Cumulative versions of the above (the "translation" summary row every 300 frames takes the difference; on a real device read through the log port: instructions per draw / submit CPU per frame)
extern int thread_selfcounts(int type, void *buf, size_t nbytes);   // This thread's cumulative {instructions, cycles} (libSystem private interface, present on both Mac and iOS)
static uint64_t thr_instr(void) { uint64_t c[2] = {0, 0}; thread_selfcounts(1, c, sizeof c); return c[0]; }
// Supplementary readings for the submit path (on a real device Metal 4 instruction count is -18% while submit CPU time is +49%; need to tell apart kernel mode, execution efficiency, or frequency throttling):
// this thread's cycle count (the second item of the same interface), kernel-mode CPU time (THREAD_BASIC_INFO), wall clock
static void thr_counts(uint64_t *instr, uint64_t *cyc) { uint64_t c[2] = {0, 0}; thread_selfcounts(1, c, sizeof c); *instr = c[0]; *cyc = c[1]; }
static uint64_t thr_sys_ns(void) {
    thread_basic_info_data_t bi; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT; mach_port_t me = mach_thread_self(); uint64_t r = 0;
    if (thread_info(me, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) == KERN_SUCCESS) r = (uint64_t)bi.system_time.seconds * 1000000000ull + (uint64_t)bi.system_time.microseconds * 1000ull;
    mach_port_deallocate(mach_task_self(), me); return r;
}
static _Atomic uint64_t g_cum_sub_cyc, g_cum_sub_sys_ns, g_cum_sub_wall_ns;
static int frame_rec(void);
static _Atomic uint64_t g_nvn_ns;   // Host time spent in submit / present this frame (replay encoding + present), used by the timing instrumentation

// (hle_nvn.c lines 302-303 before the split)
void rq_drain(void);   // the replay thread, below: wait until what is queued has been replayed
#include "nvn_rq.h"   // Faster rendering's queue (DM_NVN_ASYNC), with the registrations it carries in order

// (hle_nvn.c lines 692-697 before the split)
// Fence = "all commands previously submitted to the queue have completed": record the fence value of the most recent submit
void sync_fence_now(sync_t *s);
NVN(nvnQueueFenceSync, void, NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) { (void)q; (void)c; (void)f; sync_fence_now((sync_t *)s); }
// A sync object that was never fenced waits until timeout, as on a real device; a fenced one is released only after the GPU has actually completed up to that fence value
// A GPU-side wait on a sync: the host has a single Metal queue that executes submissions in order, so commands before the fence are always done first and nothing needs waiting. A sync not fenced yet (fenced later by another thread) is not waited for here; logged once
NVN(nvnQueueWaitSync, NVNboolean, NVNqueue *q, const NVNsync *s) { (void)q; static int once; if (!((const sync_t *)s)->fenced && !once++) LOG("[nvn] QueueWaitSync: the sync object has no fence yet, the host does not wait"); return 1; }

// (hle_nvn.c lines 701-747 before the split)
_Atomic uint64_t g_wait_sync_ns, g_wait_sync_n;   // DM_VK_PROF: the game thread's time in sync waits (GPU not done yet)
static _Atomic uint64_t g_st_sync_ns;   // the same, never reset (the long-frame log's per-frame differences)
static NVNsyncWaitResult sync_wait_(const sync_t *o, uint64_t timeout);
NVN(nvnSyncWait, NVNsyncWaitResult, const NVNsync *s, uint64_t timeout) {
    NVN_WHERE();
    const sync_t *o = (const sync_t *)s; uint64_t last = mtl_last_fence(), behind = o->fenced && o->fence <= last ? last - o->fence : 99;
    uint64_t t0 = now_ns(); NVNsyncWaitResult r = sync_wait_(o, timeout); uint64_t d = now_ns() - t0;
    if (timeout) { atomic_fetch_add(&g_wait_sync_ns, d); atomic_fetch_add(&g_wait_sync_n, 1); atomic_fetch_add(&g_st_sync_ns, d); t_sync_ns += d;
        // DM_VK_PROF: which submission the game waits for, counted back from the newest (0: the one it just submitted), and how long that took
        static int prof = -1; if (prof < 0) prof = getenv("DM_VK_PROF") != NULL;
        if (prof) {   // (and by the sync's kind: 1 a plain fence, 2 inside a command list, 3 an acquired image's previous present, 4 a game fence at its queue place; by caller)
            static uint64_t kn[5], kns[5], wn; static struct { uint64_t at, ns, n; } cw[16]; int fk = o->fenced >= 0 && o->fenced <= 4 ? o->fenced : 0; kn[fk]++; kns[fk] += d;
            uint64_t ra = (uint64_t)(uintptr_t)__builtin_return_address(0); for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main") && ra >= (uint64_t)(uintptr_t)g_mod[i].base) { ra -= (uint64_t)(uintptr_t)g_mod[i].base; break; }
            { int j = 0; while (j < 16 && cw[j].n && cw[j].at != ra) j++; if (j < 16) { cw[j].at = ra; cw[j].ns += d; cw[j].n++; } }
            if (++wn % 600 == 0) { LOG("[prof] sync waits by kind (n, ms each): plain %llu %.1f, in a list %llu %.1f, image's present %llu %.1f, game fence at its place %llu %.1f",
                (unsigned long long)kn[1], kn[1] ? kns[1] / 1e6 / kn[1] : 0, (unsigned long long)kn[2], kn[2] ? kns[2] / 1e6 / kn[2] : 0, (unsigned long long)kn[3], kn[3] ? kns[3] / 1e6 / kn[3] : 0, (unsigned long long)kn[4], kn[4] ? kns[4] / 1e6 / kn[4] : 0);
                for (int j = 0; j < 16 && cw[j].n; j++) LOG("[prof]   caller main+%#llx: %llu waits, %.1f ms each", (unsigned long long)cw[j].at, (unsigned long long)cw[j].n, cw[j].ns / 1e6 / cw[j].n);
                memset(kn, 0, sizeof kn); memset(kns, 0, sizeof kns); memset(cw, 0, sizeof cw); } }
        if (prof) { static uint64_t n, cnt[4], ns[4]; int k = behind > 2 ? 3 : (int)behind; cnt[k]++; ns[k] += d; static uint64_t inl, inl_ns; if (o->fenced == 2) { inl++; inl_ns += d; }
            if (++n % 600 == 0) { LOG("[prof] sync waits by submissions behind the newest: 0: %llu (%.1f ms each), 1: %llu (%.1f), 2: %llu (%.1f), more: %llu (%.1f); %d submissions a frame",
                (unsigned long long)cnt[0], cnt[0] ? ns[0] / 1e6 / cnt[0] : 0, (unsigned long long)cnt[1], cnt[1] ? ns[1] / 1e6 / cnt[1] : 0, (unsigned long long)cnt[2], cnt[2] ? ns[2] / 1e6 / cnt[2] : 0,
                (unsigned long long)cnt[3], cnt[3] ? ns[3] / 1e6 / cnt[3] : 0, 0); LOG("[prof] of them fenced inside a command list: %llu (%.1f ms each)", (unsigned long long)inl, inl ? inl_ns / 1e6 / inl : 0); inl = inl_ns = 0; memset(cnt, 0, sizeof cnt); memset(ns, 0, sizeof ns); } } }
    return r;
}
// ---------- Legends: Arceus: the fence lag without the overwrite (12-25; DM_NVN_LAG_SAFE=0: the plain lag as before) ----------
// The game keeps two copies of what it fills each frame (the ring objects of main+0x2abfe84 are made with a count of 2, the copy is frame & 1), so frame n + 1 is
//   written where frame n - 1 was. Its submitter (main+0x2ac2..., gr_api_arc3.c arc3_submit) waits for frame n - 1's fence, submits frame n, and only then lets the
//   next frame be built. The plain lag let that wait end a frame early: the next frame was written over the one the GPU was drawing. Here the submitter's wait is put
//   off, not shortened: frame n goes to the queue at once (the GPU has its next work ready), then frame n - 1's fence is waited for in full before the submitter says
//   it is done. Any other wait of the game is a full one. lag_step is the rule by itself (tests/t_lag_safe.c)
static _Thread_local int g_lag_site; static _Thread_local uint64_t g_lag_owed;
int nvn_lag_safe(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NVN_LAG_SAFE"); v = DM_PORT_ARCEUS && !(e && !strcmp(e, "0")); } return v; }
void nvn_lag_site(int on) { g_lag_site = on; }   // (the submitter's two waits, between on and off)
const char *nvn_vk_gpu_name(void) __attribute__((weak));   // (NULL before the device is made)
static int lag_gpu(const char *n) { return n && (strcasestr(n, "mali") || strcasestr(n, "immortalis") || strcasestr(n, "xclipse")); }   // (Arm's GPU, Samsung's own)
void nvn_lag_finish(void) {   // (before the submitter lets the next frame be written)
    uint64_t f = g_lag_owed; if (!f) return; g_lag_owed = 0; uint64_t t0 = now_ns(); mtl_wait(f, UINT64_MAX);
    // (12-31, a Mali and an Xclipse: a sync wait like the game's others, so no work of the frame's, nvn_work.h. There the GPU is mostly the limit, and with this wait in the work the performance
    //   hint would ask for faster cores to wait on. An Adreno keeps it in the work, as its clocks were tuned)
    static int cnt = -1; if (cnt < 0) cnt = lag_gpu(nvn_vk_gpu_name ? nvn_vk_gpu_name() : NULL);
    if (cnt) { uint64_t d = now_ns() - t0; atomic_fetch_add(&g_wait_sync_ns, d); atomic_fetch_add(&g_st_sync_ns, d); t_sync_ns += d; } }
// lag_step: how a wait for a fence is made: 0 in full, 1 a submission early (the plain lag), 2 put off (*owed: the newest fence put off)
static int lag_step(int lag, int at30, int safe, int site, uint64_t fence, uint64_t *owed) {
    if (!lag || at30) return 0;
    if (!safe) return 1;
    if (!site) return 0;
    if (fence > *owed) *owed = fence;
    return 2;
}
static int arc_at30(void);   // (below: Legends: Arceus held at 30 while playing: the fence lag is for 60 only)
static NVNsyncWaitResult sync_wait_(const sync_t *o, uint64_t timeout) {
    // 3: an acquired image's previous present (nvnWindowAcquireTexture, perf-1124 G1): the replay up to that present, then its fence; 4: a fence the game set with the
    //   replay on its own thread (sync_fence_now, G1'): the replay up to that fence's place, then the fence. Later work is not waited for in either
    if (o->fenced == 3 || o->fenced == 4) {
        uint64_t t0 = timeout ? now_ns() : 0, f = 0;
        if (!(o->fenced == 3 ? rq_present_fence(o->rq_pos, timeout, &f) : rq_sync_fence(o, timeout, &f))) return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;   // (a poll, or the time is up: the replay is not there yet)
        if (mtl_wait(f, 0)) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        uint64_t d = timeout ? now_ns() - t0 : 0, left = timeout == UINT64_MAX ? UINT64_MAX : timeout > d ? timeout - d : 0;
        return left && mtl_wait(f, left) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    if (timeout) rq_drain();   // (a wait with a timeout: what is queued comes first. A poll just reads: not fenced yet is not signalled)
    if (!o->fenced) return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    // DM_NVN_SYNC_LAG=<n> (experiment, off): a wait with a timeout is satisfied once the GPU has finished all but the last n submissions before its fence, so the
    //   game builds its next frame while the GPU still draws this one. Scarlet's field on the S25+ (12-06) waits on the fence of the frame it just submitted, 33 ms
    //   a frame: game, replay and GPU take turns, the GPU idles ~11 ms a frame at 75 % busy and its clock stays at 222 MHz of 832. Unsafe where the game rewrites
    //   memory the GPU still reads or reads back what the GPU wrote: a test switch only
    { static int64_t lag = -1; if (lag < 0) { const char *e = getenv("DM_NVN_SYNC_LAG"); lag = e ? atoll(e) : 0; if (lag < 0 || lag > 2) lag = 0; if (lag) LOG("[nvn] DM_NVN_SYNC_LAG=%lld: the game's fence waits end %lld submission(s) early (an experiment)", (long long)lag, (long long)lag); }
      int how = lag && timeout && o->fence != UINT64_MAX && o->fence > (uint64_t)lag ? lag_step((int)lag, arc_at30(), nvn_lag_safe(), g_lag_site, o->fence, &g_lag_owed) : 0;
      if (how == 2) { static int said; if (!said++) LOG("[nvn] the submitter's wait is put off until its frame is in the queue (DM_NVN_LAG_SAFE)");
          return mtl_wait(o->fence, 0) ? NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED : NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED; }
      if (how == 1) { uint64_t f = o->fence - (uint64_t)lag;
          if (mtl_wait(f, 0)) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
          return mtl_wait(f, timeout) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED; } }
    if (mtl_wait(o->fence, 0)) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    return mtl_wait(o->fence, timeout) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
}

// (hle_nvn.c lines 787-787 before the split)
NVN(nvnQueueFinish, void, NVNqueue *q) { NVN_WHERE(); (void)q; rq_drain(); mtl_finish(); }

// (hle_nvn.c lines 1220-1336 before the split)
// ---------- Lifecycle: dm_gfx_suspend (called before iOS goes to the background; equivalent to Switch suspend) ----------
// on=1: subsequent submits / presents block until on=0; before returning, wait for in-progress submit / present calls to exit and for all in-flight GPU work to complete (iOS requires no GPU work in the background).
static pthread_mutex_t g_susp_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_susp_cv = PTHREAD_COND_INITIALIZER;
static int g_susp, g_inflight_api;
__thread _Atomic int dm_host_work;   // see hle.h (defined here: the graphics unit tests compile this file but not hle_thread.c)
static void gfx_enter(void) { pthread_mutex_lock(&g_susp_mu); while (g_susp) pthread_cond_wait(&g_susp_cv, &g_susp_mu); g_inflight_api++; pthread_mutex_unlock(&g_susp_mu); dm_host_work++; }
static void gfx_leave(void) { dm_host_work--; pthread_mutex_lock(&g_susp_mu); g_inflight_api--; pthread_cond_broadcast(&g_susp_cv); pthread_mutex_unlock(&g_susp_mu); }
void dm_gfx_enter(void) { gfx_enter(); }   // the same gate for the Vulkan layer's submits and presents (dm/gfx/vk)
void dm_gfx_leave(void) { gfx_leave(); }
__attribute__((weak)) void dm_vk_drain(void) {}   // dm/gfx/vk/hle_vk.m: wait for the Vulkan layer's queue (the graphics unit tests do not link it)
void dm_gfx_suspend(int on) {
    pthread_mutex_lock(&g_susp_mu);
    g_susp = on != 0;
    if (on) while (g_inflight_api) pthread_cond_wait(&g_susp_cv, &g_susp_mu);
    else pthread_cond_broadcast(&g_susp_cv);
    pthread_mutex_unlock(&g_susp_mu);
    if (on) { dm_vk_drain(); mtl_drain(); LOG("[nvn] graphics suspended: in-flight GPU work drained"); } else LOG("[nvn] graphics resumed");   // the Vulkan queue first: presents on the NVN queue wait for its frames
}
// One submission at a time: the Metal replay keeps one command buffer and one upload batch for the submission in progress (nvn_mtl.m g_cb). Fire Emblem: Three Houses initializes two queues and
// submits on both from two threads; the second submission arrived while the first was replaying and the host stopped with "submit re-entered" at the ninth frame. NVN orders work on different queues only
// through syncs, so replaying the two queues' submissions in lock order is one valid order
static pthread_mutex_t g_sub_mu = PTHREAD_MUTEX_INITIALIZER;
// DM_NVN_ASYNC: the replay on a thread of its own: the queue is nvn_rq.h (included above, with the registrations it carries in order)
static void sub_run(NVNqueue *q, int n, const NVNcommandHandle *h);
// DM_NVN_ASYNC=1 on, 0 / off off; unset (Auto): on where it has been run (Adreno: a Galaxy S25+ went from 42 ms frames to a steady 33 at 30 fps, the replay's 28-33 ms
//   moved off the game's thread; Arm's own Mali driver; PowerVR and Xclipse since perf-1124 fix 3), off for other GPUs until it has been run there. Auto is the quirk
//   table's Q_NVN_ASYNC (vk_quirks.h; off for a game whose profile says nvn_async_never), asked from nvn_vk.c once its device exists (weak: a build without the Vulkan
//   replay has Auto off, as before)
int nvn_vk_quirk_default(int q) __attribute__((weak)); int nvn_vk_quirk_note(int q, int value, int from_env) __attribute__((weak));
static int rq_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NVN_ASYNC");
    // (Auto before the device exists: off for now, decided at a later call. The table answers -1 until then, and the game renderer's first submission (gr_rec.c
    //   grl_execute → nvn_rq_gr) comes before it: S25+ 11-30 Auto came out "off for this GPU" with DM_GR=2. Nothing was queued while off, so turning on later is safe)
    if (!(e && *e) && (!nvn_vk_quirk_default || nvn_vk_quirk_default(Q_NVN_ASYNC) < 0)) return 0;
    int autoon = !(e && *e) && nvn_vk_quirk_default && nvn_vk_quirk_default(Q_NVN_ASYNC) > 0;
    v = autoon || (e && *e && strcmp(e, "off") && strcmp(e, "0"));
#if DM_GAME_ENG_NVN_ASYNC_NEVER   // (profile engine_quirks nvn_async_never, Legends: Arceus: the game crashed at loading screens with it, Arceus-Native-Android#3; android_main.c drops the setting too.
    { const char *rr = getenv("DM_RENDERER"); int nat = rr && !strcmp(rr, "native"), expl = e && !strcmp(e, "1");
      if (!(nat && expl)) { v = 0; autoon = 0; } }   // (under the native renderer an explicit DM_NVN_ASYNC=1 is kept, for testing; Auto stays off)
    //   Q_NVN_ASYNC's default is off for it already; this also refuses the player's own setting: a crash workaround, not a GPU rule)
#endif
    if (nvn_vk_quirk_note) nvn_vk_quirk_note(Q_NVN_ASYNC, v, e && *e);
    LOG("[nvn] the replay %s (DM_NVN_ASYNC %s)", v ? "runs on its own thread" : "runs on the game's thread", e && *e ? e : autoon ? "Auto: on for this GPU" : "Auto: off for this GPU"); } return v; }
int nvn_rq_tid(void) { return atomic_load(&g_rq_tid); }
extern _Atomic uint64_t g_st_slot_ns, g_nvn_replay_work_ns;   // (nvn_vk.c: waits for a free submission slot, never reset; the replay thread's work for its last frame)
static nvn_replay_work g_rq_work;   // (replay thread only)
// The game renderer's submissions (DM_GR=2, gr_rec.c grl_execute) go into the same queue with the replay thread on: in order with the fences, the ID registrations
//   and the presents, and off the game's thread (S25+ 11-30: ~22 ms of a field frame recorded on it)
void gr_rq_run(const void *l, const void *nvn, uint64_t serial) __attribute__((weak));
int nvn_rq_gr(const void *l, const void *nvn, uint64_t serial);
int nvn_rq_gr(const void *l, const void *nvn, uint64_t serial) { if (!rq_on() || !gr_rq_run) return 0; rq_push((rq_item){ .kind = RQ_GR, .o = (void *)l, .q = (void *)nvn, .tag = serial }); return 1; }
// The game renderer's own descriptor registrations (dm/gfx/gr/gr_nvn.c, DM_GR=2): into the same queue, in order with its submissions, until the queue is its own too
void nvn_rq_reg_tex(int id, const tex_t *t, const view_t *v); void nvn_rq_reg_samp(int id, const samp_par *s);
void nvn_rq_reg_tex(int id, const tex_t *t, const view_t *v) { rq_reg_tex(id, t, v); }
void nvn_rq_reg_samp(int id, const samp_par *s) { rq_reg_samp(id, s); }
void nvn_rq_before_remap(void) { rq_before_remap(); }   // (hle_nvn.c: a sparse pool's MapVirtual)
static void rq_run(const rq_item *it) {   // (nvn_rq.h rq_main: on the replay thread)
    uint64_t w0 = now_ns(), s0 = atomic_load(&g_st_slot_ns);
    if (it->kind == RQ_SUBMIT) { g_rq_at = "submit"; sub_run((NVNqueue *)it->q, it->n, (const NVNcommandHandle *)it->h); free(it->h); }
    else if (it->kind == RQ_GR) { g_rq_at = "game renderer"; if (gr_rq_run) gr_rq_run(it->o, it->q, it->tag); }
    else if (it->kind == RQ_FENCE) { g_rq_at = "fence"; ((sync_t *)it->s)->fence = mtl_last_fence(); }
    if (it->kind != RQ_PRESENT) { nvn_replay_item(&g_rq_work, now_ns() - w0, atomic_load(&g_st_slot_ns) - s0); return; }
    atomic_store(&g_nvn_replay_work_ns, nvn_replay_present(&g_rq_work));   // (the frame's replay work, before its present reports it: nvn_vk.c mtl_present)
    { win_t *o = (win_t *)it->o; g_rq_at = "present"; gfx_enter(); GOLDEN_PRESENT(CTX(o->tex[it->idx]), it->crop); uint64_t t = mtl_present(CTX(o->tex[it->idx]), it->period, it->crop); o->ticket[it->idx] = t; gfx_leave(); }
}
// (nvn_rq.h rq_main, right after a present: the acquire's sync for that image waits for this. mtl_present sent the held frame first (DM_VK_FRAME_HOLD), and the
//   replay thread is the only one that submits, so this fence is already submitted: the wait never flushes held work from the game's thread)
static uint64_t rq_fence_now(void) { return mtl_last_fence(); }
// (nvn_rq.h rq_sync_fence: a fence the whole-frame hold keeps from the GPU until the next present. The Metal backend holds nothing)
__attribute__((weak)) int mtl_fence_held(uint64_t fence) { (void)fence; return 0; }
static int rq_fence_held(uint64_t f) { return mtl_fence_held(f); }
int nvn_on_replay_thread(void) { return g_rq_self; }   // (nvn_vk.c mtl_present: the replay thread's present does not sleep, perf-1124 G1')
int nvn_async_on(void) { return rq_on(); }
void rq_drain(void) { rq_drain_now(); }
// The game's sync waits: everything queued first, then the fence (as before perf-1124 G1'), by default in v0.99: waiting only as far as the sync's own fence lets the
//   game build the next frame while the replay still reads this one's memory, the in-place rewrite window (fable-cpu fix 3), and that has not been played on a phone.
//   The present no longer sleeps on the replay thread either way (DM_VK_PRESENT_SLEEP), so a drain waits for work, not for pacing. DM_NVN_SYNC_DRAIN=0: own fence only
static int sync_drain(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NVN_SYNC_DRAIN"); v = !(e && (!strcmp(e, "0") || !strcmp(e, "off")));
    if (rq_on()) LOG("[nvn] the game's sync waits: %s (DM_NVN_SYNC_DRAIN%s)", v ? "everything queued first, then the fence" : "as far as the sync's own fence, at its place in the replay queue",
                     v ? " unset; =0: own fence only" : "=0"); } return v; }
// DM_HINT_WORK=wall: the hint, the fps guard and the frame step get the time from one present to the next, sleeps and waits in it, as before perf-1124 G2'
//   (nvn_work.h); unset: the work alone. nvn_vk.c asks it too (its hint report)
int nvn_hint_wall(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_HINT_WORK"); v = e && !strcmp(e, "wall");
    LOG("[nvn] frame work for the performance hint and the fps guard: %s (DM_HINT_WORK%s)", v ? "the whole time between presents, sleeps and waits included"
        : "the game thread's own work without its acquire sleep and sync waits, or the replay thread's if longer", v ? "=wall" : " unset; =wall: the whole time between presents"); } return v; }
void sync_fence_now(sync_t *s) {   // this sync is signalled by what has been submitted so far: known once the queue has reached this point (UINT64_MAX until then: not signalled)
    if (rq_on() && !sync_drain()) { rq_push_fence(s); return; }   // (fenced 4: its place in the queue)
    s->fenced = 1;
    if (rq_on()) { s->fence = UINT64_MAX; rq_push((rq_item){ .kind = RQ_FENCE, .s = s }); } else s->fence = mtl_last_fence();
}
NVN(nvnQueueSubmitCommands, void, NVNqueue *q, int n, const NVNcommandHandle *h) {
    NVN_WHERE();
    if (gr_nvn_submit && gr_nvn_submit(n, (const uint64_t *)h)) { ((queue_t *)q)->submits++; return; }   // (the game renderer: in order with fences and presents through the replay queue)
    if (rq_on()) { uint64_t *c = malloc((size_t)(n ? n : 1) * sizeof *c); if (!c) die("replay queue allocation failed"); memcpy(c, h, (size_t)n * sizeof *c); rq_push((rq_item){ .kind = RQ_SUBMIT, .n = n, .h = c, .q = q }); return; }
    sub_run(q, n, h);
}
static void sub_run(NVNqueue *q, int n, const NVNcommandHandle *h) {
    gfx_enter();
    pthread_mutex_lock(&g_sub_mu);
    uint64_t t0 = now_ns(), c0 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID), i0, y0, s0 = thr_sys_ns(); thr_counts(&i0, &y0);
    ((queue_t *)q)->submits++;
    GOLDEN_SUB_BEGIN(n, h);
    mtl_sub_begin();
    nvn_ft_poll();
    mtl_sub_index((const uint64_t *)h, n);
    for (int i = 0; i < n; i++) { mtl_exec_rest((const uint64_t *)h + i + 1, n - i - 1); mtl_exec((const uint8_t *)h[i]); }
    mtl_exec_rest(NULL, 0);
    mtl_sub_commit();
    GOLDEN_SUB_END();
    pthread_mutex_unlock(&g_sub_mu);
    uint64_t dw = now_ns() - t0;
    atomic_fetch_add(&g_nvn_ns, dw); atomic_fetch_add(&g_sub_wall_ns, dw);
    uint64_t i1, y1; thr_counts(&i1, &y1); uint64_t dc = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - c0, di = i1 - i0;
    atomic_fetch_add(&g_cum_sub_cyc, y1 - y0); atomic_fetch_add(&g_cum_sub_sys_ns, thr_sys_ns() - s0); atomic_fetch_add(&g_cum_sub_wall_ns, dw);
    atomic_fetch_add(&g_sub_cpu_ns, dc); atomic_fetch_add(&g_cum_sub_cpu_ns, dc);
    atomic_fetch_add(&g_sub_instr, di); atomic_fetch_add(&g_cum_sub_instr, di);
    gfx_leave();
}

// (hle_nvn.c lines 1383-2104 before the split)
// ---------- Window / present ----------
#define WB(b) ((win_builder_t *)(b))
NVN(nvnWindowBuilderSetDefaults, void, NVNwindowBuilder *b) { NVNdevice *dev = WB(b)->dev; memset(b, 0, sizeof(win_builder_t)); WB(b)->dev = dev; WB(b)->interval = 1; }
NVN(nvnWindowBuilderSetDevice, void, NVNwindowBuilder *b, NVNdevice *d) { WB(b)->dev = d; }
NVN(nvnWindowBuilderSetNativeWindow, void, NVNwindowBuilder *b, NVNnativeWindow w) { WB(b)->native = w; }
NVN(nvnWindowBuilderSetTextures, void, NVNwindowBuilder *b, int n, NVNtexture *const *t) {
    if (n < 0 || n > 4) { LOG("[RED] WindowBuilderSetTextures count %d", n); n = n < 0 ? 0 : 4; }
    WB(b)->ntex = n; for (int i = 0; i < n; i++) WB(b)->tex[i] = t[i];
}
NVN(nvnWindowBuilderSetPresentInterval, void, NVNwindowBuilder *b, int v) { WB(b)->interval = v; }
NVN(nvnWindowInitialize, NVNboolean, NVNwindow *w, const NVNwindowBuilder *b) {
    const win_builder_t *s = (const win_builder_t *)b; win_t *o = (win_t *)w;
    memset(o, 0, sizeof *o); o->magic = MAGIC('W', 'I', 'N', 'D'); o->native = s->native; o->ntex = s->ntex; o->interval = s->interval;
    memcpy(o->tex, s->tex, sizeof o->tex);
    for (int i = 0; i < o->ntex; i++) if (o->tex[i]) mtl_xv_window_tex(CTX(o->tex[i])->serial);
    LOG("[nvn] WindowInitialize swap chain %d textures, interval %d, first %dx%d format %#x", o->ntex, o->interval,
        o->ntex ? (int)CTX(o->tex[0])->d.width : 0, o->ntex ? (int)CTX(o->tex[0])->d.height : 0, o->ntex ? CTX(o->tex[0])->d.format : 0);
    return 1;
}
// The interval the game reads back. With Sword / Shield's 60 fps patch the window runs at interval 1 while each frame is held 1 or 2 slots of 60 Hz (vstep_tick):
//   the game is told the hold in use (reported_hold), as the game itself sets 2 at 30 fps. The stadium crowd's flipbook flickered whenever a frame was held 2 slots
//   while the game read 1 (79 jumps in 160 frames); reading a fixed 2 cut that to 12, the frames then held 1 slot. DM_NVN_REPORT_INTERVAL=<n> (test): always n;
//   =0: the window's own interval, as before
static int reported_hold(void);
static int report_interval(int real) {
    static int r = -1; if (r < 0) { const char *e = getenv("DM_NVN_REPORT_INTERVAL"); r = e ? atoi(e) : 1000; }
    if (r > 0 && r < 1000) return r;
    int k = r == 1000 ? reported_hold() : 0; return k > 0 ? k : real;
}
NVN(nvnWindowGetPresentInterval, int, const NVNwindow *w) { return report_interval(((const win_t *)w)->interval); }   // Link's Awakening reads it back every frame
void dm_step_trace_interval(int v) __attribute__((weak));   // (hle_steptrace.c: DM_STEP_TRACE=1 keeps every interval the game sets)
NVN(nvnWindowSetPresentInterval, void, NVNwindow *w, int v) {   // (with the game's call site: the function that picks its frame rate, for a high-frame-rate patch)
    if (dm_step_trace_interval) dm_step_trace_interval(v);
    if (((win_t *)w)->interval != v) { void *lr = __builtin_return_address(0); module_t *m = module_of(lr);
        if (m) LOG("[nvn] the game sets present interval %d → %d (called from %s+%#llx)", ((win_t *)w)->interval, v, m->name, (unsigned long long)((uint8_t *)lr - m->base));
        else LOG("[nvn] the game sets present interval %d → %d", ((win_t *)w)->interval, v); }
    ((win_t *)w)->interval = v; }
NVN(nvnWindowSetCrop, void, NVNwindow *w, int x, int y, int ww, int hh) {
    win_t *o = (win_t *)w; int v[4] = {x, y, ww, hh};
    if (memcmp(o->crop, v, sizeof v)) LOG("[nvn] WindowCrop %d,%d %dx%d", x, y, ww, hh);
    memcpy(o->crop, v, sizeof v);
}
static void trow(uint64_t f, const char *name, double v);
static void set_time_constraint(uint64_t period_ns);
static void rt_comp_tick(uint64_t period_ns);
static double g_rt_comp_ms;   // Currently declared real-time computation amount (ms; 0 = not declared)
static double g_rt_period_ms;
static void sleep_until_ns(uint64_t dl);
static uint64_t present_period(const win_t *o);
static uint64_t rt_period_ns(const win_t *o, uint64_t period);
static int present_itv(const win_t *o);
__attribute__((weak)) void dm_main_yield_stats(uint64_t *n, uint64_t *ns) { *n = 0; *ns = 0; }   // The host's hle_thread.c provides the ground truth; 0 in graphics unit tests
__attribute__((weak)) uint32_t dm_guest_work_qos(unsigned *count) { if (count) *count = 0; return QOS_CLASS_UNSPECIFIED; }
__attribute__((weak)) void dm_yield_top(char *out, size_t n) { if (n) snprintf(out, n, "-"); }   // hle_thread.c: the threads that yielded most since the last call; none in graphics unit tests
__attribute__((weak)) void dm_thread_cpu(char *out, size_t n, double secs) { (void)secs; if (n) snprintf(out, n, "-"); }   // hle_thread.c: guest-thread CPU by Switch priority band since the last call
void mtl_res_stats(char *out, size_t n);
void mtl_barrier_stats(uint64_t *skip, uint64_t *full);
extern uint32_t mtl_present_qos(void);
static uint64_t g_frame;
static uint64_t g_acq_wait_ns, g_pq_wait_ns;   // Accumulated display-link wait / wait for the present queue to return inside acquire, recorded per frame at present (there can be several acquires within one frame)
static uint64_t g_fs_start, g_fs_wait;   // frame step (fstep_tick): when the first acquire after a present returned (the frame's start, 0 = none yet), and its pacing wait
uint64_t dm_nvn_frame_count(void) { return g_frame; }
extern uint64_t g_t0_ns;   // Host process start point (main.c; same base as the UIMSG timestamps)
NVN(nvnWindowAcquireTexture, NVNwindowAcquireTextureResult, NVNwindow *w, NVNsync *s, int *idx) {
    NVN_WHERE();
    win_t *o = (win_t *)w;
    *idx = o->ntex ? o->next++ % o->ntex : 0;
    // Vsync blocks here (real-device NVN: when all textures in the swapchain are waiting for display, wait for the next one to be released), not in present -- the game often calls present while holding a lock
    uint64_t at = *idx < 4 ? o->avail[*idx] : 0, now = dm_detclock_enabled() ? guest_ns() : now_ns(), wait = at > now ? at - now : 0, pace_ns = 0;
    if (!dm_detclock_enabled()) {   // Register the acquire thread as a time-constraint thread (no longer registered only when it "arrived early": it must also declare itself when it is constantly behind in the hot state)
        static uint64_t rt_period; uint64_t period = present_period(o), rtp = rt_period_ns(o, period);
        if (rtp && rt_period != rtp) { rt_period = rtp; set_time_constraint(rtp); }
        rt_comp_tick(rtp);
        uint64_t p0 = now_ns();
        if (mtl_link_active()) { if (!mtl_link_wait_tick(present_itv(o), period ? 2 * period : 33333333ull) && wait) sleep_until_ns(at); }   // DM_PRESENT_LINK: pacing fully follows the display link (wait for the present interval's display-link ticks when running fast, go immediately when behind); our own 60 Hz clock is only the fallback when no display-link tick arrives
        else if (wait) sleep_until_ns(at);
        pace_ns = now_ns() - p0; t_acq_ns += pace_ns;
    } else {   // DM_DETCLOCK_PACE=1 (used by the screenshot gate): while the guest clock advances per frame, each frame's wall clock is no shorter than one step -- frame count and in-game time are deterministic, and the background loading thread has at least one step of wall clock available per frame;
               // When the machine is fully loaded frames only get slower and the background only gets more wall clock, so the picture captured at "the Nth frame after the message" is independent of load
        static int pace = -1; static uint64_t step, last;
        if (pace < 0) { const char *e = getenv("DM_DETCLOCK_PACE"), *d = getenv("DM_DETCLOCK"); step = d ? strtoull(d, 0, 0) : 0; pace = e && atoi(e) && step; }
        if (pace) { if (last && now_ns() < last + step) sleep_until_ns(last + step); last = now_ns(); }
    }
    g_acq_wait_ns += wait; trow(g_frame, "@late_ms", wait ? (now_ns() - at) / 1e6 : 0);
    // The previous present of this texture has not yet been processed by the present thread (display cannot keep up, a whole swapchain round behind): wait for it to be returned, then hand it to the game to draw
    uint64_t tk = *idx < 4 ? o->ticket[*idx] : 0;
    if (tk) { uint64_t w0 = now_ns(); mtl_present_wait(tk); uint64_t d = now_ns() - w0; g_pq_wait_ns += d; t_acq_ns += d; }
    // The image is free once the work up to its own last present is done: with 2 images that is the frame before last, so the game builds the next frame while the GPU
    //   draws the last one, as on the console. Fenced with everything submitted so far, the game waited on its sync for the whole of the frame it had just submitted
    //   (Violet on a Galaxy S25+: 24.6 ms of each 43 ms frame, CPU and GPU taking turns). DM_NVN_ACQUIRE_FENCE=all: the old fence
    // With the replay on its own thread (Faster rendering) the same rule (perf-1124 G1): that present's place in the replay queue (pq_pos), and the wait goes as far as
    //   the replay passing it and the fence it had reached there (nvn_rq.h rq_present_fence, sync_wait_), not through work queued after it. Before, it fenced with
    //   everything submitted and drained the queue: game, replay and GPU in turn, "GPU sync 30.0" in each long 33 ms frame of Sword / Shield on the S25+.
    //   Sword / Shield and Scarlet / Violet; Legends: Arceus never runs the replay thread (nvn_async_never)
    { static int all = -1; if (all < 0) { const char *e = getenv("DM_NVN_ACQUIRE_FENCE"); all = e && !strcmp(e, "all");
          LOG("[nvn] the acquire's sync: %s (DM_NVN_ACQUIRE_FENCE%s)", all ? "everything submitted so far" : rq_on() ? "the image's previous present, at its place in the replay queue" : "the image's previous present",
              all ? "=all" : " unset; =all: everything submitted"); }
      if (s && !all && !rq_on() && *idx < 4 && o->pfence[*idx]) { ((sync_t *)s)->fenced = 1; ((sync_t *)s)->fence = o->pfence[*idx]; }
      else if (s && !all && rq_on() && *idx < 4 && o->pq_pos[*idx]) { sync_t *y = (sync_t *)s; y->fence = UINT64_MAX; y->rq_pos = o->pq_pos[*idx]; y->fenced = 3; }
      else if (s) sync_fence_now((sync_t *)s); }
    // (the swapchain texture is available once the work fenced above is done; an `if (0)` left here made the frame-start line below dead code)
    if (!g_fs_start) { g_fs_start = now_ns(); g_fs_wait = pace_ns; }   // the frame starts when the first acquire after a present returns: on a display-link tick when on time
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
}
// The older API (NVN 53, Super Mario 3D World + Bowser's Fury): the queue waits for the texture on the GPU and no sync object is handed out. The host replays in submission order, so later commands already come after earlier presents; the same as WindowAcquireTexture without a sync object
NVN(nvnQueueAcquireTexture, NVNqueueAcquireTextureResult, NVNqueue *q, NVNwindow *w, int *idx) {
    (void)q; return h_nvnWindowAcquireTexture(w, NULL, idx) == NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS ? (NVNqueueAcquireTextureResult)0 : (NVNqueueAcquireTextureResult)1;
}

// Frame boundary: on each present, print / write to disk the call count of each NVN function for this frame
static uint64_t g_prev[NVN_NFUNC];
static FILE *g_tsv;
static void dump_frame(void) {
    static int inited, nframes = 3, calls = 1;
    if (!inited) {
        inited = 1;
        const char *e = getenv("DM_NVN_FRAMES"); if (e) nframes = atoi(e);
        const char *c = getenv("DM_NVN_TSV_CALLS"); if (c) calls = atoi(c);   // 0 = write only the @ timing rows (pulling files from a real device has a size limit, and the call-count rows take about 2/3)
        const char *t = getenv("DM_NVN_TSV"); if (t && !(g_tsv = fopen(t, "w"))) LOG("[RED] cannot open %s", t);
        if (g_tsv) fprintf(g_tsv, "# kind: nvn-per-frame  value = call count when name is an NVN function name; names starting with @ are timing probes (ms / count)\nframe\tname\tvalue\n");
    }
    uint64_t total = 0; unsigned nfn = 0;
    char line[8192]; size_t o = 0; line[0] = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++) {
        uint64_t c = atomic_load(&nvn_slot[i].cnt), d = c - g_prev[i];
        g_prev[i] = c;
        if (!d) continue;
        total += d; nfn++;
        if (g_tsv && calls) fprintf(g_tsv, "%llu\t%s\t%llu\n", g_frame, nvn_names[i], d);
        if ((g_frame <= (uint64_t)nframes || g_frame % 300 == 0) && o < sizeof line - 96) o += snprintf(line + o, sizeof line - o, " %s=%llu", nvn_names[i] + 3, d);   // (and every 300th frame: which NVN calls the game still makes)
    }
    if (g_tsv) fflush(g_tsv);
    if (g_frame <= (uint64_t)nframes) LOG("[nvn] %s %llu: %u functions %llu calls |%s", g_frame ? "frame" : "init", g_frame, nfn, total, line);
    else if (g_frame % 300 == 0) LOG("[nvn] frame %llu: %u functions %llu calls%s%s", g_frame, nfn, total, nfn ? " |" : "", line);
    if (g_frame % 300 == 0 && g_frame && rq_on() && g_rq_order > 0) { pthread_mutex_lock(&g_rq_mu); uint64_t q = g_rq_reg_n, s = g_rq_reg_same; pthread_mutex_unlock(&g_rq_mu);
        LOG("[nvn] frame %llu: registrations through the replay queue %llu, left out as unchanged %llu (nvn_rq.h)", (unsigned long long)g_frame, (unsigned long long)q, (unsigned long long)s); }
    g_frame++; nvn_cs_dump();
    // Every 300 frames read resident memory and hand it to the graphics layer to print the memory readout line (mtl_mem_stat, low frequency, capped). Memory watchdog: when resident memory exceeds the cap, log a failure and exit on its own. On by default only on the Mac host (24 GB: runaway host memory
    // drags the whole machine into a kernel panic, which happened twice with other programs on the same machine), or set for tests with DM_MEM_CAP_GB=<integer>; the player's iOS app has no cap (exiting before the system kills it is pointless and only adds another kind of crash)
    if (g_frame % 300 == 0) { task_vm_info_data_t vi; mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &cnt) == KERN_SUCCESS) { unsigned long long mb = (unsigned long long)(vi.phys_footprint >> 20); void mtl_mem_stat(unsigned long long, unsigned long long); mtl_mem_stat(g_frame, mb);
            static long cap = -1; if (cap < 0) { const char *e = getenv("DM_MEM_CAP_GB"); cap = e ? atol(e) : DM_MEM_CAP_DEFAULT_GB; }
            if (cap > 0 && mb > (unsigned long long)cap * 1024) { LOG("[RED] memory watchdog: resident %llu MB over the limit of %ld GB (frame %llu), exiting", mb, cap, (unsigned long long)g_frame); _exit(86); } } }
    dm_guest_frame_tick();   // Deterministic guest clock (DM_DETCLOCK, host hle_os.c): each present advances a fixed step; a no-op when not enabled
}
// ---------- Timing instrumentation (per-frame rows written to DM_NVN_TSV: frame / @metric / value; every 300 frames a summary of p50 / p95 / max) ----------
#define TWIN 300
static double g_tw[6][TWIN]; static unsigned g_tn[6];
static double g_pres_iv[TWIN]; static unsigned g_presn;   // Present interval (ms; -1 = dropped by the system, 0 = no reading)
static double g_pres_exp[TWIN], g_pres_exp_last;   // how long that frame should have stayed on screen (ms, pres_expect_ms); the last one for slow_emit
// The hold (60 Hz vsyncs) each present was given, by present number. On-screen intervals are read 8 presents late, so each is judged against the holds of its own presents:
// with the frame step at 2 vsyncs every frame stays 33.3 ms, which is not a dropped frame
static uint8_t g_hold_ring[16];
static double pres_expect_ms(uint64_t n) {   // the interval between presents n - 1 and n shows frame n - 1: the display link holds it for its own present's hold, the Mac pacer spaces present n by n's, so the larger of the two
    int k = g_hold_ring[n % 16] > g_hold_ring[(n - 1) % 16] ? g_hold_ring[n % 16] : g_hold_ring[(n - 1) % 16];
    double held = (k ? k : 1) * 1000.0 / 60, tgt = 1000.0 / mtl_fps_target();   // at least one frame period of the target (33.3 ms when the game itself asks for 30)
    return held > tgt ? held : tgt;
}
__attribute__((weak)) double dm_brightness_now(void) { return -1; }
__attribute__((weak)) void dm_perf_present(double iv_ms) { (void)iv_ms; }   // Default (unit tests); strong definition in the host's diag.c: always-on performance record perf.txt
uint64_t dm_nvn_sub_cpu_ns(void) { return atomic_load(&g_cum_sub_cpu_ns); }   // Cumulative CPU nanoseconds of submit (excluding present)
__attribute__((weak)) int dm_thermal_now(void) { return -1; }   // Default (Mac); overridden by iOS front_ios.m   // default (Mac); the strong definition in the iOS front end front_ios.m overrides it
// Per-frame ring for the long-frame log (GPU time only arrives 8 frames late, so store first and judge later)
#define LFN 16
// (the waits inside the frame: the game's GPU sync waits, a free submission slot, the queue submissions, the swapchain image, the present queue; ms)
typedef struct { uint64_t f; double fr, nv, t_s, make_ms, up_mb, up_ms, w_sync, w_slot, w_sub, w_acq, w_pq, cpu, own, rw; unsigned pso, lib, up, rup; } lf_rec;   // own: the game thread's own work, rw: the replay thread's (G2')
static lf_rec g_lf[LFN];
__attribute__((weak)) void dm_longframe_note(const char *what) { LOG("[longframe] %s", what); }   // Default (graphics unit tests); the strong definition in the host's diag.c adds scene context and writes perf.txt
extern void mtl_create_ns(uint64_t *lib_ns, uint64_t *pso_ns); extern uint64_t mtl_upload_bytes(void); extern void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads);
static const char *const g_tname[6] = {"frame time", "frame work", "NVN submit+present", "GPU", "translation layer recording", "translation layer submit"};
static void tpush(int k, double v) { g_tw[k][g_tn[k]++ % TWIN] = v; }
// The calibration's CPU figure (dm_calib_window): the fps guard's frame work, the game thread's own work without its sync and acquire waits or the replay thread's,
//   whichever is longer. "frame work" (kind 1) still holds the pacer's wait, so on a phone capped at 30 or 40 it equals the frame time (S25+ 12-12: 25.0 of 25.0 ms at 40)
static double g_cw[TWIN]; static unsigned g_cwn;
// Thermal attribution (iOS DM_HEAT): per-frame GPU milliseconds are kept in a separate ring, taking the mean / p95 "since the last read" (at most the last HRN frames), without interfering with the timing summary's 300-frame window
#define HRN 1024
static double g_hr[HRN]; static uint64_t g_hn, g_hn_read;
// The GPU's average time per frame over the last n frames measured (ms; -1 when the driver gives no timestamps): android_main.c graphics_auto tells a GPU-bound
//   slowdown from a CPU-bound one with it (read from the log thread; a sample torn by the present thread only shifts the average a little)
double dm_gpu_avg_ms(int n) {
    uint64_t h = g_hn; if (!h || n <= 0) return -1; if ((uint64_t)n > h) n = (int)h; if (n > HRN) n = HRN;
    double s = 0; for (int i = 1; i <= n; i++) s += g_hr[(h - (uint64_t)i) % HRN];
    return s / n;
}
static int dcmp(const void *a, const void *b);
void nvn_gpu_recent(double *avg, double *p95, unsigned *n) {
    uint64_t hi = g_hn, lo = g_hn_read > hi ? hi : g_hn_read; if (hi - lo > HRN) lo = hi - HRN; g_hn_read = hi;
    unsigned c = (unsigned)(hi - lo); static double v[HRN]; double s = 0;
    for (unsigned i = 0; i < c; i++) { v[i] = g_hr[(lo + i) % HRN]; s += v[i]; }
    qsort(v, c, sizeof *v, dcmp); *n = c; *avg = c ? s / c : -1; *p95 = c ? v[(c * 95) / 100 < c ? (c * 95) / 100 : c - 1] : -1;
}
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
// Power over the window since the last summary, for the whole process: CPU energy (task_energy in nJ, Apple silicon), CPU time (100% = one core) and the share of it on performance cores,
// wakeups per second (interrupt / out of platform idle), GPU time per second (task_gpu_utilisation), thermal state, and the guest threads that yielded most (hle_thread.c);
// then render-target traffic per frame (attachment load / store bytes, passes that load and store everything, stores saved by DM_NVN_UNWRITTEN_DC) and guest-thread CPU by Switch priority
static void power_line(uint64_t frame) {
    static uint64_t pt, pe, pcpu, pp, piw, ppw, pg, pf, pld, pst, pfu, pudc; static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    task_power_info_v2_data_t pw; mach_msg_type_number_t n = TASK_POWER_INFO_V2_COUNT;
    if (task_info(mach_task_self(), TASK_POWER_INFO_V2, (task_info_t)&pw, &n) != KERN_SUCCESS) return;
    uint64_t t = now_ns(), cpu = (pw.cpu_energy.total_user + pw.cpu_energy.total_system) * tb.numer / tb.denom, p = pw.task_ptime * tb.numer / tb.denom;
#if defined(__arm64__)
    uint64_t e = pw.task_energy;
#else
    uint64_t e = 0;
#endif
    uint64_t iw = pw.cpu_energy.task_interrupt_wakeups, idw = pw.cpu_energy.task_platform_idle_wakeups, g = pw.gpu_energy.task_gpu_utilisation;
    if (pt && t > pt) { double s = (t - pt) / 1e9; char yt[192]; dm_yield_top(yt, sizeof yt);
        double nf = frame > pf ? (double)(frame - pf) : 1;   // per frame: the fair comparison when one build holds the frame rate better than another
        LOG("[nvn] power up to frame %llu: CPU energy %.2f W, %.1f mJ per frame (%.1f fps); CPU %.0f%% (100 = one core), %.0f%% of it on performance cores; wakeups %.0f/s (out of platform idle %.0f); GPU %.1f ms/s; thermal %d; top yielders: %s", frame,
            (e - pe) / 1e9 / s, (e - pe) / 1e6 / nf, nf / s, (cpu - pcpu) / 1e7 / s, cpu > pcpu ? 100.0 * (double)(p - pp) / (double)(cpu - pcpu) : 0, (iw - piw) / s, (idw - ppw) / s, (g - pg) / 1e6 / s, dm_thermal_now(), yt);
        char rs[400]; mtl_res_stats(rs, sizeof rs); static uint64_t pbs, pbf; uint64_t bs, bf; mtl_barrier_stats(&bs, &bf);
        uint64_t mtl_cut_count(void), mtl_blit_splits(void); void mtl_ubd_stats(uint64_t *, uint64_t *); static uint64_t pcut, pbsp, pud, puc; uint64_t cut = mtl_cut_count(), bsp = mtl_blit_splits(), ud, uc; mtl_ubd_stats(&ud, &uc);
        uint64_t ld, st, fu, udc = mtl_udc_saved_bytes(); mtl_bw(&ld, &st, &fu);
        LOG("[nvn] residency set up to frame %llu: %s; draw-pass entry barriers full %llu / saved %llu; split submits %llu; passes broken by copies / buffer updates %llu; in-pass uniform updates deferred %llu, passes ended to land them for a read %llu; "
            "attachments per frame load %.0f MB / store %.0f MB, load-all store-all passes %.0f, saved by not storing unwritten attachments %.1f MB", frame, rs, (unsigned long long)(bf - pbf), (unsigned long long)(bs - pbs),
            (unsigned long long)(cut - pcut), (unsigned long long)(bsp - pbsp), (unsigned long long)(ud - pud), (unsigned long long)(uc - puc),
            (ld - pld) / 1048576.0 / nf, (st - pst) / 1048576.0 / nf, (fu - pfu) / nf, (udc - pudc) / 1048576.0 / nf); pbs = bs; pbf = bf; pcut = cut; pbsp = bsp; pud = ud; puc = uc;
        char tc[400]; dm_thread_cpu(tc, sizeof tc, s);
        LOG("[nvn] threads up to frame %llu: CPU %s", frame, tc); }
    else { char yt[192], rs[400], tc[400]; dm_yield_top(yt, sizeof yt); mtl_res_stats(rs, sizeof rs); dm_thread_cpu(tc, sizeof tc, 1); }   // the first call only takes the baselines
    pt = t; pe = e; pcpu = cpu; pp = p; piw = iw; ppw = idw; pg = g; pf = frame; mtl_bw(&pld, &pst, &pfu); pudc = mtl_udc_saved_bytes();
}
static void tsummary(uint64_t frame) {
    char line[1024]; size_t o = 0;
    for (int k = 0; k < 6; k++) {
        unsigned n = g_tn[k] < TWIN ? g_tn[k] : TWIN; if (!n) continue;
        double v[TWIN]; memcpy(v, g_tw[k], n * sizeof *v); qsort(v, n, sizeof *v, dcmp);
        o += snprintf(line + o, sizeof line - o, " %s p50 %.2f / p95 %.2f / max %.2f ms (%u frames);", g_tname[k], v[n / 2], v[(n * 95) / 100 < n ? (n * 95) / 100 : n - 1], v[n - 1], n);
    }
    { extern int dm_ab_side(void) __attribute__((weak)); int ab = dm_ab_side ? dm_ab_side() : -1;   // (DM_AB: which side this window ran on; use a multiple of 300 frames)
      if (ab >= 0) LOG("[nvn] timing up to frame %llu (ab %d):%s", frame, ab, line); else LOG("[nvn] timing up to frame %llu:%s", frame, line); }
    {   // the performance calibration (android_main.c dm_calib_window, calib.h): this window's 90th percentiles of the CPU work, the GPU (-1: none) and the frame
        extern void dm_calib_window(double cpu, double gpu, double frame) __attribute__((weak));
        if (dm_calib_window) { double p90[4] = { -1, -1, -1, -1 };
            for (int k = 0; k < 4; k++) { unsigned n = g_tn[k] < TWIN ? g_tn[k] : TWIN; if (!n) continue; double v[TWIN]; memcpy(v, g_tw[k], n * sizeof *v); qsort(v, n, sizeof *v, dcmp); p90[k] = v[(n * 9) / 10 < n ? (n * 9) / 10 : n - 1]; }
            { unsigned n = g_cwn < TWIN ? g_cwn : TWIN; if (n) { double v[TWIN]; memcpy(v, g_cw, n * sizeof *v); qsort(v, n, sizeof *v, dcmp); p90[1] = v[(n * 9) / 10 < n ? (n * 9) / 10 : n - 1]; } }   // (the work without waits, g_cw)
            dm_calib_window(p90[1], p90[3], p90[0]); } }
    double tgt = 1000.0 / mtl_fps_target();   // milliseconds one frame should take: 16.7 at 60 fps, 33.3 when the game itself asks for 30 (the over-time / dropped-frame counts below use it)
    { unsigned n = g_tn[0] < TWIN ? g_tn[0] : TWIN, over = 0; double v[TWIN];   // frame interval gets its own line (M1 baseline): number of frames longer than one frame period in this window and p99
      if (n) { memcpy(v, g_tw[0], n * sizeof *v); qsort(v, n, sizeof *v, dcmp); for (unsigned i = 0; i < n; i++) over += v[i] > tgt;
        LOG("[nvn] frame interval up to frame %llu: >%.1fms %u / %u frames, p99 %.2f ms", frame, tgt, over, n, v[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1]); } }
    { unsigned n = g_presn < TWIN ? g_presn : TWIN, k = 0, drop = 0, discard = 0; double v[TWIN];   // on-screen present: dropped frame = on screen longer than its hold × 1.5 (pres_expect_ms) or discarded
      for (unsigned i = 0; i < n; i++) { double x = g_pres_iv[i]; if (x < 0) { drop++; discard++; } else if (x > 0) { v[k++] = x; drop += x > g_pres_exp[i] * 1.5; } }
      task_vm_info_data_t vi; mach_msg_type_number_t vc = TASK_VM_INFO_COUNT; double fp = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &vc) == KERN_SUCCESS ? vi.phys_footprint / 1048576.0 : -1;
      double br = dm_brightness_now();   // footprint / brightness are carried on the on-screen present row: does not depend on the tick-entry observation gate (camp runs have it too)
      if (k) { qsort(v, k, sizeof *v, dcmp); LOG("[nvn] on-screen up to frame %llu: %u frames, dropped %u (discarded %u), p99 %.2f ms; footprint %.0f MiB; brightness %.2f; thermal %d", frame, k + discard, drop, discard, v[(k * 99) / 100 < k ? (k * 99) / 100 : k - 1], fp, br, dm_thermal_now()); }
      g_presn = 0; }
    power_line(frame);
    { static uint64_t pi, pc, pd, pf; uint64_t ci = atomic_load(&g_cum_sub_instr), cc = atomic_load(&g_cum_sub_cpu_ns), ps_, dr_; mtl_stats(&ps_, &dr_);   // translation layer
      if (pf && frame > pf && dr_ > pd) LOG("[nvn] translation up to frame %llu: %.0f instructions per draw, submit per frame %.2f M instructions / CPU %.3f ms, %.0f draws per frame", frame,
          (double)(ci - pi) / (double)(dr_ - pd), (ci - pi) / 1e6 / (double)(frame - pf), (cc - pc) / 1e6 / (double)(frame - pf), (double)(dr_ - pd) / (double)(frame - pf));
      { static uint64_t py, pk, pw; uint64_t cy = atomic_load(&g_cum_sub_cyc), ck = atomic_load(&g_cum_sub_sys_ns), cw = atomic_load(&g_cum_sub_wall_ns);
        if (pf && frame > pf && ci > pi && cy > py) { double nf = (double)(frame - pf), cyc = (double)(cy - py), cpu = (double)(cc - pc);
          qos_class_t qc = QOS_CLASS_UNSPECIFIED; int rp = 0; pthread_get_qos_class_np(pthread_self(), &qc, &rp);
          uint64_t aw = 0, ag = 0; int an = 0; void mtl_alloc_stats(uint64_t *, uint64_t *, int *); mtl_alloc_stats(&aw, &ag, &an);
          static uint64_t pyn, pyns; uint64_t yn = 0, yns = 0; dm_main_yield_stats(&yn, &yns);
          LOG("[nvn] translation detail up to frame %llu: submit per frame %.2f M cycles (%.2f cycles per instruction), CPU %.3f ms of which kernel %.3f ms, wall clock %.3f ms; mean clock %.2f GHz (cycles / CPU time); this thread's QoS %#x; allocator pools %d, GPU waits so far %llu; real-time declared computation %.2f ms; main thread yields per frame %.0f / %.3f ms", frame,
              cyc / 1e6 / nf, cyc / (double)(ci - pi), cpu / 1e6 / nf, (double)(ck - pk) / 1e6 / nf, (double)(cw - pw) / 1e6 / nf, cpu > 0 ? cyc / cpu : 0, (unsigned)qc, an, (unsigned long long)aw, g_rt_comp_ms, (double)(yn - pyn) / nf, (double)(yns - pyns) / 1e6 / nf); pyn = yn; pyns = yns; }
        if (frame % 300 == 0) { unsigned wn = 0; uint32_t wq = dm_guest_work_qos(&wn); thread_extended_info_data_t xi; mach_msg_type_number_t xc = THREAD_EXTENDED_INFO_COUNT; int okx = thread_info(pthread_mach_thread_np(pthread_self()), THREAD_EXTENDED_INFO, (thread_info_t)&xi, &xc) == KERN_SUCCESS;
            thread_time_constraint_policy_data_t tp; mach_msg_type_number_t tc = THREAD_TIME_CONSTRAINT_POLICY_COUNT; boolean_t def = 0; int rt_live = thread_policy_get(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&tp, &tc, &def) == KERN_SUCCESS && !def;   // def = 1: the real-time policy is not in effect (never set / revoked)
            LOG("[nvn] thread policy: main thread real-time computation %.2f ms / period %.2f ms, real-time policy %s, current priority %d (base %d, policy %d); %u worker threads QoS %#x; present QoS %#x", g_rt_comp_ms, g_rt_period_ms, rt_live ? "in effect" : "not in effect", okx ? xi.pth_curpri : -1, okx ? xi.pth_priority : -1, okx ? xi.pth_policy : -1, wn, wq, mtl_present_qos()); }
        py = cy; pk = ck; pw = cw; }
      pi = ci; pc = cc; pd = dr_; pf = frame; }
    uint64_t up, re, fa, pr; mtl_pkg_stats(&up, &re); nvn_dirty_stats(&fa, &pr);
    LOG("[nvn] packaged textures: first uploads %llu, re-uploads on pool content change %llu; write-protection faults %llu, pages unprotected before host writes %llu; missed %llu (cumulative)", up, re, fa, pr, mtl_pkg_miss());
    memset(g_tn, 0, sizeof g_tn);
}
// DM_SLOWFRAME=1 (test switch, read over the log port on a real device): per-frame timings are first stored in a ring of the last 16 frames; dropped frames are judged 8 frames late (GPU / on-screen present times are back by then),
// and only for dropped frames is one line "[slowframe]\t<frame number>\t@<name>=<value>..." written to the log, plus one denominator line every 300 frames. No per-frame file is written: the log tee fsyncs every line, and writing line by line would disturb the readings
#define SRN 16
static struct { uint64_t f; int n; const char *k[64]; double v[64]; } g_sr[SRN];
static int g_slow = -1;
static int slow_on(void) { if (g_slow < 0) g_slow = getenv("DM_SLOWFRAME") != NULL; return g_slow; }
static int frame_rec(void) { return g_tsv || slow_on(); }
static void trow(uint64_t f, const char *name, double v) {
    if (g_tsv) fprintf(g_tsv, "%llu\t%s\t%.3f\n", f, name, v);
    if (slow_on()) { __typeof__(g_sr[0]) *r = &g_sr[f % SRN]; if (r->f != f) { r->f = f; r->n = 0; } if (r->n < 64) { r->k[r->n] = name; r->v[r->n++] = v; } }
}
static double srow(uint64_t f, const char *name, double dflt) {
    __typeof__(g_sr[0]) *r = &g_sr[f % SRN];
    if (r->f == f) for (int i = 0; i < r->n; i++) if (!strcmp(r->k[i], name)) return r->v[i];
    return dflt;
}
// Dropped-frame definition: on-screen present interval > the frame's hold (pres_expect_ms: 16.7 ms at 60 fps, 33.3 ms at 30 or with the frame step at 2 vsyncs) ×1.5 or −1; without a window (no on-screen present time) fall back to the present call interval
static void slow_emit(uint64_t f) {
    static uint64_t judged, slow;
    double pm = srow(f, "@presented_ms", 0), fr = srow(f, "@frame_ms", 0), lim = (g_pres_exp_last > 0 ? g_pres_exp_last : 1000.0 / mtl_fps_target()) * 1.5;   // called right after that frame's interval was recorded
    int has = mtl_has_window(), bad = has ? (pm > lim || pm < 0) : fr > lim;
    if (has ? pm != 0 : fr != 0) judged++;
    if (bad) {
        slow++;
        char b[4096]; size_t o = snprintf(b, sizeof b, "[slowframe]\t%llu", f);
        __typeof__(g_sr[0]) *r = &g_sr[f % SRN];
        for (int i = 0; i < r->n && o < sizeof b - 64; i++) o += snprintf(b + o, sizeof b - o, "\t%s=%.3f", r->k[i], r->v[i]);
        double m = 0; for (uint64_t p = f >= 3 ? f - 3 : 0; p < f; p++) { double x = srow(p, "@frame_ms", 0); if (x > m) m = x; }
        snprintf(b + o, sizeof b - o, "\t@prev3_max_frame_ms=%.3f", m);
        fprintf(stderr, "%s\n", b);
    }
    if (f % 300 == 0) fprintf(stderr, "[slowframe]\t#\tup to frame %llu\tjudged=%llu\tslow=%llu\tcriterion=%s\n", f, judged, slow, has ? "on-screen interval" : "present call interval (no window)");
}
// Declaration for the time-constraint (real-time) thread: period = present period, constraint = period, computation = the CPU time this thread actually needs per frame.
// The computation used to be hard-coded at 2 ms, while the game main thread (game logic + recording + submit replay) takes about 10 ms per frame when hot - a 5× gap between declared and actual:
// a real-time thread that exceeds its declared computation gets demoted by the system, and the performance controller also sets frequency from the declaration (this declaration is how the system learns the frame deadline and the workload).
// DM_RT_COMP=<ms> fixes the declaration; default auto = every 120 frames take the p90 of this thread's per-frame CPU time and re-declare if it differs from the declared value by > 15% (capped at 0.9 × period).
// DM_RT=0 leaves the acquire thread on the standard policy (its QoS only), for power A/B: the real-time declaration is how the performance controller learns the frame deadline, and it may hold the clock up for it
static int rt_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RT"); v = !(e && !strcmp(e, "0")); if (!v) LOG("[nvn] DM_RT=0: the present thread gets no time-constraint policy (QoS only)"); } return v; }
static void set_time_constraint_comp(uint64_t period_ns, uint64_t comp_ns) {
    if (!rt_on()) return;
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    if (comp_ns < 1000000ull) comp_ns = 1000000ull; if (comp_ns > period_ns * 9 / 10) comp_ns = period_ns * 9 / 10;
    thread_time_constraint_policy_data_t p = {
        .period = (uint32_t)(period_ns * tb.denom / tb.numer), .computation = (uint32_t)(comp_ns * tb.denom / tb.numer),
        .constraint = (uint32_t)(period_ns * tb.denom / tb.numer), .preemptible = 1};
    kern_return_t kr = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (kr == KERN_SUCCESS) { g_rt_comp_ms = comp_ns / 1e6; g_rt_period_ms = period_ns / 1e6; }
    LOG("[nvn] present thread time-constraint policy (period %.3f ms, computation %.3f ms) %s", period_ns / 1e6, comp_ns / 1e6, kr == KERN_SUCCESS ? "set" : "failed to set");
}
static int rt_comp_fixed_ms(void) { static int v = -2; if (v == -2) { const char *e = getenv("DM_RT_COMP"); v = e && *e && strcmp(e, "auto") ? atoi(e) : -1; } return v; }   // −1 = auto
// The fixed value, or in auto mode the computation declared so far (auto's starting value of 2 ms only the first time): a reset to 2 ms at each period change under-declared the thread until the next p90
static void set_time_constraint(uint64_t period_ns) { int f = rt_comp_fixed_ms(); set_time_constraint_comp(period_ns, f > 0 ? (uint64_t)f * 1000000ull : g_rt_comp_ms > 0 ? (uint64_t)(g_rt_comp_ms * 1e6) : 2000000ull); }
// Called every frame at acquire: records this thread's CPU time since the last call; in auto mode re-declares based on p90
static void rt_comp_tick(uint64_t period_ns) {
    if (rt_comp_fixed_ms() > 0 || !period_ns || !g_rt_comp_ms) return;
    static uint64_t last; static double win[120]; static int n;
    uint64_t c = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); if (!last) { last = c; return; }
    win[n++] = (double)(c - last) / 1e6; last = c;
    if (n < 120) return;
    double v[120]; memcpy(v, win, sizeof v); qsort(v, 120, sizeof *v, dcmp); n = 0;
    double p90 = v[107], comp = p90 * 1.25, cap = period_ns * 0.9 / 1e6; if (comp > cap) comp = cap; if (comp < 1) comp = 1;
    if (comp > g_rt_comp_ms * 1.15 || comp < g_rt_comp_ms * 0.85) set_time_constraint_comp(period_ns, (uint64_t)(comp * 1e6));
}
static void sleep_until_ns(uint64_t dl) {   // absolute time on the monotonic clock
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    uint64_t now = now_ns(); if (dl <= now) return;
    mach_wait_until(mach_absolute_time() + (dl - now) * tb.denom / tb.numer);
}
// Present is fixed at 60 Hz: the adaptive mechanism stepped down at frame 60 in 24/24 real-device logs and never came back up, so for this phase 60 fps is the hard floor.
// DM_PRESENT_HZ=0 (uncapped frame rate) serves only as an explicit performance profiling switch: some of the game's UI logic counts frames (with the same save, uncapped gives
// 4181 SaveIndicatorPanel entries and capped at 60 fps gives 0, which matches the ground truth), so uncapped is a semantically wrong way to run and must not be used as a criterion / cross-check / default. Unit tests set it directly with nvn_present_config
static int g_hz = -1, g_display_mode;
static _Atomic int g_game_itv = 1;   // when pacing by the game's interval, the interval the game currently sets (in game mode 2 = 30 fps; nvn_game_fps reports it to the graphics layer, which sets the display link from it)
void nvn_present_config(int hz, int display_mode) { g_hz = hz; g_display_mode = display_mode; }
static _Atomic uint64_t g_itv2_since;   // start of the game's current run of intervals >= 2 (now_ns; 0 = it is 1 now)
// The frame rate the game itself asks for: 30 in game mode when the present interval has been >= 2 for a full second (the display link follows at 30 Hz, mtl_fps_target), otherwise 60; back to 60 at once when the interval returns to 1. Intervals of 3 or more (20 fps or less) have no matching display-link mode and run at 30.
// The one-second hold: Mario 1.2.1 picks the interval from the previous frame's time (main+0xcfd24), setting 2 for the frame after a slow one and then 1 again (123 times in two minutes on an iPhone). Following that frame by frame would flap the display-link mode;
//   a single interval-2 frame is instead kept on screen for its own period by the display-link callback, and the next acquire waits as many ticks (mtl_link_wait_tick, nvn_mtl.m), without changing the mode
// Frame step (patch_nso.py FRAME_STEP: Tears of the Kingdom 1.4.3, Breath of the Wild 1.9.0): the game no longer picks an interval. The host hands it each frame's step in whole vsyncs
// (fstep_tick, nvn_fstep.h) and presents follow the hold k it decides with it
__attribute__((weak)) uint8_t *dm_fps_state;   // loader.c; graphics unit tests have no loader
__attribute__((weak)) void dm_fps_lock_tick(void) {}   // hle_fpslock.c: engine frame limits in game memory (Monster Hunter Rise); graphics unit tests have no host
__attribute__((weak)) void dm_res_scale_tick(void) {}   // hle_resscale.c: an engine's 3D render scale in game memory, capped by the front end (Pokémon Sword / Shield)
__attribute__((weak)) void dm_step_trace_present(uint64_t sync_ns, uint64_t acq_ns) { (void)sync_ns; (void)acq_ns; }   // hle_steptrace.c: DM_STEP_TRACE=1, Sword / Shield's own frame measure (S-0)
static int fps_step_cap(void) {
    if (!dm_fps_state) return 0;
    uint32_t b = __atomic_load_n((uint32_t *)dm_fps_state, __ATOMIC_RELAXED); float t; memcpy(&t, &b, sizeof t);
    return t <= 0 ? 0 : __atomic_load_n((uint32_t *)(dm_fps_state + 4), __ATOMIC_RELAXED) || t <= 30 ? 30 : 60;
}
static int fstep_on(void) { return fps_step_cap() != 0; }   // the host decides the steps in whole vsyncs
static nvn_fstep g_fs;   // present thread only
// A frame rate that was lost after ten good seconds is tried again a second later, without waiting for light frames (nvn_fstep.h: the phone's clocks went down with the longer frame)
_Atomic uint64_t g_nvn_step_wait;   // (the first of its two tries is with the picture as it was, and a try's own frames say nothing yet: the automatic resolution waits until then, ns, half a second at a time; nr_tex.c)
static void step_wait(const nvn_fstep *s) { atomic_store(&g_nvn_step_wait, s->once > 1 || s->trial ? now_ns() + 500000000ull : 0); }
static int step_noonce(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NVN_STEP_ONCE"); v = e && *e == '0';
    LOG("[nvn] a frame rate lost after ten good seconds: %s", v ? "back only once frames are light (DM_NVN_STEP_ONCE=0)" : "tried again after a second, with a smaller picture after two more (DM_NVN_STEP_ONCE=0: back only once frames are light)"); } return v; }
static _Atomic int g_fs_k;   // the hold presentation follows (0 = not decided yet)
// Shield's high frame rate (loader.c fps_patch, DM_FPS_TARGET): the same controller with slots of 1 / dm_step_hz, the step going into the game's own step word
__attribute__((weak)) int dm_step_hz; __attribute__((weak)) uint8_t *dm_step_word;   // graphics unit tests have no loader
static uint32_t *g_arc_step;   // Legends: Arceus's own frame time, once arc_step holds it (below)
__attribute__((weak)) int dm_fps_live;   // loader.c: the live target, 30 or 60 (0: not live); the menu changes it while playing
static int vstep_on(void) { return &dm_step_hz && dm_step_hz > 0 && &dm_step_word && dm_step_word && !dm_detclock_enabled(); }
static int live_fps(void) { return &dm_fps_live ? __atomic_load_n(&dm_fps_live, __ATOMIC_RELAXED) : 0; }
// the hold in use (report_interval): at 60 Hz slots only, where a slot is the Switch's own vsync and the hold is the interval the game would set itself
static int reported_hold(void) { return !vstep_on() ? 0 : dm_step_hz == 60 ? atomic_load(&g_fs_k) : dm_step_hz == 120 ? (atomic_load(&g_fs_k) + 1) / 2 : 0; }   // (120 Hz slots: in 60 Hz vsyncs)
// Sword / Shield's frame-rate cap in 120 Hz slots (android_main.c, DM_FPS_SLOTS=120): DM_FPS_CAP=40 holds 40 / 30 (3 / 4 slots), else 60 / 40 / 30 (2 / 3 / 4)
static int fps_cap40(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_FPS_CAP"); v = e && atoi(e) == 40; } return v; }
// Scarlet / Violet up to 60 (loader.c paldea_fps_patch, dm_dynfps): presentation paced in whole vsyncs of 60 Hz, and the game's step the time each frame took (dm_dyn_step)
__attribute__((weak)) void dm_lua_step_tick(int k);
__attribute__((weak)) int dm_dynfps; __attribute__((weak)) uint8_t *dm_dyn_step;   // graphics unit tests have no loader
static int dyn_on(void) { return &dm_dynfps && dm_dynfps; }
// The display link runs at 30 Hz at a 30 cap, except while the game fixes its own step at 1 (BotW's VFR override)
int nvn_game_fps(void) { int c = fps_step_cap(); if (c) return c == 30 && atomic_load(&g_fs_k) == 1 && fstep_on() ? 60 : c; uint64_t s = atomic_load(&g_itv2_since); return g_hz > 0 && !g_display_mode && s && now_ns() - s >= 1000000000ull ? 30 : 60; }
static void present_cfg(const win_t *o) {
    if (g_hz >= 0) return;
    // The interval mode comes from the game profile (present_interval, default game): whether frames follow the present interval the game sets depends on whether the game's logic counts frames, which differs per game. Environment variables override it, and can override the fixed 60 Hz.
    int scr = mtl_display_hz();
    const char *e = getenv("DM_PRESENT_HZ"); g_hz = e ? atoi(e) : vstep_on() ? dm_step_hz : 60;
    if (!g_hz) LOG("[nvn] [WARNING] DM_PRESENT_HZ=0: frame rate uncapped, frame pacing unlike the device, UI logic may drift (for profiling only, not for verdicts / cross-checks)");
    // Cut (intentional deviation from the original game's behavior): with DM_PRESENT_INTERVAL=display the present interval set by the game is not followed and one frame is presented per display-link tick,
    // with a fixed hard floor of 60 fps; the logic stays at 25 ticks, and the client's frame-counted UI logic is unaffected -
    // with the same save and the same input, the UI message streams of the two modes match message by message. Proof (before character select): r9 game / display 60 ×3 / display 120 ×2, 6 groups in total, uicmp consistent
    // (the save indicator is exempted as a timing race), and the timing differences of key messages are within game mode's own noise band; proof after entering a run is still missing, pending action script coverage
    const char *m = getenv("DM_PRESENT_INTERVAL"); g_display_mode = m ? !strcmp(m, "display") : DM_GAME_PRESENT_DISPLAY;
    LOG("[nvn] present tick %d Hz, interval mode %s (%s; present interval set by the game %d; %s)", g_hz, g_display_mode ? "display (one frame per tick, a cut)" : "game (original semantics)",
        m ? "DM_PRESENT_INTERVAL" : "game profile present_interval", o->interval, scr > 0 ? "window, fixed 60 Hz" : "no window, fixed 60 Hz");
}
static int present_itv(const win_t *o) { if (g_arc_step) return live_fps() == 30 ? 2 : 1;   // (Legends: Arceus, 30 / 60 live: arc_step)
    int c = fps_step_cap(), k = atomic_load(&g_fs_k); if (!c && (vstep_on() || dyn_on())) return k ? k : 1; return c ? (k && fstep_on() ? k : 60 / c) : g_display_mode ? 1 : o->interval > 0 ? o->interval : 1; }   // vsyncs per frame that presentation follows
static uint64_t present_period(const win_t *o) {
    present_cfg(o);
    // the slot rate set after the first present (Sword / Shield's 120 Hz slots: the fps patch lands after the title's first frames): the tick follows it, else a hold of
    //   3 / 4 slots was paced as 3 / 4 sixtieths (12-09 S25+: 40 / 30 shown as 20 / 15), and goes back to 60 while the patch is out. DM_PRESENT_HZ still wins
    { static int fixed = -1; if (fixed < 0) fixed = getenv("DM_PRESENT_HZ") != NULL;
      static int fed; int on = vstep_on(), hz = fixed ? g_hz : vp_tick_hz(g_hz, on ? dm_step_hz : 0, &fed);
      if (hz != g_hz) { LOG("[nvn] present tick %d -> %d Hz (%s)", g_hz, hz, on ? "the frame step's slots" : "the 60 fps patch is out"); g_hz = hz; } }
    int was = atomic_load(&g_game_itv), want = o->interval > 0 ? o->interval : 1;
    if (want != was) {
        atomic_store(&g_game_itv, want);
        if (want < 2) atomic_store(&g_itv2_since, 0);
        else if (was < 2) atomic_store(&g_itv2_since, now_ns() | 1);   // | 1: the start is never 0
    }
    int itv = present_itv(o), hz = g_hz;
    return hz > 0 ? (uint64_t)itv * 1000000000ull / (uint64_t)hz : 0;
}
// The period the acquire thread declares to the scheduler (set_time_constraint): the present period, except that a hold the frame step raised for late frames keeps the cap's deadline.
// Declaring the longer hold let the performance controller move the game to the efficiency cores at half the clock (TOTK on an iPhone: 3.4 → 1.5 GHz and 65% → 5% on performance
// cores within 10 frames of a step to 30), where 60 fps no longer fits and every trial back to it fails. A step the game fixes itself (BotW's VFR override) is declared as it is
static uint64_t rt_period_ns(const win_t *o, uint64_t period) {
    int c = fps_step_cap();
    if (!period || !c || !fstep_on() || __atomic_load_n((uint32_t *)(dm_fps_state + 0x24), __ATOMIC_RELAXED)) return period;
    int kmin = 60 / c;
    return present_itv(o) > kmin ? (uint64_t)kmin * 1000000000ull / (uint64_t)g_hz : period;
}
// Once per present, before this frame's period is taken: the time since the previous frame's start (shown) and the frame's cost decide this frame's hold and the next frame's step.
// Cost = max(CPU: the time between the frames' starts without the pacing wait, GPU: the latest finished frame's GPU time), in vsyncs
static void fstep_tick(const win_t *o) {
    static uint64_t prev, t0, v0, fixed_sum, held[FSTEP_MAX + 1]; static int nlog;
    const double v = 1e9 / 60;
    uint64_t st = g_fs_start ? g_fs_start : now_ns(), pw = g_fs_wait; g_fs_start = g_fs_wait = 0;
    double shown = prev ? (st - prev) / v : 0, gpu = 0; prev = st;
    for (uint64_t f = g_frame; f-- > 0 && g_frame - f <= 8;) { double g = mtl_gpu_ms(f); if (g >= 0) { gpu = g * 1e6 / v; break; } }
    double cpu = shown - pw / v, cost = cpu > gpu ? cpu : gpu;
    int c = fps_step_cap(), kmin = 60 / c, kmax = kmin >= 2 ? 2 : FSTEP_MAX, k0 = g_fs.k, kmin0 = g_fs.kmin;
    int fixed = (int)__atomic_load_n((uint32_t *)(dm_fps_state + 0x24), __ATOMIC_RELAXED);
    g_fs.noonce = step_noonce(); int n = nvn_fstep_next(&g_fs, shown, cost, kmin, kmax, fixed); step_wait(&g_fs);
    __atomic_store_n((uint32_t *)(dm_fps_state + 0x20), (uint32_t)n, __ATOMIC_RELAXED); atomic_store(&g_fs_k, g_fs.k);
    held[g_fs.k]++; if (fixed) fixed_sum += (uint64_t)n;   // the stubs count only the host's steps
    static int fixed_was, nfix;
    if (fixed != fixed_was && nfix < 40) { nfix++; if (fixed) LOG("[nvn] frame step: the game fixes its own step at %d vsyncs at present %llu", fixed, (unsigned long long)o->presents); else LOG("[nvn] frame step: the game hands the step back to the host at present %llu", (unsigned long long)o->presents); }
    fixed_was = fixed;
    if (k0 && g_fs.k != k0 && nlog < 40)
        LOG("[nvn] frame step: hold %d → %d vsyncs at present %llu (%s; cost %.2f vsyncs, GPU %.2f)%s", k0, g_fs.k, (unsigned long long)o->presents,
            fixed ? "the game's own step" : kmin0 > FSTEP_MAX ? "the game's own step ended" : kmin != kmin0 ? "the cap changed" : g_fs.k > k0 ? "3 late frames" : "trial", cost, gpu, ++nlog == 40 ? "; further changes only counted below" : "");
    if (o->presents % 1800 == 0) {   // game time against real time (1.000 = normal speed; lower when a device cannot hold 20 fps or after long stalls)
        uint64_t vs = __atomic_load_n((uint64_t *)(dm_fps_state + 0x30), __ATOMIC_RELAXED) + fixed_sum, t = now_ns();
        if (t0) LOG("[nvn] frame step: game time %.2f s in %.2f s (%.3f of real time); held 1 / 2 / 3 vsyncs %llu / %llu / %llu frames, %llu late, %llu vsyncs paid back, %.0f dropped, %llu up / %llu down (%llu failed trials)",
                    (vs - v0) / 60.0, (t - t0) / 1e9, (vs - v0) / 60.0 / ((t - t0) / 1e9), (unsigned long long)held[1], (unsigned long long)held[2], (unsigned long long)held[3],
                    (unsigned long long)g_fs.late, (unsigned long long)g_fs.paid, g_fs.dropped, (unsigned long long)g_fs.ups, (unsigned long long)g_fs.downs, (unsigned long long)g_fs.failed);
        t0 = t; v0 = vs; memset(held, 0, sizeof held);
    }
}
// A frame that keeps its slot is held 1 slot and the game steps 1 slot; when frames run late the hold steps up (60 → 30 → 20 fps at 60) and the game steps as many slots
static nvn_fstep g_vs;   // present thread only
_Atomic int dm_fps_dyn;   // frame rate Dynamic: the game step follows the hold (android_main.c sets it at start and when the menu changes the frame rate)
static void vstep_tick(const win_t *o) {
    static uint64_t prev, held[FSTEP_SLOTS_MAX + 1]; static int nlog;
    const double v = 1e9 / dm_step_hz;
    uint64_t st = g_fs_start ? g_fs_start : now_ns(), pw = g_fs_wait; g_fs_start = g_fs_wait = 0;
    double shown = prev ? (st - prev) / v : 0, gpu = 0; prev = st;
    for (uint64_t f = g_frame; f-- > 0 && g_frame - f <= 8;) { double g = mtl_gpu_ms(f); if (g >= 0) { gpu = g * 1e6 / v; break; } }
    double cpu = shown - pw / v;
    // the game's own work for the last frame (present return to the next present: its code and submissions, not the pacing wait). The wait for the slot is taken in
    //   present here, not in acquire, so shown - pw counted it as cost: at 2 slots the cost read 2 slots forever and 60 fps never came back after a slow start
    //   (Sword on a Galaxy S25+: 3 ms of work a frame, held at 30 fps for the whole run)
    { extern _Atomic uint64_t g_nvn_game_work_ns; double w = atomic_load(&g_nvn_game_work_ns) / v; if (w > 0 && w < cpu) cpu = w; }
    double cost = cpu > gpu ? cpu : gpu;
    // at most 2 slots: 30 fps is the floor, 60 when frames fit (a 3-slot hold, 20 fps, swung the picture between 20 and 60). The live target 30 holds every frame 2
    // 120 Hz slots (Sword / Shield on a 120 Hz screen, 12-09: at most 40 fps by default, 60 for the phones that hold it): 2 / 3 / 4 slots = 60 / 40 / 30, each shown
    //   evenly on the 120 Hz display; the step follows the hold (Dynamic), so the world keeps its real speed at each
    int s120 = dm_step_hz == 120, kmin = s120 ? (live_fps() == 30 ? 4 : fps_cap40() ? 3 : 2) : live_fps() == 30 ? 2 : 1, kmax = s120 ? 4 : 2;
    g_vs.noonce = step_noonce(); int k0 = g_vs.k, n = nvn_fstep_next(&g_vs, shown, cost, kmin, kmax, 0);
    step_wait(&g_vs);
    // The game's step: the 60 FPS mod's (Fl4sh's pchtxt for Sword / Shield 1.3.2, loader.c fps_patch), and nothing else: the interval-2 entry of the game's
    //   frame-time table holds one constant step, 1 / fps (16.67 ms; 33.33 ms while the live rate is 30), written when it changes; the rest of the table stays
    //   the game's own. The world and its animations move by the same step every frame (a step that followed real time, v0.73, moved them by 1-2-3 slots:
    //   the player's run swung between two poses, #190, and fast objects skipped collisions, #187). A phone that cannot hold the rate plays slower, as with the
    //   mod. Presentation still holds frames 1 or 2 slots (above), so they are shown evenly
    // Frame rate Dynamic (dm_fps_dyn): the step follows the hold, 1 slot at 60, 2 at 30, so the world moves at its real speed whichever the phone holds (a constant
    //   1 / 60 at a 2-slot hold walked the player at half speed, S25+ 2026-11-20). The hold changes only after 3 late frames or a 30-frame trial, never frame by frame,
    //   so the step does not swing between frames (the pose swing of the real-time step, #190)
    int mult = s120 ? (live_fps() == 30 ? 4 : atomic_load(&dm_fps_dyn) && g_vs.k >= 2 && g_vs.k <= 4 ? g_vs.k : 2)
                    : live_fps() == 30 && dm_step_hz == 60 ? 2 : atomic_load(&dm_fps_dyn) && dm_step_hz == 60 && g_vs.k >= 1 && g_vs.k <= 2 ? g_vs.k : 1;
    uint32_t ns = (uint32_t)((1000000000ull * (uint64_t)mult + (uint64_t)dm_step_hz - 1) / (uint64_t)dm_step_hz);
    { static uint32_t last; if (ns != last) { dm_guest_write_prepare(dm_step_word, 4); __atomic_store_n((uint32_t *)dm_step_word, ns, __ATOMIC_RELAXED); last = ns;
          LOG("[nvn] game step: %.2f ms a frame%s", ns / 1e6, atomic_load(&dm_fps_dyn) ? " (Dynamic: the step follows the hold)" : ", as the 60 FPS mod"); } }
    atomic_store(&g_fs_k, g_vs.k); held[g_vs.k]++;
    if (k0 && g_vs.k != k0 && nlog < 40) LOG("[nvn] frame step: hold %d → %d slots of %.2f ms at present %llu (cost %.2f slots, GPU %.2f)%s", k0, g_vs.k, v / 1e6,
                                             (unsigned long long)o->presents, cost, gpu, ++nlog == 40 ? "; further changes not logged" : g_vs.grace == FSTEP_GRACE ? ", tried without waiting for light frames" : "");
    if (o->presents % 1800 == 0) { LOG("[nvn] frame step: held 1 / 2 / 3 / 4 slots of %.2f ms %llu / %llu / %llu / %llu frames, %llu late", v / 1e6, (unsigned long long)held[1], (unsigned long long)held[2],
                                       (unsigned long long)held[3], (unsigned long long)held[4], (unsigned long long)g_vs.late); memset(held, 0, sizeof held); }
}
// Scarlet / Violet at up to 60: the same controller as vstep_tick: 2 vsyncs (30 fps) while frames do not fit in one, 1 (60 fps) after a run that fits, never 3.
//   Frames steady at 30 rather than swinging between 24 and 50 as each one finished. The game's next step is the hold it is shown for (paldea_fps.h): 16.67 ms at 1,
//   the game's own 33.33 ms at 2 (and before the first hold), so the world moves at real speed at 60 and at 30; the hold changes only after late frames or a trial
//   run, never frame by frame, so the step does not swing between frames
static void dyn_tick(const win_t *o) {
    static uint64_t prev; static nvn_fstep vs; static int nlog;
    const double v = 1e9 / 60;
    uint64_t st = g_fs_start ? g_fs_start : now_ns(), pw = g_fs_wait; g_fs_start = g_fs_wait = 0;
    double shown = prev ? (st - prev) / v : 0, gpu = 0; prev = st;
    for (uint64_t f = g_frame; f-- > 0 && g_frame - f <= 8;) { double g = mtl_gpu_ms(f); if (g >= 0) { gpu = g * 1e6 / v; break; } }
    double cpu = shown - pw / v;
    { extern _Atomic uint64_t g_nvn_game_work_ns; double w = atomic_load(&g_nvn_game_work_ns) / v; if (w > 0 && w < cpu) cpu = w; }
    double cost = cpu > gpu ? cpu : gpu;
    vs.noonce = step_noonce(); int k0 = vs.k; nvn_fstep_next(&vs, shown, cost, 1, 2, 0); step_wait(&vs);
    atomic_store(&g_fs_k, vs.k);
    if (&dm_dyn_step && dm_dyn_step) { static uint64_t last; uint64_t ns = vs.k == 1 ? 16666667ull : 33333334ull;   // (the game's frame-time table entry, u64 ns)
        if (&dm_lua_step_tick) dm_lua_step_tick(vs.k);   // (Scarlet / Violet's Lua movement steps follow it: hle_oodle.c)
        if (ns != last) { dm_guest_write_prepare(dm_dyn_step, 8); __atomic_store_n((uint64_t *)dm_dyn_step, ns, __ATOMIC_RELAXED); last = ns;
            LOG("[nvn] game step: %.2f ms a frame (the hold it is shown for)", ns / 1e6); } }
    if (k0 && vs.k != k0 && nlog < 40) LOG("[nvn] dynamic fps: %d fps at present %llu (cost %.2f slots of 16.67 ms, GPU %.2f)%s", 60 / vs.k, (unsigned long long)o->presents, cost, gpu, ++nlog == 40 ? "; further changes not logged" : vs.grace == FSTEP_GRACE ? ", tried without waiting for light frames" : "");
}
// Legends: Arceus at 60 fps (DM_FPS_TARGET=60; the in-game menu): the game advances its logic by a frame time it keeps in its data at main+0x397e8d8, in nanoseconds
//   (33,333,334: 1/30 s), and asks NVN for present interval 2. The community's "60 FPS Regular Game Speed" cheat for 1.1.1 does the same two things as here: it skips
//   the interval-2 call (main+0x2aa2780; here the present interval is not followed instead, android_main.c DM_PRESENT_INTERVAL=display) and writes 16,666,667 there.
//   Here the frame time written is the time each frame really took, in whole refreshes of 60 Hz: 16,666,667 ns for one, the game's own 33,333,334 (never more) for two
//   or more, so the game keeps to real time when a frame comes late. Only for the 1.1.1 main build holding 33,333,334 there, in memory it may write; otherwise nothing
//   Since 12-24 at every start, so the menu's 30 / 60, Battery saver and the idle rate switch it while playing (dm_fps_live; it was read once at the start;
//   heat does not: only Sword / Shield's build lowers 60 to 30 on a hot phone, android_main.c heat_fps_hold): live 30 holds every
//   frame two refreshes (present_itv) and the game's step is its own again. DM_FPS_LIVE=0: only at a start with 60, as before
int dm_photo_step_hold(void) __attribute__((weak));   // photo.c: the world paused
static int arc_at30(void) { return g_arc_step && live_fps() == 30; }
static void arc_step(uint64_t frame_ns) {
    static int init; if (!init) { init = 1;
        const char *e = getenv("DM_FPS_TARGET"), *lv = getenv("DM_FPS_LIVE"); int at60 = e && atoi(e) >= 60, live = DM_PORT_ARCEUS && !(lv && !strcmp(lv, "0"));
        if (!at60 && !live) return;
        module_t *m = NULL; for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) m = &g_mod[i];
        if (!m || strncasecmp(m->build_id, "aee8f150dda1b5a838806e1a5ea6827a", 32) || m->size < 0x397e8dc) {   // (the build id may come in capitals)
            LOG("[RED] 60 fps: not Legends: Arceus 1.1.1's main (build %s): the game's frame time left alone", m ? m->build_id : "-"); return; }
        // Fl4sh's Dynamic FPS mod (a .pchtxt in the mods folder) sets the same frame time from its own timer, and presents every refresh (MOV W1, #1 at +0x2aa278c):
        //   with it in, the frame time is left to the mod
        if (*(uint32_t *)(m->base + 0x2aa278c) == 0x52800021u) { LOG("60 fps: the Dynamic FPS mod is in: the game's frame time is left to it"); return; }
        uint32_t *t = (uint32_t *)(m->base + 0x397e8d8);
        if (*t != 33333334u) { LOG("[RED] 60 fps: the game's frame time is %u ns here, not 33333334: left alone, the game stays at 30", *t); return; }
        int w = 0; FILE *f = fopen("/proc/self/maps", "r"); char ln[512];   // (writable where it is: a write to a read-only page would close the game)
        if (f) { while (fgets(ln, sizeof ln, f)) { unsigned long lo, hi; char pm[8];
            if (sscanf(ln, "%lx-%lx %7s", &lo, &hi, pm) == 3 && (uintptr_t)t >= lo && (uintptr_t)t + 4 <= hi) { w = pm[1] == 'w'; break; } } fclose(f); }
        if (!w) { LOG("[RED] 60 fps: the game's frame time is in memory that is not writable: left alone"); return; }
        if (live) __atomic_store_n(&dm_fps_live, at60 ? 60 : 30, __ATOMIC_RELAXED);
        g_arc_step = t; if (live) LOG("frame rate: live, now %d (the menu switches 30 / 60 at once)", at60 ? 60 : 30);
        LOG("60 fps: the game's frame time follows the time each frame takes (16.7 ms, or 33.3 ms for a late frame)"); }
    if (!g_arc_step || !frame_ns) return;
    if (dm_photo_step_hold && dm_photo_step_hold()) return;   // (photo mode's pause, photo.c: the frame time is its own meanwhile; written again once it lets go)
    *g_arc_step = frame_ns >= 25000000ull || live_fps() == 30 ? 33333334u : 16666667u;   // (25 ms: halfway between one refresh and two)
}
// ---------- Loading screens (fable-loads.md L1 / I1) ----------
// A load told by the picture (load_detect.h: reads of 8 MB/s or more with under 60 draws in each of the last 15 presents, over at the first present with 60 or
//   more), judged at every present and by android_main.c's 500 ms poll (a frozen picture). dm_loading() is what the rest asks: android_main.c's load hint,
//   report, profile and boost, touch_menu.c's scans, nvn_vk.c's upload-ahead budget in a load
#include "load_detect.h"
extern _Atomic uint64_t dm_fs_read_bytes __attribute__((weak));   // (host hle_fs.c: bytes the game has read; none in graphics unit tests)
__attribute__((weak)) void dm_touch_scan_stats(uint64_t *n, uint64_t *ns) { *n = *ns = 0; }   // (touch_menu.c: all-memory scans and their time)
__attribute__((weak)) void mtl_pso_stats(uint64_t *draw, uint64_t *bg) { *draw = *bg = 0; }   // (nvn_vk.c: pipelines built by draws / in the background)
__attribute__((weak)) void mtl_pre_stats(uint64_t *budget, uint64_t *queue) { *budget = *queue = 0; }   // (nvn_vk.c: textures left to their first use)
__attribute__((weak)) uint64_t mtl_prewarm_play_n(void) { return 0; }   // (nvn_vk.c: list pipelines the start-up prewarm handled while the game ran; a stamped start, perf-1124 S3, holds nothing, so its prewarm goes on through the first loads)
__attribute__((weak)) void mtl_upload_fg_stats(uint64_t *n, uint64_t *ns) { *n = *ns = 0; }   // (nvn_vk.c: uploads the drawing threads waited for)
static load_det g_ld; static pthread_mutex_t g_ld_mu = PTHREAD_MUTEX_INITIALIZER; static _Atomic int g_ld_on; static _Atomic uint64_t g_ld_since, g_ld_n; static _Atomic int g_ld_bare = 1;   // (g_ld_bare: the last picture had next to no scene in it, LP_BARE)
int dm_loading(void) { return atomic_load(&g_ld_on); }
uint64_t dm_loading_since(void) { return atomic_load(&g_ld_since); }   // (CLOCK_MONOTONIC ns, 0 before the first load)
uint64_t dm_loading_count(void) { return atomic_load(&g_ld_n); }      // loads seen so far (a poll that missed a short one sees this move)
static uint64_t dm_fs_read_bytes_now(void) { return &dm_fs_read_bytes ? atomic_load(&dm_fs_read_bytes) : 0; }
static uint64_t ld_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
// What one load cost (I1's corrected report), summed over its presents and printed when it ends
static struct { uint64_t t0, frames, sync0, psod0, psob0, pspw0, scans0, scan_ns0, preb0, preq0, up0, upns0; double work_ms, own_ms, acq_ms; } g_ls;
static void ld_change(int r, uint64_t t) {
    if (r > 0) { memset(&g_ls, 0, sizeof g_ls); g_ls.t0 = t; g_ls.sync0 = atomic_load(&g_st_sync_ns); mtl_pso_stats(&g_ls.psod0, &g_ls.psob0); g_ls.pspw0 = mtl_prewarm_play_n();
        dm_touch_scan_stats(&g_ls.scans0, &g_ls.scan_ns0); mtl_pre_stats(&g_ls.preb0, &g_ls.preq0); mtl_upload_fg_stats(&g_ls.up0, &g_ls.upns0);
        atomic_store(&g_ld_since, t); atomic_fetch_add(&g_ld_n, 1); atomic_store(&g_ld_on, 1);
        LOG("[load] a loading screen (the game reads %.0f MB/s, under %d draws in each of the last %d presents)", load_det_rate(&g_ld, t, dm_fs_read_bytes_now()), LD_DRAWS, LD_PRESENTS); }
    else if (r < 0) { atomic_store(&g_ld_on, 0);
        uint64_t pd, pb, sc, scn, qb, qq, un, uns; mtl_pso_stats(&pd, &pb); dm_touch_scan_stats(&sc, &scn); mtl_pre_stats(&qb, &qq); mtl_upload_fg_stats(&un, &uns);
        LOG("[load] over after %.2f s: %llu frames presented, frame work %.1f ms on average (the game thread's own %.1f), %.2f s slept in the image acquire (the pacing), %.2f s in GPU sync waits; "
            "texture uploads the drawing threads waited for %llu, %.0f ms; textures left to their first use %llu (budget) + %llu (queue full); pipelines built %llu by draws + %llu in the background + %llu by the start-up prewarm; "
            "all-memory touch scans %llu, %.0f ms", (t - g_ls.t0) / 1e9, (unsigned long long)g_ls.frames, g_ls.frames ? g_ls.work_ms / g_ls.frames : 0, g_ls.frames ? g_ls.own_ms / g_ls.frames : 0, g_ls.acq_ms / 1e3,
            (atomic_load(&g_st_sync_ns) - g_ls.sync0) / 1e9, (unsigned long long)(un - g_ls.up0), (uns - g_ls.upns0) / 1e6, (unsigned long long)(qb - g_ls.preb0), (unsigned long long)(qq - g_ls.preq0),
            (unsigned long long)(pd - g_ls.psod0), (unsigned long long)(pb - g_ls.psob0), (unsigned long long)(mtl_prewarm_play_n() - g_ls.pspw0), (unsigned long long)(sc - g_ls.scans0), (scn - g_ls.scan_ns0) / 1e6); }
}
// Reads that could have been a load and were not told as one (the Galar logs of 12-23 have doors and no load at all): the fewest draws a present had while the game read
//   LD_MBS_ON or more, one line a burst. A black screen that still draws the reflection cubes (~108 draws) would show here as a floor above LD_DRAWS
static void ld_burst(uint64_t t, uint64_t draws, uint64_t all) {   // (under g_ld_mu, after the detector's own look)
    static uint64_t t0, last, lo, hi, n, ahi; static double peak; static unsigned said; double m = load_det_rate(&g_ld, t, dm_fs_read_bytes_now());
    if (m >= LD_MBS_ON) { if (!t0) { t0 = t; lo = ~0ull; hi = n = ahi = 0; peak = 0; } last = t; n++; if (draws < lo) lo = draws; if (draws > hi) hi = draws; if (all > ahi) ahi = all; if (m > peak) peak = m; return; }
    if (!t0 || t - last < 500000000ull) return;
    if (last - t0 >= 300000000ull && said < 200 && !atomic_load(&g_ld_on)) { said++;
        LOG("[load] reads of up to %.0f MB/s for %.2f s: %llu presents of %llu to %llu scene draws (at most %llu draws in all; a loading screen counts from %d presents under %d)", peak, (last - t0) / 1e9, (unsigned long long)n, (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)ahi, LD_PRESENTS, LD_DRAWS); }
    t0 = 0;
}
static void ld_present(uint64_t draws, uint64_t all) {
    if (!&dm_fs_read_bytes) return;
    uint64_t t = ld_now_ns(); pthread_mutex_lock(&g_ld_mu); int r = load_det_present(&g_ld, t, dm_fs_read_bytes_now(), draws); ld_change(r, t); ld_burst(t, draws, all); pthread_mutex_unlock(&g_ld_mu);
}
int dm_loading_poll(void) {   // android_main.c nativeLoading, every 500 ms: a frozen picture while the game reads
    if (!&dm_fs_read_bytes) return 0;
    uint64_t t = ld_now_ns(); pthread_mutex_lock(&g_ld_mu); int r = load_det_poll(&g_ld, t, dm_fs_read_bytes_now()); ld_change(r, t); pthread_mutex_unlock(&g_ld_mu);
    return dm_loading();
}
// L1: the frames of a load paced by the display, not by the game's interval. DM_LOAD_PACE=game (the default until a phone A/B decides: today's behaviour) |
//   display (one refresh a frame) | free (no hold); the profile key load_pace pins a game's own default (Scarlet / Violet: game, dm_dynfps owns their hold).
//   The cause it removes is not proven: the loads advance with frames on the Adreno 830 and the Xclipse 530 (about 300 frames: 5 s at 60 fps, 9-11 at 30), and
//   Arceus #98's 15-20 s match 30 fps. Risks: the game's clock runs 2-4 times fast on the loading screen (spinner, fades); Arceus's 60 fps step (arc_step) is
//   left as it was while a load is paced. The acquire's hold, the pacer's slot and the present's own wait follow it (present_hold).
// L1' (perf-1124): as first built only the acquire followed it. The present still got the game's period and slept it out (nvn_vk.c mtl_present), and every sync
//   wait drained the queue through that sleep, so a load stayed at 33 ms frames whatever DM_LOAD_PACE said and its A/B would have shown nothing. Now the present
//   gets the load's hold as its period (0 for free: no wait), and with G1' the replay thread's present does not sleep at all
#ifndef DM_GAME_LOAD_PACE
#define DM_GAME_LOAD_PACE -1
#endif
static int load_pace_mode(void) {
    static int m = -1; if (m >= 0) return m;
    const char *e = getenv("DM_LOAD_PACE");
    m = e && !strcmp(e, "display") ? LP_DISPLAY : e && !strcmp(e, "free") ? LP_FREE : e && !strcmp(e, "game") ? LP_GAME : DM_GAME_LOAD_PACE >= 0 ? DM_GAME_LOAD_PACE : LP_GAME;
    LOG("[load] loading screens paced by %s (%s)", m == LP_DISPLAY ? "the display (one refresh a frame)" : m == LP_FREE ? "nothing (no hold)" : "the game's own interval",
        e ? "DM_LOAD_PACE" : DM_GAME_LOAD_PACE >= 0 ? "game profile load_pace" : "default");
    return m;
}
static int g_lp_active;   // the last present's hold was a load's (arc_step leaves the game's step alone then)
// This frame's hold: the game's period (present_period), or a load's shorter one (L1). Asked before the present (its own wait) and after it (the acquire's grid):
//   the load detector judges this present's draws in between, so the present follows the last frame's verdict, a frame behind at a load's start and end.
// DM_PACE_GRID=display (perf-1124 G3', off by default): the game's period on whole refreshes of the display's measured one first (nvn_pace.h nvn_pace_grid):
//   33.37 ms on a 59.93 Hz panel, where 2 / 60 s slides a refresh against the display every 15 s. The game's own step (dt) and present_period stay. Not the
//   default: it fixes the hand-over's phase against the vsync for good, and t_vk_pace's simulated compositor found a bad phase then stays bad (uneven 4.8 ->
//   8.9 % at GPU 22 ms) where the drift used to sweep past it; the default keeps the game's grid and snaps the asked times (nvn_vk.c, vk_pace.h
//   vkp_want_grid). Legends: Arceus at 60 has one refresh a frame and no time pacing. *grid: the period before a load's hold
extern uint64_t dm_display_refresh_ns(void) __attribute__((weak)); extern int dm_pace_grid_mode(void) __attribute__((weak));
static uint64_t present_hold(uint64_t period, uint64_t *grid) {
    uint64_t r = dm_display_refresh_ns && dm_pace_grid_mode && dm_pace_grid_mode() == 2 ? dm_display_refresh_ns() : 0, g = nvn_pace_grid(period, r);
    int hz_ = mtl_display_hz(); uint64_t one = r ? nvn_pace_grid(16666667ull, r) : 1000000000ull / (uint64_t)(hz_ > 0 ? hz_ : 60);   // (a load's one refresh at 60 Hz)
    { static uint64_t said; if (g != period && g != said && period) { said = g; LOG("[nvn] frame grid %.3f ms: %llu refreshes of the display's %.3f ms (the game's own %.3f ms; DM_PACE_GRID=display)",
          g / 1e6, (unsigned long long)(g / (r ? r : 1)), r / 1e6, period / 1e6); } }
    if (grid) *grid = g;
    return load_pace_period(load_pace_mode(), atomic_load(&g_ld_on) && atomic_load(&g_ld_bare), g, one);
}
// The present runs on the thread's own pthread stack, not the game's (hle_thread.c dm_on_thread_stack: vkAcquireNextImageKHR can attach the thread to Java; Arceus #194)
static void present_texture(NVNqueue *q, NVNwindow *w, int idx);
struct present_args { NVNqueue *q; NVNwindow *w; int idx; };
static void *present_texture_on(void *p) { struct present_args *a = p; present_texture(a->q, a->w, a->idx); return NULL; }
NVN(nvnQueuePresentTexture, void, NVNqueue *q, NVNwindow *w, int idx) {
    NVN_WHERE();
    void *dm_on_thread_stack(void *(*fn)(void *), void *a);   // hle_thread.c
    struct present_args a = {q, w, idx}; dm_on_thread_stack(present_texture_on, &a);
}
static void present_texture(NVNqueue *q, NVNwindow *w, int idx) {
    (void)q; win_t *o = (win_t *)w; o->presents++;
    dm_fps_lock_tick(); dm_res_scale_tick(); dm_step_trace_present(t_sync_ns, t_acq_ns);
    if (dm_fps_state) { static int was; int c = fps_step_cap(); if (c != was) { LOG("[nvn] frame step cap %d → %d fps at present %llu%s", was, c, (unsigned long long)o->presents, c == 30 && was == 60 ? " (prerendered movie)" : ""); was = c; } }
    { extern void dm_fps_tick(void) __attribute__((weak)); if (dm_fps_tick) dm_fps_tick(); }   // (loader.c: the 60 fps patch deferred to a field area goes in)
    if (fstep_on()) fstep_tick(o); else if (vstep_on()) vstep_tick(o); else if (dyn_on()) dyn_tick(o);
    static uint64_t prev_in, prev_out, prev_pass, prev_draw;
    present_cfg(o);
    {
        // Test switch DM_TEST_PRESENT_LAG=every N presents,milliseconds: sleep that long before the Nth, 2Nth… present, imitating an occasional slow frame on a phone (Mario 1.2.1 then sets present interval 2; checks that the display link holds frames by interval). Not set in the product
        static int lag_n = -1, lag_ms; if (lag_n < 0) { const char *e = getenv("DM_TEST_PRESENT_LAG"); lag_n = 0; if (e && sscanf(e, "%d,%d", &lag_n, &lag_ms) == 2 && lag_n > 0) LOG("DM_TEST_PRESENT_LAG: every %d presents, sleep an extra %d ms", lag_n, lag_ms); else lag_n = 0; }
        if (lag_n && o->presents % lag_n == 0) usleep((useconds_t)lag_ms * 1000);
    }
    gfx_enter();
    uint64_t t0 = now_ns();
    // The frame's work (nvn_work.h, perf-1124 G2'): the time since the last present without this thread's acquire sleep and sync waits, or the replay thread's
    //   work if that is longer; what the hint (nvn_vk.c front_frame_work), the fps guard and the frame step get. DM_HINT_WORK=wall: the time since the last present
    uint64_t own = 0;
    { extern _Atomic uint64_t g_nvn_game_work_ns, g_nvn_game_work_avg_ns; static __thread nvn_work_snap snap;
      own = nvn_work_own(&snap, prev_out ? t0 - prev_out : 0, t_sync_ns, t_acq_ns);
      if (prev_out) { uint64_t w = nvn_work_frame(nvn_hint_wall(), t0 - prev_out, own, rq_on() ? atomic_load(&g_nvn_replay_work_ns) : 0), a = atomic_load(&g_nvn_game_work_avg_ns);
          atomic_store(&g_nvn_game_work_ns, w); g_cw[g_cwn++ % TWIN] = w / 1e6;
          if (w > 500000000ull) w = 500000000ull;   // (a load or a pause: counted as half a second, so one stall does not swamp the average)
          atomic_store(&g_nvn_game_work_avg_ns, a ? a + (uint64_t)(((int64_t)w - (int64_t)a) / 16) : w); } }   // (the average over about 16 frames: the fps guard's CPU test)
    if (idx >= 0 && idx < o->ntex && idx < 4) {
        double php = present_hold(present_period(o), NULL) / 1e9;   // (the present's own wait: the display's grid, a load's hold, L1')
        if (rq_on()) { rq_item it = { .kind = RQ_PRESENT, .o = o, .idx = idx, .period = php }; memcpy(it.crop, o->crop, sizeof it.crop); gfx_leave(); o->pq_pos[idx] = rq_push(it); gfx_enter(); }   // (pq_pos: this image's next acquire waits for the replay to pass it)
        else { GOLDEN_PRESENT(CTX(o->tex[idx]), o->crop); o->ticket[idx] = mtl_present(CTX(o->tex[idx]), php, o->crop); o->pfence[idx] = mtl_last_fence(); }   // enqueue only, return immediately
    }
    gfx_leave();
    atomic_fetch_add(&g_nvn_ns, now_ns() - t0);
    uint64_t f = g_frame, ps, dr; mtl_stats(&ps, &dr);
    { extern uint64_t gr_draws_total(void) __attribute__((weak)); if (gr_draws_total) dr += gr_draws_total(); }   // (the game renderer's draws too, DM_GR=2: they reach no backend counter)
    // The load detector: this present's draws. With the game renderer, those with a depth buffer (the scene and its shadow maps): Sword / Shield's reflection cubes
    //   and picture passes are ~150 draws a frame whatever is on screen, so a black screen never came under LD_DRAWS and no load was ever told (12-23).
    //   DM_LOAD_COUNT=all: every draw, as before
    { extern uint64_t gr_scene_draws_total(void) __attribute__((weak)); static uint64_t ps0; static int sc = -1;
      if (sc < 0) { const char *e = getenv("DM_LOAD_COUNT"); sc = gr_scene_draws_total && !(e && !strcmp(e, "all")); }
      uint64_t s = sc ? gr_scene_draws_total() : 0, all = dr - prev_draw; atomic_store(&g_ld_bare, !(sc && s) || s - ps0 < LP_BARE); ld_present(sc && s ? s - ps0 : all, all); ps0 = s; }   // (none ever counted: another renderer draws)
    if (nvn_real[0] || nvn_real[1]) {   // DM_NVN_PROF: record phase = time of all implemented functions except submit; submit phase = QueueSubmitCommands
        static unsigned isub = ~0u; static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
        if (isub == ~0u) for (isub = 0; isub < NVN_NFUNC && strcmp(nvn_names[isub], "nvnQueueSubmitCommands"); isub++) {}
        uint64_t rec = 0, sub = 0;
        static uint64_t acc[NVN_NFUNC];
        for (unsigned i = 0; i < NVN_NFUNC; i++) { uint64_t t = atomic_exchange(&nvn_prof_ticks[i], 0); acc[i] += t; if (i == isub) sub = t; else rec += t; }
        if ((g_frame + 1) % TWIN == 0) {   // every 300 frames list the 5 most time-consuming functions
            char line[1024]; size_t o = 0;
            for (int k = 0; k < 5; k++) { unsigned best = 0; for (unsigned i = 1; i < NVN_NFUNC; i++) if (acc[i] > acc[best]) best = i;
                if (!acc[best]) break; o += snprintf(line + o, sizeof line - o, " %s %.2f ms;", nvn_names[best] + 3, acc[best] * tb.numer / tb.denom / 1e6); acc[best] = 0; }
            LOG("[nvn] translation layer top 5 by time (sum over the last 300 frames):%s", line); memset(acc, 0, sizeof acc);
        }
        trow(g_frame, "@rec_ms", rec * tb.numer / tb.denom / 1e6); trow(g_frame, "@submit_ms", sub * tb.numer / tb.denom / 1e6);
        tpush(4, rec * tb.numer / tb.denom / 1e6); tpush(5, sub * tb.numer / tb.denom / 1e6);
    }
    if (prev_in) {
        if (!g_lp_active) arc_step(t0 - prev_in);
        double fr = (t0 - prev_in) / 1e6, wk = (t0 - prev_out) / 1e6, nv = atomic_exchange(&g_nvn_ns, 0) / 1e6;
        tpush(0, fr); tpush(1, wk); tpush(2, nv);
        if (atomic_load(&g_ld_on)) { g_ls.frames++; g_ls.work_ms += wk; g_ls.own_ms += own / 1e6; g_ls.acq_ms += g_acq_wait_ns / 1e6; }   // (the load's report)
        trow(f, "@frame_ms", fr); trow(f, "@work_ms", wk); trow(f, "@nvn_ms", nv); trow(f, "@itv", (double)present_itv(o));
        // Slow-frame attribution (taken only when DM_NVN_TSV is on): this frame's present-thread CPU time (−1 if the thread changed), CPU of all threads in the process, acquire wait accumulated per frame, present call time (same base as the GPU / on-screen present times: ms since process start)
        trow(f, "@wait_ms", g_acq_wait_ns / 1e6); trow(f, "@pq_wait_ms", g_pq_wait_ns / 1e6);
        if (frame_rec()) {
            static pthread_t pth; static uint64_t pcpu, pproc;
            uint64_t c = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); pthread_t th = pthread_self();
            trow(f, "@cpu_ms", pcpu && pthread_equal(th, pth) ? (c - pcpu) / 1e6 : -1); pth = th; pcpu = c;
            struct rusage ru; getrusage(RUSAGE_SELF, &ru);
            uint64_t pc = (uint64_t)(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000000ull + (uint64_t)(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1000ull;
            if (pproc) trow(f, "@proc_cpu_ms", (pc - pproc) / 1e6); pproc = pc;
            trow(f, "@call_ms", (t0 - g_t0_ns) / 1e6);
        }
        trow(f, "@passes", (double)(ps - prev_pass)); trow(f, "@draws", (double)(dr - prev_draw));
        static uint64_t pl, pst, pf, pudc; uint64_t l, st, fu; mtl_bw(&l, &st, &fu);
        trow(f, "@rt_load_mb", (l - pl) / 1048576.0); trow(f, "@rt_store_mb", (st - pst) / 1048576.0); trow(f, "@pass_full_rw", (double)(fu - pf));
        uint64_t udc = mtl_udc_saved_bytes(); trow(f, "@unwritten_dc_mb", (udc - pudc) / 1048576.0);
        pl = l; pst = st; pf = fu; pudc = udc;
        static uint64_t pae, par; uint64_t ae_, ar_; mtl_args_stats(&ae_, &ar_);
        trow(f, "@args_enc", (double)(ae_ - pae)); trow(f, "@args_reuse", (double)(ar_ - par)); pae = ae_; par = ar_;
        static uint64_t puc, pus; uint64_t uc_, us_; mtl_use_stats(&uc_, &us_);
        static uint64_t pdo; uint64_t do_ = mtl_ds_omit(); trow(f, "@ds_omit", (double)(do_ - pdo)); pdo = do_;
        trow(f, "@use_call", (double)(uc_ - puc)); trow(f, "@use_skip", (double)(us_ - pus)); puc = uc_; pus = us_;
        static uint64_t pfa, pre_; uint64_t fa_, pr_, up_, re_; nvn_dirty_stats(&fa_, &pr_); mtl_pkg_stats(&up_, &re_);
        trow(f, "@faults", (double)(fa_ - pfa)); trow(f, "@reuploads", (double)(re_ - pre_)); pfa = fa_; pre_ = re_;
        static uint64_t pmc, pmp, pmn; uint64_t mc_, mpg_, mn_; nvn_dirty_mp_stats(&mc_, &mpg_, &mn_);
        trow(f, "@mprotect_calls", (double)(mc_ - pmc)); trow(f, "@mprotect_pages", (double)(mpg_ - pmp)); trow(f, "@mprotect_ms", (mn_ - pmn) / 1e6); pmc = mc_; pmp = mpg_; pmn = mn_;
        double up_ms = mtl_upload_ns_take() / 1e6; trow(f, "@upload_ms", up_ms);
        trow(f, "@upload_gpu_ms", mtl_upload_gpu_ns_take() / 1e6);
        // Accounting: number of synchronous creations on the submit thread this frame + a timestamp on the same clock as UIMSG (offline, frames are split into front end / loading / in-run by the loading screen intervals)
        static uint64_t plib, ppso; uint64_t lib_, pso_; mtl_create_stats(&lib_, &pso_);
        trow(f, "@lib_new", (double)(lib_ - plib)); trow(f, "@pso_new", (double)(pso_ - ppso));
        {   // long-frame log: this frame's items are first recorded into the ring; whether to print is decided 8 frames later, once the GPU time has arrived (see below)
            static uint64_t plns, ppns, pup, prup, pub; uint64_t lns, pns, up, rup, ub; mtl_create_ns(&lns, &pns); mtl_pkg_stats(&up, &rup); ub = mtl_upload_bytes();
            lf_rec *r = &g_lf[f % LFN]; r->f = f; r->fr = fr; r->nv = nv; r->own = own / 1e6; { static __thread uint64_t c0; uint64_t c = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); r->cpu = c0 ? (c - c0) / 1e6 : 0; c0 = c; } r->rw = rq_on() ? atomic_load(&g_nvn_replay_work_ns) / 1e6 : 0; r->t_s = (now_ns() - g_t0_ns) / 1e9; r->pso = (unsigned)(pso_ - ppso); r->lib = (unsigned)(lib_ - plib);
            r->make_ms = ((lns - plns) + (pns - ppns)) / 1e6; r->up = (unsigned)(up - pup); r->rup = (unsigned)(rup - prup); r->up_mb = (ub - pub) / 1048576.0; r->up_ms = up_ms;
            plns = lns; ppns = pns; pup = up; prup = rup; pub = ub;
            { extern _Atomic uint64_t g_st_slot_ns, g_st_submit_ns; static uint64_t psy, psl, psu; uint64_t sy = atomic_load(&g_st_sync_ns), sl = atomic_load(&g_st_slot_ns), su = atomic_load(&g_st_submit_ns);
              r->w_sync = (sy - psy) / 1e6; r->w_slot = (sl - psl) / 1e6; r->w_sub = (su - psu) / 1e6; r->w_acq = g_acq_wait_ns / 1e6; r->w_pq = g_pq_wait_ns / 1e6; psy = sy; psl = sl; psu = su; }
        }
        plib = lib_; ppso = pso_;
        trow(f, "@t_s", (now_ns() - g_t0_ns) / 1e9);
        trow(f, "@drawable_ms", mtl_drawable_ns_take() / 1e6);
        trow(f, "@sub_wall_ms", atomic_exchange(&g_sub_wall_ns, 0) / 1e6); trow(f, "@sub_cpu_ms", atomic_exchange(&g_sub_cpu_ns, 0) / 1e6); trow(f, "@sub_instr", (double)atomic_exchange(&g_sub_instr, 0));
    } else atomic_store(&g_nvn_ns, 0);
    g_acq_wait_ns = g_pq_wait_ns = 0;
    if (f >= 8) { double g = mtl_gpu_ms(f - 8); if (g >= 0) { tpush(3, g); trow(f - 8, "@gpu_ms", g); g_hr[g_hn++ % HRN] = g; }   // GPU time is taken 8 frames late (already completed)
        { lf_rec *r = &g_lf[(f - 8) % LFN];   // long-frame log (on by default, DM_LONGFRAME=0 turns it off): a line is printed only when the whole frame > 20 ms or GPU > 16.7 ms, and it is clearly above recent conditions
          static int on = -1; if (on < 0) { const char *e = getenv("DM_LONGFRAME"); on = !(e && !strcmp(e, "0")); }
          // "Long" is relative to recent conditions: when running steadily at 30 fps (menus / windowless host) or under sustained overload, every frame is > 20 ms; those are not long frames and must not flood the log - a frame has to be 40% above the sliding mean of the last 16 frames to count
          static double ef = 16.7, eg = 8; int lf = r->fr > 20.0 && r->fr > 1.4 * ef, lg = g > 16.7 && g > 1.3 * eg;
          if (r->f == f - 8) { ef += ((r->fr < 3 * ef ? r->fr : 3 * ef) - ef) / 16; eg += ((g < 3 * eg ? g : 3 * eg) - eg) / 16; }
          if (on && r->f == f - 8 && f - 8 > 0 && (lf || lg)) { char b[720];
              snprintf(b, sizeof b, "frame %llu (%.2f s) whole frame %.1f ms (game thread's own work %.1f, replay thread %.1f), submit+present %.1f ms, GPU %.1f ms; new pipelines %u + shader libraries %u, %.1f ms in all; texture uploads %u first + %u re-uploads, %.1f MB / %.1f ms; "
                       "waits: GPU sync %.1f, submission slot %.1f, queue submit %.1f, image acquire %.1f, present queue %.1f ms; this thread on a core %.1f ms",
                       (unsigned long long)r->f, r->t_s, r->fr, r->own, r->rw, r->nv, g, r->pso, r->lib, r->make_ms, r->up, r->rup, r->up_mb, r->up_ms, r->w_sync, r->w_slot, r->w_sub, r->w_acq, r->w_pq, r->cpu);
              // Visibility: during the time a long frame "comes out late", what stays on screen is the previous frame; if the previous frame was a loading screen (or this frame itself is one), all the player sees is the loading screen staying a bit longer, with no motion interrupted
              dm_longframe_note(b); } }
        uint64_t g0, g1; if (frame_rec() && mtl_gpu_span(f - 8, &g0, &g1)) { trow(f - 8, "@gpu_beg_ms", (g0 - g_t0_ns) / 1e6); trow(f - 8, "@gpu_end_ms", (g1 - g_t0_ns) / 1e6); } }
    prev_in = t0; prev_pass = ps; prev_draw = dr;
    dump_frame();
    if (g_frame % TWIN == 0) tsummary(g_frame);
    mtl_set_frame(g_frame);
    // Real-device semantics: present only enqueues and returns immediately; this frame's display time is scheduled by the pacer, and the texture can be acquired again only at "display time + one period" (blocking in AcquireTexture)
    uint64_t period = present_period(o), now = dm_detclock_enabled() ? guest_ns() : now_ns();
    g_hold_ring[o->presents % 16] = (uint8_t)present_itv(o);
    uint64_t grid = period, hold = present_hold(period, &grid);
    g_lp_active = hold != grid;   // (a load's hold: L1)
    nvn_pacer pc = {o->pace};
    uint64_t slot = now + nvn_pace(&pc, now, hold);
    o->pace = pc.target;
    if (idx >= 0 && idx < 4) o->avail[idx] = hold ? slot + hold : 0;
    static uint64_t prev_slot; if (prev_slot && period) trow(f, "@display_ms", (slot - prev_slot) / 1e6); prev_slot = slot;   // display interval between two adjacent frames on screen (this is the one to look at for dropped frames)
    // Actual presentation interval (windowed mode): taken 8 presents late (the presented callback has arrived by then), as the difference between the n-th and the (n−1)-th; −1 = discarded
    if (o->presents > 9) { uint64_t n = o->presents - 8; double a_ = mtl_presented_time(n), b_ = mtl_presented_time(n - 1);
        if (a_ < 0) trow(f - 8, "@presented_ms", -1); else if (a_ > 0 && b_ > 0) trow(f - 8, "@presented_ms", (a_ - b_) * 1e3);
        g_pres_exp[g_presn % TWIN] = g_pres_exp_last = pres_expect_ms(n);
        g_pres_iv[g_presn++ % TWIN] = a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0);
        { double iv_ = a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0); mtl_ub_present(iv_); }   // same-process alternating measurement (DM_NVN_UB) tallies on-screen present intervals per phase; when off it is just one atomic read
        dm_perf_present(a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0));   // on-screen present intervals are also kept in a separate ring; tsummary reports dropped frames every 300 frames (M1 criterion)
        if (a_ > 0) trow(f - 8, "@pres_at_ms", a_ * 1e3 - g_t0_ns / 1e6); }   // on-screen present time (ms since process start; presentedTime shares a time base with mach_absolute_time)
    if (f >= 8 && slow_on()) slow_emit(f - 8);
    prev_out = now_ns();
}


// Object serials (textures, samplers, pools; the backend's caches key on them): one count for both renderers
uint64_t nvn_new_serial(void) { static _Atomic uint64_t n; return ++n; }

// The frame driver as the game renderer's own (gr_nvn.c gr_impl finds these first): the same functions the NVN layer registers above
NVN_FRAME(nvnQueueSubmitCommands); NVN_FRAME(nvnQueueFenceSync); NVN_FRAME(nvnQueueFinish); NVN_FRAME(nvnSyncWait);
NVN_FRAME(nvnWindowInitialize); NVN_FRAME(nvnWindowGetPresentInterval); NVN_FRAME(nvnWindowSetPresentInterval);
NVN_FRAME(nvnWindowAcquireTexture); NVN_FRAME(nvnQueueAcquireTexture); NVN_FRAME(nvnQueuePresentTexture);
NVN_FRAME(nvnQueueWaitSync); NVN_FRAME(nvnWindowSetCrop); NVN_FRAME(nvnWindowBuilderSetDefaults); NVN_FRAME(nvnWindowBuilderSetDevice);
NVN_FRAME(nvnWindowBuilderSetNativeWindow); NVN_FRAME(nvnWindowBuilderSetTextures); NVN_FRAME(nvnWindowBuilderSetPresentInterval);
// The GPU timestamp clock: 614.4 MHz with DM_GPU_TS=614, else the Switch's 19.2 MHz (hle_nvn.c nvnDeviceGetTimestampInNanoseconds, nr_core.c): here so the native renderer
//   takes it from the frame driver, not from the NVN layer
int dm_gpu_ts614(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_GPU_TS"); v = e && !strcmp(e, "614"); } return v; }
