// Native renderer: the Vulkan device, the game's memory pools as buffers, submissions and their scratch memory (see nr.h)
#define _GNU_SOURCE 1
#include "nr.h"
#include <stdatomic.h>
#include "game_profile.h"   // (DM_GAME_RENDER_COND)
#include "vk_quirks.h"     // (Q_GPU_TIME_OFF: gputime_mode)
#include <pthread.h>
#include "nr_fence_time.h"
#include "nr_pool_late.h"
#ifdef DM_GAME_RENDER_COND
#define NR_RENDER_COND DM_GAME_RENDER_COND
#else
#define NR_RENDER_COND 0
#endif
enum { RQ_PER = 64, RQ_END = RQ_PER - 1 };   // (counter report queries per submission: nr_report_counter)
static int rts_on(void);
#include "../tex/nvn_fmt_vk.h"
#include "../tex/bc_gpu.h"
#include "../tex/etc_encode.h"
static void bc_layer_setup(void);
static void guard_install(void);
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>   // (getpagesize: the own pools' blocks)
#ifdef __ANDROID__
#include <android/log.h>
#else
#include <execinfo.h>
#include <ucontext.h>
#include <signal.h>
#include <unistd.h>
// the PC player: where it crashed (addr2line -e golden_play_native <addresses>), as the last of the host's page-fault hooks (nvn_dirty.c's come first)
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) __attribute__((weak));
static int segv_hook(void *addr, int wr, void *uc) {
    void *b[64]; int n = backtrace(b, 64); fprintf(stderr, "[nr] fault at %p (%s), backtrace:\n", addr, wr ? "write" : "read"); backtrace_symbols_fd(b, n, 2);
#if defined(__x86_64__)
    { ucontext_t *u = uc; uint64_t rip = (uint64_t)u->uc_mcontext.gregs[REG_RIP], rsp = (uint64_t)u->uc_mcontext.gregs[REG_RSP]; uint64_t ret = rsp ? *(uint64_t *)rsp : 0;
      Dl_info di; fprintf(stderr, "[nr] rip %#llx, return address on the stack %#llx", (unsigned long long)rip, (unsigned long long)ret);
      if (dladdr((void *)ret, &di) && di.dli_fbase) fprintf(stderr, " = %s+%#llx", di.dli_fname, (unsigned long long)(ret - (uint64_t)(uintptr_t)di.dli_fbase));
      fprintf(stderr, "\n"); }
#endif
    _exit(139);
}
#endif

nr_vkfn nrv;
nr_dev N;
nr_sub *g_nr_sub;
uint32_t g_nr_cbgen, g_nr_subgen;
static PFN_vkCmdSetFragmentShadingRateKHR g_vrs_fn;   // (N.vrs: nr_vrs_set)

void nr_log(const char *fmt, ...) {
    char b[2048]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "dm", "[nr] %s", b);
#endif
    fprintf(stderr, "[nr] %s\n", b);
}

// ---------- Loading ----------
// A driver package (DM_VK_DRIVER: Turnip, PanVK) opened as the older engine opens it (dm/gfx/nvn/vk_driver_open.h, shared with nvn_vk.c and the driver check),
//   else the system's loader (DM_NR_VULKAN names another, PC tests)
#include "vk_driver_open.h"
static int g_vk_custom;   // the library loaded is a driver package
static int vk_load(void) {
    void *lib = vkdrv_open_custom(nr_log, NULL); g_vk_custom = lib != NULL;
    const char *names[] = { getenv("DM_NR_VULKAN"), "libvulkan.so.1", "libvulkan.so" };
    for (unsigned i = 0; i < 3 && !lib; i++) if (names[i]) lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { NLOG("[RED] no Vulkan loader (%s)", dlerror()); return 0; }
    nrv.vkGetInstanceProcAddr = vkdrv_gipa(lib);
    if (!nrv.vkGetInstanceProcAddr) { NLOG("[RED] the Vulkan library has no vkGetInstanceProcAddr"); return 0; }
#define G(n) nrv.n = (PFN_##n)nrv.vkGetInstanceProcAddr(NULL, #n);
    NR_VK_GLOBAL(G)
#undef G
    return nrv.vkCreateInstance != NULL;
}
static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }

uint32_t nr_mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < N.memp.memoryTypeCount; i++) if ((bits >> i & 1) && (N.memp.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < N.memp.memoryTypeCount; i++) if (bits >> i & 1) return i;
    return 0;
}
VkBuffer nr_buf_make(VkDeviceSize n, VkBufferUsageFlags use, VkMemoryPropertyFlags props, void **map, VkDeviceMemory *mem) {
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = use };
    VkBuffer b; if (nrv.vkCreateBuffer(N.dev, &bi, NULL, &b)) return VK_NULL_HANDLE;
    VkMemoryRequirements r; nrv.vkGetBufferMemoryRequirements(N.dev, b, &r);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = nr_mem_type(r.memoryTypeBits, props) };
    VkDeviceMemory m; if (nrv.vkAllocateMemory(N.dev, &ai, NULL, &m)) { nrv.vkDestroyBuffer(N.dev, b, NULL); return VK_NULL_HANDLE; }
    nrv.vkBindBufferMemory(N.dev, b, m, 0);
    if (map) nrv.vkMapMemory(N.dev, m, 0, VK_WHOLE_SIZE, 0, map);
    if (mem) *mem = m;
    return b;
}
static const VkBufferUsageFlags BUF_ALL = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
    VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;

// ---------- Device ----------
// once, from whichever entry point the game reaches first (the app never calls it itself: pools, registrations and submissions start it)
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static void init_once(void);
static void init_dev(void);
void nr_init(void) { pthread_once(&g_init_once, init_once); }
int nr_dev_ready(void) { nr_init(); return N.dev != VK_NULL_HANDLE; }   // (gr_exec.c: nothing is recorded for a device that never came up)
static void init_once(void) {
    { extern void dm_boot_mark(const char *what) __attribute__((weak)); if (dm_boot_mark) dm_boot_mark("graphics set-up begins (nr_init)"); }
    init_dev();
    // (android_main.c boot_state: a crash from here on counts as the driver's, as after the older engine's device; safe_start.h moves on from it)
    if (N.dev) { extern void dm_boot_device_up(void) __attribute__((weak)); if (dm_boot_device_up) dm_boot_device_up(); }
    // no device (Vulkan not loaded, or the driver refused the device: Galar #456, Mali-G715 with a PanVK-era env.txt, six starts that crashed in nr_buf_make on
    //   a null vkCreateBuffer as the game renderer went on submitting): the app switches this driver and version to the older engine and restarts once into it
    else { extern void dm_nr_nodev_note(void) __attribute__((weak)); if (dm_nr_nodev_note) dm_nr_nodev_note(); }
}
// A driver package that finds no GPU here (Turnip, Adreno only, chosen on a Mali phone: #71) or makes no instance: this start goes on with the phone's own driver,
//   as the older engine does (DM_VK_DRIVER unset for the rest of the run, so the quirk table and the crash markers see the stock driver)
static int vk_fallback(const char *why, VkResult r) {
    if (!g_vk_custom) return 0;
    NLOG("[RED] the chosen Vulkan driver %s %s (%d): the phone's own driver is used (Settings: graphics driver)", getenv("DM_VK_DRIVER"), why, (int)r);
    { char t[300]; snprintf(t, sizeof t, "the driver package %s (%d): the system driver is used", why, (int)r); vkdrv_not_loaded(t); }   // (the player told, the next starts kept off it)
    if (N.inst) { PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)nrv.vkGetInstanceProcAddr(N.inst, "vkDestroyInstance"); if (di) di(N.inst, NULL); }
    N.inst = VK_NULL_HANDLE; memset(&nrv, 0, sizeof nrv); unsetenv("DM_VK_DRIVER"); g_vk_custom = 0;   // (the package stays loaded: closing a driver is not safe)
    init_dev();
    return 1;
}
static void init_dev(void) {
    if (!vk_load()) { NLOG("[RED] Vulkan not loaded: nothing will be drawn"); return; }
    uint32_t api = VK_API_VERSION_1_1; if (nrv.vkEnumerateInstanceVersion) nrv.vkEnumerateInstanceVersion(&api);
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "nxnative", .pEngineName = "native renderer", .apiVersion = api >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : api };
    const char *iext[6]; uint32_t nie = 0;
#ifdef __ANDROID__
    iext[nie++] = "VK_KHR_surface"; iext[nie++] = "VK_KHR_android_surface";
#endif
    // Vulkan 1.0 drivers (Adreno 5xx, Mali Midgard / G71-G72 on old firmware): the 1.1 queries (features 2, properties 2, external buffer properties) come from
    // these instance extensions instead (their KHR names, loaded below once the GPU is known); harmless where the driver is newer
    { uint32_t n = 0; nrv.vkEnumerateInstanceExtensionProperties(NULL, &n, NULL); VkExtensionProperties *ie = calloc(n ? n : 1, sizeof *ie); nrv.vkEnumerateInstanceExtensionProperties(NULL, &n, ie);
      for (uint32_t i = 0; i < n; i++) {
          if (!strcmp(ie[i].extensionName, "VK_KHR_get_physical_device_properties2")) iext[nie++] = "VK_KHR_get_physical_device_properties2";
          else if (!strcmp(ie[i].extensionName, "VK_KHR_external_memory_capabilities")) iext[nie++] = "VK_KHR_external_memory_capabilities"; }
      free(ie); }
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app, .enabledExtensionCount = nie, .ppEnabledExtensionNames = iext };
    { VkResult ir = nrv.vkCreateInstance(&ici, NULL, &N.inst);
      if (ir) { N.inst = VK_NULL_HANDLE; if (vk_fallback("made no Vulkan instance", ir)) return; NLOG("[RED] vkCreateInstance failed"); return; } }
#define I(n) nrv.n = (PFN_##n)nrv.vkGetInstanceProcAddr(N.inst, #n);
    NR_VK_INSTANCE(I)
#undef I
    uint32_t npd = 0; nrv.vkEnumeratePhysicalDevices(N.inst, &npd, NULL);
    VkPhysicalDevice pds[16]; if (npd > 16) npd = 16; nrv.vkEnumeratePhysicalDevices(N.inst, &npd, pds);
    if (!npd) { if (vk_fallback("found no GPU on this phone", VK_SUCCESS)) return; NLOG("[RED] no Vulkan device"); return; }
    const char *want = getenv("DM_VK_DEVICE"); N.pd = pds[0];
    for (uint32_t i = 0; i < npd; i++) { VkPhysicalDeviceProperties p; nrv.vkGetPhysicalDeviceProperties(pds[i], &p);
        if (want && *want && (strstr(p.deviceName, want) || (want[0] >= '0' && want[0] <= '9' && (uint32_t)atoi(want) == i))) { N.pd = pds[i]; break; } }
    nrv.vkGetPhysicalDeviceProperties(N.pd, &N.props); nrv.vkGetPhysicalDeviceMemoryProperties(N.pd, &N.memp);
    // The device's Vulkan is the lower of the driver's and the instance's (the loader's, app.apiVersion): a function of a newer core version is not handed out
    //   past the instance's (Arceus-Native-Android #179: Turnip through adrenotools says 1.3 on a phone whose loader is older; dynamic rendering was taken as core,
    //   its extension not asked for, and vkCmdBeginRendering came back NULL: a crash at the first upscaled present). Every version test below reads this one
    if (N.props.apiVersion > app.apiVersion) { NLOG("Vulkan: the driver has %u.%u, the loader %u.%u: %u.%u used (extensions for the rest)", VK_API_VERSION_MAJOR(N.props.apiVersion),
        VK_API_VERSION_MINOR(N.props.apiVersion), VK_API_VERSION_MAJOR(app.apiVersion), VK_API_VERSION_MINOR(app.apiVersion), VK_API_VERSION_MAJOR(app.apiVersion), VK_API_VERSION_MINOR(app.apiVersion));
        N.props.apiVersion = app.apiVersion; }
    if (N.props.apiVersion < VK_API_VERSION_1_1) {   // (a Vulkan 1.0 GPU: the 1.1 queries by their extension names, or none: core features only below)
        nrv.vkGetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)nrv.vkGetInstanceProcAddr(N.inst, "vkGetPhysicalDeviceFeatures2KHR");
        nrv.vkGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)nrv.vkGetInstanceProcAddr(N.inst, "vkGetPhysicalDeviceProperties2KHR");
        nrv.vkGetPhysicalDeviceFormatProperties2 = (PFN_vkGetPhysicalDeviceFormatProperties2)nrv.vkGetInstanceProcAddr(N.inst, "vkGetPhysicalDeviceFormatProperties2KHR");
        NLOG("a Vulkan 1.0 GPU: %s", nrv.vkGetPhysicalDeviceFeatures2 ? "the 1.1 queries from VK_KHR_get_physical_device_properties2" : "no VK_KHR_get_physical_device_properties2: core features only");
    }
    nr_quirk_init(); nr_quirk_g615();   // (the older engine's driver rules for this GPU, nr_quirk.c: before the device and the format table)
    // PowerVR: BC textures decoded to RGBA, not transcoded to ETC2 / ASTC (vk_quirks.h Q_BC_DECODE, the older engine's rule: nvn_vk.c). The native renderer never
    //   applied it, so on PowerVR it encoded every BC texture on the CPU: Arceus #181, a Tensor G6 (C-Series), 42 textures in 4.1 s at their first draw, the picture
    //   stopped for seconds while the sound went on; and transcoded BC is what drew Tensor G5 meshes flat lavender (#32). DM_VK_BC_TRANSCODE in env.txt decides
    if (nr_q(Q_BC_DECODE)) { const char *tc = getenv("DM_VK_BC_TRANSCODE"); nr_qnote(Q_BC_DECODE, !(tc && strcmp(tc, "off")), tc != NULL); if (!tc) setenv("DM_VK_BC_TRANSCODE", "off", 0); }
    uint32_t nq = 0; nrv.vkGetPhysicalDeviceQueueFamilyProperties(N.pd, &nq, NULL);
    VkQueueFamilyProperties qp[16]; if (nq > 16) nq = 16; nrv.vkGetPhysicalDeviceQueueFamilyProperties(N.pd, &nq, qp);
    for (uint32_t i = 0; i < nq; i++) if ((qp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) { N.qf = i; break; }
    uint32_t ne = 0; nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep); nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, ep);
    const char *dext[36]; uint32_t nde = 0;
    int dynr13 = N.props.apiVersion >= VK_API_VERSION_1_3, dynr_ext = 0;
    if (!dynr13) { if ((dynr_ext = has_ext(ep, ne, "VK_KHR_dynamic_rendering") && has_ext(ep, ne, "VK_KHR_depth_stencil_resolve") && has_ext(ep, ne, "VK_KHR_create_renderpass2")))
                       { dext[nde++] = "VK_KHR_dynamic_rendering"; dext[nde++] = "VK_KHR_depth_stencil_resolve"; dext[nde++] = "VK_KHR_create_renderpass2"; }
                   else NLOG("no Vulkan 1.3 and no VK_KHR_dynamic_rendering (a Vulkan %u.%u driver): render passes for every pass", VK_API_VERSION_MAJOR(N.props.apiVersion), VK_API_VERSION_MINOR(N.props.apiVersion)); }
#ifdef __ANDROID__
    dext[nde++] = "VK_KHR_swapchain";
    if ((N.dtiming = has_ext(ep, ne, "VK_GOOGLE_display_timing"))) dext[nde++] = "VK_GOOGLE_display_timing";
