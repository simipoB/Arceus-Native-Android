// Memory pools given back without waiting for the GPU (native/nr_pool_late.h, nr_core.c nr_pool_del_late), run for real on lavapipe: nr_core.c and nr_pool_fd.c themselves; this
//   file plays the game. A pool is filled, a submission copies from it and is still running when the game frees the pool and writes over its memory:
//   - the call comes back while the GPU still works (the old way waits; measured beside it),
//   - what the GPU copied is what the pool held, not what the game wrote afterwards,
//   - the game's memory holds its content, and is its own: what it writes stays,
//   - the memory goes only once the submission is done and 8 frames have passed, and all of it goes,
//   - a pool a submission's end still writes into is waited for; over the limit held back it is waited for,
//   - many pools freed on one thread while another draws and ends frames (with SAN=thread: no race in the lists).
// And all of that through the function the game itself calls under the game renderer (DM_GR=2): gr_impl("nvnMemoryPoolFinalize"), gr/gr_nvn_pure.inc, which answers before hle_nvn.c.
//   It kept the old wait until 12-31, under the lock the drawing thread submits with. So also here, with that lock (gr_exec.c's, the real one):
//   - the drawing thread gets its lock while the GPU still works on the pool another thread frees,
//   - new pools and textures at the address of one just freed show their own content, each in the submission that read it,
//   - a virtual pool's borrowed storage stays, a render-target pool without GPU memory goes, two threads free at once,
//   - a texture ID that outlives its pool forgets the freed image; the worker that uploads textures ahead makes none for a pool freed under its hands.
//   ./t [wait|import|own]: DM_NR_POOL_LATE=0, pools imported from the game's pages, pools in our own memory: those wait for the GPU as before
// t_pool_free.sh
#define _GNU_SOURCE
#include "../native/nr_core.c"
#include <dlfcn.h>
#include <sys/mman.h>
void nr_grave_add(int kind, uint64_t h, uint64_t h2); void nr_tex_preupload(const tex_t *t); void nr_img_each(void (*fn)(nr_img *x, void *u), void *u);
uint32_t gr_za_unmapped;   // (gr_api_za.c, not linked here)
// ---- what gr_nvn.c asks of the rest of the game's program: none of it is reached from the memory-pool functions but the two empty ones ----
void *gr_impl(const char *name); void gr_pool_del_begin(void); void gr_pool_del_end(void);
void rq_drain(void) {} void mtl_alias_drop_pool(const void *p) { (void)p; }   // (no replay queue here: nothing to wait for; no aliases)
#define NOT_HERE(f) void not_##f(void) __asm__(#f); void not_##f(void) { fprintf(stderr, "t_pool_free: %s called\n", #f); abort(); }
NOT_HERE(CC_SHA256_Init) NOT_HERE(CC_SHA256_Update) NOT_HERE(CC_SHA256_Final) NOT_HERE(dm_backtrace) NOT_HERE(gr_nvn_alloc) NOT_HERE(gr_nvn_begin) NOT_HERE(gr_nvn_call) NOT_HERE(gr_nvn_end)
NOT_HERE(module_of) NOT_HERE(mtl_addr) NOT_HERE(mtl_prog_release) NOT_HERE(mtl_read_texels) NOT_HERE(nvn_async_on) NOT_HERE(nvn_rq_reg_samp) NOT_HERE(nvn_rq_reg_tex)
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
static double ms(void) { return own_now() / 1e6; }
static uint8_t *pages(size_t n) { return mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }
static void fill(uint8_t *p, size_t n, uint32_t seed) { uint32_t *w = (uint32_t *)p; for (size_t i = 0; i < n / 4; i++) w[i] = seed * 2654435761u + (uint32_t)i; }
static size_t differ(const uint8_t *p, size_t n, uint32_t seed) { const uint32_t *w = (const uint32_t *)p; size_t b = 0; for (size_t i = 0; i < n / 4; i++) b += w[i] != seed * 2654435761u + (uint32_t)i; return b; }
static VkBuffer big, rb; static void *bigm, *rbm; enum { BIG = 64 << 20, PN = 1 << 20 };
static VkCommandBuffer begin(void) { nr_sub_begin(); return g_nr_sub->cb; }
static void busy(VkCommandBuffer cb, int k) { for (int i = 0; i < k; i++) { VkBufferCopy c = { i & 1 ? BIG / 2 : 0, i & 1 ? 0 : BIG / 2, BIG / 2 }; nrv.vkCmdCopyBuffer(cb, big, big, 1, &c); nr_barrier_all(cb); } }
static int known(const void *p) { VkBuffer b; VkDeviceSize o, l; return nr_pool_buf((uint64_t)(uintptr_t)p, &b, &o, &l); }
static void copy_out(VkCommandBuffer cb, const uint8_t *p, size_t n, size_t at) { VkBuffer b; VkDeviceSize o, l; if (!nr_pool_buf((uint64_t)(uintptr_t)p, &b, &o, &l)) { CHECK(0, "the pool is known"); return; } VkBufferCopy c = { o, at, n }; nrv.vkCmdCopyBuffer(cb, b, rb, 1, &c); }
static void frame(void) { nr_pool_late_frame(); }
static int del(const uint8_t *p) { int l = nr_pool_del_late(p); if (l) nr_pool_del_pages(); else nr_pool_del(p); return l; }
// ---- the game: its pools are NVN objects, made and freed by the functions gr_impl gives it ----
enum { FL_BUF = NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, FL_RT = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE };
static void game_new(NVNmemoryPool *o, void *mem, size_t n, int flags) { NVNmemoryPoolBuilder b; memset(&b, 0xee, sizeof b); memset(o, 0, sizeof *o);
    ((void (*)(NVNmemoryPoolBuilder *))gr_impl("nvnMemoryPoolBuilderSetDefaults"))(&b); ((void (*)(NVNmemoryPoolBuilder *, void *, size_t))gr_impl("nvnMemoryPoolBuilderSetStorage"))(&b, mem, n);
    ((void (*)(NVNmemoryPoolBuilder *, int))gr_impl("nvnMemoryPoolBuilderSetFlags"))(&b, flags); if (!((NVNboolean (*)(NVNmemoryPool *, const NVNmemoryPoolBuilder *))gr_impl("nvnMemoryPoolInitialize"))(o, &b)) CHECK(0, "the pool is made"); }
