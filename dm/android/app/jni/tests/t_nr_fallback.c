// Older-engine fallback unit test (nr_fallback.h): lost GPUs counted only on the phone's own driver and a Mali / Immortalis, PowerVR or Xclipse, the switch at the second, a player's
// DM_RENDERER kept, the count started over by 10 minutes of play (not once switched) and by another driver or app version. A scratch folder stands in for the
// app's files. Expected values are hand-written.
// Linux / WSL / macOS: cc -o /tmp/t_nr_fallback t_nr_fallback.c && /tmp/t_nr_fallback
#define _GNU_SOURCE
#include "../nr_fallback.h"
#include <sys/stat.h>

static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)
static char D[256];
static void put(const char *name, const char *text) {
    char p[400]; snprintf(p, sizeof p, "%s/%s", D, name);
    if (!text) { unlink(p); return; }
    FILE *f = fopen(p, "w"); fputs(text, f); fclose(f);
}
static const char *get(const char *name) {
    static char b[512]; char p[400]; snprintf(p, sizeof p, "%s/%s", D, name); b[0] = 0;
    FILE *f = fopen(p, "r"); if (!f) return NULL; size_t k = fread(b, 1, sizeof b - 1, f); b[k] = 0; fclose(f); return b;
}
static void env(const char *ver, const char *drv, const char *renderer) {
    unsetenv("DM_NR_FALLBACK");
    if (ver) setenv("DM_APP_VERSION", ver, 1); else unsetenv("DM_APP_VERSION");
    if (drv) setenv("DM_VK_DRIVER", drv, 1); else unsetenv("DM_VK_DRIVER");
    if (renderer) setenv("DM_RENDERER", renderer, 1); else unsetenv("DM_RENDERER");
}
static int is(const char *k, const char *v) { const char *e = getenv(k); return v ? e && !strcmp(e, v) : !e; }

