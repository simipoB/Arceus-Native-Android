// The native renderer's own start on a simulated GPU: nr_init and the game's first memory pool as a phone runs them, and what was decided on the way. t_vkdev does this for the
// older engine (nvn_vk.c mtl_init) only, and every player gets this one. Checked: the device is made; the pool is the GPU's memory (read and written by both sides) or the app is
// told that there is no way (dm_nr_nopool_note: the older engine at the next start, nr_fallback.h); how BC textures are read, and what the app is told of it (dm_tex_note);
// that the setup converts them exactly where this renderer reads converted ones (tex_prefill.c --gpu-check-only: the pack is 6-10 GB and minutes of work); whether the
// upload-ahead worker runs.
//   t_nrinit              as the driver has it
//   t_nrinit nomap        the memory it exports can not be mapped (mmap: errno 38, MediaTek's PowerVR BXM-8-256, Galar #431 #441), on a phone without a dma-buf heap
//   t_nrinit nomap heap   the same on a phone with one (/dev/dma_heap: memfds here, which lavapipe imports as dma-bufs)
//   t_nrinit nomap heap bad   ... whose dma-bufs the driver takes, but what it reads through them is not what the game wrote
//   t_nrinit compact      the player chose Compact for the texture format (DM_VK_BC_TRANSCODE=on)
// One DECIDED line a run; the expected values are written out below (want_*), not asked of the engine's rule table. Built by build_nrinit.sh, run by run_simdev.sh all
#include "nr.h"
#include "nvn_fmt_vk.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static int g_nomap, g_heap, g_bad, g_compact, g_in_add, g_heap_opens, g_note, g_second_note, g_second_early, g_fails;
static int g_hfd[64], g_nhfd;   // (the pretended heap's dma-bufs)
void dm_nr_nopool_note(void) { g_note++; }
void dm_nr_heap_note(void) { g_second_note++; }   // (the heap is tried as the second choice: a crash on it sends the phone to the older engine, nr_fallback.h)
static char g_told[16]; void dm_tex_note(const char *w) { snprintf(g_told, sizeof g_told, "%s", w); }
int tex_prefill_main(int argc, char **argv);   // (tex_prefill.c, its main renamed)
void nr_tex_preupload(const tex_t *t);
// the device is lavapipe's: features only the phone has are left off it (golden_play.c's filter, DM_SIMGAP), but not out of the engine's own copy, which decides from ETC2 / ASTC
//   after the device is made how BC textures are read. The shading rate, decided before it, goes with its feature
void golden_device_info(VkDeviceCreateInfo *ci);
void nr_test_device_info(VkDeviceCreateInfo *ci) {
    static VkPhysicalDeviceFeatures2 f2; const VkBaseInStructure *s = ci->pNext;
    if (s && s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) { f2 = *(const VkPhysicalDeviceFeatures2 *)s; ci->pNext = &f2; }
    golden_device_info(ci);
#ifdef NRI_VRS   // (build_nrinit.sh: this tree's renderer has one)
    for (s = ci->pNext; s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR && !((const VkPhysicalDeviceFragmentShadingRateFeaturesKHR *)s)->pipelineFragmentShadingRate) N.vrs = 0;
#endif
}

// the phone's kernel, for the renderer's own calls (nr_pool_fd.c; lavapipe's own go to libc under other names)
void *mmap(void *a, size_t n, int p, int f, int fd, off_t o) {
    int heap = 0; for (int i = 0; i < g_nhfd; i++) heap |= g_hfd[i] == fd;
    if (g_nomap && g_in_add && fd >= 0 && (f & MAP_SHARED) && !heap) { errno = ENOSYS; return MAP_FAILED; }
    if (g_bad && heap && (f & MAP_SHARED)) { static int other = -1; if (other < 0) other = memfd_create("other", MFD_CLOEXEC); if (ftruncate(other, (off_t)n)) return MAP_FAILED; fd = other; }
    return (void *)syscall(SYS_mmap, a, n, p, f, fd, o);
}
int access(const char *p, int m) { if (strstr(p, "/dev/dma_heap/")) { if (g_heap) return 0; errno = ENOENT; return -1; } return (int)syscall(SYS_faccessat, AT_FDCWD, p, m); }
int open(const char *p, int fl, ...) {
    va_list v; va_start(v, fl); int m = fl & O_CREAT ? va_arg(v, int) : 0; va_end(v);
    if (strstr(p, "/dev/dma_heap/")) { g_heap_opens++; if (!g_heap) { errno = ENOENT; return -1; } return (int)syscall(SYS_openat, AT_FDCWD, "/dev/null", O_RDONLY | O_CLOEXEC, 0); }
    return (int)syscall(SYS_openat, AT_FDCWD, p, fl, m);
}
struct heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };   // (linux/dma-heap.h)
int ioctl(int fd, unsigned long rq, ...) {
    va_list v; va_start(v, rq); void *a = va_arg(v, void *); va_end(v);
    if (g_heap && rq == _IOWR('H', 0x0, struct heap_alloc)) { struct heap_alloc *h = a; int m = memfd_create("dma_heap", MFD_CLOEXEC); if (!g_nhfd) g_second_early = g_second_note;
        if (m < 0 || ftruncate(m, (off_t)h->len)) return -1; if (g_nhfd < 64) g_hfd[g_nhfd++] = m; h->fd = (uint32_t)m; return 0; }
    return (int)syscall(SYS_ioctl, fd, rq, a);
}