static uint64_t late_n(void) { pthread_mutex_lock(&g_late.mu); uint64_t n = g_late.taken; pthread_mutex_unlock(&g_late.mu); return n; }
static int game_del(NVNmemoryPool *o) { uint64_t n = late_n(); ((void (*)(NVNmemoryPool *))gr_impl("nvnMemoryPoolFinalize"))(o); return late_n() > n; }   // (1: given back without waiting; on one thread)
static int g_work = 60;
enum { W_OLD, W_STEPS, W_GAME };   // how the pool goes: nr_pool_del, which waits; nr_core.c's two steps; the game's own call
static double one(int way, uint32_t seed) {   // the game frees a pool a running submission reads; the time the call took
    uint8_t *p = pages(PN); fill(p, PN, seed); NVNmemoryPool o; if (way == W_GAME) game_new(&o, p, PN, FL_BUF); else nr_pool_add(p, PN); memset(rbm, 0, PN);
    VkCommandBuffer cb = begin(); busy(cb, g_work); copy_out(cb, p, PN, 0); uint64_t f = nr_sub_commit();
    double t = ms(); int was = 1; if (way == W_STEPS) was = del(p); else if (way == W_GAME) was = game_del(&o); else nr_pool_del(p); t = ms() - t;
    int running = !nr_wait(f, 0);
    if (way) CHECK(was && running, "%sfreed while the GPU still works (%.2f ms)", way == W_GAME ? "nvnMemoryPoolFinalize: " : "", t); else CHECK(!running, "the old way: back once the GPU is idle (%.1f ms)", t);
    if (way == W_GAME && !was) { munmap(p, PN); return t; }   // (it waited: the rest is about the memory held back)
    CHECK(!differ(p, PN, seed), "the game's memory holds what the pool held"); fill(p, PN, seed + 1000);   // (and the game goes on writing there)
    if (way) { CHECK(g_late.n == 1 && g_late.held == PN, "its GPU memory held back"); for (int i = 0; i < 20; i++) frame(); CHECK(g_late.n == 1 || nr_done_fence() >= f, "20 frames on: still held while the submission runs"); }
    nr_wait(f, UINT64_MAX); CHECK(!differ(rbm, PN, seed), "the GPU copied what the pool held, not what the game wrote after freeing it"); CHECK(!differ(p, PN, seed + 1000), "the game's writes stayed");
    if (way) { for (int i = 0; i < 12; i++) frame(); CHECK(g_late.n == 1, "held until the submission after it is done too (that one may have been open)"); begin(); nr_wait(nr_sub_commit(), UINT64_MAX); frame(); CHECK(!g_late.n && !g_late.held, "then its GPU memory went"); }
    munmap(p, PN); return t;
}
// The drawing thread wants its lock for the next submission while the game, on another thread, frees a pool the GPU is reading
static _Atomic int g_in; static void *freer(void *o) { atomic_store(&g_in, 1); game_del(o); atomic_store(&g_in, 2); return NULL; }
static void lock_wait(int late, int own) {
    uint8_t *p = own ? nr_pool_own_alloc(PN, "test") : pages(PN); fill(p, PN, 40); NVNmemoryPool o; game_new(&o, p, PN, FL_BUF); VkCommandBuffer cb = begin(); busy(cb, g_work); copy_out(cb, p, PN, 0); uint64_t f = nr_sub_commit();
    pthread_t t; atomic_store(&g_in, 0); pthread_create(&t, NULL, freer, &o); while (!atomic_load(&g_in)) sched_yield(); usleep(5000);
    double t0 = ms(); gr_pool_del_begin(); double w = ms() - t0; int running = !nr_wait(f, 0); gr_pool_del_end(); pthread_join(t, NULL);
    if (late) CHECK(running, "the drawing thread got its lock while the GPU still works on the pool another thread freed (after %.2f ms)", w); else printf("the drawing thread's wait for its lock behind a pool freed the old way: %.1f ms\n", w);
    nr_wait(f, UINT64_MAX); CHECK(!differ(p, PN, 40) && !differ(rbm, PN, 40), "contents right"); if (own) nr_pool_own_free(p); else munmap(p, PN); }
