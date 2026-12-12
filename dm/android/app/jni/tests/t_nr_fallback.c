// Older-engine fallback unit test (nr_fallback.h): lost GPUs counted only on the phone's own driver and a Mali / Immortalis, the switch at the second, a player's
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
    env("214", NULL, NULL);
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old") && is("DM_NR_FALLBACK", "1"), "from then on: the older engine");
    nr_fallback_good(D);
    CHECK(get("nr_lost") != NULL, "once switched, a good run does not switch back");

    env("214", NULL, "native");
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", "native") && is("DM_NR_FALLBACK", NULL), "a player's DM_RENDERER=native in env.txt wins");
    env("214", NULL, "");
    CHECK(nr_fallback(D) == 1 && is("DM_RENDERER", "old"), "an empty DM_RENDERER (the menu's default) is not a choice");

    env("215", NULL, NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL) && !get("nr_lost"), "an update: the native renderer again, the count gone");
    put("nr_lost", "2\nstock|215\n"); env("215", "turnip.zip", NULL);
    CHECK(nr_fallback(D) == 0 && is("DM_RENDERER", NULL), "another driver: the native renderer again");

    put("nr_lost", NULL); put("gpu.txt", "Immortalis-G925\n"); env("215", NULL, NULL);
    nr_fallback_lost(D);
    CHECK(nr_fallback_lost(D) == 1, "an Immortalis counts as a Mali");

    put("nr_lost", NULL); put("gpu.txt", NULL); rmdir(D);
    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
