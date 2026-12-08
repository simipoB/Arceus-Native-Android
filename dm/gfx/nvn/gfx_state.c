// Frame and display state both renderers share (the NVN->Vulkan engine nvn_vk.c and the native renderer dm/gfx/native), and that the app reads and writes
// (android_main.c, nvn_frame.c): kept here, outside either renderer, so a build without the engine (Makefile.host NATIVE_ONLY=1) still has them.
#include <stdint.h>
#include <stdatomic.h>

// the in-game menu sets these (android_main.c); -1 / -2: not read yet (each renderer reads DM_SCALER / DM_COLOR / the sharpness itself then)
volatile int dm_scaler_mode = -1;        // 0 sharp, 1 SGSR, 2 smooth (the plain stretch), 3 FSR 1
volatile int dm_color_mode = -1;         // 0 the game's, 1 vibrant, 2 cinematic
volatile float dm_scaler_sharpness = -2; // -1: off (smooth); an aligned float load / store is single-copy atomic on arm64

_Atomic uint64_t g_nvn_game_work_ns;      // the frame's work (nvn_work.h: the game thread's own, without its acquire sleep and sync waits, or the replay thread's)
_Atomic uint64_t g_nvn_game_work_avg_ns;  // its average over about 16 frames (android_main.c: the fps guard tells a CPU-bound slowdown from a GPU-bound one)
_Atomic uint64_t g_nvn_replay_work_ns;    // the replay thread's work for its last frame (DM_NVN_ASYNC; 0 without it)
_Atomic uint64_t g_st_slot_ns, g_st_submit_ns;   // waits for a free submission slot, and the queue submissions; never reset (the long-frame log takes differences)

// "[start] <what>: <n> ms since the process started" (android_main.c, main.c): the start-up marks, timed from the process's own start (/proc/self/stat)
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t boot_t0_ns(void) {
    static _Atomic uint64_t t0; uint64_t v = atomic_load(&t0); if (v) return v;
    uint64_t mono = mono_ns(); v = mono;
#ifdef __linux__
    FILE *f = fopen("/proc/self/stat", "r"); char b[1024]; size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0; if (f) fclose(f); b[n] = 0;
    char *p = strrchr(b, ')'); unsigned long long st = 0;
    if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &st) == 1) {
        struct timespec bt; clock_gettime(CLOCK_BOOTTIME, &bt); long tck = sysconf(_SC_CLK_TCK);
        int64_t age = (int64_t)bt.tv_sec * 1000000000ll + bt.tv_nsec - (int64_t)(st * (1000000000ull / (uint64_t)(tck > 0 ? tck : 100)));
        if (age > 0 && (uint64_t)age < mono) v = mono - (uint64_t)age;
    }
#endif
    uint64_t z = 0; if (!atomic_compare_exchange_strong(&t0, &z, v)) v = z;
    return v;
}
void dm_boot_mark(const char *what) { fprintf(stderr, "[dm] [nvn-vk] [start] %s: %.0f ms since the process started\n", what, (mono_ns() - boot_t0_ns()) / 1e6); }