static void drain(void) { begin(); nr_wait(nr_sub_commit(), UINT64_MAX); for (int i = 0; i < 12 + g_late.n / PL_TICK; i++) frame(); }
static tex_t packaged(uint8_t *mem, int w) { tex_t t; memset(&t, 0, sizeof t); t.d = (nvn_texdesc){ .target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .width = (uint32_t)w, .height = (uint32_t)w, .depth = 1, .levels = 1 }; nvn_tex_layout(&t.d, &t.L); t.has_layout = 1; t.mem = mem; return t; }
// Pool after pool and texture after texture at one address, each freed while the submission reading it still runs, the memory written over at once
static void same_address(int late, int own) {
    enum { K = 4, TW = 64, TS = TW * TW * 4 }; uint8_t *p = own ? nr_pool_own_alloc(PN, "test") : pages(PN); uint64_t f = 0; size_t bad = 0; int took = 0;
    tex_t t = packaged(p + PN / 2, TW);   // (uploaded from the pool)
    for (int round = 0; round < 3; round++) { memset(rbm, 0, 4 * PN);
        for (int k = 0; k < K; k++) { uint32_t c = 0x01010101u * (uint32_t)(round * K + k + 1); fill(p, PN / 2, 200u + (uint32_t)k); for (uint32_t *w = (uint32_t *)t.mem; w < (uint32_t *)(p + PN); w++) *w = c;
            NVNmemoryPool o; game_new(&o, p, PN, FL_BUF); VkCommandBuffer cb = begin(); nr_img *x = nr_img_for(&t); if (!x) { CHECK(0, "the texture has an image"); return; } nr_img_ready(x, &t);
            busy(cb, 6); copy_out(cb, p, PN / 2, (size_t)k * PN); VkBufferImageCopy r = { .bufferOffset = (VkDeviceSize)k * PN + PN / 2, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { TW, TW, 1 } };
            nrv.vkCmdCopyImageToBuffer(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, rb, 1, &r); f = nr_sub_commit();
            took += game_del(&o); bad += (known(p) != 0) + (*(volatile uint32_t *)t.mem != c); memset(p, 0xee, PN); frame(); nr_res_frame(); }
        nr_wait(f, UINT64_MAX);
        for (int k = 0; k < K; k++) { uint32_t c = 0x01010101u * (uint32_t)(round * K + k + 1); const uint8_t *q = (const uint8_t *)rbm + (size_t)k * PN; bad += differ(q, PN / 2, 200u + (uint32_t)k); for (int i = 0; i < TW * TW; i++) bad += ((const uint32_t *)(q + PN / 2))[i] != c; } }
    CHECK(!bad && took == (late ? 3 * K : 0), "%d pools with a texture in them, one after the other at one address (%d given back without waiting): each submission saw its own (%zu differ)", 3 * K, took, bad);
    drain(); CHECK(!g_late.n, "nothing held back at the end"); if (own) nr_pool_own_free(p); else munmap(p, PN); }
