// Native renderer: the rest of the backend API (see nr.h): window state set by the game's NVN device, and presenting the game's window texture on the screen
#include "nr.h"
#include "nvn_tex.h"
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#include "nvn_ovl.h"   // dm_picture_box (the menu's Picture setting)
#ifdef __ANDROID__
#include <android/native_window.h>
#include <vulkan/vulkan_android.h>
#endif

void nr_set_origin_lower_left(int on) { if (N.origin_ll != on) NLOG("window origin: %s", on ? "lower left (GL)" : "upper left"); N.origin_ll = on; }
void nr_set_depth_zero(int on) { if (N.depth_zero != on) NLOG("depth mode: %s", on ? "near = 0" : "near = -w (GL)"); N.depth_zero = on; }
void nr_set_tex_pool_n(int n) { N.tex_pool_n = n; }

// ---------- The screen: a FIFO swapchain the size of the window, each present a blit of the game's window texture scaled to fit (black bars), flipped for the
// lower-left origin, through a swapchain format of the same sRGB-ness so its bytes reach the screen as they are ----------
void *front_metal_layer(void) __attribute__((weak));   // the app's window (Android: its ANativeWindow), NULL while there is none
enum { SC_MAX = 32, NSLOT = 3 };
static struct { void *win; VkSurfaceKHR surf; VkSwapchainKHR sc; VkImage img[SC_MAX]; uint32_t n; VkFormat fmt; VkExtent2D ext, lext; uint32_t ww, wh; int rot; int srgb;
                VkSemaphore acq[NSLOT], acqx[NSLOT][3], done[SC_MAX]; VkFence fence[NSLOT]; VkCommandPool pool; VkCommandBuffer cb[NSLOT]; uint32_t slot; } W;
int nr_sc_rot(void) { return W.rot; }
static pthread_mutex_t g_wmu = PTHREAD_MUTEX_INITIALIZER;
// ---------- Pre-acquired images: with the present thread on, it alone touches the swapchain. vkQueuePresentKHR can block a refresh or more in Android's queueBuffer,
// and the swapchain is externally synchronized for acquire and present alike, so a render thread acquiring under the same lock waited out whole presents
// (Scarlet battle on the S25+, 12-02: "image acquire 30.7 ms" a frame with 6 images and a 19 ms GPU, about 20 fps). Now the present thread acquires the next images
// itself when it has no present to run (2 ms tries, so a present queued meanwhile is never held up), up to the images the swapchain can have out at once, each
// with a semaphore of its own pool; the render thread takes them ready (frame generation's pictures too, without waiting) and gives the semaphores back once its
// slot's fence passed. Remade with each swapchain. OFF by default (12-02 S25+ Scarlet battle: acquire waits stayed ~24 ms with it); DM_NR_PREACQUIRE=1 turns it on
enum { PA_SEM = 16, PA_MAX = 8 };
static struct { VkSemaphore sem[PA_SEM]; uint8_t used[PA_SEM]; uint32_t ridx[PA_MAX]; int rsem[PA_MAX]; int head, tail, cap, acquiring, pause, made;
                int slot_sem[3][4], slot_n[3]; uint64_t waits, taken; } PA;
static int pa_on(void);
static void pa_make(uint32_t nimg, uint32_t minimg) {   // (swap_make_now, the render thread waiting for it: the present thread is drained and paused)
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (int i = 0; i < PA_SEM; i++) { if (!PA.sem[i]) nrv.vkCreateSemaphore(N.dev, &sci, NULL, &PA.sem[i]); PA.used[i] = 0; }
    PA.head = PA.tail = 0; memset(PA.slot_n, 0, sizeof PA.slot_n);
    int cap = (int)nimg - (int)minimg; if (cap < 1) cap = 1; if (cap > PA_MAX - 1) cap = PA_MAX - 1; PA.cap = cap; PA.made = 1;
}
static void pa_drop(void) {   // (swap_destroy_now, after the queues are idle: semaphores an acquire signalled and nobody waited on cannot be used again)
    for (int i = 0; i < PA_SEM; i++) if (PA.sem[i]) { nrv.vkDestroySemaphore(N.dev, PA.sem[i], NULL); PA.sem[i] = VK_NULL_HANDLE; }
    PA.head = PA.tail = 0; PA.made = 0;
}
// A screen slower than the game (slow_screen.h): the image asked for with a fence instead of a semaphore, kept until it is ready
#include "slow_screen.h"
static slow_screen g_ss; static struct { VkFence f; uint32_t idx; int held; } SH;
static void slow_drop(void) {   // (the swapchain goes: its image with it; a fence that does not come is left behind, it may still be in use)
    if (SH.held) { if (nrv.vkWaitForFences(N.dev, 1, &SH.f, VK_TRUE, 500000000ull) == VK_SUCCESS) nrv.vkResetFences(N.dev, 1, &SH.f); else SH.f = VK_NULL_HANDLE; SH.held = 0; }
    ss_reset(&g_ss);
}
static void swap_destroy_now(void) {
    if (!N.dev) return;
    nr_queue_idle_all();
    slow_drop(); pa_drop();
    nr_scale_sc_drop(); nr_ovl_sc_drop();   // (their kept views of this swapchain's images: a new one may get the same image handles, Arm's driver does)
    if (W.pool) {   // (a present dropped with its swapchain leaves its semaphore signalled: fresh ones, so the next submit never signals a signalled one)
        VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        for (int i = 0; i < SC_MAX; i++) { nrv.vkDestroySemaphore(N.dev, W.done[i], NULL); nrv.vkCreateSemaphore(N.dev, &sci, NULL, &W.done[i]); } }
    if (W.sc) nrv.vkDestroySwapchainKHR(N.dev, W.sc, NULL); W.sc = VK_NULL_HANDLE; W.n = 0;
    if (W.surf) nrv.vkDestroySurfaceKHR(N.inst, W.surf, NULL); W.surf = VK_NULL_HANDLE; W.win = NULL;
}
static int swap_make_now(void *win, int srgb) {
#ifdef __ANDROID__
    PFN_vkCreateAndroidSurfaceKHR cs = (PFN_vkCreateAndroidSurfaceKHR)nrv.vkGetInstanceProcAddr(N.inst, "vkCreateAndroidSurfaceKHR");
    VkAndroidSurfaceCreateInfoKHR si = { .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, .window = (ANativeWindow *)win };
    if (!cs || cs(N.inst, &si, NULL, &W.surf)) { NRED_ONCE(111, "window: no surface"); return 0; }
#else
    (void)win; (void)srgb; return 0;
#endif
    VkBool32 ok = 0; nrv.vkGetPhysicalDeviceSurfaceSupportKHR(N.pd, N.qf, W.surf, &ok); if (!ok) { NRED_ONCE(112, "window: this queue cannot present"); return 0; }
    VkSurfaceCapabilitiesKHR caps; nrv.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(N.pd, W.surf, &caps);
    uint32_t nf = 0; nrv.vkGetPhysicalDeviceSurfaceFormatsKHR(N.pd, W.surf, &nf, NULL); VkSurfaceFormatKHR fm[64]; if (nf > 64) nf = 64; nrv.vkGetPhysicalDeviceSurfaceFormatsKHR(N.pd, W.surf, &nf, fm);
    VkFormat want = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; W.fmt = nf ? fm[0].format : want;
    for (uint32_t i = 0; i < nf; i++) if (fm[i].format == want) W.fmt = want;
    W.srgb = srgb;
    W.ext = caps.currentExtent;
#ifdef __ANDROID__
    if (W.ext.width == 0xffffffffu || 1) { W.ext.width = (uint32_t)ANativeWindow_getWidth((ANativeWindow *)win); W.ext.height = (uint32_t)ANativeWindow_getHeight((ANativeWindow *)win); }
    W.ww = W.ext.width; W.wh = W.ext.height;   // (the window's size the swapchain was made for: present_body remakes it when the window changes size)
#endif
    // DM_NR_SC_LIMIT=<lines> (opt-in until checked on phones): a window taller than that (a 1440p panel) gets a swapchain that size and the display scales it
    //   up (Android's swapchain scales to the window): no full-panel write each frame, and the game's 3D is never above 1080p anyway
    { const char *e = getenv("DM_NR_SC_LIMIT"); uint32_t lim = e ? (uint32_t)atoi(e) : 0, sh = W.ext.width < W.ext.height ? W.ext.width : W.ext.height;
      if (lim >= 480 && sh > lim) { uint32_t w = (uint32_t)((uint64_t)W.ext.width * lim / sh) & ~1u, h = (uint32_t)((uint64_t)W.ext.height * lim / sh) & ~1u;
          if (w >= caps.minImageExtent.width && h >= caps.minImageExtent.height && w <= caps.maxImageExtent.width && h <= caps.maxImageExtent.height) {
              static int said; if (!said++) NLOG("window: %ux%u, swapchain %ux%u (DM_NR_SC_LIMIT=%u: the display scales it up)", W.ext.width, W.ext.height, w, h, lim);
              W.ext.width = w; W.ext.height = h; } } }
    // Pre-rotation (DM_NR_PRETRANSFORM=1, opt-in until checked on phones; nvn_vk.c had the same): the panel is portrait and the game landscape, so with an
    //   IDENTITY swapchain the compositor turns every frame, which can take the layer off the display's overlay planes into a GPU pass. Made in the panel's
    //   orientation instead, the upscaler and the touch overlay draw the picture already turned (their shaders' rot). Only when the upscaler can be made
    W.lext = W.ext; W.rot = 0; VkSurfaceTransformFlagBitsKHR pre = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    { const char *e = getenv("DM_NR_PRETRANSFORM"); VkSurfaceTransformFlagBitsKHR t = caps.currentTransform;
      int q = t == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? 1 : t == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2 : t == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3 : 0;
      if (e && atoi(e) && q && nr_scale_ready(W.fmt)) { W.rot = q; pre = t; if (q & 1) W.ext = (VkExtent2D){ W.lext.height, W.lext.width }; }
      static int said; if (e && atoi(e) && !said++) NLOG("window: pre-rotation %s (surface transform 0x%x)", W.rot ? "on" : q ? "off: the upscaler cannot be made" : "not needed", (unsigned)t); }
    // (frame generation: up to 4 images a frame in flight, nr_fg.c, and the next frame's acquired while the last ones still wait for their time; with 4 more, 4x
    //   got only 1.5 pictures a frame on the S26+ (none free within 4 ms: 2x and 3x in turn, 300 of 750 uneven), so 7 more (DM_NR_FG_IMAGES 2..10); else one more
    //   than before for the frame the present thread holds for its place)
    int fgx = 2; if (nr_fg_on()) { const char *e = getenv("DM_NR_FG_IMAGES"); fgx = e && atoi(e) >= 2 && atoi(e) <= 10 ? atoi(e) : 7; }
    uint32_t want_n = caps.minImageCount + (uint32_t)fgx;
    if (caps.maxImageCount && want_n > caps.maxImageCount) want_n = caps.maxImageCount;
    VkSwapchainCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = W.surf, .minImageCount = want_n, .imageFormat = W.fmt, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = W.ext, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .preTransform = pre,
        .compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE };
    if (!(caps.supportedCompositeAlpha & ci.compositeAlpha)) for (uint32_t b = 1; b <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; b <<= 1) if (caps.supportedCompositeAlpha & b) { ci.compositeAlpha = (VkCompositeAlphaFlagBitsKHR)b; break; }
    VkResult r = nrv.vkCreateSwapchainKHR(N.dev, &ci, NULL, &W.sc);
    if (r && W.rot) { NLOG("[RED] window: turned swapchain not made (%d): again unturned", r); W.rot = 0; W.ext = W.lext; ci.imageExtent = W.ext;
        ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform; r = nrv.vkCreateSwapchainKHR(N.dev, &ci, NULL, &W.sc); }
    if (r) { NLOG("[RED] window: swapchain %ux%u not made (%d)", W.ext.width, W.ext.height, r); return 0; }
    W.n = SC_MAX; nrv.vkGetSwapchainImagesKHR(N.dev, W.sc, &W.n, W.img);
    if (!W.pool) {
        VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = N.qf };
        nrv.vkCreateCommandPool(N.dev, &pi, NULL, &W.pool);
        VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = W.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = NSLOT };
        nrv.vkAllocateCommandBuffers(N.dev, &ai, W.cb);
        VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO }; VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
        for (int i = 0; i < NSLOT; i++) { nrv.vkCreateSemaphore(N.dev, &sci, NULL, &W.acq[i]); for (int k = 0; k < 3; k++) nrv.vkCreateSemaphore(N.dev, &sci, NULL, &W.acqx[i][k]); nrv.vkCreateFence(N.dev, &fci, NULL, &W.fence[i]); }
        for (int i = 0; i < SC_MAX; i++) nrv.vkCreateSemaphore(N.dev, &sci, NULL, &W.done[i]);
    }
    W.win = win;
    pa_make(W.n, caps.minImageCount);
    NLOG("window: %ux%u, %u images, format %d%s", W.ext.width, W.ext.height, W.n, W.fmt, pa_on() ? "; the present thread acquires them" : "");
    return 1;
}
// making and dropping the surface on a thread of its own: the present runs on a game thread whose stack is the game's, and releasing an Android surface calls into
// Java, which aborts on such a stack (the older engine found this: nvn_vk.c swap_job_run)
struct swap_job { int make; void *win; int srgb, r; };
static void *swap_job_main(void *p) { struct swap_job *j = p; if (j->make) j->r = swap_make_now(j->win, j->srgb); else swap_destroy_now(); return NULL; }
static int swap_job(int make, void *win, int srgb) { struct swap_job j = { make, win, srgb, 0 }; pthread_t t; if (pthread_create(&t, NULL, swap_job_main, &j)) return 0; pthread_join(t, NULL); return j.r; }
static void present_drain(void);
static int present_lost_take(void);
void nr_window_term(void) { if (!N.dev) return; pthread_mutex_lock(&g_wmu); present_drain(); present_lost_take(); if (W.sc || W.surf) swap_job(0, NULL, 0); pthread_mutex_unlock(&g_wmu); }

