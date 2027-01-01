// Which of the game's memory pools get GPU memory when they are made, for both copies of MemoryPoolInitialize: the game renderer's (gr/gr_nvn_pure.inc) answers before
//   hle_nvn.c's, so a rule put into one of them only does nothing (until 12-31 the render-target pools of Arceus, Z-A and Scarlet's public line got all their GPU memory:
//   250 to 270 MB nobody reads), or drops the pool where the older engine draws, which backs every pool itself. Run by t_pool_bare.sh, which cuts the real functions out.
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn_obj.h"
#define GRN(name, ret, ...) static ret init(__VA_ARGS__)
#define NVN(name, ret, ...) static ret init(__VA_ARGS__)
#define NVN_WHERE() do { } while (0)
#define LOG(...) do { } while (0)
#define OLOG(...) do { } while (0)
static char g_said[4096]; static void say(const char *f, ...) { va_list a; va_start(a, f); size_t n = strlen(g_said); vsnprintf(g_said + n, sizeof g_said - n, f, a); strcat(g_said, "\n"); va_end(a); }
#define NLOG(...) say(__VA_ARGS__)
static void pool_tally(const char *k, const char *r, uint64_t n) { (void)k; (void)r; (void)n; }
static uint8_t *vpool_reserve(void *o) { (void)o; return NULL; }
void nvn_dirty_add_range(const void *mem, uint64_t size) { (void)mem; (void)size; } void dm_backtrace(uint64_t fp) { (void)fp; }
static int g_native, g_nr, g_old, g_nr_flags, g_old_flags;   // which renderer draws; pools given GPU memory by either; flags told to either
int rsel_native(void) { return g_native; }
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
void nr_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; g_nr++; }
void nr_pool_flags(const void *mem, int flags) { (void)mem; g_nr_flags = flags; }
void vk_mtl_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; g_old++; }
void vk_mtl_pool_add_ex(const void *mem, uint64_t size, int flags) { (void)mem; (void)size; g_old++; g_old_flags = flags; }
void vk_mtl_pool_flags(const void *mem, int flags) { (void)mem; g_old_flags = flags; }
void mtl_pool_flags(const void *mem, int flags) __attribute__((weak)); void mtl_pool_add(const void *mem, uint64_t size) __attribute__((weak)); void mtl_pool_add_ex(const void *mem, uint64_t size, int flags) __attribute__((weak));
#include "bare_cut.h"
#include "rsel_cut.h"
#ifdef OLD_ENGINES_OWN_EX
void mtl_pool_add_ex(const void *mem, uint64_t size, int flags) { vk_mtl_pool_add_ex(mem, size, flags); }
#endif
#include "init_cut.h"
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("  %s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fails += !ok_; } while (0)
static void make(uint8_t *mem, uint64_t size, int flags) { static NVNmemoryPool p; NVNmemoryPoolBuilder b; memset(&b, 0, sizeof b); pool_builder_t *s = (pool_builder_t *)&b; s->mem = mem; s->size = size; s->flags = flags;
    memset(&p, 0, sizeof p); g_nr = g_old = 0; g_nr_flags = g_old_flags = -1; init(&p, &b); }
int main(int argc, char **argv) {
    int on = argc < 2 || strcmp(argv[1], "off"); static uint8_t mem[64]; const uint64_t RT = 268ull << 20;
    g_native = 1; make(mem, RT, 0xa1); CHECK(on ? !g_nr && !g_old : g_nr == 1 && !g_old, on ? "render targets (0xa1), the native renderer: no GPU memory" : "DM_NR_RTPOOL_BARE=0: render targets backed as before");
    CHECK(!on || (g_nbare == 1 && g_bare[0].base == mem && g_bare[0].size == RT && strstr(g_said, "left without GPU memory")), "in the list of pools left bare, and said");
    make(mem, RT, 0xa1); CHECK(on ? !g_nr && g_nbare == 1 : g_nr == 1, "made again at the same place: %s", on ? "once in the list" : "backed");
    static const int F[] = { 0x22, 0x21, 0x12, 0x24, 0x61, 0x144, 0x281, 0x2a1, 0xa2 }; int wrong = 0;   // (buffers, textures, commands, shader code, physical, virtual, compressible but the CPU's)
    for (unsigned i = 0; i < sizeof F / sizeof *F; i++) { make(mem + 1 + i, 64ull << 20, F[i]); if (g_nr != 1 || g_old || g_nr_flags != F[i]) { wrong++; printf("    flags %#x: %d by the native renderer, %d by the older engine, flags told %#x\n", F[i], g_nr, g_old, g_nr_flags); } }
    CHECK(!wrong, "every other kind: GPU memory from the renderer that draws, its flags told");
    g_native = 0; make(mem + 32, RT, 0xa1); CHECK(g_old == 1 && !g_nr && g_old_flags == 0xa1, "the older engine drawing: it gets the render-target pool too");
    make(mem + 33, 64ull << 20, 0x22); CHECK(g_old == 1 && !g_nr && g_old_flags == 0x22, "and the others"); CHECK(g_nbare == on, "the list as before");
    printf("  %s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