static void other_kinds(void) {
    {   // a virtual pool's storage is a physical pool's, borrowed (hle_nvn.c MapVirtual): its end leaves that pool alone
        uint8_t *p = pages(PN); fill(p, PN, 7); NVNmemoryPool o, v; game_new(&o, p, PN, FL_BUF); game_new(&v, NULL, PN, FL_BUF | NVN_MEMORY_POOL_FLAGS_VIRTUAL); int n = g_npools; game_del(&v);
        game_new(&v, NULL, PN, FL_BUF | NVN_MEMORY_POOL_FLAGS_VIRTUAL); ((pool_t *)&v)->mem = p; game_del(&v); CHECK(g_npools == n && known(p) && !differ(p, PN, 7), "a virtual pool's end leaves the pool under it");
        CHECK(game_del(&o) && !known(p) && !differ(p, PN, 7), "which goes with its own"); munmap(p, PN); drain(); }
    {   // a render-target pool without GPU memory (nr_pool_bare): nothing of it on the GPU, nothing to wait for
        uint8_t *p = pages(PN); NVNmemoryPool o; int n = g_npools, nb = g_nbare; game_new(&o, p, PN, FL_RT);
        if (g_nbare == nb) { printf("skipped: this tree's nvnMemoryPoolInitialize gives a render-target pool GPU memory\n"); game_del(&o); }
        else { VkCommandBuffer cb = begin(); busy(cb, g_work); uint64_t f = nr_sub_commit(); int l = game_del(&o), running = !nr_wait(f, 0); CHECK(g_npools == n && g_nbare == nb && !l && running, "a render-target pool without GPU memory: gone, the GPU not waited for"); nr_wait(f, UINT64_MAX); }
        munmap(p, PN); drain(); }
}
static void stale_id(void) {   // a texture ID is still registered when its pool goes, its image with it
    enum { ID = 77 }; uint8_t *p = pages(PN); NVNmemoryPool o; game_new(&o, p, PN, FL_BUF); tex_t t = packaged(p, 32); nr_reg_tex(ID, &t, NULL);
    begin(); nr_img *x = nr_tex_img(ID); nr_wait(nr_sub_commit(), UINT64_MAX); game_del(&o); void *q[64]; for (int i = 0; i < 64; i++) memset(q[i] = malloc(sizeof(nr_img)), 0xa5, sizeof(nr_img));   // (the freed image's memory, used by something else now)
    begin(); nr_img *y = nr_tex_img(ID); int ok = x && y && y->mem == t.mem; nr_wait(nr_sub_commit(), UINT64_MAX); CHECK(ok, "a texture ID that outlives its pool: an image of its own, not the one freed with the pool");
    for (int i = 0; i < 64; i++) free(q[i]); nr_reg_tex(ID, NULL, NULL); nr_tex_pool_gone(p, PN); munmap(p, PN); drain(); }