// ---------- Frame pacing (VK_GOOGLE_display_timing), as the older engine paces by default (nvn_vk.c pace_time, vk_pace.h vkp_want_grid): each frame asks to be shown
// one frame interval (1 / the game's frame rate, whole refreshes of the display) after the one before, on the display's own vsyncs, a full interval ahead of being handed
// over; a late frame takes a full lead again. The display's refresh is asked once a second (Android changes the mode after the swapchain is made). Every 10 s the display's
// record goes to the log: frames shown, uneven (more than half a refresh off the interval), pauses (over 4 intervals), mean interval. DM_NR_PACE=0: off
#include "vk_pace.h"
#include <time.h>
#include <errno.h>
#include <pthread.h>
int nr_fps_target(void);
static vk_pacer g_vkp; static uint64_t g_refresh, g_pid;
static PFN_vkGetRefreshCycleDurationGOOGLE p_refresh; static PFN_vkGetPastPresentationTimingGOOGLE p_past;
static struct { uint64_t last_log, n, uneven, pauses, sum, nsum, prev; } PS;
_Atomic uint64_t g_nr_shown_total, g_nr_uneven_total;   // (running totals of the same: nr_tex.c nr_res_frame steps the scale down for uneven frames)
extern int dm_fps_live __attribute__((weak));   // (loader.c: the live target the in-game menu switches)
static uint64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint64_t nr_display_refresh_ns(void) { return g_refresh; }   // (nvn_vk.c dm_display_refresh_ns under the native renderer: the game's vsync timer follows the display)
static int g_fg_shown = 1;   // (presents a game frame last time: frame generation shows more, each an interval / that apart)
static uint64_t g_iv;         // (the frame interval nr_pace last asked for)
// ---------- Pacing without display timing (nr_vsync.c): the grid on the display's vsyncs as Choreographer reports them ----------
// The frame's place on the grid is one interval after the one before; it is handed to the display (the present thread below) just after the vsync before that
// place, so FIFO shows it there and never a refresh early. A frame that can not make its place any more (handed over later than that) takes the first place it
// can make, and the grid goes on from there. No Choreographer (or not yet): a 60 Hz timer grid. Every 10 s: frames handed over, late ones, mean interval.
// The default, also where the driver has display timing: on the S25+ (Shield, 12-02) it held 300 frames / 10 s with 0 uneven, display timing 5 uneven.
// DM_NR_PACE=timing: display timing where the driver has it, as before; DM_NR_PACE=0: off (as soon as ready)
int nr_vsync_get(uint64_t *vs, uint64_t *period);
static int pace_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("DM_NR_PACE"); m = e && !strcmp(e, "0") ? 0 : e && !strcmp(e, "timing") ? 1 : 2;
    NLOG("frame pacing: %s", m == 0 ? "off (DM_NR_PACE=0)" : m == 2 ? "the display's vsyncs from Choreographer" : N.dtiming ? "display timing" : "the display's vsyncs from Choreographer (no display timing)"); } return m; }
