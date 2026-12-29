// hle_audio.c when the phone's audio gets stuck (Paldea #50, a Galaxy S24+): the device stops calling back and AudioOutputUnitStop blocks for more than a second. A fake AudioUnit, so it runs
// on any machine. The game side does what the crash log shows: an output that releases nothing for 1 s is given up, its buffers freed (here: pointers nothing is mapped at written over them).
// Checked: no output goes 600 ms without a release, blocks come back in order, two consumers never take beside each other, the device plays again afterwards, Stop / Close during a stuck job return
#include "../hle.h"
#ifndef __aarch64__
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG HLE_FORCE   // (the jump to the big host stack is arm64 code)
#undef HLE_CALLER
#define HLE_CALLER() __builtin_return_address(0)
#endif
#include "../hle_audio.c"
#include <time.h>
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static struct { const void *k; void *v; } om[8]; static pthread_mutex_t om_m = PTHREAD_MUTEX_INITIALIZER;
void *objmap_get(const void *k) { void *v = NULL; pthread_mutex_lock(&om_m); for (int i = 0; i < 8; i++) if (om[i].k == k) v = om[i].v; pthread_mutex_unlock(&om_m); return v; }
void objmap_put(const void *k, void *v) { pthread_mutex_lock(&om_m); for (int i = 0; i < 8; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; break; } pthread_mutex_unlock(&om_m); }
void *objmap_del(const void *k) { void *v = NULL; pthread_mutex_lock(&om_m); for (int i = 0; i < 8; i++) if (om[i].k == k) { om[i].k = 0; v = om[i].v; } pthread_mutex_unlock(&om_m); return v; }
void hle_signal_system_event(void *g) { (void)g; }
void hle_bind_system_event(void *g, int a) { (void)g; (void)a; }
module_t *module_of(const void *p) { (void)p; return NULL; }
uint64_t mach_absolute_time(void) { return now_ns(); }
void dm_host_helper_qos(qos_class_t q) { (void)q; }

// ---- the fake phone: one callback thread per unit, 96 frames every 2 ms
typedef struct { AURenderCallbackStruct cb; _Atomic int on, quit; pthread_t th; } fake;
static _Atomic int g_stuck, g_late;   // stuck: no callbacks, Stop blocks 1.5 s; late: callbacks go on although Stop was asked for
struct dm_audio_component { int d; }; static struct dm_audio_component g_c;
static void *fake_th(void *p) {
    fake *f = p; int16_t out[96 * 2];
    while (!atomic_load(&f->quit)) {
        usleep(2000); if ((!atomic_load(&f->on) && !atomic_load(&g_late)) || atomic_load(&g_stuck)) continue;
        AudioBufferList bl = { 1, { { 2, sizeof out, out } } }; AudioUnitRenderActionFlags fl = 0; AudioTimeStamp ts; memset(&ts, 0, sizeof ts);
        f->cb.inputProc(f->cb.inputProcRefCon, &fl, &ts, 0, 96, &bl);
    }
    return NULL;
}
AudioComponent AudioComponentFindNext(AudioComponent c, const AudioComponentDescription *d) { (void)c; (void)d; return &g_c; }
OSStatus AudioComponentInstanceNew(AudioComponent c, AudioComponentInstance *o) { (void)c; *o = (AudioComponentInstance)calloc(1, sizeof(fake)); return 0; }
OSStatus AudioUnitSetProperty(AudioUnit u, AudioUnitPropertyID p, AudioUnitScope s, AudioUnitElement e, const void *d, UInt32 n) {
    (void)s; (void)e; if (p == kAudioUnitProperty_SetRenderCallback) memcpy(&((fake *)u)->cb, d, n); return 0; }
OSStatus AudioUnitInitialize(AudioUnit u) { pthread_create(&((fake *)u)->th, NULL, fake_th, u); return 0; }
OSStatus AudioComponentInstanceDispose(AudioComponentInstance u) { fake *f = (fake *)u; atomic_store(&f->quit, 1); pthread_join(f->th, NULL); free(u); return 0; }
OSStatus AudioOutputUnitStart(AudioUnit u) { if (atomic_load(&g_stuck)) { usleep(700000); return -1; } atomic_store(&((fake *)u)->on, 1); return 0; }
OSStatus AudioOutputUnitStop(AudioUnit u) { if (atomic_load(&g_stuck)) usleep(1500000); atomic_store(&((fake *)u)->on, 0); return 0; }

