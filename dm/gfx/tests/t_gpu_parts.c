// The GPU's time of a frame sent in several parts (native/nr_core.c gputime_mode, nr_fence_time.h), for real on lavapipe: nr_core.c itself, with work whose length is
//   measured beside it. DM_VK_GPU_TIME=0: from fences, as on Mali and PowerVR; =1: from timestamps, as on Adreno and Xclipse. What has to come out is the same:
//   - a heavy part, and a light last one the CPU hands over while the GPU still works on it: the time of both (until 12-31 the fences gave the time since the last hand-over),
//   - parts with the CPU busy between them: the parts' work, not the time the GPU waited,
//   - texture uploads sent ahead of their frame count too,
//   - a frame behind the window's copy: its own work, not what the copy waited for (until 12-31 the fences counted it in; nr_gpu_time_mark),
//   - with timestamps nothing is new: no part has a fence, no submission is added, no thread runs; with fences each part has its own, and none is added either.
// t_gpu_parts.sh
#include "../native/nr_core.c"
uint32_t gr_za_unmapped;   // (gr_api_za.c, not linked here)
static int fails, g_soft;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : g_soft ? "not yet" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
// One scenario, again up to six times while something in it does not come out: other work on the PC wakes the threads that read the clock milliseconds late. A wrong rule fails every time
#define TRIES(...) do { for (int t_ = 0; t_ < 6; t_++) { int was_ = fails; g_soft = t_ < 5; { __VA_ARGS__ } if (fails == was_ || !g_soft) break; fails = was_; usleep(150000); } g_soft = 0; } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static VkBuffer big; static void *bigm; enum { BIG = 32 << 20 };
static void work(VkCommandBuffer cb, int k) { for (int i = 0; i < k; i++) { nrv.vkCmdFillBuffer(cb, big, 0, BIG, (uint32_t)i); nr_barrier_all(cb); } }
static PFN_vkQueueSubmit real_submit; static int g_sent, g_fenced, g_empty, g_count = 1;
static VKAPI_ATTR VkResult VKAPI_CALL count_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) { if (g_count) { g_sent++; if (f) g_fenced++; if (!n) g_empty++; } return real_submit(q, n, si, f); }
static void settle(void) { for (int i = 0; i < 4000; i++) { pthread_mutex_lock(&FT.mu); int n = FT.n; pthread_mutex_unlock(&FT.mu); if (!n) break; usleep(500); } }   // (the waiting thread has seen it all)
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static double med(double *v, int n) { qsort(v, (size_t)n, sizeof *v, cmpd); return v[n / 2]; }
static int unit_k = 1; static double g_units;   // the work of one unit; what frames() gave last, in units
static uint64_t g_frame = 100;
// a frame of n parts, k[i] units each, the CPU busy for gap ms before each part but the first; up: the first part is a texture upload's. Its GPU time; *wall: from the first hand-over to the end
static double frame(int n, const int *k, double gap, int up, double *wall, double *perframe) {
    nr_set_frame(++g_frame); nr_sub_begin(); double t0 = 0;
    for (int i = 0; i < n; i++) {
        if (i && gap > 0) usleep((useconds_t)(gap * 1000));
        if (!i && up) { work(nr_pre_cb(), k[0] * unit_k); t0 = now(); nr_pre_uploaded(nr_upload_split_bytes() + 1); continue; }
        work(g_nr_sub->cb, k[i] * unit_k); if (!t0) t0 = now(); if (i < n - 1) nr_sub_split(); }
    uint64_t f = nr_sub_commit(); nr_wait(f, UINT64_MAX); *wall = now() - t0; settle(); *perframe = nr_gpu_ms(g_frame); return nr_gpu_last_ms();
}
// the median of nine. gap: in units, and the unit is measured anew before each frame: other work on the PC changes lavapipe's speed from one moment to the next
static double frames(const char *what, int n, const int *k, double gap, int up, double *wall) {
    double g[9], w[9], p[9], u[9], x, y, b = 0; int one = 1; g_sent = g_fenced = g_empty = 0;
    for (int i = 0; i < 9; i++) { if (gap > 0) { g_count = 0; b = frame(1, &one, 0, 0, &x, &y); g_count = 1; } g[i] = frame(n, k, gap * b, up, &w[i], &p[i]); u[i] = b > 0 ? g[i] / b : 0; }
    double a = med(g, 9), c = med(p, 9); *wall = med(w, 9); g_units = med(u, 9); printf("  %s: %.2f ms (the frame's sum %.2f; %.2f from the first hand-over to the end)\n", what, a, c, *wall); CHECK(c > 0.6 * a && c < 1.4 * a, "the frame's sum says the same"); return a;
}
// the window's copy, sent as nr_api.c present_body sends it; k units of work stand for its wait for the screen's image
static VkFence g_cf; static void window_copy(int k) {
    static VkCommandPool pool; static VkCommandBuffer cb; if (!pool) { VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = N.qf }; nrv.vkCreateCommandPool(N.dev, &pi, NULL, &pool);
        VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 }; nrv.vkAllocateCommandBuffers(N.dev, &ai, &cb); VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; nrv.vkCreateFence(N.dev, &fi, NULL, &g_cf); }
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; nrv.vkResetCommandPool(N.dev, pool, 0); nrv.vkBeginCommandBuffer(cb, &bi); nr_barrier_all(cb); work(cb, k * unit_k); nrv.vkEndCommandBuffer(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb }; pthread_mutex_lock(&g_nr_qmu); nrv.vkQueueSubmit(N.q, 1, &si, g_cf); pthread_mutex_unlock(&g_nr_qmu); nr_gpu_time_mark(); }
static void behind_copy(double *units, double *wall) {   // the median of nine frames of one unit, each behind a copy of eight, in units of a frame alone
    double u[9], v[9], w, p; int one = 1; for (int i = 0; i < 9; i++) { double b = frame(1, &one, 0, 0, &w, &p); window_copy(8); double a = frame(1, &one, 0, 0, &w, &p); nrv.vkWaitForFences(N.dev, 1, &g_cf, VK_TRUE, UINT64_MAX); nrv.vkResetFences(N.dev, 1, &g_cf); u[i] = a / b; v[i] = w / b; } *units = med(u, 9); *wall = med(v, 9); }
