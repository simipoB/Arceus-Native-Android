// Memory pools given back without waiting for the GPU (native/nr_pool_late.h, nr_core.c nr_pool_del_late), run for real on lavapipe: nr_core.c and nr_pool_fd.c themselves; this
//   file plays the game. A pool is filled, a submission copies from it and is still running when the game frees the pool and writes over its memory:
//   - the call comes back while the GPU still works (the old way waits; measured beside it),
//   - what the GPU copied is what the pool held, not what the game wrote afterwards,
//   - the game's memory holds its content, and is its own: what it writes stays,
//   - the memory goes only once the submission is done and 8 frames have passed, and all of it goes,
//   - a pool a submission's end still writes into is waited for; over the limit held back it is waited for,
//   - many pools freed on one thread while another draws and ends frames (with SAN=thread: no race in the lists).
// t_pool_free.sh
#include "../native/nr_core.c"
#include <sys/mman.h>
void nr_grave_add(int kind, uint64_t h, uint64_t h2);
uint32_t gr_za_unmapped;   // (gr_api_za.c, not linked here)
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
static double ms(void) { return own_now() / 1e6; }
static uint8_t *pages(size_t n) { return mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }
static void fill(uint8_t *p, size_t n, uint32_t seed) { uint32_t *w = (uint32_t *)p; for (size_t i = 0; i < n / 4; i++) w[i] = seed * 2654435761u + (uint32_t)i; }
static size_t differ(const uint8_t *p, size_t n, uint32_t seed) { const uint32_t *w = (const uint32_t *)p; size_t b = 0; for (size_t i = 0; i < n / 4; i++) b += w[i] != seed * 2654435761u + (uint32_t)i; return b; }
static VkBuffer big, rb; static void *bigm, *rbm; enum { BIG = 64 << 20, PN = 1 << 20 };
static VkCommandBuffer begin(void) { nr_sub_begin(); return g_nr_sub->cb; }
static void busy(VkCommandBuffer cb, int k) { for (int i = 0; i < k; i++) { VkBufferCopy c = { i & 1 ? BIG / 2 : 0, i & 1 ? 0 : BIG / 2, BIG / 2 }; nrv.vkCmdCopyBuffer(cb, big, big, 1, &c); nr_barrier_all(cb); } }
static void copy_out(VkCommandBuffer cb, const uint8_t *p, size_t n, size_t at) { VkBuffer b; VkDeviceSize o, l; if (!nr_pool_buf((uint64_t)(uintptr_t)p, &b, &o, &l)) { CHECK(0, "the pool is known"); return; } VkBufferCopy c = { o, at, n }; nrv.vkCmdCopyBuffer(cb, b, rb, 1, &c); }
static void frame(void) { nr_pool_late_frame(); }
static int del(const uint8_t *p) { int l = nr_pool_del_late(p); if (l) nr_pool_del_pages(); else nr_pool_del(p); return l; }
static int g_work = 60;
static double one(int late, uint32_t seed) {   // the game frees a pool a running submission reads; the time the call took
    uint8_t *p = pages(PN); fill(p, PN, seed); nr_pool_add(p, PN); memset(rbm, 0, PN);
    VkCommandBuffer cb = begin(); busy(cb, g_work); copy_out(cb, p, PN, 0); uint64_t f = nr_sub_commit();
    double t = ms(); int was = 1; if (late) was = del(p); else nr_pool_del(p); t = ms() - t;
    int running = !nr_wait(f, 0);
    if (late) CHECK(was && running, "freed while the GPU still works (%.2f ms)", t); else CHECK(!running, "the old way: back once the GPU is idle (%.1f ms)", t);
    CHECK(!differ(p, PN, seed), "the game's memory holds what the pool held"); fill(p, PN, seed + 1000);   // (and the game goes on writing there)
    if (late) { CHECK(g_late.n == 1 && g_late.held == PN, "its GPU memory held back"); for (int i = 0; i < 20; i++) frame(); CHECK(g_late.n == 1 || nr_done_fence() >= f, "20 frames on: still held while the submission runs"); }
    nr_wait(f, UINT64_MAX); CHECK(!differ(rbm, PN, seed), "the GPU copied what the pool held, not what the game wrote after freeing it"); CHECK(!differ(p, PN, seed + 1000), "the game's writes stayed");
    if (late) { for (int i = 0; i < 12; i++) frame(); CHECK(g_late.n == 1, "held until the submission after it is done too (that one may have been open)"); begin(); nr_wait(nr_sub_commit(), UINT64_MAX); frame(); CHECK(!g_late.n && !g_late.held, "then its GPU memory went"); }
    munmap(p, PN); return t;
}
static _Atomic int g_stop, g_bad, g_nfreed; static pthread_mutex_t g_game = PTHREAD_MUTEX_INITIALIZER;   // (gr's submission lock)
static uint8_t *volatile g_cur; static uint32_t g_cseed;
static void *loader(void *u) { (void)u;
    for (uint32_t k = 1; !atomic_load(&g_stop); k++) { size_t n = 4096u << (k % 6); uint8_t *p = pages(n); fill(p, n, k); nr_pool_add(p, n);
        pthread_mutex_lock(&g_game); int l = nr_pool_del_late(p); if (!l) nr_pool_del(p); pthread_mutex_unlock(&g_game); if (l) nr_pool_del_pages();
        nr_grave_add(9, 0, 0);
        if (differ(p, n, k)) atomic_fetch_add(&g_bad, 1);
        munmap(p, n); atomic_fetch_add(&g_nfreed, 1); }
    return NULL; }