static struct { uint64_t tgt, last_log, n, late, sum, nsum, prev; } VG;
// The frame interval to pace to: the one the present asked for (hle_nvn.c present_hold: whole vsyncs of the frame-step hold, so at 60 a frame the 60 fps controller
//   holds 2 slots is paced at 33.3 ms, not left uneven at 16.7), else 1 / the target rate (live menu or DM_FPS_TARGET). DM_NR_PACE_PERIOD=0: the target rate only (before 12-02)
static uint64_t g_want_ns;   // nr_present sets it from period_s
static uint64_t asked_frame_ns(void) {   // the present's own period; 0: none usable, or DM_NR_PACE_PERIOD=0
    static int use = -1; if (use < 0) { const char *e = getenv("DM_NR_PACE_PERIOD"); use = !(e && !strcmp(e, "0")); }
    uint64_t w = g_want_ns; return use && w >= 4000000ull && w <= 100000000ull ? w : 0;
}
static uint64_t want_frame_ns(void) {
    uint64_t w = asked_frame_ns(); if (w) return w;
    int lf = &dm_fps_live ? __atomic_load_n(&dm_fps_live, __ATOMIC_RELAXED) : 0, fps = lf ? lf : nr_fps_target();
    return 1000000000ull / (uint64_t)(fps > 0 ? fps : 30);
}
// The gate's phase from what the frames did (12-08): the present thread notes each frame's fence at its gate (busy: the GPU not done when the frame is handed
//   over, so it can miss its refresh). Every 60 presents: over 10 % busy with over 5 % of the frames shown unevenly (nr_api.c display timing) moves the grid one
//   refresh later; a clean window (none busy, under 1 % uneven) after the hold tries one refresh earlier (less delay), and a failed try doubles the hold
//   (20 s .. 320 s). Within the frame's interval only (at most k-1 refreshes later than the grid's start). No queue is added. DM_NR_PACE_PHASE=0: off
static _Atomic int g_pace_shift; static uint64_t g_gate_r;   // (g_gate_r: the refresh the last gate used, for the present job)
static _Atomic int g_phase_reset, g_phase_stop; static _Atomic uint64_t g_phase_stepped;   // (vsync_gate: the grid started again, its steps with it; no more steps later; the last step's time)
static void pace_phase_note(int busy, uint64_t iv, uint64_t r) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_PACE_PHASE"); on = !(e && !strcmp(e, "0")); }
    if (!on || !r || iv < 2 * r) return;
    static int n, nb, net, probing; static uint64_t sh0, un0, hold_ns = 20000000000ull, hold_until;
    if (atomic_exchange(&g_phase_reset, 0)) { n = nb = net = probing = 0; sh0 = atomic_load(&g_nr_shown_total); un0 = atomic_load(&g_nr_uneven_total); }
    n++; nb += busy; if (n < 60) return;
    uint64_t sh = atomic_load(&g_nr_shown_total), un = atomic_load(&g_nr_uneven_total), ds = sh - sh0, du = un - un0, now = mono(); sh0 = sh; un0 = un;
    int k = (int)(iv / r), bad = nb * 10 > n && du * 20 > ds, clean = nb == 0 && du * 100 <= ds;
    if (bad && net < k - 1 && !atomic_load(&g_phase_stop)) { atomic_fetch_add(&g_pace_shift, 1); net++; atomic_store(&g_phase_stepped, now);
        if (probing) { hold_ns = hold_ns * 2 > 320000000000ull ? 320000000000ull : hold_ns * 2; probing = 0; }
        hold_until = now + hold_ns;
        NLOG("frame pacing (vsync): %d of %d frames' GPU busy at the gate, %llu of %llu shown unevenly: the grid a refresh later (%d)", nb, n, (unsigned long long)du, (unsigned long long)ds, net); }
    else if (clean && net > 0 && now >= hold_until) { atomic_fetch_add(&g_pace_shift, -1); net--; probing = 1; hold_until = now + hold_ns;
        NLOG("frame pacing (vsync): a clean %d frames: the grid a refresh earlier (%d), less delay", n, net); }
    else if (clean) probing = 0;
    n = nb = 0;
}
// The vsync link (nr_link_active) off for the rest of the run once the gate's rescue has stood aside (12-10, S25+ Shield lobby: with the link the game thread
//   slept to each vsync, the CPU and the GPU never overlapped, the GPU sat at 160 MHz and frames came 66.7 ms apart; DM_NR_LINK=0 there: 301 of 301 at 33.4 ms, 419 MHz.
//   12-24: the link itself asked for those 66.7 ms, 4 slots of 120 Hz taken as 60 Hz refreshes, vsync_period.h vp_link_iv; the rescue stays as the safety net)
#include "pace_rescue.h"
#include "vsync_period.h"
static _Atomic int g_link_rescued;
static uint64_t g_body_t0, g_body_ns;   // (the present now running: its start; the one before: how long it took. The render thread only)
static pace_rescue pr = { .len = 10 * PR_S };
static uint64_t vsync_gate(uint64_t *iv_out) {
    uint64_t now = mono(), vs = 0, r = 0;
    if (!nr_vsync_get(&vs, &r) || !r) { r = 16666667ull; vs = 0; }
    uint64_t frame = want_frame_ns(), k = (frame + r / 16 * 9) / r; if (!k) k = 1;   // (9/16: vsync_period.h vp_due)
    // The hand-over's place in the refresh before the frame's own: eps after that vsync (Choreographer's). At 1 ms the present raced the compositor's own wake
    //   on the S25+ (Shield Route 4, gr, 60 Hz, 12-04): the present path's 'gpu' split 15.6 / 32.3 ms, about half the frames shown a refresh late, so uneven.
    //   DM_NR_PACE_GATE_US: microseconds after that vsync (kept under a refresh)
    static int64_t geps = -1; if (geps < 0) { const char *e = getenv("DM_NR_PACE_GATE_US"); geps = e && *e ? (int64_t)strtoll(e, NULL, 10) * 1000 : 1000000; if (geps < 0) geps = 0;
        NLOG("frame pacing (vsync): hand-over %.1f ms after the vsync before the frame's place", geps / 1e6); }
    uint64_t iv = k * r, eps = (uint64_t)geps + 500000ull < r ? (uint64_t)geps : r - 500000ull; *iv_out = iv; g_gate_r = r;
    // The rate the phone gives the app moves by itself (120 Hz while touched, 60 Hz after): how often, for the log
    { static uint64_t r0, last; static int ch; if (r0 && (r > r0 + r0 / 8 || r + r / 8 < r0)) ch++; r0 = r;
      if (ch && now - last >= 10000000000ull) { NLOG("frame pacing (vsync): the app's vsync changed its rate %d time(s), now %.2f ms", ch, r / 1e6); ch = 0; last = now; } }
    if (k < 2) return 0;   // (the display's own rate: FIFO paces it)
    // Rescue (12-10): when the GPU can not fit the interval, the gate's hold starves it: the render thread waits for a swapchain image behind the held present,
    //   the GPU idles, the governor lowers its clock and frames grow later still. S25+ Shield, Wyndon stadium lobby, native: 150 of 150 frames late, 66.7 ms
    //   apart, the GPU at 160-222 MHz; the same scene without the gate (DM_NR_PACE=0): 30 fps, 33.2 ms p50, GPU 24 ms at 67 % busy. So: half or more of 30 frames
    //   late, the gate stands aside (present at once, FIFO paces) for 10 s, then tries again; each failed try doubles the wait (to 160 s). DM_NR_PACE_RESCUE=0: off
    //   (12-24: those 66.7 ms were also what the vsync link asked for by mistake, vp_link_iv, so how much the gate's own hold did there is not known)
    static int rescue_on = -1;
    if (rescue_on < 0) { const char *e = getenv("DM_NR_PACE_RESCUE"); rescue_on = !(e && !strcmp(e, "0")); }
    // (12-23: a screen that changes its rate ends it at once: what could not fit was measured at the other rate. S26+ Shield: the idle screen at 60 Hz took frames
    //   slowly, the wait doubled to 160 s, and play went on unpaced after the player was back)
    static uint64_t rescue_r; if (rescue_r && (r > rescue_r + rescue_r / 8 || r + r / 8 < rescue_r)) {
        if (pr.until || pr.tries) NLOG("frame pacing (vsync): the screen's rate changed (%.2f -> %.2f ms): the grid again", rescue_r / 1e6, r / 1e6);
        pr_reset(&pr); atomic_store(&g_phase_stop, 0); }
    rescue_r = r;
    if (rescue_on) { int again;
        if (pr_aside(&pr, now, &again)) { VG.tgt = 0; return 0; }
        if (again) NLOG("frame pacing (vsync): the grid tried again after %.0f s at once", pr.len / 1e9); }
    uint64_t t = VG.tgt ? VG.tgt + iv : 0;
    if (t && vs) { int64_t m = ((int64_t)(t - vs) + (int64_t)r / 2) / (int64_t)r; t = vs + (uint64_t)(m * (int64_t)r); }   // (on a vsync the display reported: no drift)
    // The lead, as the display-timing route asks (vkp_want_grid with a lead of one interval): a frame (re)starting the grid takes the place an interval after the
    // first it could make, so a later frame that comes up to an interval late (the game's own work, 40-60 ms frames on the S25+) still makes its place and the
    // screen does not show the hitch. Costs an interval of input delay. DM_NR_PACE_LEAD=0: the first place it can make, no lead.
    static int lead = -1; if (lead < 0) { const char *e = getenv("DM_NR_PACE_LEAD"); lead = e && !strcmp(e, "0") ? 0 : e && !strcmp(e, "2") ? 2 : 1; }
    // the phase controller's step (present thread, pace_phase_note): the grid one refresh later or earlier
    { int sh = atomic_exchange(&g_pace_shift, 0); if (sh && t) t += (uint64_t)((int64_t)sh * (int64_t)r); }
    // A late frame keeps the grid's phase (12-08): it skips whole intervals. Before, it took the first refresh it could still make, so each hitch picked
    //   the phase by chance: one with the GPU done at the gate (even, an interval of extra delay) or one where it was still busy (30-65 % of the frames a
    //   refresh late), flipping at 100-150 ms hitches either way (S25+ Shield, 12-08). The phase is the controller's. DM_NR_PACE_KEEPPHASE=0: as before
    static int keep = -1; if (keep < 0) { const char *e = getenv("DM_NR_PACE_KEEPPHASE"); keep = !(e && !strcmp(e, "0")); }
    uint64_t late0 = VG.late;
    if (t && keep && t - r + eps < now) { VG.late++; while (t - r + eps < now) t += iv; }
    else if (!t || t - r + eps < now) {   // late (or the first): the first place it can still make, plus the lead
        if (t) VG.late++;
        uint64_t base = vs ? vs : now; t = base + ((now + r - eps - base) / r + 1) * r; while (t - r + eps < now) t += r;
        if (lead == 2 || (lead && !VG.tgt && !keep)) t += iv; }   // (no start lead while the phase is kept: it would stay as an interval of delay until a hitch)   // (DM_NR_PACE_LEAD=2: the lead again after every late frame; on the S25+ (Shield Route 4, 12-04) a late frame in the load left play
                                                         //   with ~15 ms at the gate instead of ~30, and a 19-21 ms GPU frame then missed its refresh 5-13 % of the time)
        // (the lead once, when the grid starts: after a late frame the first place it can make, no lead again: a restart then shows a 3-4 refresh gap, not 5 (scratchpad sim/gate2.c))
    VG.tgt = t;
    // (a late frame counts only with the GPU busy for most of the interval: a load's late frames, the game's own work with 2-6 ms of GPU, tripped it at the
    //   first area load on the S25+, 12-10)
    if (rescue_on) { extern double nr_gpu_last_ms(void); double gms = nr_gpu_last_ms();
        double pms = g_body_t0 && now > g_body_t0 ? (now - g_body_t0) / 1e6 : 0; if (g_body_ns / 1e6 > pms) pms = g_body_ns / 1e6;   // (waiting in this present, or in the one before)
        if (pr_frame(&pr, now, pr_counts(VG.late != late0, gms, pms, iv / 1e6))) { VG.tgt = 0;
            atomic_store(&g_pace_shift, 0); atomic_store(&g_phase_reset, 1);
            int heavy = pr_gpu(gms, iv / 1e6);
            if (pr_step_blamed(now, atomic_load(&g_phase_stepped)) && !atomic_exchange(&g_phase_stop, 1)) NLOG("frame pacing (vsync): the grid is not moved later again at this screen rate (the stall came with it)");
            // (a stall that is not the GPU's: the game keeps the vsync link, unless it comes back)
            if ((heavy || pr.tries > 1) && !atomic_exchange(&g_link_rescued, 1)) NLOG("game pacing: the game's own clock from now on (frames could not fit the vsync link's interval: its wait idled the GPU and kept its clock low)");
            NLOG("frame pacing (vsync): half or more of 2 s of frames late, %s %.1f ms (GPU %.1f, present %.1f ms): the gate stands aside for %.0f s (presents at once, FIFO paces)", heavy ? "the GPU can not fit" : "frames stuck behind each other at", iv / 1e6, gms, pms, pr.len / 1e9); } }
    uint64_t g = t - r + eps;
    if (VG.prev) { uint64_t d = g - VG.prev; VG.sum += d; VG.nsum++; } VG.prev = g; VG.n++;
    if (now - VG.last_log >= 10000000000ull) {
        if (VG.last_log && VG.n) NLOG("frame pacing (vsync): %llu frames handed over in 10 s, %llu late, mean interval %.2f ms (target %.2f ms = %llu refreshes of %.2f ms%s)",
            (unsigned long long)VG.n, (unsigned long long)VG.late, VG.nsum ? VG.sum / 1e6 / (double)VG.nsum : 0.0, iv / 1e6, (unsigned long long)k, r / 1e6, vs ? "" : ", no vsyncs: a timer");
        VG.n = VG.late = VG.sum = VG.nsum = 0; VG.last_log = now; }
    return g;
}