#endif
    // The game's pools imported as host memory: not on Samsung's Xclipse (vk_quirks.h Q_HOST_IMPORT_OFF, the older engine's rule since #39, which the native renderer
    //   never applied): the import pins every pool for every submission, and that driver refuses it a few frames into play (vkQueueSubmit
    //   VK_ERROR_OUT_OF_HOST_MEMORY, then a submission that never finishes: Arceus #199, Xclipse 940, 656 MB of pools imported at frame 10; Galar #463 #470 end the
    //   same way on that GPU). The Xclipse 530 / 540 list no import and play on the fd routes. DM_VK_HOST_IMPORT=1 forces it, DM_NR_NO_HOST_IMPORT=1 turns it off anywhere
    int himp = has_ext(ep, ne, "VK_EXT_external_memory_host") && !getenv("DM_NR_NO_HOST_IMPORT");
    if (himp && nr_q(Q_HOST_IMPORT_OFF)) {
        const char *e = getenv("DM_VK_HOST_IMPORT"); int force = e && atoi(e) == 1;
        nr_qnote(Q_HOST_IMPORT_OFF, !force, e != NULL);
        if (!force) { himp = 0; NLOG("memory pools: host import off (Samsung Xclipse, #39, Arceus #199): the fd routes back the pools (DM_VK_HOST_IMPORT=1 forces it)"); }
    }
    if ((N.host_import = himp)) { dext[nde++] = "VK_EXT_external_memory_host"; if (N.props.apiVersion < VK_API_VERSION_1_1) dext[nde++] = "VK_KHR_external_memory"; }
    int drawp_ext = N.props.apiVersion < VK_API_VERSION_1_1 && has_ext(ep, ne, "VK_KHR_shader_draw_parameters"); if (drawp_ext) dext[nde++] = "VK_KHR_shader_draw_parameters";
    if ((N.clip_control = has_ext(ep, ne, "VK_EXT_depth_clip_control"))) dext[nde++] = "VK_EXT_depth_clip_control";
    if ((N.u8_index = has_ext(ep, ne, "VK_EXT_index_type_uint8"))) dext[nde++] = "VK_EXT_index_type_uint8";
    if ((N.custom_border = has_ext(ep, ne, "VK_EXT_custom_border_color"))) dext[nde++] = "VK_EXT_custom_border_color";
    // ASTC textures in linear formats (normal maps, masks: the games' own, and BC7 made into ASTC on upload) decoded to 8 bits a channel, not to 16-bit floats (VK_EXT_astc_decode_mode, 12-31):
    //   what they were made from has no more, and a decoded texel takes half the room in the texture cache (Arm's advice for Mali). DM_NR_ASTC_RGBA8: 0 never, 1 any GPU that lists it, unset Arm's
    { const char *e = getenv("DM_NR_ASTC_RGBA8"); int listed = N.props.apiVersion >= VK_API_VERSION_1_1 && has_ext(ep, ne, "VK_EXT_astc_decode_mode");
      if ((N.astc8 = listed && (e && *e ? atoi(e) > 0 : N.props.vendorID == 0x13B5))) dext[nde++] = "VK_EXT_astc_decode_mode";
      if (N.props.vendorID == 0x13B5 || (e && *e)) NLOG("ASTC textures in linear formats: decoded to %s", N.astc8 ? "8 bits (VK_EXT_astc_decode_mode; DM_NR_ASTC_RGBA8=0: 16-bit floats)" : listed ? "16-bit floats (DM_NR_ASTC_RGBA8=0)" : "16-bit floats (no VK_EXT_astc_decode_mode)"); }
    // store op NONE (gr_vk.c: an attachment a pass writes nothing into is not written back): core in Vulkan 1.3, else one of its extensions; Qualcomm's own covers render passes only
    //   load op NONE (gr_vk.c load_none_on) is the extensions' alone on 1.3: enabled there too where listed (DM_GR_LOAD_NONE: 0 never, 1 any GPU, unset Qualcomm's and, since 12-31, PowerVR's)
    const char *lne = getenv("DM_GR_LOAD_NONE"); int lnw = lne && *lne ? strcmp(lne, "0") != 0 : N.props.vendorID == 0x5143 || N.props.vendorID == 0x1010;
    const char *lnx = has_ext(ep, ne, "VK_KHR_load_store_op_none") ? "VK_KHR_load_store_op_none" : has_ext(ep, ne, "VK_EXT_load_store_op_none") ? "VK_EXT_load_store_op_none" : NULL; N.none_ext = lnx != NULL;
    if (N.props.apiVersion >= VK_API_VERSION_1_3) { N.store_none = 1; if (lnw && lnx) { N.load_none = 1; dext[nde++] = lnx; } }
    else if (lnx) { N.store_none = 1; N.load_none = lnw; dext[nde++] = lnx; }
    else if (has_ext(ep, ne, "VK_QCOM_render_pass_store_ops")) { N.store_none = 2; dext[nde++] = "VK_QCOM_render_pass_store_ops"; }
    if ((N.divisor = has_ext(ep, ne, "VK_EXT_vertex_attribute_divisor"))) dext[nde++] = "VK_EXT_vertex_attribute_divisor";
    { const char *e = getenv("DM_NR_PUSH"); if ((N.maxpush = has_ext(ep, ne, "VK_KHR_push_descriptor") && !(e && !strcmp(e, "0")))) dext[nde++] = "VK_KHR_push_descriptor"; }
    // Float controls (the Switch's float rules kept by the driver, nr_shader.c spv_norm): core in 1.2, an extension on 1.1 (Mali-G52 / G72 / G76 phones list it there)
    int fctl_ext = N.props.apiVersion >= VK_API_VERSION_1_1 && N.props.apiVersion < VK_API_VERSION_1_2 && has_ext(ep, ne, "VK_KHR_shader_float_controls");
    if (fctl_ext) dext[nde++] = "VK_KHR_shader_float_controls";
    // the GPU clock floor through Qualcomm's own driver (VK_QCOM_queue_perf_hint, nr_gpufloor.c nr_gpu_hint_*): only on Qualcomm's GPUs; DM_NR_GPU_HINT=0 leaves it out
    int ph_ext = N.props.vendorID == 0x5143 && has_ext(ep, ne, "VK_QCOM_queue_perf_hint") && !(getenv("DM_NR_GPU_HINT") && !strcmp(getenv("DM_NR_GPU_HINT"), "0"));
    if (ph_ext) dext[nde++] = "VK_QCOM_queue_perf_hint";
    // the fragment shading rate per pass (VK_KHR_fragment_shading_rate, its pipeline rate only; gr_vk.c vrs_*, 12-22): Vulkan 1.2 and up, not on Mali (not supported
    //   for now); with DM_NR_MT the call is a record the workers make (nr_mt_fsr). DM_GR_VRS=0 leaves it out, and the device and its pipelines are made as before
    int vrs_ext = N.props.apiVersion >= VK_API_VERSION_1_2 && N.props.vendorID != 0x13B5 && has_ext(ep, ne, "VK_KHR_fragment_shading_rate")
                  && !(getenv("DM_GR_VRS") && !strcmp(getenv("DM_GR_VRS"), "0"));
    if (vrs_ext) dext[nde++] = "VK_KHR_fragment_shading_rate";
    free(ep);
    if (!N.host_import) nr_pool_fd_dev_exts(dext, &nde);   // (phones: GPU memory mapped over the pools, nr_pool_fd.c)
    // features: everything the device has, as queried (the game was made for a GPU that has it all)
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT f8 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT };
    VkPhysicalDeviceDepthClipControlFeaturesEXT fdc = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT };
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fcb = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fvd = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT };
    VkPhysicalDeviceDynamicRenderingFeatures fdr = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
    VkPhysicalDeviceVulkan13Features f13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features f12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceVulkan11Features f11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    void **tail = &f2.pNext;
    #define CHAIN(s) do { *tail = &(s); tail = &(s).pNext; } while (0)
    // draw parameters (the translated shaders read the base vertex / instance: SPIR-V DrawParameters): 1.2 in the 1.1 features, 1.1 in a structure of its own, 1.0 from
    // VK_KHR_shader_draw_parameters (no feature to ask: enabling the extension is enough). Without any of them the shaders that declare it are not valid there (logged)
    VkPhysicalDeviceShaderDrawParametersFeatures fdp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES };
    if (N.props.apiVersion >= VK_API_VERSION_1_2) { CHAIN(f11); CHAIN(f12); } else if (N.props.apiVersion >= VK_API_VERSION_1_1) CHAIN(fdp);
    if (dynr13) CHAIN(f13); else if (dynr_ext) CHAIN(fdr);   // (a feature structure only for an extension enabled)
    if (N.u8_index) CHAIN(f8);
    if (N.clip_control) CHAIN(fdc);
    if (N.custom_border) CHAIN(fcb);
    if (N.divisor) CHAIN(fvd);
    struct { VkStructureType sType; void *pNext; VkBool32 queuePerfHint; } fph = { (VkStructureType)1000302001, NULL, VK_FALSE };   // (VkPhysicalDeviceQueuePerfHintFeaturesQCOM: not in the NDK's headers yet)
    if (ph_ext) CHAIN(fph);
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR ffsr = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
    if (vrs_ext) CHAIN(ffsr);
    int have_f2 = nrv.vkGetPhysicalDeviceFeatures2 != NULL;
    if (have_f2) nrv.vkGetPhysicalDeviceFeatures2(N.pd, &f2);
    else {   // (a Vulkan 1.0 driver without VK_KHR_get_physical_device_properties2: core features, and no extension that needs a feature structure)
        nrv.vkGetPhysicalDeviceFeatures(N.pd, &f2.features); f2.pNext = NULL;
        static const char *const needs_f2[] = { "VK_EXT_index_type_uint8", "VK_EXT_depth_clip_control", "VK_EXT_custom_border_color", "VK_EXT_vertex_attribute_divisor" };
        uint32_t k = 0; for (uint32_t i = 0; i < nde; i++) { int drop = 0; for (size_t j = 0; j < sizeof needs_f2 / sizeof *needs_f2; j++) drop |= !strcmp(dext[i], needs_f2[j]); if (!drop) dext[k++] = dext[i]; }
        nde = k; N.u8_index = N.clip_control = N.custom_border = N.divisor = 0; }
    // descriptor updates after bind: never used here, and asking for them with robustBufferAccess is invalid where the driver says so (VUID-VkDeviceCreateInfo-
    // robustBufferAccess-10247, Turnip on the Adreno 740; the older engine leaves them off too, nvn_vk.c)
    f12.descriptorBindingUniformBufferUpdateAfterBind = f12.descriptorBindingStorageBufferUpdateAfterBind = f12.descriptorBindingUniformTexelBufferUpdateAfterBind =
        f12.descriptorBindingStorageTexelBufferUpdateAfterBind = f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingStorageImageUpdateAfterBind = VK_FALSE;
    N.dynren = dynr13 ? f13.dynamicRendering : dynr_ext && fdr.dynamicRendering;
    ffsr.primitiveFragmentShadingRate = ffsr.attachmentFragmentShadingRate = VK_FALSE; N.vrs = vrs_ext && have_f2 && ffsr.pipelineFragmentShadingRate;   // (the pipeline rate alone: no rate image, no per-primitive rate)
    { int dp = N.props.apiVersion >= VK_API_VERSION_1_2 ? f11.shaderDrawParameters : N.props.apiVersion >= VK_API_VERSION_1_1 ? fdp.shaderDrawParameters : drawp_ext;
      if (!dp) NLOG("[RED] no shader draw parameters on this GPU (VK_KHR_shader_draw_parameters / shaderDrawParameters): the shaders that read the base vertex or instance are not valid here"); }
    N.mdic = N.props.apiVersion >= VK_API_VERSION_1_2 && f12.drawIndirectCount;
    N.out_layer = N.props.apiVersion >= VK_API_VERSION_1_2 && f12.shaderOutputLayer && f12.shaderOutputViewportIndex;
    N.imageless = N.props.apiVersion >= VK_API_VERSION_1_2 && f12.imagelessFramebuffer;   // (nr_rp.c: render passes only with it)
    // robustBufferAccess stays as queried: reads past a bound range give 0 or stay in it instead of running off (the games read past their bound sizes)
    if (getenv("DM_VK_NO_BC") && atoi(getenv("DM_VK_NO_BC"))) f2.features.textureCompressionBC = VK_FALSE;   // (a test: the path of GPUs without BC on any GPU, as the older engine's switch)
    N.has_bc = f2.features.textureCompressionBC && !getenv("DM_NR_NO_BC");   // (DM_NR_NO_BC=1, testing: as a GPU without BC, the conversions taken)
    N.aniso = f2.features.samplerAnisotropy; N.dual_src = f2.features.dualSrcBlend; N.logic_op = f2.features.logicOp;
    N.depth_clamp = f2.features.depthClamp; N.nonsolid = f2.features.fillModeNonSolid; N.ind_blend = f2.features.independentBlend;
    N.geom = f2.features.geometryShader; N.tess = f2.features.tessellationShader; N.vstores = f2.features.vertexPipelineStoresAndAtomics;
    N.u8_index = N.u8_index && f8.indexTypeUint8; N.clip_control = N.clip_control && fdc.depthClipControl; N.custom_border = N.custom_border && fcb.customBorderColorWithoutFormat;
    if ((N.props.apiVersion >= VK_API_VERSION_1_2 || fctl_ext) && nrv.vkGetPhysicalDeviceProperties2) {   // (a property, not a feature: nothing to ask at device creation)
        VkPhysicalDeviceFloatControlsProperties fc = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &fc }; nrv.vkGetPhysicalDeviceProperties2(N.pd, &p2);
        N.fctl = fc.shaderSignedZeroInfNanPreserveFloat32; }
    // Two queues of the family where it has them: presents go on the second (nr_queue_present), so vkQueuePresentKHR blocking in the window system (Android's
    //   queueBuffer with the FIFO full, a vsync or more) no longer holds the lock every vkQueueSubmit takes: in Scarlet the game then waited 47 ms a frame on fences
    //   for work its GPU did in 18-20 (12-02, phone). DM_NR_PRESENT_QUEUE=0: one queue as before
    float prio[3] = { 1, 1, 1 };
    //   Not on Mali unless DM_NR_PRESENT_QUEUE=1: Arm's driver fails the present on the second queue (QueueSignalReleaseImageANDROID returns VK_TIMEOUT), Android
    //   then drops the swapchain, and it was made again every few frames: 40 fps fell to an uneven 30 and the picture froze (Galar #439, Mali-G615, 12-12).
    //   The older engine always presented on its one queue and ran on that phone
    //   Nor on Samsung's Xclipse: its present on the second queue failed with -1 and the game froze at frame 10, the GPU then declared lost (Arceus #199, Xclipse 940,
    //   12-12). The gain was measured on Adreno only, so the second queue is Qualcomm's alone (Adreno, Turnip); every other GPU presents on the one queue, as the older engine
    int two_q = qp[N.qf].queueCount >= 2, mali_q = N.props.vendorID != 0x5143;   // (mali_q: "not a GPU the second queue was measured on")
    { const char *e = getenv("DM_NR_PRESENT_QUEUE"); if (e && !strcmp(e, "0")) two_q = 0; else if (mali_q && !(e && !strcmp(e, "1"))) two_q = 0; else mali_q = 0; }
    uint32_t nqc = two_q ? 2 : 1;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = N.qf, .queueCount = nqc, .pQueuePriorities = prio };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci, .enabledExtensionCount = nde, .ppEnabledExtensionNames = dext };
    if (!have_f2) { dci.pNext = NULL; dci.pEnabledFeatures = &f2.features; }   // (features the 1.0 way)
    { extern void nr_test_device_info(VkDeviceCreateInfo *ci) __attribute__((weak)); if (nr_test_device_info) nr_test_device_info(&dci); }   // (PC tests only: golden_play.c's SIMGAP filter)
    VkResult r = nrv.vkCreateDevice(N.pd, &dci, NULL, &N.dev);
    if (r) { NLOG("[RED] vkCreateDevice failed (%d)", r); return; }
#define D(n) nrv.n = (PFN_##n)nrv.vkGetDeviceProcAddr(N.dev, #n);
    NR_VK_DEVICE(D)