int main(void) {
    snprintf(D, sizeof D, "/tmp/t_nr_fallback.%d", (int)getpid()); mkdir(D, 0700);

    put("gpu.txt", "Adreno (TM) 830\n"); put("nr_lost", NULL); env("214", NULL, NULL);
    CHECK(nr_fallback_lost(D) == 0 && !get("nr_lost"), "an Adreno: a lost GPU is not counted");
    put("gpu.txt", "Mali-G615 MC2\n"); env("214", "panvk.zip", NULL);
    CHECK(nr_fallback_lost(D) == 0 && !get("nr_lost"), "a Mali on a driver package (PanVK): not counted");

    env("214", NULL, NULL);
    CHECK(nr_fallback_lost(D) == 0 && get("nr_lost") && !strcmp(get("nr_lost"), "1\nstock|214\n"), "a Mali on its own driver: 1 counted, no switch yet");
    env("214", NULL, NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "one lost start: the next start keeps the native renderer");
    nr_fallback_good(D);
    CHECK(!get("nr_lost"), "10 minutes of play: the count starts over");

    nr_fallback_lost(D);
    CHECK(nr_fallback_lost(D) == 1 && !strcmp(get("nr_lost"), "2\nstock|214\n"), "the second lost start makes the switch (the player is told)");
    env("214", NULL, NULL); unsetenv("DM_VK_BASELINE");
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old") && is("DM_NR_FALLBACK", "1"), "from then on: the older engine");
    CHECK(is("DM_VK_BASELINE", "1"), "the older engine at its Vulkan 1.1 floor (Old-driver mode, #438)");
    env("214", NULL, NULL); setenv("DM_VK_BASELINE", "0", 1);
    CHECK(nr_fallback(D) == 1 && is("DM_VK_BASELINE", "0"), "a player's own Old-driver mode choice wins");
    unsetenv("DM_VK_BASELINE");
    nr_fallback_good(D);
    CHECK(get("nr_lost") != NULL, "once switched, a good run does not switch back");

    env("214", NULL, "native");
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", "native") && is("DM_NR_FALLBACK", NULL), "a player's DM_RENDERER=native in env.txt wins");
    env("214", NULL, "");
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old"), "an empty DM_RENDERER (the menu's default) is not a choice");

    // compiler crashes (nr_shader.c's marker): counted like lost GPUs, Mali on its own driver only, the marker always taken
    put("nr_lost", NULL); put("gpu.txt", "Mali-G925-Immortalis MC11\n"); env("214", NULL, NULL);
    CHECK(nr_fallback_compiler(D) == 0 && !get("nr_lost"), "no marker: nothing counted");
    put("nr_compiler_crash", "1\n");
    CHECK(nr_fallback_compiler(D) == 0 && !get("nr_compiler_crash") && !strcmp(get("nr_lost"), "1\nstock|214\n"), "a compiler crash: 1 counted, the marker taken");
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "after one: still the native renderer (its pipeline skipped)");
    put("nr_compiler_crash", "1\n"); env("214", NULL, NULL);
    CHECK(nr_fallback_compiler(D) == 1 && nr_fallback(D) == 1 && is("DM_RENDERER", "old"), "the second: the older engine at this start");
    put("nr_lost", NULL); put("gpu.txt", "Adreno (TM) 830\n"); put("nr_compiler_crash", "1\n"); env("214", NULL, NULL);
    CHECK(nr_fallback_compiler(D) == 0 && !get("nr_compiler_crash") && !get("nr_lost"), "an Adreno: the marker taken, nothing counted");
    put("gpu.txt", "Mali-G615 MC2\n"); put("nr_lost", "2\nstock|214\n");
    env("215", NULL, NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL) && !get("nr_lost"), "an update: the native renderer again, the count gone");
    put("nr_lost", "2\nstock|215\n"); env("215", "turnip.zip", NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "another driver: the native renderer again");

    put("nr_lost", NULL); put("gpu.txt", "Immortalis-G925\n"); env("215", NULL, NULL);
    nr_fallback_lost(D);
    CHECK(nr_fallback_lost(D) == 1, "an Immortalis counts as a Mali");

    // PowerVR and Xclipse the same (12-31): two starts that lost the GPU, or three that crashed the compiler (counted apart: its plainer forms come first); Mali's extras (the Vulkan 1.1 floor, the 70 % resolution floor) are not for them
    static const char *const G[] = { "PowerVR D-Series DXT-48-1536 MC1", "PowerVR BXM-8-256", "Samsung Xclipse 940" };
    for (int i = 0; i < 3; i++) { char l[80], w[200]; snprintf(l, sizeof l, "%s\n", G[i]); put("nr_lost", NULL); put("gpu.txt", l); env("216", NULL, NULL); unsetenv("DM_VK_BASELINE");
#define SAY(s) (snprintf(w, sizeof w, "%s: %s", G[i], s), w)
        int a = nr_fallback_lost(D); CHECK(a == 0 && get("nr_lost") && !strcmp(get("nr_lost"), "1\nstock|216\n"), SAY("a lost GPU: 1 counted, no switch yet"));
        CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), SAY("one lost start: the native renderer again"));
        CHECK(nr_fallback_lost(D) == 1, SAY("the second makes the switch (the player is told)"));
        CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old") && is("DM_NR_FALLBACK", "1"), SAY("from then on: the older engine"));
        CHECK(is("DM_VK_BASELINE", NULL), SAY("... without Mali's Vulkan 1.1 floor (#438)"));
        env("216", NULL, "native"); CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", "native"), SAY("a player's DM_RENDERER=native wins"));
        put("nr_lost", NULL); a = nr_fallback_lost(D); int b = nr_fallback_lost(D); CHECK(!a && !b && get("nr_lost") && !strcmp(get("nr_lost"), "2\nstock|216\n"), SAY("... and is told of no switch after two lost GPUs"));
        put("nr_lost", NULL); put("nr_ccrash", "2\nstock|216\n"); put("nr_compiler_crash", "1\n"); CHECK(!nr_fallback_compiler(D) && !nr_fallback(D) && !get("nr_ccrash"), SAY("... nor after three crashes of the compiler"));
        env("216", NULL, NULL); CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old"), SAY("... back on Auto: the older engine"));
        put("nr_lost", "1\nstock|216\n"); env("216", NULL, NULL); a = nr_fallback(D); setenv("DM_RENDERER", "native", 1); CHECK(!a && nr_fallback_lost(D) == 1, SAY("the default, set under the same name after that, is not a choice: told"));
        put("nr_lost", NULL); env("216", NULL, NULL); put("nr_compiler_crash", "1\n"); a = nr_fallback_compiler(D);
        CHECK(a == 0 && !get("nr_compiler_crash") && !get("nr_lost") && get("nr_ccrash") && !strcmp(get("nr_ccrash"), "1\nstock|216\n") && nr_fallback(D) == 0, SAY("a compiler crash: 1 counted, still the native renderer (its pipeline in a plainer form)"));
        put("nr_compiler_crash", "1\n"); a = nr_fallback_compiler(D); CHECK(a == 0 && !strcmp(get("nr_ccrash"), "2\nstock|216\n") && nr_fallback(D) == 0 && is("DM_RENDERER", NULL), SAY("the second: still the native renderer (without the driver's optimizer)"));
        a = nr_fallback_compiler(D); CHECK(a == 0 && !strcmp(get("nr_ccrash"), "2\nstock|216\n"), SAY("a start without a crash in between: the count stays"));
        put("nr_compiler_crash", "1\n"); CHECK(nr_fallback_compiler(D) == 1 && nr_fallback(D) == 1 && is("DM_RENDERER", "old") && !get("nr_ccrash"), SAY("the third: the older engine at this start"));
        env("216", NULL, NULL); CHECK(nr_fallback_compiler(D) == 0 && nr_fallback(D) == 1, SAY("... and at the next ones, told once"));
        put("nr_lost", "1\nstock|216\n"); env("216", NULL, NULL); put("nr_compiler_crash", "1\n"); a = nr_fallback_compiler(D); CHECK(a == 0 && !strcmp(get("nr_lost"), "1\nstock|216\n") && nr_fallback(D) == 0, SAY("a lost GPU and a compiler crash: two counts, no switch"));
        put("nr_ccrash", "2\nstock|215\n"); put("nr_compiler_crash", "1\n"); a = nr_fallback_compiler(D); CHECK(a == 0 && !strcmp(get("nr_ccrash"), "1\nstock|216\n"), SAY("crashes of an older version: not counted"));
        put("nr_lost", NULL); nr_fallback_good(D); CHECK(!get("nr_ccrash"), SAY("10 minutes of play: the compiler's count starts over too"));
        put("nr_lost", NULL); env("216", NULL, NULL); nr_fallback_lost(D); nr_fallback_good(D); CHECK(!get("nr_lost"), SAY("10 minutes of play: the count starts over"));