int main(void) {
    setenv("DM_NR_NO_HOST_IMPORT", "1", 1);   // (the phones route: the driver s memory mapped over the pool)
    nr_init(); if (!N.dev) { puts("no device"); return 2; }
    printf("pool route %d (1 the driver's memory, 2 a heap)\n", nr_pool_fd_route()); if (!nr_pool_fd_route()) { puts("no route on this driver"); return 2; }
    VkDeviceMemory m1, m2; big = nr_buf_make(BIG, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &bigm, &m1); rb = nr_buf_make(4 * PN, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rbm, &m2);
    double a = one(0, 1), b = one(1, 2); CHECK(b < a / 4, "%.2f ms against %.1f ms", b, a);
    for (uint32_t s = 3; s < 6; s++) one(1, s);
    {   // the submissions done at once, the frames not yet: views and passes of the frames before may still name it
        uint8_t *p = pages(PN); fill(p, PN, 60); nr_pool_add(p, PN); del(p); begin(); nr_wait(nr_sub_commit(), UINT64_MAX); for (int i = 0; i < PL_FRAMES; i++) frame(); CHECK(g_late.n == 1, "held for %d frames in any case", PL_FRAMES); frame(); CHECK(!g_late.n, "gone the frame after"); munmap(p, PN); }
    {   // a submission not sent yet reads it: held until that one is done
        uint8_t *p = pages(PN); fill(p, PN, 77); nr_pool_add(p, PN); VkCommandBuffer cb = begin(); copy_out(cb, p, PN, 0);
        CHECK(del(p) == 1, "freed while its frame is still being recorded"); fill(p, PN, 78); for (int i = 0; i < 20; i++) frame(); CHECK(g_late.n == 1, "held: that frame is not sent yet");
        busy(cb, 4); uint64_t f = nr_sub_commit(); nr_wait(f, UINT64_MAX); CHECK(!differ(rbm, PN, 77), "the frame drew with the pool's content"); for (int i = 0; i < 12; i++) frame(); CHECK(!g_late.n, "then gone"); munmap(p, PN); }
    {   // the CPU still has to write a submission's result into it
        uint8_t *p = pages(PN); fill(p, PN, 5); nr_pool_add(p, PN); VkCommandBuffer cb = begin(); busy(cb, 10); nr_cpu_write_at_end(p + 256, 0, 0xabcd1234u); nr_sub_commit();
        CHECK(!del(p), "a pool a submission's end writes into is waited for"); uint32_t v; memcpy(&v, p + 256, 4); CHECK(v == 0xabcd1234u, "and the result is in it"); munmap(p, PN); }
    {   // the limit
        int late = 0, waited = 0; enum { K = 8, SZ = 16 << 20 }; uint8_t *p[K];
        for (int i = 0; i < K; i++) { p[i] = pages(SZ); fill(p[i], SZ, 90u + (uint32_t)i); nr_pool_add(p[i], SZ); if (del(p[i])) late++; else waited++; }
        size_t d = 0; for (int i = 0; i < K; i++) { d += differ(p[i], SZ, 90u + (uint32_t)i); munmap(p[i], SZ); }
        CHECK(late == 6 && waited == 2 && !d, "8 pools of 16 MB at once: %d held back, %d waited for (96 MB at most)", late, waited);
        VkCommandBuffer cb = begin(); (void)cb; nr_wait(nr_sub_commit(), UINT64_MAX); for (int i = 0; i < 12; i++) frame(); CHECK(!g_late.n && !g_late.held, "all of it went"); }
    {   // one thread loads the city, one draws
        pthread_t t; pthread_create(&t, NULL, loader, NULL); double t0 = ms(); int fr = 0;
        while (ms() - t0 < 8000) { pthread_mutex_lock(&g_game); VkCommandBuffer cb = begin(); busy(cb, 1); nr_sub_commit(); pthread_mutex_unlock(&g_game); frame(); nr_res_frame(); fr++; usleep(500); }
        atomic_store(&g_stop, 1); pthread_join(t, NULL); nr_finish(); { VkCommandBuffer cb = begin(); (void)cb; nr_wait(nr_sub_commit(), UINT64_MAX); } int left = g_late.n; for (int i = 0; i < 12 + left / PL_TICK; i++) frame();
        CHECK(g_nfreed > 200 && fr > 50 && !g_bad, "%d pools freed on one thread through %d frames of another, contents right", g_nfreed, fr); CHECK(!g_late.n && !g_late.held, "nothing left behind (%.1f MB held at most)", g_late.peak / 1048576.0); }
    printf("%s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