#undef D
    if (!nrv.vkCmdBeginRendering) { nrv.vkCmdBeginRendering = (PFN_vkCmdBeginRendering)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdBeginRenderingKHR"); nrv.vkCmdEndRendering = (PFN_vkCmdEndRendering)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdEndRenderingKHR"); }
    if (N.dynren && (!nrv.vkCmdBeginRendering || !nrv.vkCmdEndRendering)) { NLOG("[RED] dynamic rendering on, but the driver gave no vkCmdBeginRendering: render passes for every pass"); N.dynren = 0; }   // (#179: never a call through NULL)
    nrv.vkGetDeviceQueue(N.dev, N.qf, 0, &N.q); N.qpres = N.q;
    { void nr_gpu_hint_init(void *fn, int ext, int feat); nr_gpu_hint_init(ph_ext && fph.queuePerfHint ? (void *)nrv.vkGetDeviceProcAddr(N.dev, "vkQueueSetPerfHintQCOM") : NULL, ph_ext, fph.queuePerfHint); }
    // a driver package that libadrenotools did not load (it hands over the phone's own driver without a word) or that is not the package's kind: said, and this start
    //   goes on as one on the phone's own driver (vk_driver_open.h vkdrv_pkg_wrong / vkdrv_not_loaded, as the older engine's pkg_check). Always logged with a package
    if (g_vk_custom) { const char *lib = NULL, *wrong = vkdrv_pkg_wrong((const void *)nrv.vkCreateGraphicsPipelines, nr_driver_id(), &lib);
        NLOG("driver package %s: its functions come from %s (%s); %s, vendor %#x, driver ID %d, version %#x", getenv("DM_VK_DRIVER"), lib ? lib : "(unknown)",
             wrong ? wrong : "the package answers", N.props.deviceName, N.props.vendorID, nr_driver_id(), N.props.driverVersion);
        if (wrong) { char t[1400]; snprintf(t, sizeof t, "the driver package did not load (%s: %s): the system driver is used (%s, driver ID %d, version %#x)", getenv("DM_VK_DRIVER"), wrong,
                                            N.props.deviceName, nr_driver_id(), N.props.driverVersion);
            NLOG("[RED] %s", t); g_vk_custom = 0; vkdrv_not_loaded(t); { extern void nr_quirk_stock(void); nr_quirk_stock(); } } }
    if (two_q) nrv.vkGetDeviceQueue(N.dev, N.qf, 1, &N.qpres);
    if (N.vrs && (!ffsr.pipelineFragmentShadingRate || !(g_vrs_fn = (PFN_vkCmdSetFragmentShadingRateKHR)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdSetFragmentShadingRateKHR")))) N.vrs = 0;   // (the feature as the device was made with it: the PC tests' filter takes it off)
    if (N.vrs) nr_mt_fsr_fn(g_vrs_fn);
    NLOG("shading rate: %s", N.vrs ? "per pass (VK_KHR_fragment_shading_rate: the game's pipelines take it as dynamic state; DM_GR_VRS=0 leaves it out)" : vrs_ext ? "[RED] the extension without its pipeline rate: every pixel shaded" : "every pixel shaded (no VK_KHR_fragment_shading_rate, Mali, DM_NR_MT or DM_GR_VRS=0)");
    NLOG("presents: %s", N.qpres != N.q ? "a queue of their own" : qp[N.qf].queueCount < 2 ? "the one queue (the family has one)" : mali_q ? "the one queue (not Adreno: Mali and Xclipse fail presents on a second queue, #439, Arceus #199; DM_NR_PRESENT_QUEUE=1: two)" : "the one queue (DM_NR_PRESENT_QUEUE=0)");
    if (N.maxpush && !nrv.vkGetPhysicalDeviceProperties2) N.maxpush = 0;   // (no properties 2: its limit can not be read, so no push descriptors)
    if (N.maxpush) { VkPhysicalDevicePushDescriptorPropertiesKHR pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp }; nrv.vkGetPhysicalDeviceProperties2(N.pd, &p2);
        nrv.vkCmdPushDescriptorSetKHR = (PFN_vkCmdPushDescriptorSetKHR)nrv.vkGetDeviceProcAddr(N.dev, "vkCmdPushDescriptorSetKHR"); N.maxpush = nrv.vkCmdPushDescriptorSetKHR ? pp.maxPushDescriptors : 0; NLOG("push descriptors: programs with up to %u descriptors", N.maxpush); }
    nr_memory_install();   // (every allocation counted, nr_memory.c)
    guard_install();   // (the lost-device and hang guard, below nr_mt's and nr_mm's wrappers: they call it)
    nr_mt_install();   // (DM_NR_MT: the submission's commands recorded on worker threads, nr_mt.c; after every vkCmd* is loaded, before anything records)
    { void nr_mm_install(void); nr_mm_install(); }   // (DM_NR_MM=<folder>, a PC test: the frame written out for the Mali cost model, nr_mm.c)
    if (N.host_import && !nrv.vkGetPhysicalDeviceProperties2) N.host_import = 0;
    if (N.host_import) { VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &hp }; nrv.vkGetPhysicalDeviceProperties2(N.pd, &p2); N.import_align = hp.minImportedHostPointerAlignment; }
    NLOG("device %s (Vulkan %u.%u.%u, driver %#x): pools %s, GL depth %s, 8-bit indices %s, BC %s",
         N.props.deviceName, VK_VERSION_MAJOR(N.props.apiVersion), VK_VERSION_MINOR(N.props.apiVersion), VK_VERSION_PATCH(N.props.apiVersion), N.props.driverVersion,
         N.host_import ? "imported where the game put them" : nr_pool_fd_route() == 1 ? "the driver's memory mapped over them" : nr_pool_fd_route() == 2 ? "dma-bufs from Android's heap mapped over them" : "[RED] no route: nothing drawn",
         N.clip_control ? "by depth clip control" : "[RED] not supported", N.u8_index ? "native" : "widened", N.has_bc ? "native" : f2.features.textureCompressionETC2 && !nr_bc_decoded() ? (f2.features.textureCompressionASTC_LDR ? "transcoded to ETC2 / ASTC on upload" : "transcoded to ETC2 on upload") : "decoded on upload");
    {   // the format table (dm/gfx/tex/nvn_fmt_vk.c) told what this device has: 24-bit depth where it renders to it, BC textures
        VkFormatProperties a, b; nrv.vkGetPhysicalDeviceFormatProperties(N.pd, VK_FORMAT_X8_D24_UNORM_PACK32, &a); nrv.vkGetPhysicalDeviceFormatProperties(N.pd, VK_FORMAT_D24_UNORM_S8_UINT, &b);
        nvn_fmt_vk_depth24(!!(a.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT), !!(b.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
        nvn_fmt_vk_bc(N.has_bc);
        // no BC (Mali, Xclipse, PowerVR): BC textures transcoded to ETC2 / EAC (ASTC where it has it) on upload, else decoded (nr_tex.c img_upload); DM_VK_BC_TRANSCODE=off: decoded
        nvn_fmt_vk_etc(!N.has_bc && f2.features.textureCompressionETC2 && !nr_bc_decoded(), f2.features.textureCompressionASTC_LDR);
        nr_bc_tell(N.has_bc, f2.features.textureCompressionETC2);
        // the fast encoders on the CPU in place of the GPU converter for transcodes (12-14, DM_TEX_FAST=0: as before). The GPU converter's ETC2 / EAC search ran at
        //   about 3 MB/s on a Mali-G57 and held the one queue while it did: an area's 1.8-13 MB of new textures froze the picture for 2.3-5.8 s (a player's Scarlet,
        //   paldea-33 l1.txt: GPU sync waits of 2304-5815 ms). The fast ones (etc_encode.c bc_transcode_fast) run 4-8 times the full search's speed on a CPU core,
        //   on the upload worker's threads, leave the GPU to the game and are kept on disk (tex_cache.c), with the setup's pack read first (tex_prefill.c)
        if (!N.has_bc) { const char *e = getenv("DM_TEX_FAST"); bc_transcode_fast(!(e && !strcmp(e, "0")));
            NLOG("BC textures: %s", bc_transcode_fast_on() ? "the fast encoders on the CPU, kept on disk (DM_TEX_FAST=0: the full search, on the GPU where its check passes)" : "the full search, on the GPU where its check passes (DM_TEX_FAST=0)"); }
    }
    void *m;
    N.zero_buf = nr_buf_make(65536, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, NULL); memset(m, 0, 65536);
    N.support_buf = nr_buf_make(65536, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, NULL); memset(m, 0, 65536);
    for (int i = 0; i < 73; i++) *(float *)((uint8_t *)m + 192 + 16 * i) = 1.0f;   // render scale 1.0 (float4 [73] from byte 192, .x read)
    nr_tex_setup();
    bc_layer_setup();
    nr_quirk_report();
}
// ---------- The BC layer (gfx/tex/bc_gpu.c) on GPUs without BC (Mali, Xclipse, PowerVR), as the older engine has it (nvn_vk.c g_bcgpu): BC textures decoded or
// transcoded by a compute shader instead of on the CPU at upload (nr_tex.c img_upload). Set up here, before the queue is shared (one checking submission: each kind
// both ways against the CPU, bit for bit, or that kind stays on the CPU). Not on Vulkan 1.0 (its shader is SPIR-V 1.3). A driver that crashed setting it up is not
// asked again: a marker beside the pipeline cache (DM_VK_PCACHE's folder) stays while it runs. DM_NR_BC_GPU=0: never; =1: try even after a crash
static int g_bcgpu;
int nr_bc_gpu_on(void) { return g_bcgpu; }
static void bc_log(const char *fmt, ...) { char b[512]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a); NLOG("BC layer: %s", b); }
static void bc_layer_setup(void) {
    const char *e = getenv("DM_NR_BC_GPU"), *ve = getenv("DM_VK_BC_GPU");
    if (N.has_bc || (e && !strcmp(e, "0"))) return;
    if (ve && *ve && !atoi(ve)) { NLOG("BC layer: off (DM_VK_BC_GPU=0%s): BC textures converted on the CPU", getenv("DM_SAFE_START_LEVEL") ? ", a safe start" : ""); return; }   // (the older engine's switch: safe_start.h level 3)
    if (N.props.apiVersion < VK_API_VERSION_1_1) { NLOG("BC layer: not on Vulkan 1.0: BC textures converted on the CPU"); return; }
    // Arm's own Mali driver: on the CPU unless DM_NR_BC_GPU=1 (vk_quirks.h Q_BC_GPU_OFF: the layer's transcode ran at 0.3-0.6 MB/s on a Mali-G720 r44p1, and the frame
    //   converting the textures left to their first draw hung the GPU: device lost, a black screen after Scarlet's title)
    // Nor on Samsung's Xclipse (nor PowerVR): setting it up hung or crashed that driver at the start (the same quirk)
    if (nr_q(Q_BC_GPU_OFF) && !nr_arm_own_driver() && !(e && !strcmp(e, "1")) && !(ve && atoi(ve) > 0)) { NLOG("BC layer: off on this driver: BC textures converted on the CPU (DM_NR_BC_GPU=1 turns it on)"); return; }
    if (nr_arm_own_driver() && !(e && !strcmp(e, "1"))) { NLOG("BC layer: off on Arm's own Mali driver: BC textures converted on the CPU (DM_NR_BC_GPU=1 turns it on)"); return; }
    char mk[1200] = ""; const char *pc = getenv("DM_VK_PCACHE"); const char *sl = pc ? strrchr(pc, '/') : NULL;
    { char b[64]; if (sl) snprintf(mk, sizeof mk, "%.*s/%s.mark", (int)(sl - pc), pc, vkdrv_mark(b, sizeof b, "nr_bc_gpu_setup")); }   // (one per driver kind: vk_driver_open.h)
    if (*mk && !(e && !strcmp(e, "1"))) { FILE *f = fopen(mk, "r"); if (f) { fclose(f); NLOG("[RED] BC layer: the driver crashed setting it up at an earlier start: BC textures converted on the CPU (DM_NR_BC_GPU=1 tries again)"); return; } }
    FILE *f = *mk ? fopen(mk, "w") : NULL; if (f) { fputs("setting up the BC layer; if this file is still here the driver crashed doing so, and later starts convert on the CPU\n", f); fclose(f); }
    bc_gpu_info bi = { N.dev, N.q, N.qf, nrv.vkGetDeviceProcAddr, &N.memp, bc_log };
    g_bcgpu = bc_gpu_init(&bi) ? 1 : 0;
    if (*mk) remove(mk);
    NLOG("BC layer: %s", g_bcgpu ? "BC textures converted on the GPU where its check passed" : "not usable here: BC textures converted on the CPU");
}

// ---------- Game memory pools ----------
static uint64_t g_fence_next = 1, g_fence_done;   // (the submissions', below)
enum { PK_IMPORT, PK_FD, PK_OWN };   // pool_ent.fd: imported host memory (the entry owns buffer + memory), nr_pool_fd.c's mapping, our own memory (g_own owns them)
typedef struct { const uint8_t *base; uint64_t size; VkBuffer buf; VkDeviceMemory mem; VkDeviceSize shift; int fd, flags, read; } pool_ent;   // (flags: the game's NVN flags; read: the GPU was given an address in it as a buffer, nr_memory.c's count)   // fd: PK_*   // shift: base - the imported range's start
static pool_ent *g_pools; static int g_npools, g_cpools;
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
// Each thread keeps the pool its last lookup hit: draws mostly read the same pool again, and then no lock or search is needed. g_pgen moves on every add or
// delete (under g_pmu), which voids every thread's cached entry
static uint64_t g_pgen = 1;   // (plain: read and moved with __atomic_*)
static __thread struct { uint64_t gen, base, size; VkBuffer buf; VkDeviceSize shift; uint64_t hits; } t_plast;   // (hits: found here since its last search)
static struct { uint64_t hit, other, list, was[3], at, frames; } g_look;   // (pool_look_log. Under g_pmu: found in the pool the thread remembers; searched for as in another one; as the list had changed)
static void pool_put(const void *mem, uint64_t size, VkBuffer b, VkDeviceMemory dm, VkDeviceSize shift, int fd) {
    pthread_mutex_lock(&g_pmu);
    if (g_npools == g_cpools) { g_cpools = g_cpools ? 2 * g_cpools : 64; g_pools = realloc(g_pools, g_cpools * sizeof *g_pools); }
    int i = g_npools; while (i > 0 && g_pools[i - 1].base > (const uint8_t *)mem) { g_pools[i] = g_pools[i - 1]; i--; }
    g_pools[i] = (pool_ent){ mem, size, b, dm, shift, fd, 0, 0 }; g_npools++;
    __atomic_add_fetch(&g_pgen, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_pmu);
}
// Which route backed the pools of each kind: one line per (kind, route) at its 1st, 2nd, 4th, 8th ... pool, so a phone log says where the game's memory went
// without a line per pool. Kind: what made the pool's storage ("other" for storage the game allocated itself: only the routes below can back those)
static void pool_tally(const char *kind, const char *route, uint64_t size) {
    static struct { const char *kind, *route; uint64_t n, bytes; } t[32]; static int nt; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    int i = 0; while (i < nt && (strcmp(t[i].kind, kind) || strcmp(t[i].route, route))) i++;
    if (i == nt && nt < 32) { t[nt].kind = kind; t[nt].route = route; nt++; }
    if (i < nt) { t[i].n++; t[i].bytes += size;
        if (!(t[i].n & (t[i].n - 1))) NLOG("pools: %s: %llu backed by %s (%.1f MB in all)", kind, (unsigned long long)t[i].n, route, t[i].bytes / 1048576.0); }
    pthread_mutex_unlock(&mu);
}
static const char *pool_route_name(void) {
    return N.host_import ? "host import (VK_EXT_external_memory_host)" : nr_pool_fd_route() == 1 ? "the driver's memory exported and mapped over the pool"
         : nr_pool_fd_route() == 2 ? "a dma-buf heap mapped over the pool" : "[RED] nothing (not drawn)";
}
// DM_NR_POOL_FD_CHECK / DM_NR_POOL_CHECK: the GPU reads what the CPU wrote through the pool's pointer (the first and last 16 bytes, copied out by the GPU), once per pool
static void pool_gpu_check(VkBuffer bf, VkDeviceSize off, uint8_t *cpu, size_t n, const char *what) {
    if ((!getenv("DM_NR_POOL_FD_CHECK") && !getenv("DM_NR_POOL_CHECK")) || n < 32) return;
    void *rm; VkDeviceMemory rmem = VK_NULL_HANDLE; VkBuffer rb = nr_buf_make(32, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rm, &rmem);
    if (!rb) return;
    uint8_t keep0 = cpu[0], keep1 = cpu[n - 1]; ((volatile uint8_t *)cpu)[0] = 0xa5; ((volatile uint8_t *)cpu)[n - 1] = 0x5a;   // (put back below)
    uint8_t want[32]; memcpy(want, cpu, 16); memcpy(want + 16, cpu + n - 16, 16);
    VkCommandBuffer cb = nr_once_begin();
    VkBufferCopy cp[2] = { { off, 0, 16 }, { off + n - 16, 16, 16 } }; nrv.vkCmdCopyBuffer(cb, bf, rb, 2, cp);
    nr_once_end(cb);
    { static int nsame; int bad = memcmp(want, rm, 32) != 0; if (bad || nsame++ < 8) NLOG("memory pool %p+%#zx (%s): GPU check %s", (void *)cpu, n, what, bad ? "[RED] DIFFERS" : "same"); }   // (the first 8 that agree, every one that differs)
    cpu[0] = keep0; cpu[n - 1] = keep1;
    nrv.vkDestroyBuffer(N.dev, rb, NULL); nrv.vkFreeMemory(N.dev, rmem, NULL);   // (freeing mapped memory unmaps it)
}

// ---------- Pools whose storage is ours (DM_NR_POOL_OWN=1) ----------
// Why: every other route makes the GPU see memory the GAME allocated, and on phones that needs a trick with the driver's memory (nr_pool_fd.c: export an fd and mmap
// it over the game's pages, or import a dma-buf from /dev/dma_heap), each of which some stock driver refuses or mishandles. Here the storage is plain Vulkan memory
// (host-visible + coherent, cached where the driver has it), mapped once with vkMapMemory, and THAT pointer is the storage the game gets: gr's copies of the game
// functions that allocate a pool's storage ask here first (dm/gfx/gr gr_pool_own_alloc; Galar's SiGfx memory heap, Arceus's and Paldea's Game Freak pool objects),
// and their frees give it back here. The game's raw pointer, nvnMemoryPoolMap and the GPU then all address the same bytes, whichever one the game writes through,
// without any page tricks. Pools whose storage the game allocates in its own code (nn::gfx MemoryPool::Initialize with the game's memory) stay on the routes
// above: the game keeps and writes through its own pointer there (it never calls Map at most sites), so their memory cannot be swapped after the fact.
// Freeing: the game frees a pool's storage after finalizing the pool (nr_pool_del waited for the GPU), but its own allocators defer frees while a scope is open
// (Arceus main+0x2acc824, Paldea main+0xb48fe8): CPU users inside that scope may still read the block. So a freed block is kept OWN_GRACE_NS, then unmapped.
typedef struct { uint8_t *ptr, *alias; uint64_t size; VkBuffer buf; VkDeviceMemory mem; VkDeviceSize shift; const char *kind; uint64_t dead_ns; int dead; } own_ent;
static own_ent *g_own; static int g_nown, g_cown; static pthread_mutex_t g_omu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_own_live;   // bytes
#define OWN_GRACE_NS 300000000ull
static uint64_t own_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
int nr_pool_own_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_POOL_OWN"); v = e && atoi(e) == 1; if (v) NLOG("memory pools: DM_NR_POOL_OWN=1: storage we allocate is our own Vulkan memory"); } return v; }
// (g_omu held) the freed blocks whose grace is over go: unmapped, buffer and memory freed (the GPU waited for first)
static void own_reap(void) {
    uint64_t now = own_now(); int fin = 0;
    PFN_vkUnmapMemory um = (PFN_vkUnmapMemory)nrv.vkGetDeviceProcAddr(N.dev, "vkUnmapMemory");
    for (int i = 0; i < g_nown; ) { own_ent *e = &g_own[i];
        if (!e->dead || now - e->dead_ns < OWN_GRACE_NS) { i++; continue; }
        if (!fin++) nr_finish();
        nrv.vkDestroyBuffer(N.dev, e->buf, NULL); if (um) um(N.dev, e->mem); nrv.vkFreeMemory(N.dev, e->mem, NULL);
        g_own[i] = g_own[--g_nown]; }
}
void *nr_pool_own_alloc(uint64_t size, const char *kind) {
    if (!nr_pool_own_on() || !size) return NULL;
    nr_init(); if (!N.dev) return NULL;
    // the block on a page (the game asks 4 KB; a 16 KB-page kernel's write tracking protects whole pages, which must hold nothing else)
    uint64_t pg = (uint64_t)getpagesize() > 0x1000 ? (uint64_t)getpagesize() : 0x1000, n = (size + pg - 1) & ~(pg - 1);
    uint64_t slack = N.props.limits.minMemoryMapAlignment >= pg ? 0 : pg;   // (a mapping only minMemoryMapAlignment-aligned: room to move to the page)
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n + slack, .usage = BUF_ALL };
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void *map = NULL; const char *why = NULL; VkResult r = VK_SUCCESS;
    if ((r = nrv.vkCreateBuffer(N.dev, &bi, NULL, &b))) { b = VK_NULL_HANDLE; why = "no buffer"; goto fail; }
    VkMemoryRequirements rq; nrv.vkGetBufferMemoryRequirements(N.dev, b, &rq);
    const VkMemoryPropertyFlags hc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t t = nr_mem_type(rq.memoryTypeBits, hc | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);   // (cached: the game reads its pools back on the CPU too)
    if ((N.memp.memoryTypes[t].propertyFlags & hc) != hc) t = nr_mem_type(rq.memoryTypeBits, hc);
    if ((N.memp.memoryTypes[t].propertyFlags & hc) != hc) { why = "no host-visible coherent memory type for a buffer"; goto fail; }   // (non-coherent would need flushes the game never asks for)
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = b };   // (its own mapping: never part of a bigger block)
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = N.props.apiVersion >= VK_API_VERSION_1_1 ? &ded : NULL, .allocationSize = rq.size, .memoryTypeIndex = t };
    if ((r = nrv.vkAllocateMemory(N.dev, &ai, NULL, &m))) { m = VK_NULL_HANDLE; why = "memory not allocated"; goto fail; }
    if ((r = nrv.vkBindBufferMemory(N.dev, b, m, 0))) { why = "buffer not bound"; goto fail; }
    if ((r = nrv.vkMapMemory(N.dev, m, 0, VK_WHOLE_SIZE, 0, &map)) || !map) { why = "memory not mapped"; goto fail; }
    uint8_t *p = (uint8_t *)(((uintptr_t)map + pg - 1) & ~(uintptr_t)(pg - 1));
    if ((uint64_t)(p - (uint8_t *)map) + n > rq.size) { why = "the mapping is not page aligned and has no room to be"; goto fail; }
    memset(p, 0, n);   // (the game's allocators hand out fresh, zeroed pages; a driver's memory need not be)
    pthread_mutex_lock(&g_omu);
    own_reap();
    if (g_nown == g_cown) { g_cown = g_cown ? 2 * g_cown : 32; g_own = realloc(g_own, g_cown * sizeof *g_own); }
    g_own[g_nown++] = (own_ent){ p, p, n, b, m, (VkDeviceSize)(p - (uint8_t *)map), kind ? kind : "?", 0, 0 };
    g_own_live += n; uint64_t live = g_own_live;
    pthread_mutex_unlock(&g_omu);
    { static int said; if (!said++) NLOG("memory pools: own memory works (first block %p, %llu KB, memory type %u flags %#x; %s)", (void *)p, (unsigned long long)(n >> 10), t,
                                     (unsigned)N.memp.memoryTypes[t].propertyFlags, kind ? kind : "?"); }
    if (getenv("DM_NR_POOL_OWN_LOG")) NLOG("memory pools: own block %p+%#llx for %s (%.1f MB live)", (void *)p, (unsigned long long)n, kind ? kind : "?", live / 1048576.0);
    return p;