#ifdef NRF_FLOOR
        put("nr_lost_scale", NULL); CHECK(nr_fallback_scale_lost(D, 0.5f) == 0 && !get("nr_lost_scale"), SAY("lost at 50 % 3D: no resolution floor, the loss itself counts"));
        put("nr_lost_scale", "stock|216\n"); CHECK(!nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", NULL), SAY("no floor at the start either")); put("nr_lost_scale", NULL); unsetenv("DM_NR_RES_MALI_MIN");
#endif
#ifdef NRF_TOLD
        char say[600]; nr_fallback_told(D, 0, say, sizeof say); CHECK(strstr(say, G[i]) && strstr(say, "lost the GPU") && !strstr(say, "Mali") && !strstr(say, "driver package"), SAY("the player is told, with this GPU's name"));
        nr_fallback_told(D, 1, say, sizeof say); CHECK(strstr(say, G[i]) && strstr(say, "crashed") && strstr(say, "three starts") && !strstr(say, "Mali") && !strstr(say, "%"), SAY("the same for the compiler"));
#endif
    }
#ifdef NRF_TOLD
    { char say[600]; put("gpu.txt", "Mali-G615 MC2\n"); nr_fallback_told(D, 0, say, sizeof say); CHECK(strstr(say, "Mali-G615 MC2") && strstr(say, "driver package"), "on a Mali the player is told of the driver packages too");
      nr_fallback_told(D, 1, say, sizeof say); CHECK(strstr(say, "Mali-G615 MC2") && strstr(say, "two starts") && strstr(say, "driver package"), "... and that two starts crashed, where the compiler did it"); }
