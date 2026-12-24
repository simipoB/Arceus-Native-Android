// GPU clock floor (DM_NR_GPU_FLOOR=1, off by default): ported from peanuts-native's dm/peanuts/peanuts_gpufloor.c (github.com/igawa6/peanuts-native, MIT:
// Copyright (c) 2026 seedds, Copyright (c) 2026 Swap2-Native contributors, Copyright (c) 2026 EddizEge; the MIT permission notice applies to this file's
// derived parts). Their finding (AYN Thor, Adreno 740, Turnip): on Adreno's gen7 hwsched kernels a KGSL_PROP_PWR_CONSTRAINT {PWRLEVEL, highest} reaches the clock
// only when a command is submitted on a context made with KGSL_CONTEXT_PWR_CONSTRAINT (0x800); so a kernel context of our own on its own /dev/kgsl-3d0
// descriptor gets that flag and the constraint, and one CP_NOP is submitted to it at most every DM_NR_GPU_FLOOR_MS (default 8): the kernel holds the GPU at its
// highest level until that command retired plus its idle interval (QCOM_KGSL_IDLE_TIMEOUT, 80 ms by default), re-armed by every beat; with no frames the floor
// lapses. Here it beats at each frame's end (nr_exec.c nr_exec_frame_end). Off by default: the highest clock costs power and heat, and the S25+'s stock driver is
// not the Turnip case their kernel log showed; for A/B runs against uneven frames (Arceus, Scarlet's battle). A failed set-up or 4 refused submits turn it off.
#if defined(__ANDROID__)
#include "nr.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <stdatomic.h>

// msm_kgsl.h (uapi), the parts used here
struct nr_kgsl_drawctxt_create { unsigned int flags, drawctxt_id; };
struct nr_kgsl_gpumem_alloc_id { unsigned int id, flags; size_t size, mmapsize; unsigned long gpuaddr, pad[2]; };
struct nr_kgsl_command_object { uint64_t offset, gpuaddr, size; unsigned int flags, id; };
struct nr_kgsl_gpu_command { uint64_t flags, cmdlist; unsigned int cmdsize, numcmds; uint64_t objlist; unsigned int objsize, numobjs; uint64_t synclist;
                             unsigned int syncsize, numsyncs, context_id, timestamp; };
struct nr_kgsl_device_constraint { unsigned int type, context_id; void *data; size_t size; };
struct nr_kgsl_setprop { unsigned int type; void *value; size_t sizebytes; };
#define NR_KGSL_DRAWCTXT_CREATE _IOWR(0x09, 0x13, struct nr_kgsl_drawctxt_create)
#define NR_KGSL_GPUMEM_ALLOC_ID _IOWR(0x09, 0x34, struct nr_kgsl_gpumem_alloc_id)
#define NR_KGSL_GPU_COMMAND     _IOWR(0x09, 0x4A, struct nr_kgsl_gpu_command)
#define NR_KGSL_SETPROPERTY     _IOW(0x09, 0x32, struct nr_kgsl_setprop)
enum { CTX_NO_GMEM_ALLOC = 0x2, CTX_PREAMBLE = 0x10, PWR_CONSTRAINT = 0x800, CMDLIST_IB = 0x1, PROP_PWR_CONSTRAINT = 0x12, CONSTRAINT_PWRLEVEL = 1, PWR_MAX = 1 };
#define CP_NOP 0x70108000u   // type-7 packet, CP_NOP (0x10), no payload, with its parity bits

static int ioc(int fd, unsigned long req, void *arg) { int r; do r = ioctl(fd, req, arg); while (r < 0 && (errno == EINTR || errno == EAGAIN)); return r < 0 ? -errno : 0; }
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_state;   // 0 not set up, 1 ready, -1 off
static int g_fd = -1; static unsigned g_ctx, g_buf_id; static uint64_t g_buf_va, g_last_ns, g_beats, g_fail; static long g_every_ms = -1;