fail:
    NRED_ONCE(ownfail, "memory pools: own memory for %s (%llu bytes) failed (%s, VkResult %d): the game's allocator gives that storage (later failures not logged)", kind ? kind : "?", (unsigned long long)size, why, r);
    if (map) { PFN_vkUnmapMemory um = (PFN_vkUnmapMemory)nrv.vkGetDeviceProcAddr(N.dev, "vkUnmapMemory"); if (um) um(N.dev, m); }
    if (b) nrv.vkDestroyBuffer(N.dev, b, NULL);
    if (m) nrv.vkFreeMemory(N.dev, m, NULL);
    return NULL;
}
void nr_pool_own_alias(void *own, const void *at) {
    pthread_mutex_lock(&g_omu);
    for (int i = 0; i < g_nown; i++) if (g_own[i].ptr == own && !g_own[i].dead) { g_own[i].alias = (uint8_t *)at; break; }
    pthread_mutex_unlock(&g_omu);
}
// (in nr_pool_add) the own block holding [mem, mem+size): its buffer, the offset of mem in it, and mem in our mapping (mem itself in the game; the golden player's aliases differ)
static int own_find(const void *mem, uint64_t size, VkBuffer *b, VkDeviceMemory *m, VkDeviceSize *sh, const char **kind, uint8_t **cpu) {
    int ok = 0; const uint8_t *a = (const uint8_t *)mem;
    pthread_mutex_lock(&g_omu);
    for (int i = 0; i < g_nown && !ok; i++) { const own_ent *e = &g_own[i];
        if (!e->dead && a >= e->alias && a + size <= e->alias + e->size) { *b = e->buf; *m = e->mem; *sh = e->shift + (VkDeviceSize)(a - e->alias); *kind = e->kind; *cpu = e->ptr + (a - e->alias); ok = 1; } }
    pthread_mutex_unlock(&g_omu);
    return ok;
}
int nr_pool_own_free(void *p) {
    if (!p || !g_nown) return 0;
    pthread_mutex_lock(&g_omu);
    own_ent *e = NULL; for (int i = 0; i < g_nown; i++) if (g_own[i].ptr == p && !g_own[i].dead) { e = &g_own[i]; break; }
    if (!e) { pthread_mutex_unlock(&g_omu); return 0; }
    e->dead = 1; e->dead_ns = own_now(); g_own_live -= e->size;
    const uint8_t *lo = e->alias, *hi = e->alias + e->size; VkBuffer eb = e->buf;
    pthread_mutex_unlock(&g_omu);
    // a pool still registered on it (the game frees storage after finalizing the pool; a pool left over would have the GPU read freed memory): dropped now
    for (;;) { const void *left = NULL;
        pthread_mutex_lock(&g_pmu);
        for (int i = 0; i < g_npools; i++) if (g_pools[i].fd == PK_OWN && g_pools[i].buf == eb && g_pools[i].base >= lo && g_pools[i].base < hi) { left = g_pools[i].base; break; }
        pthread_mutex_unlock(&g_pmu);
        if (!left) break;
        NRED_ONCE(ownleft, "memory pool %p: its storage freed while the pool is still registered: dropped first", left);
        nr_pool_del(left); }
    pthread_mutex_lock(&g_omu); own_reap(); pthread_mutex_unlock(&g_omu);
    return 1;
}

// ---------- Render-target pools left bare (the native renderer; DM_NR_RTPOOL_BARE=0 off) ----------
// A pool the game made CPU_NO_ACCESS and COMPRESSIBLE (NVN flags 0x1 | 0x80, not VIRTUAL 0x200) holds render targets: the CPU never reads or writes it, and the
// native renderer draws every target into an image of its own (nr_tex.c: "their content is the GPU's", never uploaded from memory). Backing it with the driver's
// memory (nr_pool_fd.c) commits all of it for nothing: Scarlet's Switch 2 program makes one of 800 MB (flags 0xa1, its render-target heap; S25+ 12-11 pool log).
// Such a pool is kept in a list instead: no GPU memory, its images still freed with it (nr_pool_del), and a buffer read from it said once (nr_pool_buf)
#define NBARE 16
static struct { const void *base; uint64_t size; } g_bare[NBARE]; static int g_nbare;   // (under g_pmu)
static int bare_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_RTPOOL_BARE"); v = !(e && *e && !atoi(e)); } return v; }
    // (asked from nr_pool_add_ex only, which the renderer selector calls when the native renderer runs: the older engine (nvn_vk.c) backs every pool as before)
int nr_pool_bare(const void *mem, uint64_t size, int flags);
int nr_pool_bare(const void *mem, uint64_t size, int flags) {   // (MemoryPoolInitialize, in gr_nvn_pure.inc and hle_nvn.c, and nr_api.c nr_pool_add_ex: 1 = left bare, not added; a pool already left bare answers 1 again)
    extern int rsel_native(void) __attribute__((weak));
    if (!mem || !size || (flags & 0x281) != 0x81 || !bare_on()) return 0;
    if (rsel_native && !rsel_native()) return 0;   // (a build with both renderers and the older one drawing: it backs every pool)
    pthread_mutex_lock(&g_pmu); for (int i = 0; i < g_nbare; i++) if (g_bare[i].base == mem) { pthread_mutex_unlock(&g_pmu); return 1; }   // (asked by both callers)
    int ok = g_nbare < NBARE; if (ok) { g_bare[g_nbare].base = mem; g_bare[g_nbare].size = size; g_nbare++; } pthread_mutex_unlock(&g_pmu);
    if (ok) { pool_tally("render targets (CPU no access, compressible)", "nothing: their images are the renderer's own (DM_NR_RTPOOL_BARE)", size);
        NLOG("pools: %p, %.1f MB, flags %#x: a render-target pool, left without GPU memory", mem, size / 1048576.0, flags); }
    return ok;
}
static int bare_has(uint64_t addr) { for (int i = 0; i < g_nbare; i++) if (addr - (uint64_t)(uintptr_t)g_bare[i].base < g_bare[i].size) return 1; return 0; }   // (under g_pmu)

void nr_pool_flags(const void *mem, int flags) { uint64_t n = 0; pthread_mutex_lock(&g_pmu); for (int i = 0; i < g_npools; i++) if (g_pools[i].base == mem) { g_pools[i].flags = flags; n = g_pools[i].size; break; } pthread_mutex_unlock(&g_pmu);   // (after nr_pool_add)
    static _Atomic int said, big; if (!mem || flags < 0 || n < 4u << 20) return;   // (said: the first 24 of 4 MB and more, and those of 100 MB and more however many came before: whether such a one could be left bare shows in its flags)
    if (n >= 100u << 20 ? atomic_fetch_add(&big, 1) < 200 : atomic_fetch_add(&said, 1) < 24) NLOG("pools: %p, %.1f MB, flags %#x: with GPU memory", mem, n / 1048576.0, flags); }
void nr_pool_stats(nr_pool_stat *s) { memset(s, 0, sizeof *s); pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npools; i++) { const pool_ent *p = &g_pools[i]; s->live += p->size; s->n++; if (!p->read) { s->unread += p->size; s->nunread++; if (p->size > s->big) { s->big = p->size; s->big_flags = p->flags; } } }
    for (int i = 0; i < g_nbare; i++) { s->bare += g_bare[i].size; s->nbare++; }
    pthread_mutex_unlock(&g_pmu); }
int nr_pool_has(uint64_t addr, VkDeviceSize *left) { int ok = 0; pthread_mutex_lock(&g_pmu); int lo = 0, hi = g_npools - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)g_pools[m].base <= addr) { hit = m; lo = m + 1; } else hi = m - 1; }
    if (hit >= 0) { uint64_t o = addr - (uint64_t)(uintptr_t)g_pools[hit].base; if (o < g_pools[hit].size) { ok = 1; if (left) *left = g_pools[hit].size - o; } }
    pthread_mutex_unlock(&g_pmu); return ok; }
