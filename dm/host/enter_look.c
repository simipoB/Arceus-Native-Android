// A short look before a game thread queues in the kernel for a mutex (DM_ENTER_LOOK=<looks>, 0: the game's code as it is; unset: loader.c enter_look's number for the game). Legends: Arceus 1.1.1, Sword / Shield 1.3.2
// Why: the SDK's mutex (nn::os::detail::InternalCriticalSectionImplByHorizon::Enter) marks a taken lock "someone waits" and enters the kernel at once; the unlock then hands the
//   lock to that waiter, so the next taker finds it taken too: a queue that feeds itself. Arceus's job workers make 39,000 such lock calls a second at the camp. Most holds are
//   over within a microsecond: a taker that looks again a few times first finds the lock free and takes it with the SDK's own instructions, no kernel on either side.
// Unchanged: the lock word, the tags, the kernel's queue and its order, the hand-off. With the waiter bit set the look stops at once, so nobody overtakes a queued thread.
// Where: four words of Enter's contended path (TBNZ W8,#30 / ORR W9,W8,#0x40000000 / STLXR W10,W9,[X19] / CBNZ W10), entered only at the first (both SDKs' whole text searched
//   for branches): w8 = the lock word just read, x19 = the lock, w20 = this thread's tag. Free there: x8-x11, x16, x17 (the next thing on every way out is a load or a call).
//   Back to: ask the kernel / store our tag (after an LDAXR that read 0) / look again
#include "dm.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

extern int dm_ab(const char *key) __attribute__((weak));
__attribute__((used, visibility("hidden"))) uint64_t dm_enter_back[3];
__attribute__((used, visibility("hidden"))) _Atomic int dm_enter_looks;
static int g_looks, g_ab;
int dm_enter_look_ab;   // 1: under test in one run (DM_AB=<frames>:look); hle_thread.c asks at its lock calls
void dm_enter_look_side(void) { int s = dm_ab ? dm_ab("look") : -1, v = s == 0 ? 0 : g_looks; if (atomic_load_explicit(&dm_enter_looks, memory_order_relaxed) != v) atomic_store_explicit(&dm_enter_looks, v, memory_order_relaxed); }

#if defined(__aarch64__) && !defined(__APPLE__)
void dm_enter_look(void);
__asm__(
    ".text\n.p2align 4\n"
    ".hidden dm_enter_look\n.globl dm_enter_look\n.type dm_enter_look, %function\ndm_enter_look:\n"
    "  adrp x17, dm_enter_back\n  add x17, x17, :lo12:dm_enter_back\n"
    "  tbnz w8, #30, 3f\n"
    "  adrp x11, dm_enter_looks\n  ldr w11, [x11, :lo12:dm_enter_looks]\n"
    "  ldr x16, [x17, #8]\n"                 // (before the LDAXR: nothing but the test between it and the SDK's STLXR)
    "1: ldaxr w8, [x19]\n"
    "  cbz w8, 2f\n"                          // free, and reserved for us
    "  tbnz w8, #30, 3f\n"                    // others queue already
    "  cbz w11, 4f\n"
    "  clrex\n"
    "6: isb\n  isb\n  isb\n  isb\n"
    "  sub w11, w11, #1\n"
    "  ldr w9, [x19]\n"                      // (a plain read while it is taken: an LDAXR may pull the line from the holder and slow its unlock)
    "  cbz w9, 1b\n  tbnz w9, #30, 1b\n  cbnz w11, 6b\n"
    "  b 1b\n"
    "4: orr w9, w8, #0x40000000\n"            // the words replaced
    "  stlxr w10, w9, [x19]\n"
    "  cbnz w10, 5f\n"
    "3: clrex\n  ldr x16, [x17]\n  br x16\n"
    "2: br x16\n"
    "5: ldr x16, [x17, #16]\n  br x16\n");
#endif
// loader.c enter_look: checks and writes the place's words; here what goes there. NULL: off
void *dm_enter_look_install(uint8_t *sdk, const uint32_t back[3], int n) {
    if (n <= 0) return NULL;
    g_looks = n > 256 ? 256 : n;
    const char *a = getenv("DM_AB"), *c = a ? strchr(a, ':') : NULL; g_ab = c && !strcmp(c + 1, "look") && dm_ab; dm_enter_look_ab = g_ab;
    for (int i = 0; i < 3; i++) dm_enter_back[i] = (uint64_t)(uintptr_t)(sdk + back[i]);
    atomic_store(&dm_enter_looks, g_looks);
#if defined(__aarch64__) && !defined(__APPLE__)
    LOG("DM_ENTER_LOOK=%d: a game thread looks up to %d times at a taken mutex before it queues%s", g_looks, g_looks, g_ab ? ", under test (DM_AB)" : "");
    return (void *)dm_enter_look;
#else
    return NULL;
#endif
}