int main(void) {
    nr_init(); if (!N.dev) { puts("no device"); return 2; }
    const char *pe = getenv("DM_NR_GPUTIME_PARTS"); int fences = gputime_mode() == 2, old = pe && !strcmp(pe, "0"); printf("== %s%s\n", fences ? "from fences" : "from timestamps", fences && old ? ", the last part alone (the switch)" : "");
    VkDeviceMemory m; big = nr_buf_make(BIG, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &bigm, &m); memset(bigm, 1, BIG);
    real_submit = nrv.vkQueueSubmit; nrv.vkQueueSubmit = count_submit; double w, x;
    TRIES(int one = 1; for (unit_k = 1; unit_k < 64; unit_k *= 2) { for (int i = 0; i < 3; i++) frame(1, &one, 0, 0, &w, &x); if (w > 6) break; } double a = frames("one part, one unit", 1, &one, 0, 0, &w); CHECK(a > 0.6 * w && a < 1.3 * w, "one part: its own length (%.2f of %.2f)", a, w););
    TRIES(int k[2] = { 8, 1 }; double a = frames("a part of 8 units, and a last one of 1 after half of it", 2, k, 4, 0, &w); if (fences && old) CHECK(a < 0.8 * w, "only since the last hand-over, as before: %.2f of %.2f", a, w); else CHECK(a > 0.75 * w && a < 1.2 * w, "both parts are in it: %.2f of %.2f", a, w);
      CHECK(g_sent == 9 * (fences ? 3 : 2) && g_empty == (fences ? 9 : 0), "submissions a frame: %.1f, empty ones %.1f", g_sent / 9.0, g_empty / 9.0); CHECK(g_fenced == 9 * (fences ? old ? 2 : 3 : 1), "fences a frame: %.1f", g_fenced / 9.0););
    TRIES(int k[4] = { 1, 1, 1, 1 }; double a = frames("four parts of 1 unit, the CPU busy for three between them", 4, k, 3, 0, &w); if (fences && old) CHECK(g_units < 2, "the last part's alone, as before: %.1f units of 4", g_units); else CHECK(g_units > 2.6 && g_units < 6.5 && a < 0.65 * w, "the four units (%.1f), not the waiting (%.2f of %.2f in all)", g_units, a, w););
    TRIES(int k[2] = { 6, 1 }; double a = frames("uploads of 6 units ahead of a frame of 1, handed over after half of them", 2, k, 3, 1, &w); if (fences && old) CHECK(a < 0.8 * w, "only since the frame's own hand-over, as before: %.2f of %.2f", a, w); else if (fences) CHECK(a > 0.75 * w && a < 1.2 * w, "the uploads are in it: %.2f of %.2f", a, w););
    { const char *me = getenv("DM_NR_GPUTIME_MARK"); int mark = !(me && !strcmp(me, "0"));
      TRIES(double u; double v; g_sent = g_empty = 0; behind_copy(&u, &v); if (fences && !mark) CHECK(u > 5, "a frame of one unit behind the window's copy: %.1f units, the copy's wait in it, as before", u); else CHECK(u > 0.5 && u < 2.5 && v > 5, "a frame of one unit behind the window's copy: %.1f units of the %.1f until it was through", u, v);
            CHECK(g_empty == (fences ? mark ? 27 : 18 : 0), "empty submissions: %d in nine times two frames and a copy", g_empty);); }
    if (!fences) CHECK(!FT.on, "no thread was started");
    TRIES(int k[24]; for (int i = 0; i < 24; i++) k[i] = 1; unit_k = 1; double a = frames("24 small parts", 24, k, 0, 0, &w); if (!(fences && old)) CHECK(a > 0.6 * w && a < 1.3 * w, "all of them: %.2f of %.2f", a, w););
    printf("%s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