#endif

    // a Switch 2 program (title ID 04...) has no older engine to go to (12-31): nothing counted or switched on any of these GPUs, the compiler's marker still taken
    static const char *const S[] = { "Mali-G615 MC2", "PowerVR D-Series DXT-48-1536 MC1", "Samsung Xclipse 940" };
    for (int i = 0; i < 3; i++) { char l[80], w[200]; snprintf(l, sizeof l, "%s\n", S[i]); put("nr_lost", NULL); put("gpu.txt", l); env("217", NULL, NULL); setenv("DM_PROGRAM_ID", "0400A3D008C5C000", 1);
#define SAY2(s) (snprintf(w, sizeof w, "%s, a Switch 2 program: %s", S[i], s), w)
        int a = nr_fallback_lost(D), b = nr_fallback_lost(D); CHECK(!a && !b && !get("nr_lost"), SAY2("two lost GPUs are not counted, the player is told nothing"));
        put("nr_compiler_crash", "1\n"); a = nr_fallback_compiler(D); put("nr_compiler_crash", "1\n"); b = nr_fallback_compiler(D);
        CHECK(!a && !b && !get("nr_compiler_crash") && !get("nr_lost") && !get("nr_ccrash"), SAY2("nor two compiler crashes"));
        CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL) && is("DM_NR_FALLBACK", NULL), SAY2("the native renderer stays"));
        put("nr_lost", NULL); env("217", NULL, NULL); setenv("DM_PROGRAM_ID", "0100A3D008C5C000", 1); a = nr_fallback_lost(D); b = nr_fallback_lost(D); snprintf(w, sizeof w, "%s, the same game's Switch 1 program: switched at the second", S[i]);
        CHECK(!a && b && nr_fallback(D) == 1, w);
        put("nr_lost", NULL); unsetenv("DM_PROGRAM_ID"); unsetenv("DM_VK_BASELINE"); }