static int setup(void) {
    const char *e = getenv("DM_NR_GPU_FLOOR"); if (!(e && atoi(e) > 0)) return -1;
    { const char *m = getenv("DM_NR_GPU_FLOOR_MS"); g_every_ms = m ? atol(m) : 8; if (g_every_ms < 1) g_every_ms = 1; }
    g_fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (g_fd < 0) { NLOG("GPU clock floor: /dev/kgsl-3d0 not opened (%d): off", errno); return -1; }
    struct nr_kgsl_drawctxt_create c = { CTX_NO_GMEM_ALLOC | CTX_PREAMBLE | PWR_CONSTRAINT, 0 };
    int r = ioc(g_fd, NR_KGSL_DRAWCTXT_CREATE, &c);
    if (r) { NLOG("GPU clock floor: no kernel context (%d): off", r); goto fail; }
    g_ctx = c.drawctxt_id;
    struct nr_kgsl_gpumem_alloc_id a; memset(&a, 0, sizeof a); a.size = 4096;
    r = ioc(g_fd, NR_KGSL_GPUMEM_ALLOC_ID, &a);
    if (r || !a.gpuaddr) { NLOG("GPU clock floor: no command buffer (%d): off", r); goto fail; }
    g_buf_id = a.id; g_buf_va = a.gpuaddr;
    void *mp = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, g_fd, (off_t)a.id << 12);
    if (mp == MAP_FAILED) { NLOG("GPU clock floor: command buffer not mapped (%d): off", errno); goto fail; }
    for (int i = 0; i < 4; i++) ((volatile uint32_t *)mp)[i] = CP_NOP;
    munmap(mp, 4096);
    unsigned lv = PWR_MAX; struct nr_kgsl_device_constraint dc = { CONSTRAINT_PWRLEVEL, g_ctx, &lv, sizeof lv }; struct nr_kgsl_setprop sp = { PROP_PWR_CONSTRAINT, &dc, sizeof dc };
    r = ioc(g_fd, NR_KGSL_SETPROPERTY, &sp);
    if (r) { NLOG("GPU clock floor: the constraint was refused (%d): off", r); goto fail; }
    NLOG("GPU clock floor: on (DM_NR_GPU_FLOOR=1): kernel context %u with the power constraint, highest clock, one CP_NOP per frame at most every %ld ms", g_ctx, g_every_ms);
    return 1;
