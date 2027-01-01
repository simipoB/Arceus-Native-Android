// Native renderer: the older engine's driver rule table (dm/gfx/nvn/vk_quirks.h) for this renderer's device. One description of the GPU (gpu_id), filled the way the
//   older engine fills it (nvn_vk.c mtl_init: name, vendor, driver version, Vulkan version, the game's engine_quirks, the phone's memory; then the driver ID and Arm's
//   release r<rel>p<p> from the driver properties, "bet" in driverInfo for a beta), and the same pure decision function (quirk_default), so every rule ported here
//   decides exactly as the older engine does on the same phone, with the same DM_VK_* switches. Each site still applies its own env override and calls nr_qnote once
//   (the "[quirk]" start-up lines, one per rule, printed by vk_quirks.h's quirk_note from this one file, so its once-per-rule bookkeeping is shared by every site).
// The rules read here and where (the rest of the table is either already the same on every GPU in this renderer, or has no counterpart: nr_quirk_report lists them):
//   Q_G615_SAFE        nr_quirk_init (uniform snapshots, BC decoded): nr_exec.c / gr_vk.c stage_writes, nr_core.c's format table
//   Q_VIEW_QUARANTINE  nr_tex.c grave_tick (destroyed views and images kept back)
//   Q_PIPE_KEEP        nr_shader.c nr_pso_evict (pipelines capped, least recently used destroyed)
//   Q_TEX_HALF_UNSAFE  nr_tex.c tex_lod_drop (the profile's lighter textures not used on Arm's driver before r49)
//   Q_GPU_TIME_OFF     nr_core.c sub_make (no timestamps: the GPU time from fences instead)
//   Q_ARM_FORMATS      nr_tex.c img_make_ex (format lists / not mutable so Mali keeps AFBC)
//   Q_B10_STANDIN, Q_MALI_WHITE_CHECK  nr_mali.c (the white-screen check; route B only, see there)
// PC tests: nr_test_gpu_ident (golden_play.c, weak) gives the device another GPU's identity (SIMDEV_* from dm/gfx/tests/simdev/profile_env.py), so the decisions for a
//   Mali-G615 on r44p1 run on lavapipe; the app has no such function.
#include "nr.h"
#include "vk_quirks.h"
#include "game_profile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static gpu_id G;
static int g_ready;   // 1: the early part is in (before vkCreateDevice); 2: the driver ID and Arm's release too
void nr_test_gpu_ident(VkPhysicalDeviceProperties *p, int *driver_id, char *driver_info, size_t n) __attribute__((weak));

// nr_core.c init_once, after N.props is read and before the device is made: the whole description (the driver properties are a physical device query, so the late
//   rules are known here already, unlike the older engine's two steps), logged as the older engine logs it
void nr_quirk_init(void) {
    int did = -1; char info[VK_MAX_DRIVER_INFO_SIZE] = "", dname[VK_MAX_DRIVER_NAME_SIZE] = "";
    int drvp = N.props.apiVersion >= VK_API_VERSION_1_2;
    if (!drvp && nrv.vkGetPhysicalDeviceProperties2) {   // (Vulkan 1.1: through VK_KHR_driver_properties where the device lists it)
        uint32_t ne = 0; nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, NULL); VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
        nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, ep);
        for (uint32_t i = 0; i < ne; i++) if (!strcmp(ep[i].extensionName, "VK_KHR_driver_properties")) drvp = 1;
        free(ep);
    }
    if (drvp && nrv.vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceDriverProperties dp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp }; nrv.vkGetPhysicalDeviceProperties2(N.pd, &p2);
        did = (int)dp.driverID; snprintf(info, sizeof info, "%s", dp.driverInfo); snprintf(dname, sizeof dname, "%s", dp.driverName);
    }
    if (nr_test_gpu_ident) nr_test_gpu_ident(&N.props, &did, info, sizeof info);   // (PC tests only: another GPU's identity)
    G.port = DM_PORT_ARCEUS ? PORT_ARCEUS : DM_PORT_PALDEA ? PORT_PALDEA : PORT_GALAR;
    G.eng = (DM_GAME_ENG_QC11_NO_EDS ? ENG_QC11_NO_EDS : 0u) | (DM_GAME_ENG_ASYNC_PSO_OFF ? ENG_ASYNC_PSO_OFF : 0u) | (DM_GAME_ENG_DRIVER_SELFTESTS ? ENG_DRIVER_SELFTESTS : 0u)
          | (DM_GAME_ENG_NVN_ASYNC_NEVER ? ENG_NVN_ASYNC_NEVER : 0u) | (DM_GAME_ENG_MALI_LIT_STANDIN ? ENG_MALI_LIT_STANDIN : 0u);
    G.api = N.props.apiVersion; G.vendor = N.props.vendorID; G.driver_version = N.props.driverVersion;
    snprintf(G.name, sizeof G.name, "%s", N.props.deviceName);
    G.custom = getenv("DM_VK_DRIVER") && *getenv("DM_VK_DRIVER");
    { FILE *f = fopen("/proc/meminfo", "r"); char ln[128]; long kb = 0; while (f && fgets(ln, sizeof ln, f)) if (sscanf(ln, "MemTotal: %ld kB", &kb) == 1) break; if (f) fclose(f); G.ram_kb = kb; }
    G.driver_id = did;
    // Arm's own driver: r<rel>p<p> from driverVersion, a beta by "bet" in driverInfo; by its driver ID where the driver gives one, else by the vendor ID unless a driver
    //   package is loaded (PanVK reports Arm's vendor ID): as mtl_init
    if (did >= 0 ? gpu_is_arm_driver(&G) : (G.vendor == VEN_ARM && !G.custom)) { G.arm_rel = (int)(G.driver_version >> 22); G.arm_p = (int)(G.driver_version >> 12 & 0x3ff); G.arm_beta = did >= 0 && strstr(info, "bet") != NULL; }
    G.dynren = N.dynren;   // (made final at Q_VIEW_QUARANTINE's first use: render passes may stand in for it, nr_rp.c)
    g_ready = 2;
    gpu_id_log(&G);
    if (dname[0]) NLOG("driver %s (id %d)%s", dname, did, G.arm_rel ? ", Arm's own" : "");
}
int nr_q(int q) {
    if (!g_ready) return 0;
    if (q == Q_VIEW_QUARANTINE) { extern int nr_rp_on(void); G.dynren = N.dynren && !nr_rp_on(); }
    return quirk_default(q, &G);
}
int nr_qnote(int q, int value, int from_env) { return quirk_note(q, value, from_env); }
int nr_q_envsrc(const char *name) { return vkq_env_src(name); }
int nr_bc_decoded(void) { return g_ready && gpu_bc_decoded(&G); }
void nr_bc_tell(int has_bc, int has_etc2) { extern void dm_tex_note(const char *) __attribute__((weak)); if (dm_tex_note) dm_tex_note(gpu_bc_word(&G, has_bc, has_etc2)); }
int nr_arm_rel(void) { return G.arm_rel; }
int nr_arm_p(void) { return G.arm_p; }
int nr_arm_driver(void) { return G.arm_rel != 0; }
int nr_driver_id(void) { return g_ready ? G.driver_id : -1; }
// nr_core.c: the chosen driver package did not load (the phone's own driver answered): the rules from here on decide for the phone's own driver, as the older engine's
//   pkg_check makes its gpu_id (Arm's release read now where only a package's vendor ID kept it back)
void nr_quirk_stock(void) {
    G.custom = 0;
    if (G.driver_id < 0 && G.vendor == VEN_ARM && !G.arm_rel) { G.arm_rel = (int)(G.driver_version >> 22); G.arm_p = (int)(G.driver_version >> 12 & 0x3ff); }
}