// ---------- The present thread: vkQueuePresentKHR off the render thread (it was ~250 of its samples in 10 s on the S25+, 12-01 simpleperf), each present
// waiting first for its gate (vsync pacing above; 0: at once). The swapchain is used by one thread at a time (g_scmu: present, acquire, the display's record);
// the render thread acquires without waiting inside the lock (timeout 0, retried), so a present held for its gate (up to the lead) never blocks it. It waits
// for the queue to be empty only to drop the swapchain. DM_NR_PRESENT_THREAD=0: presents on the render thread as before.
static pthread_mutex_t g_scmu = PTHREAD_MUTEX_INITIALIZER;
// ---------- Present-path log (DM_NR_PRESENTLOG=1, off by default): where a frame's time goes between hand-over and the screen, every 10 s, p50/p95 ms:
//   acq = the render thread waiting for a swapchain image; q = presents waiting in the present thread's queue at hand-over (frames); gate = the present thread
//   sleeping to its vsync gate; wake = how late it woke past the gate; qp = vkQueuePresentKHR itself; late = actualPresentTime - earliestPresentTime from the display's
//   record (>0: shown later than it could have been; display-timing GPUs only); gpu = earliestPresentTime - the present call (the GPU finishing the frame and the
//   compositor latching it); show = actualPresentTime - the present call. Written for the Scarlet battle stall (12-02 S25+: acquire waits ~24 ms with a 16-18 ms GPU).
enum { PL_N = 1024, PL_K = 10, PL_ID = 64 };
static struct { pthread_mutex_t mu; float v[PL_K][PL_N]; int n[PL_K]; uint64_t last, ids[PL_ID], at[PL_ID]; } PL = { .mu = PTHREAD_MUTEX_INITIALIZER };
static int pl_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PRESENTLOG"); v = e && !strcmp(e, "1"); } return v; }
static int pl_cmp(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
static void pl_add(int k, double ms) { if (!pl_on()) return; pthread_mutex_lock(&PL.mu); if (PL.n[k] < PL_N) PL.v[k][PL.n[k]++] = (float)ms; pthread_mutex_unlock(&PL.mu); }
static void pl_sent(uint32_t id, uint64_t t) { if (!pl_on() || !id) return; pthread_mutex_lock(&PL.mu); PL.ids[id % PL_ID] = id; PL.at[id % PL_ID] = t; pthread_mutex_unlock(&PL.mu); }
static uint64_t pl_sent_at(uint32_t id) { pthread_mutex_lock(&PL.mu); uint64_t t = PL.ids[id % PL_ID] == id ? PL.at[id % PL_ID] : 0; pthread_mutex_unlock(&PL.mu); return t; }
static void pl_log(uint64_t now) {
    if (!pl_on()) return;
    pthread_mutex_lock(&PL.mu);
    if (!PL.last) PL.last = now;
    if (now - PL.last < 10000000000ull) { pthread_mutex_unlock(&PL.mu); return; }
    static const char *nm[PL_K] = { "acq", "q", "gate", "wake", "qp", "late", "gpu", "show", "busy", "gpuw" };
    char b[640]; int o = snprintf(b, sizeof b, "present path (10 s, p50/p95 ms):");
    for (int k = 0; k < PL_K; k++) { int n = PL.n[k]; if (!n) continue; qsort(PL.v[k], (size_t)n, sizeof(float), pl_cmp);
        o += snprintf(b + o, sizeof b - (size_t)o, " %s %.1f/%.1f (%d)", nm[k], PL.v[k][n / 2], PL.v[k][(n * 95) / 100 < n ? (n * 95) / 100 : n - 1], n); PL.n[k] = 0;
        if (o >= (int)sizeof b) break; }
    PL.last = now; pthread_mutex_unlock(&PL.mu);
    NLOG("%s", b);
}
typedef struct { uint32_t idx; VkSemaphore sem; int timed; VkPresentTimeGOOGLE pt; uint64_t gate; VkFence f; uint64_t iv, r; } pjob;
static struct { pjob q[8]; int head, tail, busy, lost, started, on; pthread_mutex_t mu; pthread_cond_t cv; } PT = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
static void *present_main(void *a) {
    (void)a;
    pthread_mutex_lock(&PT.mu);
    for (;;) {
        while (PT.head == PT.tail) {
            int k = -1;
            if (pa_on() && PA.made && !PA.pause && !PT.lost && W.sc && PA.tail - PA.head < PA.cap) for (int i = 0; i < PA_SEM; i++) if (!PA.used[i]) { k = i; break; }
            if (k < 0) { pthread_cond_wait(&PT.cv, &PT.mu); continue; }
            PA.used[k] = 1; PA.acquiring = 1; VkSwapchainKHR sc = W.sc; pthread_mutex_unlock(&PT.mu);
            uint32_t idx = 0; pthread_mutex_lock(&g_scmu); VkResult r = nrv.vkAcquireNextImageKHR(N.dev, sc, 2000000ull, PA.sem[k], VK_NULL_HANDLE, &idx); pthread_mutex_unlock(&g_scmu);
            pthread_mutex_lock(&PT.mu); PA.acquiring = 0;
            if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { PA.ridx[PA.tail % PA_MAX] = idx; PA.rsem[PA.tail % PA_MAX] = k; PA.tail++; }
            else { PA.used[k] = 0; if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) PT.lost = 1; }
            pthread_cond_broadcast(&PT.cv);
        }
        pjob j = PT.q[PT.head % 8]; PT.busy = 1; pthread_mutex_unlock(&PT.mu);
        if (j.gate) { uint64_t t0 = pl_on() ? mono() : 0; struct timespec ts = { (time_t)(j.gate / 1000000000ull), (long)(j.gate % 1000000000ull) }; while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) ;
            if (t0) { uint64_t t1 = mono(); pl_add(2, t1 > t0 ? (t1 - t0) / 1e6 : 0); pl_add(3, t1 > j.gate ? (t1 - j.gate) / 1e6 : 0); } }
        VkPresentTimesInfoGOOGLE pti = { .sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, .swapchainCount = 1, .pTimes = &j.pt };
        VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = j.timed ? &pti : NULL, .waitSemaphoreCount = 1, .pWaitSemaphores = &j.sem, .swapchainCount = 1, .pSwapchains = &W.sc, .pImageIndices = &j.idx };
        VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
        // the GPU at the gate: the phase controller's input; the present log records it, and waits for the frame only with DM_NR_PRESENTLOG_WAIT=1 (before 12-08
        //   it always waited, so every logged run paced differently from a player's)
        if (!PT.lost && j.f && j.gate) pace_phase_note(nrv.vkGetFenceStatus(N.dev, j.f) != VK_SUCCESS, j.iv, j.r);
        static int plw = -1; if (plw < 0) { const char *e = getenv("DM_NR_PRESENTLOG_WAIT"); plw = e && !strcmp(e, "1"); }
        if (!PT.lost && pl_on() && j.f) { int busy = nrv.vkGetFenceStatus(N.dev, j.f) != VK_SUCCESS; pl_add(8, busy); if (busy && plw) { uint64_t w0 = mono(); nrv.vkWaitForFences(N.dev, 1, &j.f, VK_TRUE, 100000000ull); pl_add(9, (mono() - w0) / 1e6); } }   // (DM_NR_PRESENTLOG: the frame's GPU work still running at its present? busy = fraction, gpuw = the wait for it)
        if (!PT.lost) { uint64_t t0 = pl_on() ? mono() : 0; pthread_mutex_lock(&g_scmu); r = nr_queue_present(&pi); pthread_mutex_unlock(&g_scmu);
            if (t0) { pl_add(4, (mono() - t0) / 1e6); if (j.timed) pl_sent(j.pt.presentID, t0); pl_log(t0); } }
        pthread_mutex_lock(&PT.mu);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) PT.lost = 1;   // (the rest of this swapchain's presents are dropped; the render thread remakes it)
        PT.head++; PT.busy = 0; pthread_cond_broadcast(&PT.cv);
    }
    return NULL;
}
static int pa_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PREACQUIRE"); v = e && !strcmp(e, "1"); } return v && PT.on; }
// the render thread: an image the present thread acquired (waiting up to timeout_ns), its semaphore kept with slot s until the slot's fence passed
static VkResult pa_take(uint32_t s, uint64_t timeout_ns, uint32_t *idx, VkSemaphore *sem) {
    pthread_mutex_lock(&PT.mu);
    if (PA.head == PA.tail && timeout_ns) { PA.waits++; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec + timeout_ns;
        ts.tv_sec = (time_t)(t / 1000000000ull); ts.tv_nsec = (long)(t % 1000000000ull);
        while (PA.head == PA.tail && !PT.lost) { pthread_cond_broadcast(&PT.cv); if (pthread_cond_timedwait(&PT.cv, &PT.mu, &ts) == ETIMEDOUT) break; } }
    if (PA.head == PA.tail) { VkResult r = PT.lost ? VK_ERROR_OUT_OF_DATE_KHR : VK_TIMEOUT; pthread_mutex_unlock(&PT.mu); return r; }
    *idx = PA.ridx[PA.head % PA_MAX]; int k = PA.rsem[PA.head % PA_MAX]; PA.head++; *sem = PA.sem[k]; PA.taken++;
    if (PA.slot_n[s] < 4) PA.slot_sem[s][PA.slot_n[s]++] = k; else PA.used[k] = 0;
    pthread_cond_broadcast(&PT.cv); pthread_mutex_unlock(&PT.mu); return VK_SUCCESS;
}
static void pa_release(uint32_t s) {   // (slot s's fence passed: its submission waited on these semaphores, they can be acquired with again)
    pthread_mutex_lock(&PT.mu); for (int i = 0; i < PA.slot_n[s]; i++) PA.used[PA.slot_sem[s][i]] = 0; PA.slot_n[s] = 0; pthread_cond_broadcast(&PT.cv); pthread_mutex_unlock(&PT.mu);
}
static int present_thread_on(void) {
    if (!PT.started) { PT.started = 1; const char *e = getenv("DM_NR_PRESENT_THREAD"); int want = !(e && !strcmp(e, "0"));
        pthread_t t; PT.on = want && !pthread_create(&t, NULL, present_main, NULL); if (PT.on) pthread_detach(t);
        NLOG("presents: %s", PT.on ? "on a thread of their own" : want ? "[RED] thread not started: on the render thread" : "on the render thread (DM_NR_PRESENT_THREAD=0)"); }
    return PT.on;
}
static void present_drain(void) {   // (the queue empty and no present running: the swapchain is the caller's)
    if (!PT.on) return;
    pthread_mutex_lock(&PT.mu); PA.pause = 1; while (PT.head != PT.tail || PT.busy || PA.acquiring) pthread_cond_wait(&PT.cv, &PT.mu); pthread_mutex_unlock(&PT.mu);
}
static int present_lost_take(void) { pthread_mutex_lock(&PT.mu); int l = PT.lost; PT.lost = 0; pthread_mutex_unlock(&PT.mu); return l; }
static void present_push(const pjob *j) {   // (at most 8 waiting: with the lead about two frames' worth, frame generation's pictures included)
    pthread_mutex_lock(&PT.mu); pl_add(1, PT.tail - PT.head); while (PT.tail - PT.head >= 8) pthread_cond_wait(&PT.cv, &PT.mu);
    PT.q[PT.tail++ % 8] = *j; pthread_cond_signal(&PT.cv); pthread_mutex_unlock(&PT.mu); }