fail:
    close(g_fd); g_fd = -1;   // (closing the descriptor destroys its context and frees its memory)
    return -1;
}
// The GPU clock floor through Qualcomm's own driver (VK_QCOM_queue_perf_hint; after peanuts-native's vka_dev.c vka_gpu_floor / floor_auto, MIT as above): on by default
//   where the driver has it (DM_NR_GPU_HINT=0: off; =<1-100>: a fixed floor at that % of the highest clock). The GPU's governor follows its busy time; at a capped
//   30 / 40 the GPU idles part of every frame, so it clocks down and the same frame takes longer (peanuts-native measured 26-40 ms a frame at the governor's clocks
//   against 10-13 ms with the floor, Adreno 840, 2026-11-05): the frame's GPU end then decides the frame rate, not its work. The floor follows the need, in steps
//   of 25 %: every 30 frames the GPU's average time against the frame's period (the live target, capped by DM_FPS_CAP) and the frame rate those frames got: the GPU
//   over 92 % of the period (80 until 12-23: on-time frames at 80 % need no more clock), or frames short of the target with the GPU over half of it, raise it a step; the full rate with the GPU under half the period for 60
//   frames since the last change lowers it a step (each step down that is soon short again doubles that wait, up to 1800 frames). Heat (android_main.c dm_heat_level: 1 hot) holds its top at 50 %; battery saver (2) turns it off. A hint is
//   the queue's state until changed; the kernel takes the highest of all queues' floors. Not phone-tested yet (12-22)
typedef struct { VkStructureType sType; const void *pNext; uint32_t type, scale; } nr_perf_hint;   // (VkPerfHintInfoQCOM: 0 the driver's default, 2 the highest clock, 3 scaled)
static VkResult (*g_hint_fn)(VkQueue, const nr_perf_hint *);
static int g_hint_cur = -1, g_hint_fixed = -1;
extern double dm_gpu_avg_ms(int n) __attribute__((weak));
extern int dm_fps_live __attribute__((weak));
extern _Atomic int dm_heat_level __attribute__((weak));
void nr_gpu_hint_init(void *fn, int ext, int feat) {
    const char *e = getenv("DM_NR_GPU_HINT"); g_hint_fixed = e && atoi(e) > 0 ? (atoi(e) > 100 ? 100 : atoi(e)) : -1;
    g_hint_fn = (VkResult (*)(VkQueue, const nr_perf_hint *))fn;
    NLOG("GPU clock floor (VK_QCOM_queue_perf_hint): %s", g_hint_fn ? (g_hint_fixed > 0 ? "on, fixed (DM_NR_GPU_HINT)" : "on, following the frame's need (DM_NR_GPU_HINT=0: off)")
         : ext ? (feat ? "[RED] the driver gave no vkQueueSetPerfHintQCOM" : "the extension without the feature") : "not on this device");
}
static void hint_set(int s) {
    if (!g_hint_fn || s == g_hint_cur) return;
    nr_perf_hint h = { (VkStructureType)1000302000, NULL, s >= 100 ? 2u : s > 0 ? 3u : 0u, s > 0 && s < 100 ? (uint32_t)s : 0u };
    pthread_mutex_lock(&g_nr_qmu); VkResult r = g_hint_fn(N.q, &h); pthread_mutex_unlock(&g_nr_qmu);
    static int said; if (g_hint_cur < 0 || said < 40) { said++; NLOG("GPU clock floor: %d %% (%s): %d", s, s >= 100 ? "highest" : s ? "scaled" : "the driver's governor", (int)r); }
    if (r < 0) { NLOG("[RED] GPU clock floor refused (%d): off", (int)r); g_hint_fn = NULL; }
    g_hint_cur = s;
}
static void hint_frame(void) {
    if (!g_hint_fn) return;
    int heat = &dm_heat_level ? atomic_load(&dm_heat_level) : 0, top = heat >= 2 ? 0 : heat == 1 ? 50 : 100;
    if (g_hint_fixed > 0) { hint_set(g_hint_fixed < top ? g_hint_fixed : top); return; }
    static uint64_t fr, t0, last_down; static int lvl, since, down_wait = 60;   // (12-23: from 0, was 50: raised only for frames that need it, power first)
    since++; fr++;
    if (lvl > top || g_hint_cur < 0) hint_set(lvl < top ? lvl : top);
    if (fr % 30) return;
    uint64_t now = mono_ns(); double got = t0 && now > t0 ? 30e9 / (double)(now - t0) : -1; t0 = now;   // (the frame rate over these 30 presents)
    double gpu = dm_gpu_avg_ms ? dm_gpu_avg_ms(30) : -1; if (gpu <= 0 || got <= 0) return;   // (no timestamps: the level as it is)
    int fps = &dm_fps_live && dm_fps_live > 0 ? dm_fps_live : 30; { const char *c = getenv("DM_FPS_CAP"); int cap = c ? atoi(c) : 0; if (cap >= 20 && cap < fps) fps = cap; }
    double period = 1000.0 / fps; int short_ = got < 0.95 * fps;
    // up: the GPU near the period, or frames short with the GPU over half of it (its end late on a slow clock; a short rate with little GPU time is the CPU's or a load's)
    if (lvl < top && (gpu > 0.92 * period || (short_ && gpu > 0.5 * period))) {
        if (fr - last_down < 300 && down_wait < 1800) down_wait *= 2;   // (short again soon after a step down: wait longer before the next one)
        lvl += 25; since = 0;
    } else if (lvl > 0 && !short_ && gpu < 0.5 * period && since >= down_wait) { lvl -= 25; since = 0; last_down = fr; }
    if (lvl > top) lvl = top;
    hint_set(lvl);
}
void nr_gpu_floor_beat(void) {
    hint_frame();
    if (g_state < 0) return;
    uint64_t now = mono_ns();
    if (g_state && now - g_last_ns < (uint64_t)g_every_ms * 1000000ull) return;
    pthread_mutex_lock(&g_mu);
    if (!g_state) g_state = setup();
    if (g_state > 0) {
        struct nr_kgsl_command_object o = { 0, g_buf_va, 4, CMDLIST_IB, g_buf_id };
        struct nr_kgsl_gpu_command gc; memset(&gc, 0, sizeof gc); gc.flags = PWR_CONSTRAINT; gc.cmdlist = (uint64_t)(uintptr_t)&o; gc.cmdsize = sizeof o; gc.numcmds = 1; gc.context_id = g_ctx;
        int r = ioc(g_fd, NR_KGSL_GPU_COMMAND, &gc);
        g_last_ns = now;
        if (r) { if (g_fail++ < 4) NLOG("GPU clock floor: submit refused (%d)%s", r, g_fail >= 4 ? ": off" : ""); if (g_fail >= 4) g_state = -1; }
        else if (++g_beats == 1) NLOG("GPU clock floor: first beat submitted (timestamp %u)", gc.timestamp);
    }
    pthread_mutex_unlock(&g_mu);
}
#else
void nr_gpu_floor_beat(void) {}
void nr_gpu_hint_init(void *fn, int ext, int feat) { (void)fn; (void)ext; (void)feat; }
#endif