#ifndef __SANITIZE_THREAD__
// The worker looks whether the texture's pool is there, then takes the images' lock: the pool can go between the two. Made to: the worker is held at that lock, the pool freed, the worker let go
static _Atomic int g_hold; static pthread_mutex_t *volatile g_imgmu; static pthread_t g_mainth;   // (g_hold: 1 armed, 2 held, 3 go on, 9 which mutex is it)
int pthread_mutex_lock(pthread_mutex_t *m) { static int (*real)(pthread_mutex_t *); if (!real) real = (int (*)(pthread_mutex_t *))dlsym(RTLD_NEXT, "pthread_mutex_lock"); int h = atomic_load(&g_hold);
    if (h == 9 && pthread_equal(pthread_self(), g_mainth)) { g_imgmu = m; atomic_store(&g_hold, 0); }
    else if (h == 1 && m == g_imgmu && !pthread_equal(pthread_self(), g_mainth)) { atomic_store(&g_hold, 2); while (atomic_load(&g_hold) == 2) usleep(100); }
    return real(m); }
static void count_at(nr_img *x, void *u) { void **a = u; if (x->mem == a[0]) a[1] = (void *)((intptr_t)a[1] + 1); }
static void ahead_race(void) {
    uint8_t *p = pages(PN); NVNmemoryPool o; void *at[2] = { p, 0 }; tex_t t = packaged(p, 32), tt; view_t v; int hv; g_mainth = pthread_self(); atomic_store(&g_hold, 9); nr_treg(1, &tt, &v, &hv);
    game_new(&o, p, PN, FL_BUF); atomic_store(&g_hold, 1); nr_tex_preupload(&t); for (int i = 0; i < 30000 && atomic_load(&g_hold) != 2; i++) usleep(100); int held = atomic_load(&g_hold) == 2;
    game_del(&o); atomic_store(&g_hold, held ? 3 : 0); usleep(400000); nr_img_each(count_at, at); CHECK(held && !at[1], "a texture's pool freed under the upload-ahead worker's hands: no image is made for it (%d)", (int)(intptr_t)at[1]);
    atomic_store(&g_hold, 0); nr_tex_pool_gone(p, PN); munmap(p, PN); drain(); }
#else
static void ahead_race(void) {}   // (the sanitizer has that function itself)
#endif
static _Atomic int g_stop, g_bad, g_nfreed; static double g_lockms, g_lockmax;
static void *loader(void *u) { int way = (int)(intptr_t)u & 3, id = (int)(intptr_t)u >> 2;
    for (uint32_t k = 1 + 100000u * (uint32_t)id; !atomic_load(&g_stop); k++) { size_t n = 4096u << (k % 6); uint8_t *p = pages(n); fill(p, n, k); NVNmemoryPool o;
        if (way == W_GAME) { game_new(&o, p, n, FL_BUF); ((void (*)(NVNmemoryPool *))gr_impl("nvnMemoryPoolFinalize"))(&o); }
        else { nr_pool_add(p, n); gr_pool_del_begin(); int l = nr_pool_del_late(p); if (!l) nr_pool_del(p); gr_pool_del_end(); if (l) nr_pool_del_pages(); }
        nr_grave_add(9, 0, 0);
        if (differ(p, n, k)) atomic_fetch_add(&g_bad, 1);
        munmap(p, n); atomic_fetch_add(&g_nfreed, 1); }
    return NULL; }