void nr_pool_add(const void *mem, uint64_t size) {
    nr_init();
    if (!N.dev || !mem || !size) return;
    if (g_nown) { VkBuffer b; VkDeviceMemory dm; VkDeviceSize sh; const char *kind; uint8_t *cpu;   // (storage we allocated: no import, no mapping over the pages)
        if (own_find(mem, size, &b, &dm, &sh, &kind, &cpu)) { pool_put(mem, size, b, dm, sh, PK_OWN); pool_tally(kind, "own memory", size);
            pool_gpu_check(b, sh, cpu, (size_t)size, kind); return; }
        pthread_mutex_lock(&g_omu); own_reap(); pthread_mutex_unlock(&g_omu); }
    pool_tally("other", pool_route_name(), size);
    if (!N.host_import) { VkBuffer b; VkDeviceMemory dm; VkDeviceSize sh;
        static _Atomic int fd_ok;   // (pools backed this run: a phone whose route works never falls back over one pool it could not back)
        if (nr_pool_fd_add(mem, size, &b, &dm, &sh)) { pool_put(mem, size, b, dm, sh, PK_FD); fd_ok++; }
        else { NLOG("[RED] pool %p (%llu bytes): not backed: the GPU cannot read it", mem, (unsigned long long)size);
            // (no route at all on this driver: the next start uses the older engine, android_main.c / nr_fallback.h; Galar #441, PowerVR BXM-8-256)
            static int told; if (!fd_ok && !told && size >= (1u << 20)) { told = 1; extern void dm_nr_nopool_note(void) __attribute__((weak)); if (dm_nr_nopool_note) dm_nr_nopool_note(); } }
        return; }
    uintptr_t a = (uintptr_t)mem, al = N.import_align ? N.import_align : 4096, lo = a & ~(al - 1), hi = (a + size + al - 1) & ~(al - 1);
    VkMemoryHostPointerPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
    if (nrv.vkGetMemoryHostPointerPropertiesEXT(N.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)lo, &hp)) { NLOG("[RED] pool %p (%llu bytes): host pointer not importable", mem, (unsigned long long)size); return; }
    VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = hi - lo, .usage = BUF_ALL };
    VkBuffer b; if (nrv.vkCreateBuffer(N.dev, &bi, NULL, &b)) { NLOG("[RED] pool %p: no buffer", mem); return; }
    VkMemoryRequirements rq; nrv.vkGetBufferMemoryRequirements(N.dev, b, &rq);
    VkImportMemoryHostPointerInfoEXT im = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = (void *)lo };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &im, .allocationSize = hi - lo,
                                .memoryTypeIndex = nr_mem_type(hp.memoryTypeBits & rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory dm; VkResult r = nrv.vkAllocateMemory(N.dev, &ai, NULL, &dm);
    if (r) { NLOG("[RED] pool %p (%llu bytes): import failed (%d)", mem, (unsigned long long)size, r); nrv.vkDestroyBuffer(N.dev, b, NULL); return; }
    nrv.vkBindBufferMemory(N.dev, b, dm, 0);
    pool_put(mem, size, b, dm, a - lo, PK_IMPORT);
}
void nr_pool_del(const void *mem) {
    const void *gone = NULL; uint64_t gsize = 0;
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npools; i++) if (g_pools[i].base == mem) { gone = g_pools[i].base; gsize = g_pools[i].size;
        __atomic_add_fetch(&g_pgen, 1, __ATOMIC_RELEASE);
        nr_finish();   // (the GPU may still read it)
        if (g_pools[i].fd == PK_FD) nr_pool_fd_del(g_pools[i].base, g_pools[i].size, g_pools[i].buf, g_pools[i].mem);   // (the game's pages back first)
        else if (g_pools[i].fd == PK_OWN) {}   // (the storage's own block keeps buffer and memory: nr_pool_own_free gives them back)
        else { nrv.vkDestroyBuffer(N.dev, g_pools[i].buf, NULL); nrv.vkFreeMemory(N.dev, g_pools[i].mem, NULL); }
        memmove(g_pools + i, g_pools + i + 1, (g_npools - i - 1) * sizeof *g_pools); g_npools--; break; }
    if (!gone) for (int i = 0; i < g_nbare; i++) if (g_bare[i].base == mem) { gone = mem; gsize = g_bare[i].size; g_bare[i] = g_bare[--g_nbare]; break; }   // (a bare render-target pool: its images go too)
    pthread_mutex_unlock(&g_pmu);
    if (gone) nr_tex_pool_gone(gone, gsize);   // (after g_pmu: image making takes g_tmu, then g_pmu)
}
// The same without waiting for the GPU (nr_pool_late.h has the story). Two steps, as the game's thread holds gr's submission lock over the first only: the pool leaves
//   the table, its images go; then, the lock given up, nr_pool_del_pages copies its pages and gives them back. 0: not this one, nr_pool_del as before: another route
//   than the mapped driver memory (imported pages are the game's own, the GPU would read what it writes next), a result of a submission still to be written into it by
//   the CPU at that submission's end (sub_done), or too much memory held back already
static pool_late g_late = POOL_LATE_INIT; static __thread pool_ent t_late;
static int pool_awaited(const uint8_t *base, uint64_t size);   // (below the submissions)
static void late_gone(uint64_t b, uint64_t m) { nrv.vkDestroyBuffer(N.dev, (VkBuffer)(uintptr_t)b, NULL); if (m) nrv.vkFreeMemory(N.dev, (VkDeviceMemory)(uintptr_t)m, NULL); }
int nr_pool_del_late(const void *mem) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_POOL_LATE"); on = !(e && !strcmp(e, "0")); NLOG("memory pools: %s", on ? "given back without waiting for the GPU (DM_NR_POOL_LATE=0: waits)" : "given back once the GPU is idle (DM_NR_POOL_LATE=0)"); }
    if (!on || !N.dev || t_late.base) return 0;
    int i = 0, ok = 0; pthread_mutex_lock(&g_pmu);
    while (i < g_npools && g_pools[i].base != mem) i++;
    if (i < g_npools && g_pools[i].fd == PK_FD && !pool_awaited(g_pools[i].base, g_pools[i].size) && pl_room(&g_late, g_pools[i].size)) {
        t_late = g_pools[i]; ok = 1; __atomic_add_fetch(&g_pgen, 1, __ATOMIC_RELEASE);
        memmove(g_pools + i, g_pools + i + 1, (g_npools - i - 1) * sizeof *g_pools); g_npools--; }
    pthread_mutex_unlock(&g_pmu);
    if (ok) nr_tex_pool_gone(t_late.base, t_late.size);
    return ok;
}
void nr_pool_del_pages(void) {
    pool_ent e = t_late; if (!e.base) return; t_late.base = NULL;
    uint64_t f = nr_next_fence(); int back = nr_pool_fd_back(e.base, e.size);
    if (!pl_add(&g_late, (uint64_t)(uintptr_t)e.buf, back ? (uint64_t)(uintptr_t)e.mem : 0, e.size, f)) NLOG("[RED] memory pool %p: no memory for the list of those given back: %.1f MB of the GPU's stay", (const void *)e.base, e.size / 1048576.0);   // (not nr_finish: this thread no longer has the lock the submissions are under)
}
// How often is the one pool a thread remembers the right one? A thread that needs another takes the lock and searches the whole list, 2,000 to 4,500 pools in Scarlet, for a buffer of a draw;
//   how often had never been counted, so whether remembering more of them is worth it was a guess (12-31). Only counted here: a hit is one addition in the thread's own memory, a search adds
//   both up under the lock it holds anyway. One line a minute; DM_NR_POOL_COUNT=0: none
static void pool_look_log(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_POOL_COUNT"); on = !(e && !strcmp(e, "0")); }
    if (!on) return;
    uint64_t now = own_now(); g_look.frames++; if (!g_look.at) g_look.at = now;
    if (now - g_look.at < 60000000000ull) return;
    pthread_mutex_lock(&g_pmu); uint64_t c[3] = { g_look.hit, g_look.other, g_look.list }; int n = g_npools; pthread_mutex_unlock(&g_pmu);
    double d[3], all = 0; for (int i = 0; i < 3; i++) { d[i] = (double)(c[i] - g_look.was[i]); all += d[i]; g_look.was[i] = c[i]; }
    if (all > 0) NLOG("memory pools: %.0f lookups in %.0f s, %.0f a frame: %.1f %% in the pool the thread had last; searched for among %d pools: %.1f %% as another one, %.1f %% as the list had changed (DM_NR_POOL_COUNT=0: not said)",
                      all, (double)(now - g_look.at) / 1e9, all / (double)g_look.frames, 100 * d[0] / all, n, 100 * d[1] / all, 100 * d[2] / all);
    g_look.at = now; g_look.frames = 0;
}
void nr_pool_late_frame(void) {   // (once a frame, nr_tex.c nr_res_frame)
    pool_look_log();
    pl_tick(&g_late, __atomic_load_n(&g_fence_done, __ATOMIC_ACQUIRE), late_gone);
    static uint64_t next = 1; pthread_mutex_lock(&g_late.mu); if (g_late.taken >= next) { NLOG("memory pools: %llu given back without waiting (%.1f MB, at most %.1f MB held back), %llu had no room", (unsigned long long)g_late.taken, g_late.bytes / 1048576.0, g_late.peak / 1048576.0, (unsigned long long)g_late.refused); next = g_late.taken < 512 ? 512 : g_late.taken * 2; }
    pthread_mutex_unlock(&g_late.mu);
}
int nr_pool_in(uint64_t addr) {   // (nr_tex.c, the upload-ahead worker)
    pthread_mutex_lock(&g_pmu); int lo = 0, hi = g_npools - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)g_pools[m].base <= addr) { hit = m; lo = m + 1; } else hi = m - 1; }
    int ok = hit >= 0 && addr - (uint64_t)(uintptr_t)g_pools[hit].base < g_pools[hit].size; pthread_mutex_unlock(&g_pmu); return ok;
}
int nr_pool_buf(uint64_t addr, VkBuffer *b, VkDeviceSize *off, VkDeviceSize *left) {
    uint64_t gen = __atomic_load_n(&g_pgen, __ATOMIC_ACQUIRE);
    if (t_plast.gen == gen && addr - t_plast.base < t_plast.size) { t_plast.hits++; uint64_t o = addr - t_plast.base; *b = t_plast.buf; *off = t_plast.shift + o; if (left) *left = t_plast.size - o; return 1; }
    pthread_mutex_lock(&g_pmu); gen = __atomic_load_n(&g_pgen, __ATOMIC_ACQUIRE);
    g_look.hit += t_plast.hits; t_plast.hits = 0; if (t_plast.gen == gen) g_look.other++; else g_look.list++;   // (pool_look_log)
    int lo = 0, hi = g_npools - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)g_pools[m].base <= addr) { hit = m; lo = m + 1; } else hi = m - 1; }
    int ok = hit >= 0 && addr < (uint64_t)(uintptr_t)g_pools[hit].base + g_pools[hit].size;
    if (ok) { g_pools[hit].read = 1; const pool_ent *p = &g_pools[hit]; uint64_t o = addr - (uint64_t)(uintptr_t)p->base; *b = p->buf; *off = p->shift + o; if (left) *left = p->size - o;
        t_plast.gen = gen; t_plast.base = (uint64_t)(uintptr_t)p->base; t_plast.size = p->size; t_plast.buf = p->buf; t_plast.shift = p->shift; }
    if (!ok && g_nbare && bare_has(addr)) NRED_ONCE(rtbare, "a buffer read from a render-target pool left without GPU memory (%#llx): DM_NR_RTPOOL_BARE=0 backs them again", (unsigned long long)addr);
    pthread_mutex_unlock(&g_pmu);
    return ok;
}