// ---- the game: two outputs, each kept fed with 4 blocks of 1024 frames by its own thread
typedef struct { char key[64]; gbuf b[4]; int16_t *pcm; _Atomic int stop, gave_up, bad_order; _Atomic uint64_t longest, released; pthread_t th; } game;
static void *game_th(void *p) {
    game *g = p; int next = 0; uint64_t last = now_ns();
    while (!atomic_load(&g->stop)) {
        gbuf *r = h_au_Released(g->key); uint64_t t = now_ns(), gap = t - last;
        if (gap > atomic_load(&g->longest)) atomic_store(&g->longest, gap);
        if (r) { if (r != &g->b[next]) atomic_store(&g->bad_order, 1); next = (next + 1) & 3; last = t; atomic_fetch_add(&g->released, 1); h_au_Append(g->key, r); continue; }
        if (gap > 1000000000ull) { for (int i = 0; i < 4; i++) g->b[i].ptr = (void *)0x40a3adb4d5208bull; atomic_store(&g->gave_up, 1); return NULL; }   // (the address in the player's log)
        usleep(1000);
    }
    return NULL;
}
static void game_open(game *g) {
    uint8_t prm[16] = {0}; memset(g, 0, sizeof *g); g->pcm = calloc(4, 4096);
    h_au_Open(g->key, NULL, NULL, prm);
    for (int i = 0; i < 4; i++) { h_au_SetBuf(&g->b[i], g->pcm + 2048 * i, 4096, 4096); h_au_Append(g->key, &g->b[i]); }
    h_au_Start(g->key); pthread_create(&g->th, NULL, game_th, g);
}
static int backend(game *g) { pthread_mutex_lock(&g_aos_lock); int b = ao(g->key)->backend; pthread_mutex_unlock(&g_aos_lock); return b; }
static int report(const char *what, game *g, int want_back) {
    int ok = !atomic_load(&g->gave_up) && !atomic_load(&g->bad_order) && atomic_load(&g->longest) < 600000000ull && (!want_back || backend(g) == BK_AU);
    printf("%s: longest wait for a block %.0f ms (allowed 600), in order %d, given up %d, device plays again %d %s\n", what, atomic_load(&g->longest) / 1e6, !atomic_load(&g->bad_order), atomic_load(&g->gave_up), backend(g) == BK_AU, ok ? "ok" : "FAIL");
    return !ok;
}
int main(void) {
    static game g[2]; int fail = 0; setenv("DM_AUDIO", "1", 1);
    for (int i = 0; i < 2; i++) game_open(&g[i]);
    usleep(300000);
    atomic_store(&g_stuck, 1); usleep(4000000);            // stuck for 4 s: both outputs, through the stops and at least one refused restart
    atomic_store(&g_stuck, 0); usleep(5500000);
    fail |= report("stall, output 1", &g[0], 1); fail |= report("stall, output 2", &g[1], 1);
    // callbacks that keep coming after the stop, beside the silent sink: still in order, still real time (46.9 blocks a second)
    atomic_store(&g_late, 1); uint64_t r0 = atomic_load(&g[0].released), t0 = now_ns(); dm_audio_suspend(1); usleep(1000000);
    double rate = (double)(atomic_load(&g[0].released) - r0) / ((now_ns() - t0) / 1e9); dm_audio_suspend(0); atomic_store(&g_late, 0); usleep(400000);
    int ok = rate > 35 && rate < 56; printf("late callbacks beside the silent sink: %.1f blocks a second (46.9 expected) %s\n", rate, ok ? "ok" : "FAIL"); fail |= !ok;
    fail |= report("background and back", &g[0], 1);
    // fast background / foreground changes
    for (int i = 0; i < 60; i++) { dm_audio_suspend(i & 1 ? 0 : 1); usleep(3000); } usleep(600000);
    fail |= report("60 fast switches", &g[0], 1);
    // Stop and Close while a stop is stuck: they come back, and the other output keeps going
    atomic_store(&g_stuck, 1); usleep(400000);
    atomic_store(&g[0].stop, 1); pthread_join(g[0].th, NULL); t0 = now_ns(); h_au_Stop(g[0].key); double s = (now_ns() - t0) / 1e9; h_au_Close(g[0].key); double c = (now_ns() - t0) / 1e9;
    ok = c < 5; printf("Stop during the stall %.2f s, with Close %.2f s %s\n", s, c, ok ? "ok" : "FAIL"); fail |= !ok;
    atomic_store(&g_stuck, 0); fail |= report("the other output meanwhile", &g[1], 0);
    atomic_store(&g[1].stop, 1); pthread_join(g[1].th, NULL); h_au_Close(g[1].key);
    puts(fail ? "FAILED" : "all passed"); return fail;
}
