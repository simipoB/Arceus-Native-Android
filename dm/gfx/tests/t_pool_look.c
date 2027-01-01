// nr_pool_buf's counting (native/nr_core.c g_look, pool_look_log): what a thread finds in the pool it remembers, what it searches for as another one and after the list changed; three threads at
//   once, nothing lost; one line a minute with those numbers, none with DM_NR_POOL_COUNT=0. The answers themselves are checked too. The pools are entries in the table only: no GPU is asked.
//   And what a lookup costs among 4,000 of them (printed, not judged).   t_pool_look.sh
#define _GNU_SOURCE
#include "../native/nr_core.c"
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
enum { NP = 4000 }; static const uint64_t A = 0x600000000000ull, STEP = 0x200000, SIZE = 0x100000;   // (every other megabyte a pool, a hole between)
static pool_ent f[NP + 1];
static uint64_t at(int i) { return A + (uint64_t)i * STEP; }
static void table(int n) { pthread_mutex_lock(&g_pmu); g_pools = f; g_npools = n; g_cpools = NP + 1; __atomic_add_fetch(&g_pgen, 1, __ATOMIC_RELEASE); pthread_mutex_unlock(&g_pmu); }   // (as pool_put leaves it)
static int right(int i, uint64_t o) { VkBuffer b = VK_NULL_HANDLE; VkDeviceSize off = 0, left = 0; return nr_pool_buf(at(i) + o, &b, &off, &left) && b == (VkBuffer)(uintptr_t)(i + 1) && off == o + (uint64_t)(i % 7) && left == SIZE - o; }
static void zero(void) { memset(&g_look, 0, sizeof g_look); t_plast.gen = 0; t_plast.hits = 0; }
static double ns(struct timespec a, struct timespec b, double n) { return ((double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec)) / n; }
static _Atomic int wrong; enum { EACH = 300000 };
static void *many(void *u) {   // a draw's few buffers: the same pool a few times, then another
    uint32_t r = 1 + (uint32_t)(uintptr_t)u; int i = 0; for (int k = 0; k < EACH; k++) { if (!(k % 3)) { r = r * 1103515245u + 12345u; i = (int)((r >> 8) % NP); } if (!right(i, r & 0xffff0u)) wrong++; }
    pthread_mutex_lock(&g_pmu); g_look.hit += t_plast.hits; t_plast.hits = 0; pthread_mutex_unlock(&g_pmu); return NULL; }   // (a thread's last hits are added at its next search: here, by hand)
static int lines(const char *p, char *last, size_t n) { FILE *g = fopen(p, "r"); char l[600]; int k = 0; if (!g) return -1; while (fgets(l, sizeof l, g)) if (strstr(l, "lookups in")) { k++; snprintf(last, n, "%s", l); } fclose(g); return k; }
int main(int argc, char **argv) {
    (void)argc; int off = getenv("DM_NR_POOL_COUNT") && !strcmp(getenv("DM_NR_POOL_COUNT"), "0");
    for (int i = 0; i <= NP; i++) f[i] = (pool_ent){ .base = (const uint8_t *)(uintptr_t)at(i), .size = SIZE, .buf = (VkBuffer)(uintptr_t)(i + 1), .shift = (VkDeviceSize)(i % 7), .fd = PK_FD };
    char log[300], said[600] = ""; snprintf(log, sizeof log, "%s.log", argv[0]); if (!freopen(log, "w", stderr)) return 2; setvbuf(stderr, NULL, _IONBF, 0);
    // by hand: the list new to this thread, 9 times that pool, another, 4 times, another, a pool more in the list, 3 times, a last search that adds the hits up
    table(NP); zero(); int ok = 1; for (int k = 0; k < 10; k++) ok &= right(1200, (uint64_t)k * 64);
    for (int k = 0; k < 5; k++) ok &= right(3999, 128); ok &= right(0, 0);
    table(NP + 1); for (int k = 0; k < 4; k++) ok &= right(4000, SIZE - 4); ok &= right(17, 4);
    CHECK(ok, "every address found in its pool, at its place");
    CHECK(g_look.hit == 16 && g_look.other == 3 && g_look.list == 2, "counted: %llu in the pool the thread had, %llu as another one, %llu as the list had changed (16, 3, 2)", (unsigned long long)g_look.hit, (unsigned long long)g_look.other, (unsigned long long)g_look.list);
    { VkBuffer b; VkDeviceSize o; int in = nr_pool_buf(at(5) + SIZE, &b, &o, NULL) || nr_pool_buf(at(0) - 1, &b, &o, NULL); CHECK(!in && g_look.other == 5, "an address between two pools or before the first: in none, and counted as a search"); }
    // the line: not before the minute is over, then once
    zero(); for (int k = 0; k < 1000; k++) right(k % 4 ? 7 : 8, 0);   // (7 7 7 8: half of them in the pool the thread had)
    for (int k = 0; k < 100; k++) nr_pool_late_frame(); int l0 = lines(log, said, sizeof said);
    if (!off) g_look.at -= 61000000000ull; nr_pool_late_frame(); int l1 = lines(log, said, sizeof said); nr_pool_late_frame(); int l2 = lines(log, said, sizeof said);
    if (off) CHECK(!l0 && !l1 && !l2, "DM_NR_POOL_COUNT=0: nothing said");
    else { CHECK(!l0 && l1 == 1 && l2 == 1, "one line when a minute is over (%d before, %d after, %d a frame later)", l0, l1, l2);
        CHECK(strstr(said, " 998 lookups in 61 s, 10 a frame: 49.9 % in the pool the thread had last; searched for among 4001 pools: 50.0 % as another one, 0.1 % as the list had changed") != NULL, "it says: %s", said); }   // (998: the last two hits wait for the next search)
    // three threads
    zero(); table(NP); pthread_t t[3]; for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, many, (void *)(uintptr_t)i); for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    uint64_t all = g_look.hit + g_look.other + g_look.list; CHECK(!wrong && all == 3 * EACH, "three threads: %llu lookups of %d counted, %d wrong", (unsigned long long)all, 3 * EACH, wrong);
    // the cost
    if (argc < 2) { struct timespec a, b; uint64_t sum = 0; VkBuffer v; VkDeviceSize o, l; int H = 50000000, M = 3000000; right(5, 0);
        clock_gettime(CLOCK_MONOTONIC, &a); for (int k = 0; k < H; k++) { nr_pool_buf(at(5) + (uint64_t)(k & 0xffff), &v, &o, &l); sum += o; } clock_gettime(CLOCK_MONOTONIC, &b); double h = ns(a, b, H);
        uint32_t r = 7; clock_gettime(CLOCK_MONOTONIC, &a); for (int k = 0; k < M; k++) { r = r * 1103515245u + 12345u; nr_pool_buf(at((int)((r >> 8) % NP)), &v, &o, &l); sum += o; } clock_gettime(CLOCK_MONOTONIC, &b);
        printf("a lookup on this PC: %.2f ns in the pool the thread had, %.0f ns searched for among %d (%llu)\n", h, ns(a, b, M), NP, (unsigned long long)(sum & 1)); }
    remove(log); printf("SUMMARY: %s\n", fails ? "FAILED" : "all right"); return fails != 0;
}