// ---------- Submissions ----------
// Scratch chunks of 8 MB (32 until 12-30: each of the four slots held one whole from its first use, 128 MB on every phone for the few MB a frame writes). A load's burst takes
//   more of them; one its slot has not touched for CHUNK_IDLE submissions goes back, at once when the phone is short of memory (nr_memory.c). The slot's fence has passed then, and
//   nothing keeps a scratch place beyond its submission. The last one stays
enum { NSUB = 4, CHUNK = 8u << 20, CHUNK_IDLE = 150 };
uint64_t g_nr_scratch, g_nr_scratch_most, g_nr_stage;
int nr_scratch_keep(void) {   // DM_NR_SCRATCH_KEEP=1: chunks of 32 MB, all kept, as is the upload worker's staging (nr_tex.c pre_main)
    static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_SCRATCH_KEEP"); v = e && *e && *e != '0'; NLOG("uploads' scratch: %s", v ? "pieces of 32 MB, all kept, and the worker's staging too (DM_NR_SCRATCH_KEEP=1)" : "pieces of 8 MB, those not used for a while given back, and the worker's staging too (DM_NR_SCRATCH_KEEP=1: 32 MB, all kept)"); }
    return v;
}
static nr_sub g_subs[NSUB]; static int g_subi;
// Grown without giving the old list back (a few KB in all, it doubles): pool_awaited reads it on a loading thread, which must never find it freed
static void cw_grow(nr_sub *s) { int c = s->capcw ? 2 * s->capcw : 64; nr_cpu_write *n = malloc((size_t)c * sizeof *n); if (!n) abort(); if (s->ncw) memcpy(n, s->cw, (size_t)s->ncw * sizeof *n); __atomic_store_n(&s->cw, n, __ATOMIC_RELEASE); s->capcw = c; }
static int pool_awaited(const uint8_t *base, uint64_t size) {   // a submission not finished yet will write into it (nr_cpu_write_at_end)
    for (int i = 0; i < NSUB; i++) { const nr_sub *s = &g_subs[i]; int n = __atomic_load_n(&s->ncw, __ATOMIC_ACQUIRE); const nr_cpu_write *w = __atomic_load_n(&s->cw, __ATOMIC_ACQUIRE);   // (the count first: a list is at least as long as any count read before it)
        for (int k = 0; k < n; k++) if ((uint64_t)((const uint8_t *)w[k].ptr - base) < size) return 1; }
    return 0;
}
static uint64_t g_pre_up;   // (texture bytes in the current set-up command buffer: nr_pre_uploaded)
static pthread_mutex_t g_smu = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t g_nr_qmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_nr_pqmu = PTHREAD_MUTEX_INITIALIZER;   // N.qpres when it is a queue of its own
// A present on the second queue that fails as no present should (not out of date, not the surface lost: Arm's driver gives VK_TIMEOUT, #439) moves every later
//   present to the submit queue: Android drops a swapchain whose present failed, so without this it was made again every few frames. The second queue stays for
//   nr_queue_idle_all. Logged, with the first few failed presents of any kind (a debug report then shows why a swapchain was made again)
static _Atomic int g_pq_off;
VkResult nr_queue_present(const VkPresentInfoKHR *pi) {
    int two = N.qpres != N.q && !atomic_load(&g_pq_off);
    pthread_mutex_t *m = two ? &g_nr_pqmu : &g_nr_qmu;
    pthread_mutex_lock(m); VkResult r = nrv.vkQueuePresentKHR(two ? N.qpres : N.q, pi); pthread_mutex_unlock(m);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        static _Atomic int said; if (atomic_fetch_add(&said, 1) < 8) NLOG("present failed (%d)%s", r, r == VK_ERROR_OUT_OF_DATE_KHR ? ": the swapchain is out of date" : "");
        if (two && r != VK_ERROR_OUT_OF_DATE_KHR && r != VK_ERROR_SURFACE_LOST_KHR && !atomic_exchange(&g_pq_off, 1))
            NLOG("[RED] the present on its own queue failed (%d): presents on the submit queue from now on (#439)", r); }
    return r;
}
void nr_queue_idle_all(void) {
    pthread_mutex_lock(&g_nr_qmu); nrv.vkQueueWaitIdle(N.q); pthread_mutex_unlock(&g_nr_qmu);
    if (N.qpres && N.qpres != N.q) { pthread_mutex_lock(&g_nr_pqmu); nrv.vkQueueWaitIdle(N.qpres); pthread_mutex_unlock(&g_nr_pqmu); }
}
static int ft_parts_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_GPUTIME_PARTS"); v = !(e && !strcmp(e, "0")); } return v; }   // (GPU time from fences: 0 = of a submission sent in parts the last one alone, as until 12-31)
// The GPU's time per submission: timestamps around it (1), on by default, as auto resolution (nr_res_frame) and the game layer's pacing (mtl_gpu_ms) steer by it;
//   on Mali and PowerVR the older engine took no timestamps (vk_quirks.h Q_GPU_TIME_OFF: least trustworthy around a tiler's work; DM_VK_GPU_TIME=0 / 1 decides, as
//   there): those measure it from fences instead (2: fence_time below). DM_NR_GPUTIME=0: neither (0)
static int ft_mark_on(void);
static int gputime_mode(void) {
    static int m = -1; if (m >= 0) return m;
    const char *e = getenv("DM_NR_GPUTIME"), *gt = getenv("DM_VK_GPU_TIME");
    if (e && !strcmp(e, "0")) return m = 0;
    int off = nr_qnote(Q_GPU_TIME_OFF, gt && *gt ? atoi(gt) == 0 : nr_q(Q_GPU_TIME_OFF), gt && *gt ? nr_q_envsrc("DM_VK_GPU_TIME") : 0);
    m = !off && N.props.limits.timestampPeriod > 0 ? 1 : 2;
    if (m == 2) NLOG("gpu time from fences, not timestamps (%s): each submission's end seen by a thread of its own, %s", off ? (gt && *gt ? "DM_VK_GPU_TIME=0" : "Q_GPU_TIME_OFF: this driver's timestamps are not trusted") : "no timestamps on this device",
        ft_parts_on() ? "one sent in parts part by part" : "of one sent in parts the last alone (DM_NR_GPUTIME_PARTS=0)"); if (m == 2) NLOG("gpu time from fences: the wait for the screen's image %s", ft_mark_on() ? "left out" : "counted in (DM_NR_GPUTIME_MARK=0)");
    return m;
}
static void fence_time_push(uint64_t frame);
static void sub_make(nr_sub *s) {
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = N.qf };
    nrv.vkCreateCommandPool(N.dev, &pi, NULL, &s->pool);
    VkCommandBuffer cbs[2]; VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2 };
    nrv.vkAllocateCommandBuffers(N.dev, &ai, cbs); s->cb = s->cb0 = cbs[0]; s->pre = s->pre0 = cbs[1];
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; nrv.vkCreateFence(N.dev, &fi, NULL, &s->fence);
    if (rts_on()) { VkQueryPoolCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = RQ_PER }; if (nrv.vkCreateQueryPool(N.dev, &ri, NULL, &s->rq)) s->rq = VK_NULL_HANDLE; }
    { if (gputime_mode() == 1) {
        VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 128 }; nrv.vkCreateQueryPool(N.dev, &qi, NULL, &s->qp); } }
}
static float g_gpu_ms[300]; static int g_gpu_n; static double g_gpu_last = -1;
static int fcmp(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
static void pass_time(nr_sub *s);
// ---------- The GPU time of each game frame (mtl_gpu_ms: the game layer's frame pacing and render scale read it) ----------
enum { GRING = 64 };
static struct { _Atomic uint64_t frame; _Atomic int pending; _Atomic uint64_t ns; } g_fr[GRING];
static _Atomic uint64_t g_cur_frame;
void nr_set_frame(uint64_t f) { atomic_store(&g_cur_frame, f); }
uint64_t nr_cur_frame(void) { return atomic_load(&g_cur_frame); }
void nr_frame_gpu_pending(uint64_t f, int d) {
    unsigned k = f % GRING;
    if (d > 0 && atomic_load(&g_fr[k].frame) != f) { atomic_store(&g_fr[k].frame, f); atomic_store(&g_fr[k].ns, 0); atomic_store(&g_fr[k].pending, 0); }
    if (atomic_load(&g_fr[k].frame) == f) atomic_fetch_add(&g_fr[k].pending, d);
}
static void nr_frame_gpu_add(uint64_t f, double ms) { unsigned k = f % GRING; if (atomic_load(&g_fr[k].frame) == f) atomic_fetch_add(&g_fr[k].ns, (uint64_t)(ms * 1e6)); }
double nr_gpu_ms(uint64_t f) {   // -1 while the frame is unknown or not finished, as the older engine answers
    unsigned k = f % GRING; if (atomic_load(&g_fr[k].frame) != f || atomic_load(&g_fr[k].pending) > 0 || !atomic_load(&g_fr[k].ns)) return -1;
    return atomic_load(&g_fr[k].ns) / 1e6;
}
static void gpu_time(nr_sub *s) {   // the submission's GPU time, every 300 a line with its spread
    pass_time(s);
    if (!s->qp || !s->qon) return; s->qon = 0;
    uint64_t t[128]; int n = s->nq; if (n < 1 || n > 64) return;
    if (nrv.vkGetQueryPoolResults(N.dev, s->qp, 0, (uint32_t)n * 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT)) return;
    double ms = 0; for (int i = 0; i < n; i++) ms += (double)(t[2 * i + 1] - t[2 * i]) * N.props.limits.timestampPeriod / 1e6;   // (the parts' own times: not the gaps where the GPU waited for the next part)
    if (ms < 0 || ms > 10000) return;
    nr_frame_gpu_add(s->frame, ms);
    g_gpu_last = ms; g_gpu_ms[g_gpu_n++] = (float)ms;
    if (g_gpu_n == 300) { float c[300]; memcpy(c, g_gpu_ms, sizeof c); qsort(c, 300, sizeof *c, fcmp); NLOG("gpu time per submission: p50 %.2f / p95 %.2f / max %.2f ms (300)", c[150], c[285], c[299]); g_gpu_n = 0; nr_mt_stats(); }
}
double nr_gpu_last_ms(void) { return g_gpu_last; }
// ---------- GPU time from fences (gputime_mode 2: Q_GPU_TIME_OFF, Mali / PowerVR): after each submission an empty one with a fence of its own, which a thread waits for;
//   the time from the later of its submission and the previous one's end to its end is the GPU's time for it (the GPU busy throughout when work is queued; a little
//   more than the work itself when the queue ran dry, as the submission's own wait is counted). The same nr_frame_gpu_add / g_gpu_last the timestamps feed.
//   12-31: a part sent ahead of its submission's last (nr_sub_split, nr_pre_uploaded) goes out with such a fence too, and the parts are added up (nr_fence_time.h) ----------
enum { FT_N = 64 };
static struct { pthread_mutex_t mu; pthread_cond_t cv; VkFence f[FT_N]; ft_part p[FT_N]; int head, tail, n, on; ft_open open; pthread_mutex_t one; } FT = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .one = PTHREAD_MUTEX_INITIALIZER };
//   (one: one hand-over at a time, so the fences stand in the queue's own order. The submissions come under g_smu, the mark behind the window's copy does not)
static uint64_t ft_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void *ft_main(void *arg) {
    (void)arg; ft_sum sum = { 0 };
    for (;;) {
        pthread_mutex_lock(&FT.mu); while (!FT.n) pthread_cond_wait(&FT.cv, &FT.mu);
        int k = FT.tail; VkFence f = FT.f[k]; ft_part p = FT.p[k]; pthread_mutex_unlock(&FT.mu);
        VkResult r; int late = 0; while ((r = nrv.vkWaitForFences(N.dev, 1, &f, VK_TRUE, 5000000000ull)) == VK_TIMEOUT) late = 1;   // (waited for to its end: the GPU is still to signal it, and the ring hands it out again)
        uint64_t done = ft_now();
        if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("timing a submission", r);
        double whole, ms = ft_end(&sum, &p, done, r == VK_SUCCESS && !late, &whole); if (ms > 0) nr_frame_gpu_add(p.frame, ms); if (whole > 0) g_gpu_last = whole;
        if (!p.mark) nr_frame_gpu_pending(p.frame, -1);
        pthread_mutex_lock(&FT.mu); FT.tail = (FT.tail + 1) % FT_N; FT.n--; pthread_cond_broadcast(&FT.cv); pthread_mutex_unlock(&FT.mu); }
    return NULL;
}
// What is handed over now, with the next free fence: a part (si; its hand-over counts from before the call), or the empty submission behind the last one
static VkResult ft_hand(const VkSubmitInfo *si, uint64_t frame, int mark) {
    pthread_mutex_lock(&FT.mu);
    if (!FT.on) { FT.on = -1; VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; int ok = 1;
        for (int i = 0; i < FT_N && ok; i++) ok = !nrv.vkCreateFence(N.dev, &fi, NULL, &FT.f[i]);
        pthread_t t; if (ok && !pthread_create(&t, NULL, ft_main, NULL)) { pthread_detach(t); FT.on = 1; } else NLOG("[RED] gpu time from fences: not started"); }
    int k = FT.on < 0 || FT.n == FT_N ? -1 : FT.head; pthread_mutex_unlock(&FT.mu);   // (-1: the thread behind. A last part is not measured then, another is with the part after it. The head moves here alone: FT.one)
    if (k < 0 && !si) return VK_SUCCESS;
    VkFence f = k < 0 ? VK_NULL_HANDLE : FT.f[k];
    if (f) { nrv.vkResetFences(N.dev, 1, &f); if (!mark) nr_frame_gpu_pending(frame, 1); }
    uint64_t t = ft_now();
    pthread_mutex_lock(&g_nr_qmu); VkResult r = nrv.vkQueueSubmit(N.q, si ? 1 : 0, si, f); pthread_mutex_unlock(&g_nr_qmu);
    if (!f) { ft_unseen(&FT.open, g_nr_subgen, t); return r; }
    if (r) { if (!mark) nr_frame_gpu_pending(frame, -1); return r; }
    pthread_mutex_lock(&FT.mu); FT.p[k] = mark ? (ft_part){ .handed = t, .mark = 1 } : ft_handed(&FT.open, g_nr_subgen, frame, t, !si); FT.head = (k + 1) % FT_N; FT.n++; pthread_cond_signal(&FT.cv); pthread_mutex_unlock(&FT.mu);
    return r;
}
static VkResult ft_submit(const VkSubmitInfo *si, uint64_t frame) { pthread_mutex_lock(&FT.one); VkResult r = ft_hand(si, frame, 0); pthread_mutex_unlock(&FT.one); return r; }
static void fence_time_push(uint64_t frame) { ft_submit(NULL, frame); }
// nr_api.c present_body, right behind the window's copy: that one waits on the GPU until the screen gives an image back, and the next submission's time starts when it is through
//   (nr_fence_time.h). Before 12-31 the rule for slow screens (slow_screen.h: the GPU idle for a third of the frame) never started on Mali and PowerVR, and the automatic resolution
//   went down for a GPU that only waited. Timestamps do not have the fault. DM_NR_GPUTIME_MARK=0: as before
static int ft_mark_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_GPUTIME_MARK"); v = !(e && !strcmp(e, "0")); } return v; }
void nr_gpu_time_mark(void) {
    if (gputime_mode() != 2 || !ft_mark_on()) return;
    pthread_mutex_lock(&FT.one); pthread_mutex_lock(&FT.mu); int on = FT.on == 1; pthread_mutex_unlock(&FT.mu); if (on) ft_hand(NULL, 0, 1); pthread_mutex_unlock(&FT.one);   // (not started: nothing was timed yet)
}
static VkResult part_submit(const VkSubmitInfo *si, uint64_t frame) {   // a part of a submission: with a fence only where the GPU's time comes from fences
    if (gputime_mode() == 2 && ft_parts_on()) return ft_submit(si, frame);
    pthread_mutex_lock(&g_nr_qmu); VkResult r = nrv.vkQueueSubmit(N.q, 1, si, VK_NULL_HANDLE); pthread_mutex_unlock(&g_nr_qmu); return r;
}
// ---------- DM_NR_PASSGPU=1: the GPU time of each pass and each compute dispatch of the game, a frame; every 300 frames the costliest. A pass is known by what it is
//   (size, formats, and which of that kind in the frame: "#2"), not by its place in a submission: a frame goes out in several (DM_NR_SPLIT) ----------
static int passgpu_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_PASSGPU"); v = e && strcmp(e, "0") && N.props.limits.timestampPeriod > 0; } return v; }
static struct { double sum; uint32_t n, w, h, cf, df, draws, comp, nth; } g_pt[256]; static int g_pt_n, g_pt_frames, g_pt_left; static uint64_t g_pt_frame = UINT64_MAX; static uint32_t g_pt_seen[256];
// ---------- A lost device (VK_ERROR_DEVICE_LOST, the GPU hung or faulted): the run ends here, as the older engine's does (nvn_vk.c VDIE), with the last passes
//   recorded in the log and "crashed" for the next start (android_main.c boot_state: the safe-start offers, the crash report). Carrying on with a lost device left
//   a frozen or black game and nothing in the report (26 open reports, 11-24 .. 12-09). The last 32 passes begun are kept (a few stores each pass) ----------
static struct { uint64_t frame; uint32_t w, h, cf, df; } g_crumb[32]; static _Atomic uint32_t g_crumb_n;
__attribute__((weak)) void dm_crash_note(int in_game);
__attribute__((weak)) void dm_nr_lost_note(void);   // (android_main.c: counted for the older-engine fallback, nr_fallback.h)
uint64_t nr_sub_splits(void); uint64_t nr_upload_bytes(void); uint64_t nr_last_fence(void);
static uint64_t nr_done_fence(void) { return g_fence_done; }
__attribute__((noreturn)) void nr_device_lost(const char *where, int r) {
    static _Atomic int once; if (atomic_exchange(&once, 1)) { for (;;) pause(); }   // (one thread reports; the others stop here)
    NLOG("[RED] FATAL %s (%s, %d): the run ends here. The last passes recorded, oldest first:", r == VK_TIMEOUT ? "the GPU stopped answering" : "the GPU device is lost", where, r);
    NLOG("[RED]    GPU %s, driver %#x, frame %llu, submission %llu (%llu done), %llu parts sent early, %.1f MB of textures uploaded so far", N.props.deviceName, N.props.driverVersion,
         (unsigned long long)nr_cur_frame(), (unsigned long long)nr_last_fence(), (unsigned long long)nr_done_fence(), (unsigned long long)nr_sub_splits(), nr_upload_bytes() / 1048576.0);
    uint32_t n = atomic_load(&g_crumb_n);
    for (uint32_t i = n > 32 ? n - 32 : 0; i < n; i++) { int k = (int)(i % 32);
        NLOG("[RED]    frame %llu pass %ux%u colour %u depth %u", (unsigned long long)g_crumb[k].frame, g_crumb[k].w, g_crumb[k].h, g_crumb[k].cf, g_crumb[k].df); }
    if (dm_nr_lost_note) dm_nr_lost_note();
    fflush(stderr); if (dm_crash_note) dm_crash_note(0); abort();
}
// ---------- Indirect and index reads kept inside the pool (DM_NR_IND_BOUND=0: unchecked, as before). An indirect draw's records, a multi-draw's count and an indexed
//   draw's indices are read by the GPU from the game's pool at the address the game gave; nothing held the read inside the pool's buffer. A record or an index
//   past its end (a multi-draw's maximum of 65535 records near a pool's end, a count left from a freed pool) is a read outside the buffer: undefined, and on Adreno
//   and Mali a GPU page fault = a lost device. Vulkan caps a multi-draw's count at the maximum given, so bounding the maximum bounds the GPU's reads ----------
static int ind_bound_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_IND_BOUND"); v = !(e && !strcmp(e, "0")); } return v; }
static _Atomic uint64_t g_ind_cut;
uint32_t nr_ind_fit(VkDeviceSize left, uint32_t max, uint32_t stride, uint32_t rec) {
    if (!ind_bound_on()) return max;
    uint64_t n = left < rec ? 0 : stride ? 1 + (left - rec) / stride : 1;
    if (n >= max) return max;
    uint64_t k = atomic_fetch_add(&g_ind_cut, 1) + 1; if (!(k & (k - 1))) NLOG("[RED] an indirect draw's records run past their pool's end (%u of %u bytes, %llu bytes left): %llu of %u kept (%llu such so far)", rec, stride, (unsigned long long)left, (unsigned long long)n, max, (unsigned long long)k);
    return (uint32_t)n;
}
uint32_t nr_idx_fit(VkDeviceSize left, uint32_t count, uint32_t bpi) {
    if ((uint64_t)count * bpi <= left || !ind_bound_on()) return count;
    uint64_t k = atomic_fetch_add(&g_ind_cut, 1) + 1; if (!(k & (k - 1))) NLOG("[RED] a draw's %u indices of %u bytes run past their pool's end (%llu bytes left): cut short (%llu such so far)", count, bpi, (unsigned long long)left, (unsigned long long)k);
    return (uint32_t)(left / bpi);
}
// ---------- The guard (DM_NR_GUARD=0: off, the driver's own calls as before). Every call that can report a lost device or wait on the GPU goes through here, whoever
//   makes it (nr, gr, the upload-ahead worker, the present thread, the Mali check, DM_NR_MT's and DM_NR_MM's own wrappers, which are installed after it):
//   - VK_ERROR_DEVICE_LOST from any of them ends the run with the report above. Before, only the frame's own submissions and two waits did; a lost device seen first by
//     the upload-ahead worker, a present, an acquire or a fence poll was logged at most and the game carried on frozen or black.
//   - vkWaitForFences waits a second at a time. A wait that the caller made endless (the next use of a submission's slot, a one-off's end, the worker's batch, the
//     present's frame) is logged at 3 s and, after DM_NR_HANG_S seconds (20; 0: endless as before), taken as a hung GPU: the run ends with the report. Stock Adreno and
//     Mali drivers report a hang as a lost device themselves after 2-10 s; Turnip, PanVK and Xclipse can leave the wait pending for good (a frozen picture, then
//     Android's "not responding", and nothing in the report).
//   - vkQueueSubmit, vkQueueWaitIdle and vkDeviceWaitIdle are watched by a thread (a tick a second): one that has not returned after DM_NR_HANG_S of its ticks is a
//     hung driver, reported the same way. Ticks, not clock time: a process Android froze in the background and thawed an hour later has not hung.
//   Presents and acquires are not timed (a present can wait in the window system for as long as the screen is off).
//   DM_NR_TEST_LOST=<n>: the n-th submission answers "device lost" (a test of the exit and of the report offer at the next start) ----------
static struct { PFN_vkQueueSubmit submit; PFN_vkWaitForFences wait; PFN_vkGetFenceStatus status; PFN_vkQueueWaitIdle qidle; PFN_vkDeviceWaitIdle didle;
                PFN_vkQueuePresentKHR present; PFN_vkAcquireNextImageKHR acquire; } GD;
enum { GW_N = 16 };
static struct { _Atomic uint64_t seq; const char *_Atomic what; } g_gw[GW_N]; static _Atomic uint64_t g_gw_seq;   // the watched calls in progress
static int g_hang_s = 20; static long g_test_lost; static _Atomic long g_nsubmit;
static int gw_enter(const char *what) {
    uint64_t q = atomic_fetch_add(&g_gw_seq, 1) + 1;
    for (int i = 0; i < GW_N; i++) { uint64_t z = 0; if (atomic_compare_exchange_strong(&g_gw[i].seq, &z, q)) { atomic_store(&g_gw[i].what, what); return i; } }
    return -1;   // (more calls at once than places: this one not watched)
}
static void gw_leave(int i) { if (i >= 0) atomic_store(&g_gw[i].seq, 0); }
static void *gw_main(void *a) {
    (void)a; uint64_t last[GW_N] = { 0 }; int ticks[GW_N] = { 0 }; uint64_t sv[NSUB] = { 0 }; int st[NSUB] = { 0 };
    for (;;) {
        struct timespec ts = { 1, 0 }; nanosleep(&ts, NULL);
        // the frames' submissions themselves: one the GPU has not finished DM_NR_HANG_S ticks on is a hang even when nothing waits for it without end (the game's
        //   own waits are short and repeated: with the GPU hung and the game waiting that way, no endless wait is ever reached). Under the submissions' lock, so
        //   no fence is reset under the query; a tick where the drawing thread holds it (a frame being translated) is skipped, and counts for nothing
        if (!pthread_mutex_trylock(&g_smu)) {
            for (int i = 0; i < NSUB; i++) { nr_sub *b = &g_subs[i];
                if (b->busy != 1 || !b->fence || b->value != sv[i]) { sv[i] = b->busy == 1 ? b->value : 0; st[i] = 0; continue; }
                VkResult r = GD.status(N.dev, b->fence);
                if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkGetFenceStatus (the watching thread)", r);
                if (r != VK_NOT_READY) { st[i] = 0; continue; }
                if (++st[i] == 3) NLOG("[RED] submission %llu (frame %llu) is not finished after 3 s: the GPU may hang", (unsigned long long)b->value, (unsigned long long)b->frame);
                if (st[i] >= g_hang_s) nr_device_lost("a submission the GPU never finished (found by the watching thread)", VK_TIMEOUT); }
            pthread_mutex_unlock(&g_smu); }
        for (int i = 0; i < GW_N; i++) { uint64_t q = atomic_load(&g_gw[i].seq);
            if (!q || q != last[i]) { last[i] = q; ticks[i] = 0; continue; }
            const char *w = atomic_load(&g_gw[i].what); ticks[i]++;
            if (ticks[i] == 3) NLOG("[RED] %s has not returned for 3 s: the GPU or its driver may hang", w ? w : "a driver call");
            if (ticks[i] >= g_hang_s) nr_device_lost(w ? w : "a driver call that did not return", VK_TIMEOUT); }
    }
    return NULL;
}
static VKAPI_ATTR VkResult VKAPI_CALL gd_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    if (g_test_lost > 0 && atomic_fetch_add(&g_nsubmit, 1) + 1 == g_test_lost) nr_device_lost("DM_NR_TEST_LOST: a test, no real loss", VK_ERROR_DEVICE_LOST);
    int w = gw_enter("vkQueueSubmit"); VkResult r = GD.submit(q, n, si, f); gw_leave(w);
    if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkQueueSubmit", r);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL gd_wait(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    const uint64_t step = 1000000000ull; uint64_t left = timeout; int s = 0;
    for (;;) {
        uint64_t t = left < step ? left : step;
        VkResult r = GD.wait(d, n, f, all, t);
        if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkWaitForFences", r);
        if (r != VK_TIMEOUT) return r;
        if (left != UINT64_MAX) { left -= t; if (!left) return VK_TIMEOUT; }
        if (++s == 3) NLOG("[RED] the GPU has not finished a submission for 3 s (frame %llu, submission %llu, %llu done): it may hang", (unsigned long long)nr_cur_frame(),
                           (unsigned long long)nr_last_fence(), (unsigned long long)nr_done_fence());
        if (g_hang_s > 0 && s >= g_hang_s && timeout == UINT64_MAX) nr_device_lost("a submission the GPU never finished", VK_TIMEOUT);
    }
}
static VKAPI_ATTR VkResult VKAPI_CALL gd_status(VkDevice d, VkFence f) { VkResult r = GD.status(d, f); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkGetFenceStatus", r); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL gd_qidle(VkQueue q) { int w = gw_enter("vkQueueWaitIdle"); VkResult r = GD.qidle(q); gw_leave(w); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkQueueWaitIdle", r); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL gd_didle(VkDevice d) { int w = gw_enter("vkDeviceWaitIdle"); VkResult r = GD.didle(d); gw_leave(w); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkDeviceWaitIdle", r); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL gd_present(VkQueue q, const VkPresentInfoKHR *pi) { VkResult r = GD.present(q, pi); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkQueuePresentKHR", r); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL gd_acquire(VkDevice d, VkSwapchainKHR sc, uint64_t t, VkSemaphore s, VkFence f, uint32_t *i) {
    VkResult r = GD.acquire(d, sc, t, s, f, i); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("vkAcquireNextImageKHR", r); return r; }