#define CHECK(c, ...) do { int ok_ = !!(c); g_fails += !ok_; printf("%s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); putchar('\n'); } while (0)
static const char *env(const char *k) { const char *e = getenv(k); return e ? e : ""; }
// ---------- what each GPU should get, by its own report (SIMDEV_*, profile_env.py) ----------
static int prof_bc(void) { const char *e = strrchr(env("SIMDEV_EXPECT"), ','); return e ? atoi(e + 1) : 1; }   // (the driver lists BC textures; plain lavapipe does)
static uint32_t ven(void) { return (uint32_t)strtoul(env("SIMDEV_VENDOR"), NULL, 0); }
// PowerVR (Arceus #32) and the Mali-G615 on Arm's driver before r49 (#110) read BC textures decoded, unless the player chose Compact; the rest without BC converted
static int decodes(void) { return ven() == 0x1010 || (ven() == 0x13B5 && strstr(env("SIMDEV_DEVICE_NAME"), "G615") && strtoul(env("SIMDEV_DRIVER_VERSION"), NULL, 0) >> 22 < 49); }
static const char *want_tex(void) { return prof_bc() ? "native" : !g_compact && decodes() ? "decoded" : "converted"; }
static int in(const char *list) { char k[80]; snprintf(k, sizeof k, " %s ", *env("SIMDEV_PROFILE") ? env("SIMDEV_PROFILE") : "lavapipe"); return strstr(list, k) != NULL; }