// an image of the swapchain: tried at once under g_scmu and again every half millisecond outside it, up to timeout_ns (the present thread gets the lock between)
static VkResult acquire(VkSemaphore sem, uint64_t timeout_ns, uint32_t *idx) {
    if (!PT.on) return nrv.vkAcquireNextImageKHR(N.dev, W.sc, timeout_ns, sem, VK_NULL_HANDLE, idx);
    uint64_t end = mono() + timeout_ns;
    for (;;) {
        pthread_mutex_lock(&g_scmu); VkResult r = nrv.vkAcquireNextImageKHR(N.dev, W.sc, 0, sem, VK_NULL_HANDLE, idx); pthread_mutex_unlock(&g_scmu);
        if ((r != VK_NOT_READY && r != VK_TIMEOUT) || mono() >= end) return r;
        struct timespec ts = { 0, 500000 }; nanosleep(&ts, NULL);
    }
}
// How long frame generation may wait for its pictures' images (12-23). The display gives one back a refresh at a time (8.3 ms at 120 Hz), and the wait was 4 ms an
//   image: once the images ran short the second picture's try failed frame after frame, so 40 fps was shown as 80-90 a second, 7 of 10 pictures uneven, with the GPU
//   at 8 ms of 25 (S26+ Shield vc256: 493 pictures in 400 frames). An image is free long before the frame is due: waiting for it makes this frame no later and holds
//   the images for a shorter time, which ends the shortage. So: until the frame's own hand-over (its place on the grid, vsync_gate) less the GPU's time and 2 ms,
//   at most 6 tenths of the interval and never less than the 4 ms from before. No grid: 4 ms. DM_NR_FG_WAIT=0: 4 ms an image, as before
extern double nr_gpu_last_ms(void);
static uint64_t fg_wait_until(uint64_t now) {   // (0: 4 ms an image)
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_FG_WAIT"); on = !(e && !strcmp(e, "0")); }
    if (!on) return 0;
    uint64_t least = now + 4000000ull; if (!VG.tgt || !g_iv || !g_gate_r) return least;
    double gms = nr_gpu_last_ms(); uint64_t need = (uint64_t)((gms > 0 ? gms : 8.0) * 1e6) + 2000000ull, gate = VG.tgt + g_iv - g_gate_r, most = now + g_iv / 10 * 6;
    uint64_t t = gate > need ? gate - need : 0; if (t > most) t = most;
    return t > least ? t : least;
}
static uint64_t fg_wait_ns(uint64_t until) { if (!until) return 4000000ull; uint64_t n = mono(); return until > n ? until - n : 0; }
static void fg_wait_note(int want, int got, uint64_t ns) {   // (every 10 s while frames go short of their pictures or wait long for them)
    static uint64_t last, n, miss, sum, most; uint64_t t = mono(); n++; miss += got < want; sum += ns; if (ns > most) most = ns;
    if (t - last < 10000000000ull) return;
    if (last && (miss || most > 4000000ull)) NLOG("frame generation: %llu of %llu frames without all their pictures (no image free in time); waited %.1f ms a frame, %.1f at most",
        (unsigned long long)miss, (unsigned long long)n, sum / 1e6 / (double)n, most / 1e6);
    last = t; n = miss = sum = most = 0;
}
// the swapchain found out of date and made again: the first few said, then a count every 10 s while it keeps happening (#439: hundreds of remakes, none said why)
static void sc_lost_note(const char *by) {
    static int n; static uint64_t last, cnt; cnt++; uint64_t t = mono();
    if (n < 6) { n++; NLOG("window: out of date (found by %s): swapchain made again", by); last = t; cnt = 0; }
    else if (t - last >= 10000000000ull) { NLOG("window: out of date %llu times in %.0f s: swapchain made again each time", (unsigned long long)cnt, (t - last) / 1e9); last = t; cnt = 0; }
}
static void sc_drop(void) { present_drain(); present_lost_take(); swap_job(0, NULL, 0); VG.tgt = 0; }   // (a new swapchain starts its grid again, with its lead)   // (every present handed over has run or been dropped first)