// Mali-G615 on Arm's driver before r49 (vk_quirks.h Q_G615_SAFE, nvn_vk.c mtl_init): the MC2 (r44p1) closed the game three frames in (addr 0x90 in libGLES_mali.so:
//   #63 #65 #82 #105 #112) unless its uniform buffers were copied at record time (DM_VK_UBO_SNAPSHOT) and its BC textures decoded, not transcoded (DM_VK_BC_TRANSCODE=off).
//   Both from the first start there; env.txt still wins. The snapshots only on the MC1 / MC2 (or a name without a core count): the MC6 (POCO X6 Pro, r44p1) played
//   without them and the copy at every draw cost it a third of the replay's time. Set as the older engine sets them, before the format table reads DM_VK_BC_TRANSCODE
void nr_quirk_g615(void) {
    int src_u = vkq_env_src("DM_VK_UBO_SNAPSHOT"), src_b = vkq_env_src("DM_VK_BC_TRANSCODE");
    if (!nr_qnote(Q_G615_SAFE, nr_q(Q_G615_SAFE), src_u > src_b ? src_u : src_b)) return;
    int u = !getenv("DM_VK_UBO_SNAPSHOT"), b = !getenv("DM_VK_BC_TRANSCODE");
    int small = strstr(N.props.deviceName, "MC1") || strstr(N.props.deviceName, "MC2") || !strstr(N.props.deviceName, " MC");   // (no core count in the name: the safe side)
    setenv("DM_VK_UBO_SNAPSHOT", small ? "1" : "0", 0); setenv("DM_VK_BC_TRANSCODE", "off", 0);
    NLOG("Mali-G615 on Arm's driver r%up%u: DM_VK_UBO_SNAPSHOT=%s (%s), DM_VK_BC_TRANSCODE=%s (%s): what the G615 MC2 needs to get past its first frames (#110; snapshots only there)",
         N.props.driverVersion >> 22, N.props.driverVersion >> 12 & 0x3ff, getenv("DM_VK_UBO_SNAPSHOT"), u ? "default here" : "env.txt", getenv("DM_VK_BC_TRANSCODE"), b ? "default here" : "env.txt");
}

// The rest of the table on Arm's own driver, for the log: what this renderer does about each (once, at start, on Arm's driver or with DM_NR_QUIRK_REPORT=1)
void nr_quirk_report(void) {
    const char *e = getenv("DM_NR_QUIRK_REPORT");
    if (!G.arm_rel && !(e && atoi(e) > 0)) return;
    NLOG("[quirk] native renderer, the older engine's other rules for this GPU: float controls %d, NaN min / max %d, exact math %d, registers zeroed %d, texture LOD query %d, "
         "clamp-to-zero erratum %d (shader rules: nr_shader.c spv_norm); dma-buf heap %d, dma-buf tried %d (nr_pool_fd.c, for every GPU); vertex strides per draw off %d "
         "(not needed here: every pipeline has its strides); transform feedback check %d / self-test %d (not needed here: captures by compute on every GPU)",
         nr_q(Q_FLOAT_CONTROLS), nr_q(Q_NAN_MINMAX), nr_q(Q_EXACT_MATH), nr_q(Q_INIT_LOCALS), nr_q(Q_QUERY_LOD), nr_q(Q_CLAMP_ZERO), nr_q(Q_DMAHEAP), nr_q(Q_DMABUF_TRY),
         nr_q(Q_NO_EDS), nr_q(Q_TF_CHECK), nr_q(Q_TF_SELFTEST));
}