#ifdef __SANITIZE_THREAD__
enum { SLOW = 10 };   // (many times slower, the driver's copies too)
#else
enum { SLOW = 1 };
#endif
static void city(int way, int nt, int sec, int least) {   // threads load the city, one draws
    pthread_t t[4]; atomic_store(&g_stop, 0); atomic_store(&g_nfreed, 0); g_lockms = g_lockmax = 0; for (int i = 0; i < nt; i++) pthread_create(&t[i], NULL, loader, (void *)(intptr_t)(way | i << 2));
    double t0 = ms(); int fr = 0;
    while (ms() - t0 < sec * 1000) { double w = ms(); gr_pool_del_begin(); w = ms() - w; g_lockms += w; if (w > g_lockmax) g_lockmax = w; VkCommandBuffer cb = begin(); busy(cb, 1); nr_sub_commit(); gr_pool_del_end(); frame(); nr_res_frame(); fr++; usleep(500); }
    atomic_store(&g_stop, 1); for (int i = 0; i < nt; i++) pthread_join(t[i], NULL); nr_finish(); drain();
    CHECK(g_nfreed > least / SLOW && fr > 50 / SLOW && !g_bad, "%d pools freed on %d thread%s through %d frames of another, contents right (the drawing thread's wait for its lock: %.3f ms a frame, %.1f at most)", g_nfreed, nt, nt > 1 ? "s" : "", fr, g_lockms / fr, g_lockmax);
    CHECK(!g_late.n && !g_late.held, "nothing left behind (%.1f MB held at most)", g_late.peak / 1048576.0); }