static int nr_pace(VkSwapchainKHR sc, VkPresentTimeGOOGLE *pt) {
    if (!N.dtiming || !pace_mode()) return 0;   // (DM_NR_PACE=vsync on a display-timing GPU: the display's record is still read and logged below, the time is not asked)
    if (!p_refresh) { p_refresh = (PFN_vkGetRefreshCycleDurationGOOGLE)nrv.vkGetDeviceProcAddr(N.dev, "vkGetRefreshCycleDurationGOOGLE"); p_past = (PFN_vkGetPastPresentationTimingGOOGLE)nrv.vkGetDeviceProcAddr(N.dev, "vkGetPastPresentationTimingGOOGLE"); if (!p_refresh) return 0; }
    uint64_t now = mono();
    { static uint64_t last; if (now - last >= 1000000000ull) { last = now; VkRefreshCycleDurationGOOGLE rc = { 0 };
        if (!p_refresh(N.dev, sc, &rc) && rc.refreshDuration && (rc.refreshDuration > g_refresh + g_refresh / 16 || rc.refreshDuration + rc.refreshDuration / 16 < g_refresh)) {
            NLOG("display refresh %.3f ms (%.2f Hz)", rc.refreshDuration / 1e6, 1e9 / (double)rc.refreshDuration); g_refresh = rc.refreshDuration; g_vkp.next = 0; g_vkp.vs = 0; } } }
    if (!g_refresh) return 0;
    uint64_t r = g_refresh, frame = want_frame_ns(), k = (frame + r / 2) / r; if (!k) k = 1;
    uint64_t iv = k * r;
    if (p_past) { uint32_t n = 0;
        if (!p_past(N.dev, sc, &n, NULL) && n) { VkPastPresentationTimingGOOGLE t[16]; if (n > 16) n = 16;
            if (p_past(N.dev, sc, &n, t) >= 0) for (uint32_t i = 0; i < n; i++) { uint64_t a = t[i].actualPresentTime; if (!a) continue; PS.n++; atomic_fetch_add(&g_nr_shown_total, 1); g_vkp.vs = a;
                if (pl_on()) { uint64_t e = t[i].earliestPresentTime, s0 = pl_sent_at(t[i].presentID);
                    if (e && a >= e) pl_add(5, (a - e) / 1e6);
                    if (s0) { if (e && e >= s0) pl_add(6, (e - s0) / 1e6); if (a >= s0) pl_add(7, (a - s0) / 1e6); } }
                if (PS.prev && a > PS.prev) { uint64_t dd = a - PS.prev, ivs = iv / (uint64_t)g_fg_shown; if (dd > 4 * iv) PS.pauses++; else { PS.sum += dd; PS.nsum++; if (dd + r / 2 < ivs || dd > ivs + r / 2) { PS.uneven++; atomic_fetch_add(&g_nr_uneven_total, 1); } } }
                PS.prev = a; } } }
    if (now - PS.last_log >= 10000000000ull) {
        if (PS.last_log && PS.n) NLOG("frame pacing: %llu frames shown in 10 s, %llu uneven, %llu pauses, mean interval %.2f ms (target %.2f ms = %llu refreshes of %.2f ms)",
            (unsigned long long)PS.n, (unsigned long long)PS.uneven, (unsigned long long)PS.pauses, PS.nsum ? PS.sum / 1e6 / (double)PS.nsum : 0.0, iv / 1e6, (unsigned long long)k, r / 1e6);
        PS.n = PS.uneven = PS.pauses = PS.sum = PS.nsum = 0; PS.last_log = now; }
    g_iv = iv;
    if (k < 2) return 0;   // (the display's own rate: as soon as it can)
    if (pace_mode() == 2) { pt->presentID = (uint32_t)++g_pid; pt->desiredPresentTime = 0; return 1; }   // (vsync pacing on a display-timing GPU: an ID so the display reports it, no time asked)
    pt->presentID = (uint32_t)++g_pid; pt->desiredPresentTime = vkp_want_grid(&g_vkp, now, r, iv, iv);
    return 1;
}
static uint64_t g_presents;
uint64_t nr_presents(void) { return g_presents; }
uint64_t nr_present_count(void) { return __atomic_load_n(&g_presents, __ATOMIC_RELAXED); }
void nr_present_count_add(void) { __atomic_add_fetch(&g_presents, 1, __ATOMIC_RELAXED); }   // (the PC golden player's repeats: each a frame, nr_golden.c)   // (frames presented: gr_exec.c shadow_skip's frame, on the phone and the PC player alike)
static uint64_t present_body(const tex_t *t, double period_s, const int crop[4]);
// The performance hint (android_main.c front_frame_work: the hint session, the main threads on the fast cores, the frame's GPU time) as the older engine's
//   present gives it (nvn_vk.c mtl_present): the frame's work since the last present returned. Under the native renderer nothing called it before 12-06, so
//   Android had no hint session and never heard the GPU's time (Scarlet's field on the S25+: the GPU at 222 MHz of 832 for minutes, 27 fps). DM_HINT_NATIVE=0: off
void front_frame_work(uint64_t busy_ns, uint64_t target_ns) __attribute__((weak));
int nvn_hint_wall(void) __attribute__((weak));
extern _Atomic uint64_t g_nvn_game_work_ns __attribute__((weak));
uint64_t nr_present(const tex_t *t, double period_s, const int crop[4]) {
    static uint64_t exit_ns; static int on = -1;
    if (on < 0) { const char *e = getenv("DM_HINT_NATIVE"); on = !(e && !strcmp(e, "0")) && front_frame_work; }
    if (on && exit_ns && period_s > 0) { uint64_t busy = mono() - exit_ns, gw = &g_nvn_game_work_ns ? atomic_load(&g_nvn_game_work_ns) : 0;
        int wall = nvn_hint_wall && nvn_hint_wall(); front_frame_work(!wall && gw ? gw : busy > gw ? busy : gw, (uint64_t)(period_s * 1e9)); }
    g_body_t0 = mono(); uint64_t r = present_body(t, period_s, crop); exit_ns = mono(); g_body_ns = exit_ns - g_body_t0; return r;
}
// No window (Android: the game in the background, which it keeps playing by default): nothing is shown, so no swapchain paces the game. Without this it ran
//   unpaced, and Android killed it for excessive background CPU (S25+ 12-10: "excessive cpu 136360 during 300056", the save run lost). Paced to the
//   frame interval the game asks for (30 fps when it asks none)
static void headless_pace(void) {
    static uint64_t next; uint64_t per = g_want_ns ? g_want_ns : 33333333ull, t = mono();
    if (next > t && next - t < 1000000000ull) { struct timespec s = { 0, (long)(next - t) }; nanosleep(&s, NULL); t = next; }
    next = (next > t && next - t < 1000000000ull ? next : t) + per;
}
// The slow screen's frames (slow_screen.h). slow_judge: on or not, from the frame before; slow_image: 1 an image ready for this frame, 0 none (it is not shown),
//   -1 the swapchain is gone; slow_pace: only a net, the game's own pacer holds the rate: a frame far too early waits for its time
extern double nr_gpu_last_ms(void);
static void slow_judge(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_SLOW_SCREEN"); on = !(e && !strcmp(e, "0")) && !pa_on(); }
    if (!on || g_ss.on) return;
    double iv = want_frame_ns() / 1e6, gms = nr_gpu_last_ms();
    if (ss_frame(&g_ss, mono(), g_body_ns / 1e6, gms, iv)) NLOG("window: the screen takes pictures slower than the game makes them (a frame each %.1f ms, GPU %.1f, %.1f in the present): the game keeps its own speed, a frame without a free image is not shown", iv, gms, g_body_ns / 1e6);
}
static int slow_image(uint32_t s, uint32_t *idx) {
    if (PT.on) { pthread_mutex_lock(&PT.mu); int busy = PT.head != PT.tail || PT.busy; pthread_mutex_unlock(&PT.mu); if (busy) return 0; }
    if (nrv.vkGetFenceStatus(N.dev, W.fence[s]) != VK_SUCCESS) return 0;
    if (!SH.held) {
        if (!SH.f) { VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; if (nrv.vkCreateFence(N.dev, &fi, NULL, &SH.f)) { SH.f = VK_NULL_HANDLE; return 0; } }
        pthread_mutex_lock(&g_scmu); VkResult r = nrv.vkAcquireNextImageKHR(N.dev, W.sc, 0, VK_NULL_HANDLE, SH.f, &SH.idx); pthread_mutex_unlock(&g_scmu);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) return -1;
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return 0;
        SH.held = 1; }
    if (nrv.vkGetFenceStatus(N.dev, SH.f) != VK_SUCCESS) return 0;
    nrv.vkResetFences(N.dev, 1, &SH.f); SH.held = 0; *idx = SH.idx; return 1;
}
static void slow_note(int shown) {
    static uint64_t last, n, out; uint64_t t = mono(); n++; out += !shown;
    if (ss_shown(&g_ss, t, shown)) { NLOG("window: the screen keeps up again: every frame shown"); VG.tgt = 0; pr_reset(&pr); last = n = out = 0; return; }
    if (!last) last = t; else if (t - last >= 10000000000ull) { NLOG("window: slow screen: %llu frames in %.0f s, %llu of them not shown", (unsigned long long)n, (t - last) / 1e9, (unsigned long long)out); last = t; n = out = 0; }
}
static void slow_pace(void) {
    static uint64_t was; uint64_t per = want_frame_ns(), t = mono();
    if (was && t > was && t - was < per / 4 * 3 && per < 1000000000ull) { struct timespec ts = { 0, (long)(was + per - t) }; nanosleep(&ts, NULL); t = mono(); }
    was = t;
}
static uint64_t present_body(const tex_t *t, double period_s, const int crop[4]) {
    g_presents++; g_want_ns = period_s > 0 ? (uint64_t)(period_s * 1e9 + 0.5) : 0;
    if (!N.dev || !front_metal_layer) return nr_last_fence();
    void *win = front_metal_layer(); if (!win) { headless_pace(); return nr_last_fence(); }
    nr_img *x = nr_img_for(t); if (!x || !x->img || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) { nr_exec_frame_end(); return nr_last_fence(); }
    nr_img_read(x); nr_exec_frame_end();   // (shown: its pass keeps its store; the next frame's passes are numbered from 0)
    nr_cap_present(g_presents);   // (frame capture: capture.req from the in-game menu, nr_exec.c)
    nr_mw_frame(x, crop);   // (nr_mali.c: the white-screen check, Q_MALI_WHITE_CHECK; off unless asked)
    {   // debug (DM_NR_SHOT=N): the presented texture as a PNG every N presents, six at most, next to the pipeline cache (what the phone really draws)
        static long every = -1; static int taken; if (every < 0) { const char *e = getenv("DM_NR_SHOT"); every = e ? atol(e) : 0; }
        const char *pc = getenv("DM_VK_PCACHE");
        if (every > 0 && taken < 6 && g_presents % (uint64_t)every == 0 && pc && strrchr(pc, '/')) {
            char p[1200]; snprintf(p, sizeof p, "%.*s/nr-shot-%llu.png", (int)(strrchr(pc, '/') - pc), pc, (unsigned long long)g_presents); taken++;
            NLOG("shot %s: %d", p, nr_golden_shot(t, crop, p)); }
    }
    int srgb =x->fmt == VK_FORMAT_R8G8B8A8_SRGB || x->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    pthread_mutex_lock(&g_wmu);
    if (present_thread_on() && present_lost_take()) { sc_lost_note("a present"); sc_drop(); }   // (a present found the swapchain out of date: remade below)
    if (W.sc && (W.win != win || W.srgb != srgb)) sc_drop();
#ifdef __ANDROID__
    // The window changed size under the same swapchain: back from a portrait home screen, the window is made portrait and then turns landscape. Android scales
    //   the old swapchain into it and reports nothing (no OUT_OF_DATE), so the game and the touch controls were drawn squeezed into a strip (S25+ 12-10)
    if (W.sc) { int32_t ww = ANativeWindow_getWidth((ANativeWindow *)win), wh = ANativeWindow_getHeight((ANativeWindow *)win);
        if (ww > 0 && wh > 0 && ((uint32_t)ww != W.ww || (uint32_t)wh != W.wh)) { NLOG("window: %ux%u -> %dx%d: swapchain made again", W.ww, W.wh, ww, wh); sc_drop(); } }
#endif
    if (!W.sc && !swap_job(1, win, srgb)) { pthread_mutex_unlock(&g_wmu); return nr_last_fence(); }
    slow_judge();
    uint32_t s = W.slot, idx = 0; int slow = g_ss.on;
    if (slow) { int got = slow_image(s, &idx);
        if (got < 0) { sc_lost_note("acquire"); sc_drop(); pthread_mutex_unlock(&g_wmu); return nr_last_fence(); }
        slow_note(got); if (!got) { g_fg_shown = 1; pthread_mutex_unlock(&g_wmu); slow_pace(); return nr_last_fence(); } }
    W.slot = (W.slot + 1) % NSLOT;
    nrv.vkWaitForFences(N.dev, 1, &W.fence[s], VK_TRUE, UINT64_MAX);
    VkSemaphore asem = W.acq[s], xsem[3] = { W.acqx[s][0], W.acqx[s][1], W.acqx[s][2] }; int pa = pa_on();
    if (pa) { pa_release(s); pthread_mutex_lock(&PT.mu); PA.pause = 0; pthread_cond_broadcast(&PT.cv); pthread_mutex_unlock(&PT.mu); }
    uint64_t ta = pl_on() ? mono() : 0;
    VkResult r = slow ? VK_SUCCESS : pa ? pa_take(s, 1000000000ull, &idx, &asem) : acquire(W.acq[s], 1000000000ull, &idx);
    if (ta) pl_add(0, (mono() - ta) / 1e6);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) { sc_lost_note(r == VK_ERROR_SURFACE_LOST_KHR ? "acquire (surface lost)" : "acquire"); sc_drop(); pthread_mutex_unlock(&g_wmu); return nr_last_fence(); }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { pthread_mutex_unlock(&g_wmu); return nr_last_fence(); }
    int32_t cx = 0, cy = 0, cw = (int32_t)x->w, ch = (int32_t)x->h; if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3];
        if (x->scaled) { float fx = nr_img_sx(x), fy = nr_img_sy(x); cx = (int32_t)(cx * fx + 0.5f); cy = (int32_t)(cy * fy + 0.5f); cw = (int32_t)(cw * fx + 0.5f); ch = (int32_t)(ch * fy + 0.5f); if (cw < 1) cw = 1; if (ch < 1) ch = 1; } }   // (resolution scale: the game's crop in the image's pixels)
    // frame generation (nr_fg.c): pictures between the frame before and this one, each shown before it on an image of its own (none free within 4 ms: fewer)
    uint32_t imgs[4] = { idx }; int npic = 0, fg = nr_fg_on() && g_refresh && nr_fg_ready(x->fmt, (uint32_t)cw, (uint32_t)ch);
    if (fg && !slow && nr_fg_history() >= 2) { int want = nr_fg_pictures(g_refresh, g_iv); uint64_t wt0 = mono(), until = fg_wait_until(wt0);
        for (int k = 0; k < want && k < 3; k++) { VkResult r2 = pa ? pa_take(s, 0, &imgs[1 + k], &xsem[k]) : acquire(W.acqx[s][k], fg_wait_ns(until), &imgs[1 + k]); if (r2 != VK_SUCCESS && r2 != VK_SUBOPTIMAL_KHR) break; npic++; }
        fg_wait_note(want, npic, mono() - wt0); }
    nrv.vkResetFences(N.dev, 1, &W.fence[s]);
    VkCommandBuffer cb = W.cb[s];
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; nrv.vkBeginCommandBuffer(cb, &bi);
    nr_barrier_all(cb);
    // ZeroFG goes round 8 frame contexts, one a picture (nvn_lsfg.h LS_ZF_CTX): the pictures still on the GPU in the two older slots and this frame's must fit in
    //   them, else the oldest slot's submission is waited for first (4x: 3 pictures a frame, 9 with three slots in flight)
    static int zrec[NSLOT];
    if (fg && npic && nr_fg_zero()) { uint32_t o = (s + 1) % NSLOT, o2 = (s + 2) % NSLOT;
        if (zrec[o] + zrec[o2] + npic > 8) { nrv.vkWaitForFences(N.dev, 1, &W.fence[o], VK_TRUE, 1000000000ull); zrec[o] = 0; } }
    int made = fg ? nr_fg_record(cb, x, cx, cy, npic) : 0;
    zrec[s] = made;   // (the frame always goes into the history; pictures once there are two frames before it)
    // the acquired images in the order they are shown: the pictures made, then the frame; an image acquired for a picture not made shows the frame (all are presented)
    uint32_t order[4]; int nshow = 0; for (int k = 0; k < made; k++) order[nshow++] = imgs[k];
    order[nshow++] = imgs[made]; for (int k = made + 1; k <= npic; k++) order[nshow++] = imgs[k];
    for (int j = 0; j < nshow; j++) {   // each: cleared, the picture scaled to fit and centred, the touch controls over it
        uint32_t im = order[j]; const nr_img *src = j < made ? nr_fg_picture(j) : x; int32_t sx0 = j < made ? 0 : cx, sy0 = j < made ? 0 : cy;
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = W.img[im], .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
        // the picture's box as the menu's Picture setting says (nvn_ovl.h dm_picture_box: fit / 20:9 / fill, DM_ASPECT, live), the same box the touch menu maps
        //   touches with (before this nr always fitted the picture's own aspect, whatever was chosen)
        int32_t pb[4]; dm_picture_box((int32_t)W.lext.width, (int32_t)W.lext.height, cw, ch, pb);   // (the window's unturned layout)
        int32_t dw = pb[2], dh = pb[3], ox = pb[0], oy = pb[1];
        VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { sx0, sy0, 0 }, { sx0 + cw, sy0 + ch, 1 } }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { ox, oy, 0 }, { ox + dw, oy + dh, 1 } } };
        if (N.origin_ll) { bl.dstOffsets[0].y = oy + dh; bl.dstOffsets[1].y = oy; }   // (row 0 of a lower-left texture is the bottom of the picture)
        { int32_t box[4] = { ox, oy, dw, dh };   // the upscaler the menu chose (nr_scale.c: sharp, SGSR, FSR); else, or when it cannot, the plain stretch
          // (12-22) one pass for the picture, its black and the touch controls where the upscaler draws (nr_scale_merge); the plain stretch as before
          static int one = -1; if (one < 0) { const char *e = getenv("DM_NR_PRESENT_ONE"); one = !(e && !strcmp(e, "0")); NLOG("present: %s", one ? "the picture, the black around it and the touch controls in one pass where an upscaler draws (DM_NR_PRESENT_ONE=0: as before)" : "cleared, drawn and the controls in passes of their own (DM_NR_PRESENT_ONE=0)"); }
          int drawn = 0, mg = 0;
          if (one) { nr_scale_merge = 1 | (nr_ovl_prep(cb, W.fmt, W.ext) ? 2 : 0);
              drawn = nr_scale_draw(cb, (nr_img *)src, sx0, sy0, cw, ch, N.origin_ll, W.img[im], W.fmt, W.ext, box, (int)s * 4 + j); mg = drawn ? nr_scale_merged : 0; nr_scale_merge = 0; }
          if (!drawn || !(mg & 1)) { VkClearColorValue black = {{ 0, 0, 0, 1 }}; VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
              if (drawn) NRED_ONCE(234, "present: the upscaler drew without making the black around the picture");   // (never: nr_scale.c always takes 1)
              else nrv.vkCmdClearColorImage(cb, W.img[im], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rr); }
          if (!drawn && !(!one && nr_scale_draw(cb, (nr_img *)src, sx0, sy0, cw, ch, N.origin_ll, W.img[im], W.fmt, W.ext, box, (int)s * 4 + j)))
              nrv.vkCmdBlitImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, W.img[im], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
          if (!(mg & 2)) nr_ovl_draw(cb, W.img[im], W.fmt, W.ext); }   // the touch controls over the picture (nr_ovl.c), unless drawn in the upscaler's pass
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ib.dstAccessMask = 0; ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &ib); }
    nrv.vkEndCommandBuffer(cb);
    VkPipelineStageFlags ws[4]; VkSemaphore wsem[4] = { asem }, ssem[4];
    for (int k = 0; k < 4; k++) ws[k] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    for (int k = 0; k < npic; k++) wsem[1 + k] = xsem[k];
    for (int j = 0; j < nshow; j++) ssem[j] = W.done[order[j]];
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = slow ? 0 : (uint32_t)(1 + npic), .pWaitSemaphores = wsem, .pWaitDstStageMask = ws, .commandBufferCount = 1, .pCommandBuffers = &cb,
                        .signalSemaphoreCount = (uint32_t)nshow, .pSignalSemaphores = ssem };
    VkPresentTimeGOOGLE pt; memset(&pt, 0, sizeof pt); pthread_mutex_lock(&g_scmu); int timed = nr_pace(W.sc, &pt); pthread_mutex_unlock(&g_scmu);   // (the first shown: the frame's own time; the others an interval / nshow apart)
    uint64_t gate = 0; if (!slow && (!timed || pace_mode() == 2) && pace_mode()) { uint64_t iv = 0; gate = vsync_gate(&iv); if (iv) g_iv = iv; }   // (no display timing: the hand-over's own time)
    g_fg_shown = made ? nshow : 1;
    uint64_t sp = (timed || gate) && nshow > 1 ? g_iv / (uint64_t)nshow : 0;
    pthread_mutex_lock(&g_nr_qmu);
    nrv.vkQueueSubmit(N.q, 1, &si, W.fence[s]);
    pthread_mutex_unlock(&g_nr_qmu); nr_gpu_time_mark();   // (this copy waits for the screen's image: not the next frame's GPU time)
    r = VK_SUCCESS;
    for (int j = 0; j < nshow && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR); j++) {
        pjob jb = { .idx = order[j], .sem = ssem[j], .timed = timed, .pt = pt, .gate = gate ? gate + (uint64_t)j * sp : 0, .f = W.fence[s], .iv = g_iv, .r = g_gate_r };
        if (j && timed) { jb.pt.presentID = (uint32_t)++g_pid; jb.pt.desiredPresentTime = pt.desiredPresentTime ? pt.desiredPresentTime + (uint64_t)j * sp : 0; }
        if (PT.on) { present_push(&jb); continue; }
        if (jb.gate) { struct timespec ts = { (time_t)(jb.gate / 1000000000ull), (long)(jb.gate % 1000000000ull) }; while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) ; }
        VkPresentTimesInfoGOOGLE pti = { .sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, .swapchainCount = 1, .pTimes = &jb.pt };
        VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = timed ? &pti : NULL, .waitSemaphoreCount = 1, .pWaitSemaphores = &ssem[j], .swapchainCount = 1, .pSwapchains = &W.sc, .pImageIndices = &order[j] };
        r = nr_queue_present(&pi); }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) sc_drop();
    else if (r == VK_SUBOPTIMAL_KHR && W.rot) { static uint64_t last; uint64_t now = mono(); if (now - last > 1000000000ull) { last = now; NLOG("window: turned the other way: swapchain made again"); sc_drop(); } }   // (the phone flipped: the turn changed)
    pthread_mutex_unlock(&g_wmu); if (slow) slow_pace();
    if (fg) { static uint64_t last; uint64_t now = mono(); if (now - last >= 10000000000ull) { uint64_t gn, pl; nr_fg_counts(&gn, &pl);
        if (last) NLOG("frame generation: %llu pictures made in 10 s, %llu frames without one (%dx now)", (unsigned long long)gn, (unsigned long long)pl, nshow > 1 ? nshow : 1 + npic); last = now; } }
    if (g_presents == 1 || g_presents % 1800 == 0) NLOG("present %llu (%ux%u texture on a %ux%u window)", (unsigned long long)g_presents, x->w, x->h, W.ext.width, W.ext.height);
    return nr_last_fence();
}

