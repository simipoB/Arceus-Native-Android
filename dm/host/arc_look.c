// Direct touch look for Legends: Arceus 1.1.1 (DM_TOUCH_CAMERA empty, the default; touch_ui.c look_on): a finger dragged on the screen turns the game's own camera by
//   exactly what it moved, no right stick in between (before: the finger's speed became a stick's tilt, with the stick's dead zone, ramp and top speed on it).
// How it goes in: the game's motion aiming (Switch: tilt the console) already adds a yaw and a pitch in radians to its two player cameras, past the stick's handling and
//   before the game's own limits. The finger's movement is added at the same two places:
//   - the walking camera, main+0x193d16c (the virtual every camera of that family steers with): the two extras are at [sp, #0x28] / [sp, #0x2c]; every path meets at
//     +0x193d200. The yaw is added to the camera's; the pitch is taken off the orbit's height, 0 (low, looking up) to 1. A yaw change also holds the camera's own
//     turning-behind-the-player off, as the stick does
//   - the aiming camera, main+0x19350a4 on: the extras at [sp, #0x3c] / [sp, #0x5c], written by the motion aiming (+0x193da10) called at +0x19358cc
// The camera's [+0x380] says the player's input reaches it (cleared in cutscenes and dialogue). It is trusted only once seen set with both sticks at rest; until then,
//   and with any other camera (rides, battles with one of their own), touch_ui.c keeps steering through the stick
#include "dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static float g_px, g_py;                       // what the finger moved since the camera's last step, in screen heights (y: up positive)
static _Atomic int g_ready, g_idle;            // the two places are patched; input seen reaching a camera at rest
static _Atomic uint64_t g_last;                // the camera's last step that took input
enum { LIVE_NS = 250000000 };
static uint64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

int dm_look_ready(void) { return atomic_load(&g_ready); }
int dm_look_live(void) { return atomic_load(&g_ready) && atomic_load(&g_idle) && mono() - atomic_load(&g_last) < LIVE_NS; }
void dm_look_add(float x, float y) {   // touch_ui.c: in screen heights, right and up positive, the sensitivity already on it
    if (!dm_look_live()) return;   // (nothing saved up for later)
    pthread_mutex_lock(&g_mu); g_px += x; g_py += y; pthread_mutex_unlock(&g_mu);
}
static float envf(const char *k, float d, float lo, float hi) { const char *e = getenv(k); float v = e ? (float)atof(e) : d; return v >= lo && v <= hi ? v : d; }

// One step of a camera: its yaw and pitch extras. aim: the aiming camera (the pitch is an angle there, the orbit's height in the other)
__attribute__((used, visibility("hidden"))) void dm_arc_look_step(const uint8_t *cam, float *yaw, float *pitch, int aim) {
    static float kx, kh; if (kx == 0) { kh = envf("DM_LOOK_HEIGHT", 0.9f, 0.05f, 5.0f); kx = envf("DM_LOOK_TURN", 1.75f, 0.1f, 10.0f); }   // a screen height's drag: 100 degrees; nine tenths of the orbit
    if (!cam[0x380]) return;
    float s[4]; memcpy(s, cam + 0x384, sizeof s);
    if (!atomic_load(&g_idle) && s[0] == 0 && s[1] == 0 && s[2] == 0 && s[3] == 0) { atomic_store(&g_idle, 1); LOG("[look] the camera takes the finger's movement directly"); }
    uint64_t t = mono(), l = atomic_exchange(&g_last, t);
    pthread_mutex_lock(&g_mu); float x = g_px, y = g_py; g_px = g_py = 0; pthread_mutex_unlock(&g_mu);
    if (t - l > LIVE_NS || (x == 0 && y == 0)) return;   // (the camera was away: what is left is old)
    *yaw -= x * kx; *pitch += y * (aim ? kx : kh);
    static _Atomic int n[2]; int c = atomic_fetch_add(&n[aim != 0], 1);
    if (c < 3 || c == 300 || c == 3000) { float v[4]; memcpy(v, cam + 0x360, 8); memcpy(v + 2, cam + 0x420, 4); memcpy(v + 3, cam + 0x708, 4); double h; memcpy(&h, cam + 0x700, 8);
        LOG("[look] %s camera: drag %.4f %.4f; yaw %.3f pitch %.3f height %.3f (stick speeds %.4f %.4f)", aim ? "aiming" : "walking", x, y, v[0], v[1], h, v[2], v[3]); }
}

