// Native renderer: the display's vsyncs without VK_GOOGLE_display_timing, from Android's Choreographer.
//
// Why: about 6 % of the Android GPUs in the device reports (Adreno 4xx / 5xx, Mali T7xx / T8xx / G71, older PowerVR, emulators: ~/simdev-cache coverage) have no
// display timing, so nr_pace (nr_api.c) cannot ask the display for a time; frames went to the screen whenever they were ready, and on a 60 Hz screen a 30 fps game
// showed some frames for one refresh and some for three. Choreographer (NDK, Android 7+) tells every app when each vsync happened, on any GPU and any Vulkan
// version: a thread of ours keeps a frame callback posted and records the last vsync and the refresh period. nr_api.c's present thread then hands each frame
// over just after the vsync before its time on the grid, so FIFO shows it at that time, never a refresh early.
//
// nr_vsync_get: 1 with the last vsync (CLOCK_MONOTONIC ns) and the period; 0 until there are enough of them (or off Android).
#include "nr.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __ANDROID__
#include <dlfcn.h>

typedef struct AChoreographer AChoreographer; typedef struct ALooper ALooper;
typedef void (*cb64_t)(int64_t frame_ns, void *data);
typedef void (*cb32_t)(long frame_ns, void *data);
static AChoreographer *(*p_get)(void);
static void (*p_post64)(AChoreographer *, cb64_t, void *);
static void (*p_post)(AChoreographer *, cb32_t, void *);
static ALooper *(*p_prepare)(int);
static int (*p_poll)(int, int *, int *, void **);
static AChoreographer *g_ch;

static uint64_t g_vs, g_period, g_n; static uint64_t g_d[32]; static int g_nd;
static pthread_mutex_t g_vmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_vcv = PTHREAD_COND_INITIALIZER;   // (broadcast on every vsync: nr_vsync_wait_ticks)
static void post(void);
static void on_vsync(uint64_t t) {
    pthread_mutex_lock(&g_vmu);
    if (g_vs && t > g_vs) {   // the period: the smallest of the last 32 gaps that are not a skipped vsync (a gap within 1.5x of the smallest)
        uint64_t d = t - g_vs; g_d[g_nd++ % 32] = d;
        uint64_t mn = UINT64_MAX; int n = g_nd < 32 ? g_nd : 32; for (int i = 0; i < n; i++) if (g_d[i] < mn) mn = g_d[i];
        uint64_t s = 0; int c = 0; for (int i = 0; i < n; i++) if (g_d[i] < mn + mn / 2) { s += g_d[i]; c++; }
        if (c) g_period = s / (uint64_t)c;
    }
    g_vs = t; g_n++;
    pthread_cond_broadcast(&g_vcv);
    pthread_mutex_unlock(&g_vmu);
    post();
}
static void cb64(int64_t ns, void *d) { (void)d; on_vsync((uint64_t)ns); }
static void cb32(long ns, void *d) { (void)d; on_vsync((uint64_t)ns); }
static void post(void) { if (p_post64) p_post64(g_ch, cb64, NULL); else p_post(g_ch, cb32, NULL); }
static void *vsync_main(void *a) {
    (void)a;
    p_prepare(0); g_ch = p_get(); if (!g_ch) { NLOG("[RED] vsync: no Choreographer on this thread"); return NULL; }
    post();
    for (;;) { int fd, ev; void *data; p_poll(-1, &fd, &ev, &data); }
    return NULL;
}
static int g_on;
static void vsync_start(void) {
    void *l = dlopen("libandroid.so", RTLD_NOW); if (!l) { NLOG("[RED] vsync: libandroid.so not opened"); return; }
    p_get = (AChoreographer *(*)(void))dlsym(l, "AChoreographer_getInstance");
    p_post64 = (void (*)(AChoreographer *, cb64_t, void *))dlsym(l, "AChoreographer_postFrameCallback64");   // (Android 10+)
    p_post = (void (*)(AChoreographer *, cb32_t, void *))dlsym(l, "AChoreographer_postFrameCallback");       // (Android 7+; a 64-bit long here)
    p_prepare = (ALooper *(*)(int))dlsym(l, "ALooper_prepare");
    p_poll = (int (*)(int, int *, int *, void **))dlsym(l, "ALooper_pollOnce");
    if (!p_get || !(p_post64 || p_post) || !p_prepare || !p_poll) { NLOG("[RED] vsync: Choreographer not found"); return; }
    pthread_t t; if (pthread_create(&t, NULL, vsync_main, NULL)) return;
    pthread_detach(t); g_on = 1;
    NLOG("vsync: Choreographer (%s)", p_post64 ? "64-bit callback" : "Android 7-9 callback");
}
int nr_vsync_get(uint64_t *vs, uint64_t *period) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, vsync_start);
    if (!g_on) return 0;
    pthread_mutex_lock(&g_vmu); uint64_t v = g_vs, p = g_period, n = g_n; pthread_mutex_unlock(&g_vmu);
    if (n < 8 || !p) return 0;
    if (vs) *vs = v; if (period) *period = p;
    return 1;
}
// The game's frame start on the same vsyncs the present gate uses (nr_api.c nr_link_wait_tick; the game layer's acquire, hle_nvn.c): returns at once when `ticks`
// vsyncs already passed since the frame before started (it is behind: waiting for the next vsync would turn a slightly long frame into a whole extra interval),
// else waits for that vsync. 1 = on a vsync, 0 = no vsyncs (none yet, or none within timeout_ns: the app in the background) and the caller paces by its own clock.
// Only the game's present thread calls it, as the iOS display link's mtl_link_wait_tick.
int nr_vsync_wait_ticks(uint64_t ticks, uint64_t timeout_ns) {
    if (!nr_vsync_get(NULL, NULL)) return 0;
    static uint64_t started;
    if (ticks < 1) ticks = 1;
    pthread_mutex_lock(&g_vmu);
    if (!started || g_n >= started + ticks) { started = g_n; pthread_mutex_unlock(&g_vmu); return 1; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(timeout_ns / 1000000000ull); ts.tv_nsec += (long)(timeout_ns % 1000000000ull);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (g_n < started + ticks) if (pthread_cond_timedwait(&g_vcv, &g_vmu, &ts) == ETIMEDOUT) { started = 0; pthread_mutex_unlock(&g_vmu); return 0; }
    started = g_n;
    pthread_mutex_unlock(&g_vmu); return 1;
}
#else
int nr_vsync_get(uint64_t *vs, uint64_t *period) { (void)vs; (void)period; return 0; }
int nr_vsync_wait_ticks(uint64_t ticks, uint64_t timeout_ns) { (void)ticks; (void)timeout_ns; return 0; }
#endif
