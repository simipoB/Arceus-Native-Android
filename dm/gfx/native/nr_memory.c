// The renderer's GPU memory, counted, and given back when the phone runs short (for phones of 6 and 8 GB: Android ends the app with the most memory first).
//   - every vkAllocateMemory / vkFreeMemory goes through nrv: counted here by size (nr_memory_install), so the log's total is exact, whoever asked for it;
//   - nr_memory_log: one line, from the log thread once a minute (android_main.c log_mirror): the total, the game's pools (nr_core.c nr_pool_stats: how much of them the
//     GPU has read as a buffer at all; the rest only holds textures the renderer has images of), the images (nr_tex.c), and what is left over;
//   - nr_mem_pressure (any thread; why as nvn_vk_mem_pressure's: 1 the phone's available memory low, 2 Android asked, 3 the app left the screen) asks, nr_memory_frame
//     serves it at a frame's end on the drawing thread: textures uploaded ahead and not drawn yet go (their first draw uploads them), and the worker's budget is a
//     quarter for a minute. At most every 10 s. Before 12-30 only the older engine did any of this: with this renderer drawing, nothing was given back.
//   DM_NR_MEM_PRESSURE=0: nothing given back
#include "nr.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __ANDROID__
#include <malloc.h>
#endif

enum { MH = 4096 };
typedef struct ment { VkDeviceMemory m; VkDeviceSize n; struct ment *next; } ment;
static ment *g_mh[MH]; static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_live, g_peak; static unsigned g_nlive;
static PFN_vkAllocateMemory p_alloc; static PFN_vkFreeMemory p_free;
static unsigned mh(VkDeviceMemory m) { uint64_t v = (uint64_t)(uintptr_t)m; v ^= v >> 33; v *= 0xff51afd7ed558ccdull; return (unsigned)(v >> 40) % MH; }
static VKAPI_ATTR VkResult VKAPI_CALL c_alloc(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *cb, VkDeviceMemory *m) {
    VkResult r = p_alloc(d, ai, cb, m); if (r) return r;
    ment *e = malloc(sizeof *e); if (!e) return r;
    e->m = *m; e->n = ai->allocationSize; unsigned h = mh(*m);
    pthread_mutex_lock(&g_mu); e->next = g_mh[h]; g_mh[h] = e; g_live += e->n; g_nlive++; if (g_live > g_peak) g_peak = g_live; pthread_mutex_unlock(&g_mu);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL c_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *cb) {
    if (m) { ment *e = NULL; pthread_mutex_lock(&g_mu);   // (off the list before the driver can hand the same handle out again)
        for (ment **pp = &g_mh[mh(m)]; *pp; pp = &(*pp)->next) if ((*pp)->m == m) { e = *pp; *pp = e->next; g_live -= e->n; g_nlive--; break; }
        pthread_mutex_unlock(&g_mu); free(e); }
    p_free(d, m, cb);
}
void nr_memory_install(void) { if (nrv.vkAllocateMemory == c_alloc) return; p_alloc = nrv.vkAllocateMemory; p_free = nrv.vkFreeMemory; nrv.vkAllocateMemory = c_alloc; nrv.vkFreeMemory = c_free; }
uint64_t nr_memory_live(uint64_t *peak, unsigned *n) { pthread_mutex_lock(&g_mu); uint64_t v = g_live; if (peak) *peak = g_peak; if (n) *n = g_nlive; pthread_mutex_unlock(&g_mu); return v; }

void nr_memory_log(void) {
    if (!N.dev) return;
    nr_pool_stat p; nr_pool_stats(&p); uint64_t peak, img, tgt, ahead, live; unsigned n; live = nr_memory_live(&peak, &n); nr_img_stats(&img, &tgt, &ahead);
    double M = 1048576.0; uint64_t known = p.live + img + g_nr_scratch + g_nr_stage;
    NLOG("[mem] GPU memory %.0f MB in %u blocks (at most %.0f): the game's pools %.0f MB in %d (never read as a buffer: %.0f MB in %d, the largest %.0f MB, flags %#x), images %.0f MB (drawn into %.0f, uploaded ahead and not drawn %.0f), "
         "uploads' scratch %.0f MB (at most %.0f), the worker's %.0f, other %.0f MB; pools of render targets left without memory %.0f MB in %d", live / M, n, peak / M, p.live / M, p.n, p.unread / M, p.nunread, p.big / M, (unsigned)p.big_flags, img / M, tgt / M, ahead / M,
         g_nr_scratch / M, g_nr_scratch_most / M, g_nr_stage / M, live > known ? (live - known) / M : 0, p.bare / M, p.nbare);
    uint64_t cr, cp; uint32_t co, ca; nr_code_stats(&cr, &cp, &co, &ca); NLOG("[mem] shaders' code: %u of %u packed away (%.1f MB), %.1f MB of the others here and again in the driver", co, ca, cp / M, cr / M);
#ifdef __ANDROID__
    struct mallinfo h = mallinfo(); NLOG("[mem] the C heap (the engine's and the GPU driver's): %.0f MB in use, %.0f MB mapped for it", (double)h.uordblks / M, (double)h.hblkhd / M);
#endif
}

static _Atomic int g_req; static uint64_t g_last; static _Atomic uint64_t g_cut_until;
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void nr_mem_pressure(int why) { atomic_store(&g_req, why > 0 ? why : 1); }
int nr_memory_short(void) { uint64_t c = atomic_load_explicit(&g_cut_until, memory_order_relaxed); return c && now_ns() < c; }   // (the upload-ahead worker: a quarter of its budget)
void nr_memory_frame(void) {
    if (!atomic_load_explicit(&g_req, memory_order_relaxed) || g_nr_sub || !N.dev) return;
    extern int gr_pool_del_try(void) __attribute__((weak)); extern void gr_pool_del_end(void) __attribute__((weak));   // (gr_exec.c: no images go while another thread records draws)
    uint64_t t = now_ns();
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_MEM_PRESSURE"); on = !(e && !strcmp(e, "0")); }
    if (!on || (g_last && t - g_last < 10000000000ull)) { atomic_store(&g_req, 0); return; }
    if (gr_pool_del_try && !gr_pool_del_try()) return;   // (recording: the next frame)
    int why = atomic_exchange(&g_req, 0);
    g_last = t; atomic_store(&g_cut_until, t + 60000000000ull);
    uint64_t b = 0; int n = nr_img_drop_ahead(&b); if (gr_pool_del_try && gr_pool_del_end) gr_pool_del_end();
    static const char *const W[] = { "", "the phone's available memory is low", "Android asked", "the game left the screen" };
    NLOG("[mem] pressure (%s): %d textures uploaded ahead and not drawn yet given back (%.0f MB); for a minute fewer are uploaded ahead", W[why <= 3 ? why : 1], n, b / 1048576.0);
}