int main(int argc, char **argv) {
    const char *how = argc > 1 ? argv[1] : ""; int imp = !strcmp(how, "import"), own = !strcmp(how, "own");
    if (!imp) setenv("DM_NR_NO_HOST_IMPORT", "1", 1);   // (the phones route: the driver s memory mapped over the pool)
    if (own) setenv("DM_NR_POOL_OWN", "1", 1); if (!strcmp(how, "wait")) setenv("DM_NR_POOL_LATE", "0", 1);
    nr_init(); if (!N.dev) { puts("no device"); return 2; }
    printf("---- %s: pool route %d (0 imported, 1 the driver's memory, 2 a heap)\n", *how ? how : "late", nr_pool_fd_route()); if (!nr_pool_fd_route() != imp || N.host_import != imp) { puts("no such route on this driver"); return 2; }
    VkDeviceMemory m1, m2; big = nr_buf_make(BIG, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &bigm, &m1); rb = nr_buf_make(4 * PN, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rbm, &m2);
    if (*how) {   // every pool waits for the GPU, as before
        for (uint32_t s = 1; s < 4; s++) { uint8_t *p = own ? nr_pool_own_alloc(PN, "test") : pages(PN); fill(p, PN, s); NVNmemoryPool o; game_new(&o, p, PN, FL_BUF); memset(rbm, 0, PN); VkCommandBuffer cb = begin(); busy(cb, g_work); copy_out(cb, p, PN, 0); uint64_t f = nr_sub_commit();
            double t = ms(); int late = game_del(&o); t = ms() - t; int running = !nr_wait(f, 0); CHECK(!late && !running && !known(p), "nvnMemoryPoolFinalize: back once the GPU is done with it (%.1f ms)", t);
            CHECK(!differ(p, PN, s), "the game's memory holds what the pool held"); fill(p, PN, s + 1000); CHECK(!differ(rbm, PN, s), "the GPU copied what the pool held"); if (own) nr_pool_own_free(p); else munmap(p, PN); }
        lock_wait(0, own); same_address(0, own); city(W_GAME, 2, 2, 10);
        printf("%s: %s\n", how, fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0; }
    double a = one(W_OLD, 1), b = one(W_STEPS, 2); CHECK(b < a / 4, "%.2f ms against %.1f ms", b, a);
    double c = one(W_GAME, 3); CHECK(c < a / 4, "nvnMemoryPoolFinalize: %.2f ms against %.1f ms", c, a);
    for (uint32_t s = 4; s < 8; s++) one(s & 1 ? W_STEPS : W_GAME, s);
    lock_wait(1, 0); drain(); same_address(1, 0); other_kinds(); stale_id(); ahead_race();
    {   // the submissions done at once, the frames not yet: views and passes of the frames before may still name it
        uint8_t *p = pages(PN); fill(p, PN, 60); nr_pool_add(p, PN); del(p); begin(); nr_wait(nr_sub_commit(), UINT64_MAX); for (int i = 0; i < PL_FRAMES; i++) frame(); CHECK(g_late.n == 1, "held for %d frames in any case", PL_FRAMES); frame(); CHECK(!g_late.n, "gone the frame after"); munmap(p, PN); }
    {   // a submission not sent yet reads it: held until that one is done
        uint8_t *p = pages(PN); fill(p, PN, 77); nr_pool_add(p, PN); VkCommandBuffer cb = begin(); copy_out(cb, p, PN, 0);
        CHECK(del(p) == 1, "freed while its frame is still being recorded"); fill(p, PN, 78); for (int i = 0; i < 20; i++) frame(); CHECK(g_late.n == 1, "held: that frame is not sent yet");
        busy(cb, 4); uint64_t f = nr_sub_commit(); nr_wait(f, UINT64_MAX); CHECK(!differ(rbm, PN, 77), "the frame drew with the pool's content"); for (int i = 0; i < 12; i++) frame(); CHECK(!g_late.n, "then gone"); munmap(p, PN); }
    {   // the CPU still has to write a submission's result into it
        uint8_t *p = pages(PN); fill(p, PN, 5); NVNmemoryPool o; game_new(&o, p, PN, FL_BUF); VkCommandBuffer cb = begin(); busy(cb, 10); nr_cpu_write_at_end(p + 256, 0, 0xabcd1234u); nr_sub_commit();
        CHECK(!game_del(&o), "a pool a submission's end writes into is waited for"); uint32_t v; memcpy(&v, p + 256, 4); CHECK(v == 0xabcd1234u, "and the result is in it"); munmap(p, PN); }
    {   // two threads ask, then both add, with one place left in the list
        pool_late q = POOL_LATE_INIT; int ok = 1; for (int i = 0; i < 255; i++) ok &= pl_room(&q, 4096) && pl_add(&q, 1, 0, 4096, 1);
        ok &= q.n == q.cap - 1 && pl_room(&q, 4096) && pl_room(&q, 4096); int a = pl_add(&q, 1, 0, 4096, 1), b = pl_add(&q, 1, 0, 4096, 1); CHECK(ok && a && b && q.n == 257, "one place left and two threads at once: both taken (%d, %d)", a, b); free(q.e); }
    {   // the limit
        int late = 0, waited = 0; enum { K = 8, SZ = 16 << 20 }; uint8_t *p[K]; NVNmemoryPool o[K];
        for (int i = 0; i < K; i++) { p[i] = pages(SZ); fill(p[i], SZ, 90u + (uint32_t)i); game_new(&o[i], p[i], SZ, FL_BUF); if (game_del(&o[i])) late++; else waited++; }
        size_t d = 0; for (int i = 0; i < K; i++) { d += differ(p[i], SZ, 90u + (uint32_t)i); munmap(p[i], SZ); }
        CHECK(late == 6 && waited == 2 && !d, "8 pools of 16 MB at once: %d held back, %d waited for (96 MB at most)", late, waited);
        VkCommandBuffer cb = begin(); (void)cb; nr_wait(nr_sub_commit(), UINT64_MAX); for (int i = 0; i < 12; i++) frame(); CHECK(!g_late.n && !g_late.held, "all of it went"); }
    city(W_STEPS, 1, 4, 100); city(W_GAME, 2, 6, 200);
    printf("late: %s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