// ---------- The rest of the backend API the game layer (hle_nvn.c) calls ----------
int nr_pool_bare(const void *mem, uint64_t size, int flags);
void nr_pool_flags(const void *mem, int flags);   // (nr_core.c)
void nr_pool_add_ex(const void *mem, uint64_t size, int flags) { if (nr_pool_bare(mem, size, flags)) return; nr_pool_add(mem, size); nr_pool_flags(mem, flags); }   // (every pool is GPU-visible here, but a render-target one: nr_core.c)
void nr_alias_drop_pool(const void *pool) { (void)pool; }
int nr_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) { (void)len; VkBuffer b; VkDeviceSize o; if (!nr_pool_buf(addr, &b, &o, NULL)) return 0; if (buf) *buf = NULL; if (off) *off = o; return 1; }
int nr_fps_target(void) { const char *e = getenv("DM_FPS_TARGET"); return e && atoi(e) == 60 ? 60 : 30; }   // (Sword / Shield and the other games run at 30; DM_FPS_TARGET=60 asks for 60)
int nr_display_hz(void) { return 60; }
int nr_has_window(void) { return front_metal_layer && front_metal_layer() != NULL; }
// The game's own pacer (hle_nvn.c, the window's image acquire) on the display's vsyncs, as on iOS with the display link. Before 12-03 it slept to its own clock
//   while the present gate (vsync_gate) held each frame to Choreographer's vsyncs: two clocks a frame apart beat, and Scarlet's field on the S25+ had a long frame
//   about every second with vsync pacing (78 over 50 ms in 2 min, "GPU sync" ~41 ms in them) against 27 with pacing off, all of those in one area change.
//   Now with vsync pacing and Choreographer running, the game starts each frame on a vsync, the last present's period after the last (at once when it is already
//   behind). DM_NR_LINK=0: the game's own clock, as before.
int nr_vsync_wait_iv(uint64_t iv, uint64_t timeout_ns);
int nr_link_active(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_LINK"); on = !(e && !strcmp(e, "0")); }
    if (!on || pace_mode() != 2 || atomic_load(&g_link_rescued)) return 0;
    uint64_t vs, r; int a = nr_vsync_get(&vs, &r) && r;
    static int said = -1; if (said != a) { said = a; NLOG("game pacing: %s", a ? "on the display's vsyncs (Choreographer)" : "the game's own clock (no vsyncs yet)"); }
    return a;
}
int nr_link_wait_tick(int vsyncs, uint64_t timeout_ns) {
    uint64_t vs, r; if (!nr_vsync_get(&vs, &r) || !r) return 0;
    if (vsyncs < 1) vsyncs = 1;
    // the interval the present gate paces to: the hold the game layer asked for with the last present (a load's, the frame step's slots at 60 or 120 Hz), a frame
    //   behind at a change; `vsyncs` 60 Hz refreshes only before the first present
    return nr_vsync_wait_iv(vp_link_iv(vsyncs, asked_frame_ns(), want_frame_ns()), timeout_ns);
}
uint32_t nr_present_qos(void) { return 0; }
void nr_present_wait(uint64_t ticket) { (void)ticket; }   // (nr_present hands each frame to the queue before it returns)
double nr_presented_time(uint64_t n) { (void)n; return 0; }
void nr_drain(void) { nr_finish(); }
void nr_prog_release(prog_t *p) { (void)p; }