static void guard_install(void) {
    const char *e = getenv("DM_NR_GUARD"); if (e && !strcmp(e, "0")) { NLOG("guard: off (DM_NR_GUARD=0): lost devices and hung waits as the driver leaves them"); return; }
    if ((e = getenv("DM_NR_HANG_S"))) g_hang_s = atoi(e); if (g_hang_s < 0) g_hang_s = 0; if (g_hang_s > 0 && g_hang_s < 4) g_hang_s = 4;
    if ((e = getenv("DM_NR_TEST_LOST"))) g_test_lost = atol(e);
    GD.submit = nrv.vkQueueSubmit; GD.wait = nrv.vkWaitForFences; GD.status = nrv.vkGetFenceStatus; GD.qidle = nrv.vkQueueWaitIdle; GD.didle = nrv.vkDeviceWaitIdle;
    GD.present = nrv.vkQueuePresentKHR; GD.acquire = nrv.vkAcquireNextImageKHR;
    if (GD.submit) nrv.vkQueueSubmit = gd_submit; if (GD.wait) nrv.vkWaitForFences = gd_wait; if (GD.status) nrv.vkGetFenceStatus = gd_status;
    if (GD.qidle) nrv.vkQueueWaitIdle = gd_qidle; if (GD.didle) nrv.vkDeviceWaitIdle = gd_didle;
    if (GD.present) nrv.vkQueuePresentKHR = gd_present; if (GD.acquire) nrv.vkAcquireNextImageKHR = gd_acquire;
    int th = 0; if (g_hang_s > 0) { pthread_t t; th = !pthread_create(&t, NULL, gw_main, NULL); if (th) pthread_detach(t); }
    NLOG("guard: a lost device ends the run with a report from every call; %s", g_hang_s > 0 ? th ? "a GPU wait or a submit that hangs does too (DM_NR_HANG_S, 20 s)" : "[RED] the watching thread did not start" : "hangs are waited out (DM_NR_HANG_S=0)");
}
void nr_pass_ts_begin(VkCommandBuffer cb, uint32_t w, uint32_t h, uint32_t cf, uint32_t df) {
    { uint32_t i = atomic_fetch_add(&g_crumb_n, 1) % 32; g_crumb[i].frame = g_nr_sub ? g_nr_sub->frame : 0; g_crumb[i].w = w; g_crumb[i].h = h; g_crumb[i].cf = cf; g_crumb[i].df = df; }
    nr_sub *s = g_nr_sub; if (!s || !passgpu_on()) return;
    if (!s->pq) { VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 512 }; if (nrv.vkCreateQueryPool(N.dev, &qi, NULL, &s->pq)) return; }
    if (s->npq == 0) nrv.vkCmdResetQueryPool(cb, s->pq, 0, 512);
    if (s->npq >= 256) return;
    s->pl[s->npq].w = w; s->pl[s->npq].h = h; s->pl[s->npq].cf = cf; s->pl[s->npq].df = df; s->pl[s->npq].comp = 0;
    nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s->pq, (uint32_t)s->npq * 2); s->pq_open = 1;
}
void nr_pass_ts_end(VkCommandBuffer cb, uint32_t draws) {
    nr_sub *s = g_nr_sub; if (!s || !s->pq || !s->pq_open || s->npq >= 256) return;
    nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->pq, (uint32_t)s->npq * 2 + 1); s->pl[s->npq].draws = draws; s->npq++; s->pq_open = 0;
}
// A compute dispatch between full barriers (gr_vk_dispatch): from the end of all work before it to its own end. One recorded while a pass is held open
// (DM_GR_HOIST) runs before that pass and is inside its time already: 0, no end to write
int nr_comp_ts_begin(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z, uint32_t prog) {
    nr_sub *s = g_nr_sub; if (!s || !passgpu_on() || s->pq_open) return 0;
    if (!s->pq) { VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 512 }; if (nrv.vkCreateQueryPool(N.dev, &qi, NULL, &s->pq)) return 0; }
    if (s->npq == 0) nrv.vkCmdResetQueryPool(cb, s->pq, 0, 512);
    if (s->npq >= 256) return 0;
    s->pl[s->npq].w = x; s->pl[s->npq].h = y; s->pl[s->npq].cf = prog; s->pl[s->npq].df = z; s->pl[s->npq].comp = 1;
    nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->pq, (uint32_t)s->npq * 2); s->pq_open = 1; return 1;
}
static int ptcmp(const void *a, const void *b) { double x = g_pt[*(const int *)a].sum, y = g_pt[*(const int *)b].sum; return x < y ? 1 : x > y ? -1 : 0; }
static void pass_report(void) {
    int idx[256], m = g_pt_n; double all = 0, comp = 0; for (int i = 0; i < m; i++) { idx[i] = i; all += g_pt[i].sum; if (g_pt[i].comp) comp += g_pt[i].sum; }
    double fr = g_pt_frames; qsort(idx, (size_t)m, sizeof *idx, ptcmp);
    NLOG("pass GPU times over %d frames: %d kinds, %.2f ms a frame (%.2f of it compute)%s; the costliest:", g_pt_frames, m, all / fr, comp / fr, g_pt_left ? ", some left out" : "");
    for (int k = 0; k < m && k < 24; k++) { int i = idx[k]; double ms = g_pt[i].sum / fr, per = g_pt[i].n / fr;
        if (g_pt[i].comp) NLOG("   %.2f ms: compute %08x #%u (%ux%ux%u groups, in %.2f of the frames)", ms, g_pt[i].cf, g_pt[i].nth + 1, g_pt[i].w, g_pt[i].h, g_pt[i].df, per);
        else NLOG("   %.2f ms: pass %ux%u colour %u depth %u #%u (%.0f draws, in %.2f of the frames)", ms, g_pt[i].w, g_pt[i].h, g_pt[i].cf, g_pt[i].df, g_pt[i].nth + 1, (double)g_pt[i].draws / g_pt[i].n, per); }
    memset(g_pt, 0, sizeof g_pt); g_pt_n = g_pt_frames = g_pt_left = 0;
}
static void pass_time(nr_sub *s) {
    if (!s->pq || !s->npq) return;
    uint64_t t[512]; int n = s->npq; s->npq = 0; s->pq_open = 0;
    if (nrv.vkGetQueryPoolResults(N.dev, s->pq, 0, (uint32_t)n * 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT)) return;
    if (s->frame != g_pt_frame) { if (g_pt_frames >= 300) pass_report(); g_pt_frame = s->frame; g_pt_frames++; memset(g_pt_seen, 0, sizeof g_pt_seen); }
    for (int i = 0; i < n; i++) { double ms = (double)(t[2 * i + 1] - t[2 * i]) * N.props.limits.timestampPeriod / 1e6;
        #define PT_IS(e) (g_pt[e].comp == s->pl[i].comp && g_pt[e].w == s->pl[i].w && g_pt[e].h == s->pl[i].h && g_pt[e].cf == s->pl[i].cf && g_pt[e].df == s->pl[i].df)
        // (the first entry of a kind counts how many of it this frame has had; the nth has its own entry)
        int first = -1, e = -1; uint32_t nth = 0;
        for (int k = 0; k < g_pt_n; k++) if (PT_IS(k)) { if (first < 0) { first = k; nth = g_pt_seen[k]++; } if (g_pt[k].nth == nth) { e = k; break; } }
        if (e < 0) { if (g_pt_n >= 256) { g_pt_left = 1; continue; } e = g_pt_n++; g_pt[e].w = s->pl[i].w; g_pt[e].h = s->pl[i].h; g_pt[e].cf = s->pl[i].cf; g_pt[e].df = s->pl[i].df; g_pt[e].comp = s->pl[i].comp; g_pt[e].nth = nth; g_pt_seen[e] = first < 0; }
        #undef PT_IS
        if (ms < 0 || ms > 1000) continue;
        g_pt[e].sum += ms; g_pt[e].n++; g_pt[e].draws += s->pl[i].comp ? 0 : s->pl[i].draws; }
}
// ---------- Counter reports with the GPU's own time, as the older engine writes them (nvn_vk.c report_ts_*): Game Freak's engines time their GPU work by the reports
// around it and lower their own 3D render scale when it runs long (Legends: Arceus up to 0.8 x 0.7, Sword / Shield 0.8). A report's time is the submission's completion
// less the GPU time from the report to the submission's end, on the guest's 19.2 MHz clock (614.4 MHz with DM_GPU_TS=614). DM_NR_REPORT_TS=0: the CPU's time at completion