#ifdef NRF_FLOOR
    put("nr_lost_scale", NULL); put("gpu.txt", "Mali-G615 MC2\n"); env("217", NULL, NULL); setenv("DM_PROGRAM_ID", "0400A3D008C5C000", 1); unsetenv("DM_NR_RES_MALI_MIN");
    CHECK(nr_fallback_scale_lost(D, 0.5f) == 1 && nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", "0.7"), "a Switch 2 program on a Mali, lost at 50 % 3D: the 70 % floor is for it too");
    put("nr_lost_scale", NULL); unsetenv("DM_PROGRAM_ID"); unsetenv("DM_NR_RES_MALI_MIN");
#endif

    // no way to back the game's memory pools (#441, PowerVR BXM-8-256): one start is enough, any GPU
    put("nr_lost", NULL); put("nr_nopool", NULL); put("gpu.txt", "PowerVR BXM-8-256\n"); env("222", NULL, NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "no marker: the native renderer");
    CHECK(nr_fallback_nopool(D) == 1 && get("nr_nopool") && !strcmp(get("nr_nopool"), "stock|222\n"), "no pool route: marked for this driver and version (the player is told)");
    CHECK(nr_fallback_nopool(D) == 0, "said once: a second note in the same version does not tell again");
    env("222", NULL, NULL);
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old") && is("DM_NR_FALLBACK", "2"), "the next start: the older engine");
    env("222", NULL, "native");
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", "native"), "a player's DM_RENDERER=native still wins");
    env("223", NULL, NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL) && !get("nr_nopool"), "an update: the native renderer again, the marker gone");
    put("nr_nopool", "stock|223\n"); env("223", "turnip.zip", NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL) && !get("nr_nopool"), "another driver: the native renderer again");

    // a GPU lost under 70 % 3D: the floor first, the count only after it
    put("nr_lost", NULL); put("nr_lost_scale", NULL); put("gpu.txt", "Mali-G57 MC2\n"); env("300", NULL, NULL); unsetenv("DM_NR_RES_MALI_MIN");
    CHECK(!nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", NULL), "no marker: no floor");
    CHECK(!nr_fallback_scale_lost(D, 0.7f) && !nr_fallback_scale_lost(D, 1) && !nr_fallback_scale_lost(D, 0) && !get("nr_lost_scale"), "lost at 70 % or more, or at an unknown scale: no marker");
    CHECK(nr_fallback_scale_lost(D, 0.5f) == 1 && !strcmp(get("nr_lost_scale"), "stock|300\n") && !get("nr_lost"), "lost at 50 %: marked, not counted");
    CHECK(nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", "0.7"), "the next start: 70 % at least");
    CHECK(!nr_fallback_scale_lost(D, 0.5f), "marked once"); unsetenv("DM_NR_RES_MALI_MIN");
    setenv("DM_NR_RES_MALI_MIN", "0.4", 1); CHECK(!nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", "0.4"), "a floor in env.txt wins"); unsetenv("DM_NR_RES_MALI_MIN");
    env("301", NULL, NULL); CHECK(!nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", NULL), "an update tries the lower steps again");
    put("nr_lost_scale", NULL); put("gpu.txt", "Adreno (TM) 830\n"); CHECK(!nr_fallback_scale_lost(D, 0.5f) && !get("nr_lost_scale"), "an Adreno: never");
    put("gpu.txt", "Samsung Xclipse 940\n"); CHECK(!nr_fallback_scale_lost(D, 0.5f) && !get("nr_lost_scale"), "an Xclipse: never (the floor is for a Mali alone)");
    put("gpu.txt", "PowerVR BXM-8-256\n"); put("nr_lost_scale", "stock|301\n"); CHECK(!nr_fallback_scale_lost(D, 0.5f) && !nr_fallback_scale(D) && is("DM_NR_RES_MALI_MIN", NULL), "a PowerVR: never"); put("nr_lost_scale", NULL);

    // the pools from the dma-buf heap as the second choice (12-31): one crash in its first 10 minutes goes to the older engine
    put("nr_lost", NULL); put("nr_nopool", NULL); put("nr_heap2", NULL); put("gpu.txt", "PowerVR BXM-8-256\n"); env("230", NULL, NULL);
    CHECK(!nr_fallback_heap(D) && nr_fallback(D) == 0, "no run on the heap: nothing happens"); nr_fallback_heap_crash(); CHECK(!get("nr_heap2"), "a crash without it: nothing written");
    nr_fallback_heap_on(D); CHECK(get("nr_heap2") && !strcmp(get("nr_heap2"), "stock|230\n"), "the heap tried: noted for this driver and version");
#define OVER() (close(g_nrf_heap), g_nrf_heap = -1)   // (the process ends)
    OVER(); CHECK(!nr_fallback_heap(D) && !get("nr_heap2") && !get("nr_nopool") && nr_fallback(D) == 0, "a run on it that did not crash: the native renderer again");
    nr_fallback_heap_on(D); nr_fallback_heap_crash(); OVER();
    CHECK(nr_fallback_heap(D) == 1 && !get("nr_heap2") && get("nr_nopool") && !strcmp(get("nr_nopool"), "stock|230\n"), "a crash on it: the older engine from now on (the player is told)");
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old") && is("DM_VK_BASELINE", NULL), "... at this start already");
    env("230", NULL, NULL); CHECK(!nr_fallback_heap(D) && nr_fallback(D) == 1, "and at the next, told once");
    env("231", NULL, NULL); CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "an update: the native renderer again");
    nr_fallback_heap_on(D); nr_fallback_good(D); CHECK(!get("nr_heap2"), "10 minutes of play on it: good"); nr_fallback_heap_crash(); CHECK(!nr_fallback_heap(D) && nr_fallback(D) == 0, "a later crash does not count");
    nr_fallback_heap_on(D); nr_fallback_heap_crash(); OVER(); env("232", NULL, NULL); CHECK(!nr_fallback_heap(D) && !get("nr_heap2") && !get("nr_nopool"), "a crash before an update does not count");
    nr_fallback_heap_on(D); nr_fallback_heap_crash(); OVER(); env("232", NULL, "native");
    CHECK(!nr_fallback_heap(D) && !get("nr_heap2") && !get("nr_nopool") && nr_fallback(D) == 0 && is("DM_RENDERER", "native"), "a player's DM_RENDERER=native still wins, and is not told otherwise");
    { char say[600]; nr_fallback_told(D, 2, say, sizeof say); CHECK(strstr(say, "PowerVR BXM-8-256") && strstr(say, "closed the game"), "the player is told, with this GPU's name"); }
    setenv("DM_PROGRAM_ID", "0400A3D008C5C000", 1); nr_fallback_heap_on(D); nr_fallback_heap_crash(); OVER(); env("232", NULL, NULL);
    CHECK(!nr_fallback_heap(D) && !get("nr_heap2") && !get("nr_nopool") && nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "a Switch 2 program's crash on it: no older engine to go to, nothing switched"); unsetenv("DM_PROGRAM_ID");
    put("nr_nopool", NULL);

    put("nr_lost", NULL); put("nr_nopool", NULL); put("gpu.txt", NULL); rmdir(D);
    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