#if defined(__aarch64__) && !defined(__APPLE__)
__attribute__((used, visibility("hidden"))) uint8_t *dm_arc_look_base;   // main
void dm_arc_look_walk(void); void dm_arc_look_aim(void);
// +0x193d200, five instructions replaced: s0 = the camera's yaw, x19 = the camera. The yaw is kept, the step called, then the five done here
// +0x19358cc, five instructions replaced: the motion aiming's call (its arguments are set), the frame scale's call (its result in s0), three that set q1 and s2
__asm__(
    ".text\n.p2align 2\n"
    ".hidden dm_arc_look_walk\n.globl dm_arc_look_walk\n.type dm_arc_look_walk, %function\ndm_arc_look_walk:\n"
    "  add x1, sp, #0x28\n  add x2, sp, #0x2c\n"
    "  str q0, [sp, #-16]!\n"
    "  mov x0, x19\n  mov w3, #0\n  bl dm_arc_look_step\n"
    "  ldr q0, [sp], #16\n"
    "  adrp x16, dm_arc_look_base\n  ldr x16, [x16, :lo12:dm_arc_look_base]\n"
    "  mov w17, #0xd200\n  movk w17, #0x193, lsl #16\n  add x16, x16, x17\n"
    "  ldr s1, [x19, #0x434]\n  fcmp s1, #0.0\n  b.gt 1f\n"
    "  ldr s1, [x19, #0x438]\n  fcmp s1, #0.0\n"
    "  add x16, x16, #0x14\n  br x16\n"
    "1: add x16, x16, #0x64\n  br x16\n"
    ".hidden dm_arc_look_aim\n.globl dm_arc_look_aim\n.type dm_arc_look_aim, %function\ndm_arc_look_aim:\n"
    "  adrp x16, dm_arc_look_base\n  ldr x16, [x16, :lo12:dm_arc_look_base]\n"
    "  mov w17, #0xda10\n  movk w17, #0x193, lsl #16\n  add x16, x16, x17\n  blr x16\n"
    "  mov x0, x19\n  add x1, sp, #0x3c\n  add x2, sp, #0x5c\n  mov w3, #1\n  bl dm_arc_look_step\n"
    "  adrp x16, dm_arc_look_base\n  ldr x16, [x16, :lo12:dm_arc_look_base]\n"
    "  mov w17, #0xc2c4\n  movk w17, #0x193, lsl #16\n  add x16, x16, x17\n  blr x16\n"
    "  adrp x16, dm_arc_look_base\n  ldr x16, [x16, :lo12:dm_arc_look_base]\n"
    "  mov w17, #0x58e0\n  movk w17, #0x193, lsl #16\n  add x16, x16, x17\n"
    "  ldr q1, [sp, #0x20]\n  fmul v1.2s, v1.2s, v1.2s\n  faddp v2.2s, v1.2s, v1.2s\n  br x16\n");
// loader.c arc_look: the two places' words are its to check and write; here only where they go
int dm_arc_look_install(uint8_t *base, void **walk, void **aim) {
    dm_arc_look_base = base; *walk = (void *)dm_arc_look_walk; *aim = (void *)dm_arc_look_aim; atomic_store(&g_ready, 1); return 1; }
#else
int dm_arc_look_install(uint8_t *base, void **walk, void **aim) { (void)base; (void)walk; (void)aim; return 0; }
#endif