void nr_ub_present(double iv_ms) { (void)iv_ms; }
void nr_xv_window_tex(uint64_t serial) { (void)serial; }

   // (the GPU time is only logged: DM_NR_GPUTIME, nr_core.c gpu_time; the game layer would steer the render scale by it)
void nr_early_init(void) { nr_init(); }
// the GPU's name once the device is made, else NULL (android_main.c boot_guard_main: "device" in boot_state and gpu.txt only then, as nvn_vk_gpu_name; safe_start.h)
const char *nr_gpu_name(void) { return N.dev ? N.props.deviceName : NULL; }
// a texture's texels read by the CPU (nvnTextureReadTexels): copied out once the GPU has finished what it was doing
void nr_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh); if (!bpb || !N.dev) return;
    nr_img *x = nr_img_for(t); if (x && x->drop) { nr_img_undrop(x); nr_img_ready(x, t); } if (!x || !x->img) return; nr_img_read(x);
    size_t wb = (size_t)((r->width + bw - 1) / bw) * bpb, hb = (size_t)(r->height + bh - 1) / bh; int nz = r->depth ? r->depth : 1;
    VkDeviceSize n = wb * hb * nz; void *m; VkDeviceMemory mem;
    VkBuffer b = nr_buf_make(n ? n : 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, &mem);
    nr_finish();
    VkCommandBuffer cb = nr_once_begin();
    if (x->scaled) { nr_img *tw = nr_img_twin(x); if (!tw) { nr_once_end(cb); nrv.vkDestroyBuffer(N.dev, b, NULL); nrv.vkFreeMemory(N.dev, mem, NULL); return; } nr_img_twin_sync(cb, x, level, 1); x = tw; }   // (resolution scale: read at the game's size)
    VkBufferImageCopy rg = { .imageSubresource = { x->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : x->aspect, level, x->is3d ? 0 : layer0 + (uint32_t)r->zoffset, x->is3d ? 1 : (uint32_t)nz },
        .imageOffset = { r->xoffset, r->yoffset, x->is3d ? r->zoffset : 0 }, .imageExtent = { (uint32_t)r->width, (uint32_t)r->height, x->is3d ? (uint32_t)nz : 1 } };
    nr_barrier_all(cb); nrv.vkCmdCopyImageToBuffer(cb, x->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &rg); nr_once_end(cb);
    for (int z = 0; z < nz; z++) for (size_t y = 0; y < hb; y++) memcpy(dst + z * img + y * row, (const uint8_t *)m + ((size_t)z * hb + y) * wb, wb);
    nrv.vkDestroyBuffer(N.dev, b, NULL); nrv.vkFreeMemory(N.dev, mem, NULL);
}

// ---------- Driver rules the game layer asks for (vk_quirks.h): only Q_NVN_ASYNC, the replay on a thread of its own ("Faster rendering", hle_nvn.c rq_on). Its
// Auto: on for Adreno, Arm's own Mali driver, PowerVR and Xclipse, as the older engine's table says (on the S25+ the translation, 20 ms a Sword / Shield frame, left the
// game's thread: game thread 9.5 ms). A game whose profile says nvn_async_never stays off (rq_on). Every other rule: -1, undecided, as the older engine answers before its device
#include "vk_quirks.h"
int nr_quirk_default(int q) {
    if (q != Q_NVN_ASYNC) return -1;
    nr_init(); if (!N.dev) return -1;
    const char *nm = N.props.deviceName; uint32_t v = N.props.vendorID;
    return strstr(nm, "Adreno") != NULL || (v == VEN_ARM && !strstr(nm, "Panfrost") && !strstr(nm, "PanVK")) || v == VEN_IMG || v == VEN_SAMSUNG;
}