uint64_t guest_ns(void) __attribute__((weak)); int dm_gpu_ts614(void) __attribute__((weak));
static uint64_t g_rt_last;
static int rts_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_REPORT_TS"); v = !(e && !strcmp(e, "0")) && N.props.limits.timestampPeriod > 0; } return v; }
static uint64_t guest_ticks(void) {
    uint64_t g = guest_ns ? guest_ns() : 0; if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
    return dm_gpu_ts614 && dm_gpu_ts614() ? g * 384 / 625 : g * 12 / 625;
}
void nr_report_counter(void *addr, uint32_t type, int in_pass) {
    nr_sub *s = g_nr_sub; uint32_t q = 0;
    if (s && s->rq && s->nrq < RQ_END) { q = (uint32_t)++s->nrq; if (in_pass) s->rq_pend++; else nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->rq, q - 1); }
    nr_cpu_write_at_end(addr, 2, (type & 0xffffu) | q << 16);
}
void nr_report_flush(VkCommandBuffer cb) {   // (never inside a pass: on a tiler a timestamp there can take the pass out of tile memory)
    nr_sub *s = g_nr_sub; if (!s || !s->rq) return;
    for (; s->rq_pend; s->rq_pend--) nrv.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->rq, (uint32_t)(s->nrq - s->rq_pend));
}
// The submission's report times are read with two calls at its completion (rt_fetch), not two per report: a driver call each (126 a submission at most) was 17 % of
// Scarlet's replay thread on the PC. Each value comes with its availability bit, so an unwritten query falls back to the completion time as before.
typedef struct { uint64_t v[RQ_PER][2]; int ok; } rt_vals;
static uint64_t g_rt_n, g_rt_miss;   // reports timed, of them with no GPU time read (unavailable): logged every 2000 (rt_count)
static int rt_batch_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_RT_BATCH"); v = !(e && !strcmp(e, "0")); } return v; }   // =0: one pair of reads per report, as before
static void rt_count(int miss) {
    g_rt_n++; g_rt_miss += miss != 0;
    if (!(g_rt_n % 2000)) NLOG("report times: %llu read, %llu without a GPU time (%s)", (unsigned long long)g_rt_n, (unsigned long long)g_rt_miss, rt_batch_on() ? "read per submission" : "read per report");
}
static void rt_fetch(nr_sub *s, rt_vals *r) {
    r->ok = 0; if (!s->rq || !s->nrq) return;
    if (!rt_batch_on()) { r->ok = -1; return; }
    const VkQueryResultFlags f = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    VkResult a = nrv.vkGetQueryPoolResults(N.dev, s->rq, 0, (uint32_t)s->nrq, sizeof r->v[0] * (size_t)s->nrq, r->v, sizeof r->v[0], f);
    VkResult b = nrv.vkGetQueryPoolResults(N.dev, s->rq, RQ_END, 1, sizeof r->v[0], r->v[RQ_END], sizeof r->v[0], f);
    r->ok = (a == VK_SUCCESS || a == VK_NOT_READY) && (b == VK_SUCCESS || b == VK_NOT_READY);
}
static uint64_t report_time(nr_sub *s, const rt_vals *r, uint32_t q, uint64_t now) {
    uint64_t t0, t1;
    if (r->ok < 0) {   // (DM_NR_RT_BATCH=0)
        if (nrv.vkGetQueryPoolResults(N.dev, s->rq, q - 1, 1, 8, &t0, 8, VK_QUERY_RESULT_64_BIT) || nrv.vkGetQueryPoolResults(N.dev, s->rq, RQ_END, 1, 8, &t1, 8, VK_QUERY_RESULT_64_BIT)) { rt_count(1); return now; } }
    else { if (!r->ok || q - 1 >= RQ_END || !r->v[q - 1][1] || !r->v[RQ_END][1]) { rt_count(1); return now; } t0 = r->v[q - 1][0]; t1 = r->v[RQ_END][0]; }
    rt_count(0); if (t1 < t0) return now;
    uint64_t back = (uint64_t)((double)(t1 - t0) * N.props.limits.timestampPeriod * (dm_gpu_ts614 && dm_gpu_ts614() ? 384.0 : 12.0) / 625.0);
    return back < now ? now - back : now;
}
static void sub_done(nr_sub *s) {   // its fence passed: the CPU side of its events, then it is free
    gpu_time(s); nr_frame_gpu_pending(s->frame, -1);
    rt_vals rv; rv.ok = 0; int rvf = 0;
    for (int i = 0; i < s->ncw; i++) { nr_cpu_write *w = &s->cw[i];
        if (w->mode == 1) __atomic_fetch_add((uint32_t *)w->ptr, w->value, __ATOMIC_SEQ_CST);
        else if (w->mode == 2) {   // a counter report: occlusion counts are not measured (reported as visible, as the older engine does); timestamps on the guest's clock
            uint32_t type = w->value & 0xffffu, q = w->value >> 16; uint64_t t = guest_ticks();
            if (q && s->rq) { if (!rvf) { rvf = 1; rt_fetch(s, &rv); } t = report_time(s, &rv, q, t); } if (t < g_rt_last) t = g_rt_last; g_rt_last = t;
            uint64_t r[2] = { type == 1 /* SAMPLES_PASSED */ ? 0xffffu : (type == 0 || type == 0x10) && !NR_RENDER_COND ? t : 0, t }; memcpy(w->ptr, r, 16); }
        else __atomic_store_n((uint32_t *)w->ptr, w->value, __ATOMIC_SEQ_CST); }
    __atomic_store_n(&s->ncw, 0, __ATOMIC_RELEASE); s->busy = 0; if (s->value > g_fence_done) __atomic_store_n(&g_fence_done, s->value, __ATOMIC_RELEASE);
}
static int sub_poll(nr_sub *s, uint64_t timeout) {
    if (!s->busy) return 1;
    if (s->busy == 2) { sub_done(s); return 1; }   // (not submitted: nr_sub_commit)
    if (nrv.vkWaitForFences(N.dev, 1, &s->fence, VK_TRUE, timeout) != VK_SUCCESS) return 0;
    sub_done(s); return 1;
}
void *nr_arena(VkDeviceSize n, VkDeviceSize align, VkBuffer *b, VkDeviceSize *off) {
    nr_sub *s = g_nr_sub; if (!s) { NRED_ONCE(1, "scratch memory asked for outside a submission"); return NULL; }
    if (align < 16) align = 16; if (align < N.props.limits.minUniformBufferOffsetAlignment) align = N.props.limits.minUniformBufferOffsetAlignment;
    if (align < N.props.limits.minStorageBufferOffsetAlignment) align = N.props.limits.minStorageBufferOffsetAlignment;
    for (nr_chunk *c = s->arena; c; c = c->next) { VkDeviceSize at = (c->used + align - 1) & ~(align - 1); if (at + n <= c->size) { c->used = at + n; *b = c->buf; *off = at; return c->map + at; } }
    nr_chunk *c = calloc(1, sizeof *c); if (!c) return NULL; VkDeviceSize one = nr_scratch_keep() ? 32u << 20 : CHUNK; c->size = n > one ? n : one;
    void *m; c->buf = nr_buf_make(c->size, BUF_ALL, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m, &c->mem); c->map = m;
    if (!c->buf || !m) { free(c); NRED_ONCE(3, "no scratch memory for %llu bytes", (unsigned long long)n); return NULL; }
    g_nr_scratch += c->size; if (g_nr_scratch > g_nr_scratch_most) g_nr_scratch_most = g_nr_scratch;
    c->next = s->arena; s->arena = c; c->used = n; *b = c->buf; *off = 0; return c->map;
}
VkDescriptorSet nr_desc_alloc(VkDescriptorSetLayout l) {
    nr_sub *s = g_nr_sub; if (!s) return VK_NULL_HANDLE;
    for (;;) {
        if (s->dpi < s->ndp) {
            VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s->dp[s->dpi], .descriptorSetCount = 1, .pSetLayouts = &l };
            VkDescriptorSet ds; if (!nrv.vkAllocateDescriptorSets(N.dev, &ai, &ds)) return ds;
            s->dpi++; continue;
        }
        if (s->ndp == 64) { NRED_ONCE(2, "descriptor pools full in one submission"); return VK_NULL_HANDLE; }
        VkDescriptorPoolSize ps[] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8192 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768 },
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096 }, { VK_DESCRIPTOR_TYPE_SAMPLER, 4096 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096 },
            { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2048 }, { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 2048 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 32768 } };
        VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4096, .poolSizeCount = sizeof ps / sizeof *ps - (nr_dynubo_on() ? 0 : 1), .pPoolSizes = ps };
        if (nrv.vkCreateDescriptorPool(N.dev, &pci, NULL, &s->dp[s->ndp])) return VK_NULL_HANDLE;
        s->ndp++;
    }
}
void nr_vrs_set(VkCommandBuffer cb, uint32_t px) {
    if (!N.vrs || !cb || !g_vrs_fn) return;
    if (nr_mt_fsr(cb, px)) return;   // (DM_NR_MT's stand-in: recorded, made by the worker)
    VkExtent2D e = { px, px }; VkFragmentShadingRateCombinerOpKHR ops[2] = { VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR };
    g_vrs_fn(cb, &e, ops);
}
VkCommandBuffer nr_pre_cb(void) {
    nr_sub *s = g_nr_sub; if (!s) return VK_NULL_HANDLE;
    if (!s->pre_used) { VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; nrv.vkBeginCommandBuffer(s->pre, &bi); s->pre_used = 1; nr_vrs_set(s->pre, 1); }
    return s->pre;
}
void nr_barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
// ---------- A submission's pool resets off the render thread: a helper waits for its fence and resets its command and descriptor pools, so the next use of the
// slot finds them ready. OFF by default (DM_NR_ASYNC_RESET=1 turns it on): on the S25+ (Adreno 830) it made the render thread SLOWER, Shield Route 4 replay thread
// 8.47 s per 10 s with it against 7.54-7.62 without (alternating runs of one build, cool phone; the driver seems to give the freed memory back late or lock against
// the recording), although vkResetCommandPool shows as ~8 % of the render thread in profiles. Kept for other drivers to try.
// Slots are never destroyed and the pools are only touched between nr_sub_begin and nr_sub_commit, which wait for the helper first.
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_rcv = PTHREAD_COND_INITIALIZER;
static int g_rring[NSUB], g_rst[NSUB]; static unsigned g_rhead, g_rtail;   // g_rst: 0 = reset at next use, 1 = queued for the helper, 2 = reset done
static int areset_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_NR_ASYNC_RESET"); v = e && *e && strcmp(e, "0"); } return v; }
static void pools_reset(nr_sub *s) {
    nrv.vkResetCommandPool(N.dev, s->pool, 0);
    for (int i = 0; i < s->ndp; i++) nrv.vkResetDescriptorPool(N.dev, s->dp[i], 0);
}
static void *reset_main(void *a) {
    (void)a; pthread_mutex_lock(&g_rmu);
    for (;;) {
        while (g_rhead == g_rtail) pthread_cond_wait(&g_rcv, &g_rmu);
        int i = g_rring[g_rhead % NSUB]; pthread_mutex_unlock(&g_rmu);
        VkResult r; int late = 0;   // (fences complete in submission order: the queue's head is the next to finish)
        while ((r = nrv.vkWaitForFences(N.dev, 1, &g_subs[i].fence, VK_TRUE, 10000000000ull)) == VK_TIMEOUT)
            if (!late++) NLOG("[RED] a submission is 10 s late: the GPU may hang (frame %llu)", (unsigned long long)g_subs[i].frame);
        if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("waiting for a submission", r);
        if (r == VK_SUCCESS) pools_reset(&g_subs[i]);
        pthread_mutex_lock(&g_rmu); g_rst[i] = r == VK_SUCCESS ? 2 : 0; g_rhead++; pthread_cond_broadcast(&g_rcv);
    }
    return NULL;
}
static void reset_queue(nr_sub *s) {   // (at commit, under g_smu: a slot is queued at most once until its next nr_sub_begin, so the ring of NSUB never overflows)
    static int started, ok; int i = (int)(s - g_subs);
    if (!started) { started = 1; pthread_t t; ok = !pthread_create(&t, NULL, reset_main, NULL); if (ok) pthread_detach(t); NLOG("pool resets on a helper thread%s", ok ? "" : ": [RED] thread not started, on the render thread"); }
    if (!ok) return;
    pthread_mutex_lock(&g_rmu); g_rst[i] = 1; g_rring[g_rtail++ % NSUB] = i; pthread_cond_signal(&g_rcv); pthread_mutex_unlock(&g_rmu);
}
static void reset_take(nr_sub *s) {   // at the slot's next use: wait for the helper if it is still on it, or reset here
    int i = (int)(s - g_subs), done = 0;
    pthread_mutex_lock(&g_rmu); while (g_rst[i] == 1) pthread_cond_wait(&g_rcv, &g_rmu); done = g_rst[i] == 2; g_rst[i] = 0; pthread_mutex_unlock(&g_rmu);
    if (!done) pools_reset(s);
}
static void chunks_begin(nr_sub *s) {   // (the slot's fence has passed: its scratch is free again)
    int most = nr_scratch_keep() ? 0x7fffffff : nr_memory_short() ? 2 : CHUNK_IDLE;
    for (nr_chunk **pp = &s->arena; *pp; ) { nr_chunk *c = *pp; c->idle = c->used ? 0 : c->idle + 1; c->used = 0;
        if (c->idle < most || (pp == &s->arena && !c->next)) { pp = &c->next; continue; }
        *pp = c->next; g_nr_scratch -= c->size; nrv.vkDestroyBuffer(N.dev, c->buf, NULL); nrv.vkFreeMemory(N.dev, c->mem, NULL); free(c); }
}
void nr_sub_begin(void) {
    nr_init(); if (!N.dev) return;
    nr_tex_pre_test_flush();   // (DM_NR_PREUPLOAD_TEST only: nr_tex.c)
#ifndef __ANDROID__
    { static int hooked; if (!hooked++ && dm_fault_hook_register) dm_fault_hook_register(segv_hook); }
#endif
    pthread_mutex_lock(&g_smu);
    nr_sub *s = &g_subs[g_subi]; g_subi = (g_subi + 1) % NSUB;
    if (!s->pool) sub_make(s);
    sub_poll(s, UINT64_MAX);
    reset_take(s);
    s->dpi = 0; s->pre_used = 0; s->cb = s->cb0; s->pre = s->pre0; s->spi = 0; g_pre_up = 0;
    if (g_nr_mt) { nr_mt_slot_begin((int)(s - g_subs)); s->cb = nr_mt_vcb(); }   // (DM_NR_MT: a stand-in, its commands recorded by the workers, nr_mt.c)
    chunks_begin(s);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    nrv.vkBeginCommandBuffer(s->cb, &bi); if (!g_nr_mt) nr_vrs_set(s->cb, 1);   // (a dynamic state of the game's pipelines (N.vrs): set before their first draw)
    s->frame = nr_cur_frame(); nr_frame_gpu_pending(s->frame, 1);
    if (s->rq) { nrv.vkCmdResetQueryPool(s->cb, s->rq, 0, RQ_PER); s->nrq = s->rq_pend = 0; }
    if (s->qp) { nrv.vkCmdResetQueryPool(s->cb, s->qp, 0, 128); nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s->qp, 0); s->nq = 0; }
    g_nr_sub = s; g_nr_cbgen++; g_nr_subgen++;
}
static VkCommandBuffer sub_spare(nr_sub *s) {
    if (s->spi < s->nspare) return s->spare[s->spi++];
    if (s->nspare == 64) return VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer c; if (nrv.vkAllocateCommandBuffers(N.dev, &ai, &c)) return VK_NULL_HANDLE;
    s->spare[s->nspare++] = c; s->spi++; return c;
}
static uint64_t g_splits;
void nr_sub_split(void) {
    nr_sub *s = g_nr_sub; if (!s) return;
    if (s->spi + 2 > 64) return;
    VkCommandBuffer ncb = g_nr_mt ? s->cb : sub_spare(s), npre = sub_spare(s); if (!ncb || !npre) return;   // (DM_NR_MT: the stand-in again, a new stream)
    int ts = s->qp && s->nq < 63; if (ts) { nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->qp, (uint32_t)s->nq * 2 + 1); s->nq++; }
    nrv.vkEndCommandBuffer(s->cb);
    VkCommandBuffer cbs[2]; uint32_t n = 0;
    if (s->pre_used) { nr_barrier_all(s->pre); nrv.vkEndCommandBuffer(s->pre); cbs[n++] = s->pre; }
    cbs[n++] = s->cb;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = n, .pCommandBuffers = cbs };
    VkResult r = part_submit(&si, s->frame);
    if (r) NLOG("[RED] vkQueueSubmit (a part) failed (%d)%s", r, r == VK_ERROR_DEVICE_LOST ? ": the device is lost" : ""); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("a part's submission", r);
    s->cb = ncb; s->pre = npre; s->pre_used = 0; g_splits++; g_pre_up = 0;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    nrv.vkBeginCommandBuffer(s->cb, &bi); g_nr_cbgen++; if (!g_nr_mt) nr_vrs_set(s->cb, 1);
    if (ts) nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s->qp, (uint32_t)s->nq * 2);
}
uint64_t nr_sub_splits(void) { return g_splits; }
// ---------- Texture uploads in parts (DM_NR_UPLOAD_SPLIT_MB=<MB>, 16; 0: all in one, as before). The textures a frame draws for the first time are uploaded in its
//   set-up command buffer, which went to the GPU whole with the frame: the first frame after a load carried a whole area's (S25+ nr37: Scarlet 426 textures / 67 MB,
//   Shield 508 / 55 MB, more where the upload-ahead worker is off or over its budget) as one command buffer of hundreds of copies. Now, once that many MB are in it,
//   the set-up buffer is sent on its own and a new one begun: the GPU starts on the copies while the rest is translated, and no single command buffer holds the
//   driver's attention for that long (the reports' hangs come with or right after a load's uploads: Paldea #10 #13 #18 #19, Galar #425 #426). The order is unchanged:
//   every set-up buffer of a submission runs before its drawing, as the one did. The upload-ahead worker's batches take the same limit (24 MB before) ----------
static uint64_t g_pre_splits;
uint64_t nr_upload_split_bytes(void) {
    static uint64_t v = UINT64_MAX; if (v == UINT64_MAX) { const char *e = getenv("DM_NR_UPLOAD_SPLIT_MB"); long mb = e ? atol(e) : 16; v = mb > 0 ? (uint64_t)mb << 20 : 0;
        if (v) NLOG("texture uploads: sent to the GPU every %ld MB", mb); else NLOG("texture uploads: all of a frame's in one command buffer (DM_NR_UPLOAD_SPLIT_MB=0)"); }
    return v;
}
void nr_pre_uploaded(uint64_t bytes) {   // nr_tex.c nr_img_ready, after each upload recorded into nr_pre_cb()
    nr_sub *s = g_nr_sub; uint64_t lim = nr_upload_split_bytes(); if (!s || !lim) return;
    g_pre_up += bytes; if (g_pre_up < lim || !s->pre_used) return;
    VkCommandBuffer npre = sub_spare(s); if (!npre) return;   // (no command buffer left in this submission: it goes with the frame)
    nr_barrier_all(s->pre); nrv.vkEndCommandBuffer(s->pre);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->pre };
    VkResult r = part_submit(&si, s->frame);
    if (r) NLOG("[RED] vkQueueSubmit (texture uploads) failed (%d)", r);
    s->pre = npre; s->pre_used = 0; g_pre_up = 0;
    if (!(++g_pre_splits & (g_pre_splits - 1))) NLOG("texture uploads: %llu parts sent ahead of their frames so far", (unsigned long long)g_pre_splits);
}
uint64_t nr_sub_commit(void) {
    nr_sub *s = g_nr_sub; if (!s) return g_fence_next - 1;
    nr_exec_flush();
    if (s->rq && s->nrq) { nr_report_flush(s->cb); nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->rq, RQ_END); }
    if (s->qp && s->nq < 64) { nrv.vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->qp, (uint32_t)s->nq * 2 + 1); s->nq++; s->qon = 1; }
    nrv.vkEndCommandBuffer(s->cb);
    VkCommandBuffer cbs[2]; uint32_t n = 0;
    if (s->pre_used) { nr_barrier_all(s->pre); nrv.vkEndCommandBuffer(s->pre); cbs[n++] = s->pre; }
    cbs[n++] = s->cb;
    nrv.vkResetFences(N.dev, 1, &s->fence);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = n, .pCommandBuffers = cbs };
    pthread_mutex_lock(&g_nr_qmu); VkResult r = nrv.vkQueueSubmit(N.q, 1, &si, s->fence); pthread_mutex_unlock(&g_nr_qmu);
    if (r) NLOG("[RED] vkQueueSubmit failed (%d)%s", r, r == VK_ERROR_DEVICE_LOST ? ": the device is lost" : ""); if (r == VK_ERROR_DEVICE_LOST) nr_device_lost("the frame's submission", r);
    else if (gputime_mode() == 2) fence_time_push(s->frame);
    s->value = __atomic_fetch_add(&g_fence_next, 1, __ATOMIC_ACQ_REL); s->busy = r ? 2 : 1; g_nr_sub = NULL;   // (2: the driver refused it (out of memory), so its fence never signals: the slot's next use waited
                                                                        //   for it without end. Its CPU-side events still happen, sub_poll)
    if (!r && areset_on()) reset_queue(s);   // (a failed submit never signals its fence: reset at the next use instead)
    pthread_mutex_unlock(&g_smu);
    return s->value;
}
int nr_wait(uint64_t fence, uint64_t timeout_ns) {
    if (fence <= g_fence_done) return 1;
    for (int i = 0; i < NSUB; i++) if (g_subs[i].busy && g_subs[i].value <= fence && !sub_poll(&g_subs[i], timeout_ns)) return 0;
    return 1;
}
void nr_finish(void) { for (int i = 0; i < NSUB; i++) if (g_subs[i].busy) sub_poll(&g_subs[i], UINT64_MAX); }
uint64_t nr_last_fence(void) { return g_fence_next - 1; }
uint64_t nr_next_fence(void) { return __atomic_load_n(&g_fence_next, __ATOMIC_ACQUIRE); }
void nr_cpu_write_at_end(void *ptr, uint32_t mode, uint32_t value) {
    nr_sub *s = g_nr_sub; if (!s || !ptr) return;
    if (s->ncw == s->capcw) cw_grow(s);
    s->cw[s->ncw++] = (nr_cpu_write){ ptr, mode, value };
}

static VkCommandPool g_once_pool; static VkFence g_once_fence;
VkCommandBuffer nr_once_begin(void) {
    if (!g_once_pool) { VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = N.qf };
        nrv.vkCreateCommandPool(N.dev, &pi, NULL, &g_once_pool); VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; nrv.vkCreateFence(N.dev, &fi, NULL, &g_once_fence); }
    VkCommandBuffer cb; VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_once_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    nrv.vkAllocateCommandBuffers(N.dev, &ai, &cb);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; nrv.vkBeginCommandBuffer(cb, &bi);
    nr_vrs_set(cb, 1);
    return cb;
}
void nr_once_end(VkCommandBuffer cb) {
    nr_barrier_all(cb); nrv.vkEndCommandBuffer(cb);
    nrv.vkResetFences(N.dev, 1, &g_once_fence);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    pthread_mutex_lock(&g_nr_qmu); nrv.vkQueueSubmit(N.q, 1, &si, g_once_fence); pthread_mutex_unlock(&g_nr_qmu);
    nrv.vkWaitForFences(N.dev, 1, &g_once_fence, VK_TRUE, UINT64_MAX);
}
// Without the CPU's wait (resolution scale changes, nr_tex.c res_apply: S25+ Scarlet 12-08, 28.7 ms of the render thread waiting out the frame before and the
//   blits = an uneven frame at every step). The barrier at its end orders it before every later submission on this queue; what it replaced goes to the grave
//   (8 frames). Its command buffer is freed when its fence has signalled; with every slot busy, the oldest is waited for. DM_NR_RES_NOWAIT=0: waited for, as before
#define ONCE_NW 8
static struct { VkCommandBuffer cb; VkFence f; } g_onw[ONCE_NW];
void nr_once_end_nowait(VkCommandBuffer cb) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NR_RES_NOWAIT"); on = !(e && !strcmp(e, "0")); }
    if (!on) { nr_once_end(cb); return; }
    int slot = -1;
    for (int i = 0; i < ONCE_NW; i++) if (g_onw[i].cb && nrv.vkGetFenceStatus(N.dev, g_onw[i].f) == VK_SUCCESS) { nrv.vkFreeCommandBuffers(N.dev, g_once_pool, 1, &g_onw[i].cb); g_onw[i].cb = VK_NULL_HANDLE; }
    for (int i = 0; i < ONCE_NW && slot < 0; i++) if (!g_onw[i].cb) slot = i;
    if (slot < 0) { slot = 0; nrv.vkWaitForFences(N.dev, 1, &g_onw[0].f, VK_TRUE, UINT64_MAX); nrv.vkFreeCommandBuffers(N.dev, g_once_pool, 1, &g_onw[0].cb); g_onw[0].cb = VK_NULL_HANDLE; }
    if (!g_onw[slot].f) { VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; if (nrv.vkCreateFence(N.dev, &fi, NULL, &g_onw[slot].f)) { g_onw[slot].f = VK_NULL_HANDLE; nr_once_end(cb); return; } }
    nr_barrier_all(cb); nrv.vkEndCommandBuffer(cb);
    nrv.vkResetFences(N.dev, 1, &g_onw[slot].f);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    pthread_mutex_lock(&g_nr_qmu); nrv.vkQueueSubmit(N.q, 1, &si, g_onw[slot].f); pthread_mutex_unlock(&g_nr_qmu);
    g_onw[slot].cb = cb;
}