static int setup_converts(const char *bc_transcode) {   // the setup's own question, in a process of its own on the phone (so before nr_init sets anything): 1 it converts, 0 not
    if (bc_transcode) setenv("DM_VK_BC_TRANSCODE", bc_transcode, 1); else unsetenv("DM_VK_BC_TRANSCODE");
    char *av[] = { "tex_prefill", "--gpu-check-only", NULL }; int r = tex_prefill_main(2, av); unsetenv("DM_VK_BC_TRANSCODE");
    return r == 0 ? 1 : r == 4 || r == 6 ? 0 : -1;   // (4: the GPU has BC textures, 6: the engine decodes them there)
}
static char *g_log; static int g_lfd = -1, g_err = -1;   // the engine's log (stderr), kept to be checked, then passed on
static int logged(const char *s) { fflush(stderr); off_t n = lseek(g_lfd, 0, SEEK_CUR); g_log = realloc(g_log, (size_t)n + 1); n = pread(g_lfd, g_log, (size_t)n, 0); g_log[n > 0 ? n : 0] = 0; return strstr(g_log, s) != NULL; }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) { g_nomap |= !strcmp(argv[i], "nomap"); g_heap |= !strcmp(argv[i], "heap"); g_bad |= !strcmp(argv[i], "bad"); g_compact |= !strcmp(argv[i], "compact"); }
    setvbuf(stdout, NULL, _IOLBF, 0); setenv("DM_SIMGAP", "1", 1);
    int conv_on = setup_converts("on"), conv_off = setup_converts("off"), conv = g_compact ? conv_on : setup_converts(NULL); if (g_compact) setenv("DM_VK_BC_TRANSCODE", "on", 1);
    g_lfd = memfd_create("log", 0); g_err = dup(2); dup2(g_lfd, 2);
    nr_init();
    if (!N.dev) { logged(""); (void)!write(g_err, g_log, strlen(g_log)); puts("FAIL no device"); fflush(stdout); _exit(1); }
    const char *tex = nvn_fmt_vk_transcode(0x46) ? "converted" : nvn_fmt_vk_decode(0x46) ? "decoded" : "native";
    CHECK(!strcmp(tex, want_tex()), "BC textures %s, %s expected", tex, want_tex());
    CHECK(conv == !strcmp(tex, "converted"), "the setup %s the textures, the renderer reads them %s", conv > 0 ? "converts" : conv ? "gives no answer on" : "leaves", tex);
    CHECK(!strcmp(g_told, prof_bc() ? "native" : decodes() ? "decode" : "compact"), "the app is told: %s", *g_told ? g_told : "nothing");   // (the GPU's rule, whatever the player chose)
    CHECK(conv_on == !prof_bc() && conv_off == 0, "DM_VK_BC_TRANSCODE=on: the setup %s; =off: %s", conv_on ? "converts" : "does not", conv_off ? "converts" : "does not");

    // the pools: a driver with no external memory at all has no route in any run; the export mapped is the normal case; without it only the heap is left (the Xclipse 9xx' first choice;
    //   PowerVR's and Mali's second, 12-31), where the driver takes dma-bufs
    int none = in(" mali-g72-r14p0 "), first = in(" xclipse-920 xclipse-940 xclipse-950 "), pvr = ven() == 0x1010, second = !none && !N.host_import && (pvr || ven() == 0x13B5);
    if (g_bad && !second) { logged(""); (void)!write(g_err, g_log, strlen(g_log)); puts("SKIP the heap is not this GPU's second choice"); fflush(stdout); _exit(g_fails != 0); }
    size_t P = 4u << 20; uint8_t *b = (uint8_t *)syscall(SYS_mmap, NULL, P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0L);
    for (size_t i = 0; i < P; i += 4) *(uint32_t *)(b + i) = (uint32_t)i * 2654435761u;
    g_in_add = 1; nr_pool_add(b, P); g_in_add = 0;
    VkBuffer vb = VK_NULL_HANDLE; VkDeviceSize vo = 0; int have = nr_pool_buf((uint64_t)(uintptr_t)b, &vb, &vo, NULL), route = nr_pool_fd_route();
    const char *how = !have ? "none" : N.host_import ? "host import" : route == 2 ? "dma-buf heap" : route == 1 ? "export" : "?";
    int want = !none && (N.host_import || !g_nomap || (g_heap && !g_bad && (first || second))), tried = g_nomap && g_heap && second;
    CHECK(have == want, "the first pool: %s, %s expected", how, want ? "backed" : "no route");
    CHECK(g_note == !have, "the app %s told that there is no route", g_note ? "is" : "is not");
    CHECK(g_second_note == tried && g_second_early == tried, "the app %s told that the heap is tried as the second choice%s", g_second_note ? "is" : "is not", g_second_note ? g_second_early ? ", before the driver has a dma-buf" : ", too late for a crash in the driver" : "");
    if (!have) { size_t i = 0; while (i < P && *(uint32_t *)(b + i) == (uint32_t)i * 2654435761u) i += 4; CHECK(i == P, "the pool that could not be backed holds what the game wrote"); }
    if (have) {   // the pool is one memory for both sides
        void *rm; VkBuffer rb = nr_buf_make(P, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rm, NULL);
        *(uint32_t *)b = 0x31122026; *(uint32_t *)(b + P - 4) = 0x20261231;   // (written after it was backed)
        VkCommandBuffer cb = nr_once_begin(); VkBufferCopy cp = { vo, 0, P }; nrv.vkCmdCopyBuffer(cb, vb, rb, 1, &cp); nr_once_end(cb);
        CHECK(!memcmp(rm, b, P), "the GPU reads what the game wrote, before and after");
        VkBuffer src = nr_buf_make(4096, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rm, NULL); memset(rm, 0x5a, 4096);
        cb = nr_once_begin(); VkBufferCopy c2 = { 0, vo + 8192, 4096 }; nrv.vkCmdCopyBuffer(cb, src, vb, 1, &c2); nr_once_end(cb);
        CHECK(!memcmp(b + 8192, rm, 4096) && b[8191] != 0x5a, "the game reads what the GPU wrote");
    }
    // the upload-ahead worker: asked with a texture it does not take (multisampled), so only the decision is made. Off on a PowerVR that came to this renderer by the heap
    tex_t t; memset(&t, 0, sizeof t); t.mem = b; t.has_layout = 1; t.d.target = NVN_TEXTURE_TARGET_2D; t.d.samples = 4; nr_tex_preupload(&t);
    int ahead = logged("packaged textures: uploaded ahead"), atdraw = logged("packaged textures: uploaded at their first draw");
    int want_ahead = !(pvr && have && route == 2);
    CHECK(ahead == want_ahead && atdraw == !want_ahead, "packaged textures uploaded %s", ahead ? "ahead by the worker" : atdraw ? "at their first draw" : "(nothing said)");
    logged(""); (void)!write(g_err, g_log, strlen(g_log));
    printf("DECIDED textures %s | setup %s | pool %s | heap opened %d | older engine next %s | worker %s\n", tex, conv > 0 ? "converts" : conv ? "?" : "nothing to do", how, g_heap_opens, g_note ? "yes" : "no", ahead ? "on" : "off");
    fflush(stdout); _exit(g_fails != 0);
}
