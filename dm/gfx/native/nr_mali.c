// Native renderer: the older engine's Mali white-screen fixes (dm/gfx/nvn/mali_white_vk.inc, rules in mali_white.h), as far as this renderer can hold them.
//   Arm's own Mali driver has drawn Sword / Shield's lit scene (an R11G11B10F colour target) white on some phones (#47 #110 #111 #172 #214 #282). The older engine had
//   two fixes and a check that moved between them by itself:
//  - route A, R11G11B10F drawn as an RGBA16F stand-in (vk_quirks.h Q_B10_STANDIN, DM_VK_B10_AS_RGBA16): not in this renderer (it is the older engine's format
//    conversions, shader output rewrites and quantising passes all through; off by default there too since MALI_LIT_DEFAULT 0). Asked for, it is logged and
//    route B stands in for it;
//  - route B, R11G11B10F targets made without the driver's framebuffer compression (DM_VK_B10_NOCOMPRESS): nr_mw_route_b, read by nr_tex.c img_make_ex (the image
//    mutable, no format list, so the driver leaves AFBC off as it did for the older engine; no VK_EXT_image_compression_control here);
//  - the check (Q_MALI_WHITE_CHECK, DM_MALI_LADDER / DM_MALI_WHITE_SIM as there, mali_white.h mw_enabled): the same compute pass (overlay/mali_white.comp: two 32 x 18
//    grids of texel fetches, the lit target's and the picture shown's) and the same verdict (mw_obs_kind / mw_judge_obs, every DM_MALI_* rule number), logged as
//    "[mali-white]" lines;
//  - the ladder, as the older engine's (mali_white.h mw_ladder_* / mw_marker_*: the state in mali_ladder.txt, DM_MALI_LADDER_FILE, moved start by start; the start
//    marker; the notes over the game and the PanVK offer MaliLadder.java shows), with this renderer's routes: route A is not here, so it counts as broken from the
//    first start (a state of this renderer's own code, MW_ROUTE_CODE_NR: the older engine's state is started over, never mixed) and the ladder is route B, checked;
//    B fine at fine_starts starts: kept; B white / broken (or closing the game twice): no fix, unchecked, and the PanVK offer at the app's next start.
//   Differences from the older engine's detector: the lit target is the frame's R11G11B10F colour target at least DM_MALI_WHITE_MIN_W wide that the most draws went
//   into, as there, but the part sampled is the whole image (the older engine joined each draw's viewport and scissor; nr's draw path has no such hook), so
//   DM_MALI_WHITE_COVER_PCT is not applied; the images are held by their Vulkan handles (destroyed only some presents later, nr_tex.c's grave) with views of the check's own.
#include "nr.h"
#include "vk_quirks.h"
#include "mali_white.h"
#include "overlay/mali_white_spv.h"
#include "vk_driver_open.h"   // (vkdrv_mark: the compute pass's crash marker per driver kind)
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MWLOG(...) NLOG("[mali-white] " __VA_ARGS__)
#define MW_ROUTE_CODE_NR (100 + MW_ROUTE_CODE)   // this renderer's fixes in the state file (route B only; the older engine's are MW_ROUTE_CODE)
void front_note(const char *key) __attribute__((weak));   // android_main.c: a one-line note over the game by its key (MaliLadder.java shows it, translated)
enum { MW_SLOTS = 3, MW_GX = 32, MW_GY = 18, MW_TEX = MW_GX * MW_GY, MW_WORDS = 4 * MW_TEX, MW_CAND = 4, MW_PC = 13 };

typedef struct { VkImage img; VkFormat fmt; uint32_t w, h; uint64_t draws; } mw_cand;   // a lit-target candidate of the frame (by handle: the nr_img may go meanwhile)
static struct {
    int init, on, sim, check;          // made up; the check runs (mw_enabled: 1 the rule, 2 a test switch); DM_MALI_WHITE_SIM; MW_CHECK_* now
    int route;                         // MW_ROUTE_* this start runs (B only here)
    int want, plan_check, record, record_fine, marker, rechecked;   // the ladder's route and check for this start; its verdicts are kept (fine ones too: no other test
                                                                    //   set); the start marker is up; a re-check start was counted
    char path[1100], others[200], env_names[64];
    mw_state st; mw_plan plan; uint64_t mark_ns, first_ns, mark_n;  // the ladder's state; the marker's first lit frame, the first present, presents on the route since
    mw_rules rules; mw_judge judge;
    pthread_mutex_t mu;                // the candidates: passes end on the recording thread, the frame ends at the present
    mw_cand cand[MW_CAND]; int ncand; uint64_t fdraws;
    uint64_t last_ns, presents; int nsamples, nskip[3];
    int gpu;                           // the compute pass: 0 not made, 1 ready, -1 failed
    VkShaderModule sm; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline cs; VkDescriptorPool dp; VkCommandPool cp; VkBuffer buf; VkDeviceMemory bm; const uint32_t *map;
    struct { VkCommandBuffer cb; VkFence f; VkDescriptorSet ds; VkImageView v, sv; int busy, shown; uint64_t present, draws, fdraws; uint32_t w, h; int64_t t_ms; } slot[MW_SLOTS];
} M = { .mu = PTHREAD_MUTEX_INITIALIZER };

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void mw_path(char *out, size_t n) {   // the state file: DM_MALI_LADDER_FILE (the app's files folder), else beside the pipeline cache, else none (in memory only)
    const char *f = getenv("DM_MALI_LADDER_FILE"), *pc = getenv("DM_VK_PCACHE"); const char *sl = pc ? strrchr(pc, '/') : NULL;
    if (f && *f) snprintf(out, n, "%s", f);
    else if (sl) snprintf(out, n, "%.*s/mali_ladder.txt", (int)(sl - pc), pc);
    else out[0] = 0;
}
static int mw_save(void) {
    if (!M.path[0]) return 0;
    M.st.code = MW_ROUTE_CODE_NR;
    if (mw_state_save(M.path, &M.st, &M.rules)) return 1;
    MWLOG("[RED] the state file %s could not be written (errno %d)", M.path, errno);
    return 0;
}
// the crash marker of the check's compute pass (#89: a Mali-G57 closed on a tiny test shader): beside the pipeline cache, one per driver kind
static int mw_gpu_mark(char *out, size_t n) {
    const char *pc = getenv("DM_VK_PCACHE"); const char *sl = pc ? strrchr(pc, '/') : NULL; char b[64];
    if (!sl) { out[0] = 0; return 0; }
    snprintf(out, n, "%.*s/%s", (int)(sl - pc), pc, vkdrv_mark(b, sizeof b, "nr_mali_white_crashed")); return 1;
}
static int gpu_init(void);
static void route_set(const char *ea, const char *eb, int others) {   // the route this start runs from the ladder's (want) and env.txt's switches; whose verdicts are kept
    int a_on, b_on; M.route = mw_route_apply(M.want, ea, eb, &a_on, &b_on);
    nr_qnote(Q_B10_STANDIN, a_on, ea && *ea ? nr_q_envsrc("DM_VK_B10_AS_RGBA16") : 0);
    M.record = M.route == MW_ROUTE_B;
    if (a_on) {   // (route A has no counterpart here: route B, the other fix, in its place; its verdicts not kept)
        MWLOG("[RED] route A (R11G11B10F drawn as an RGBA16F stand-in, %s) is not in the native renderer: route B (R11G11B10F without framebuffer compression) in its place", ea && *ea ? "DM_VK_B10_AS_RGBA16" : "the quirk table");
        M.route = MW_ROUTE_B; M.record = 0; }
    M.record_fine = M.record && !others;
}
static void mw_init(void) {
    if (M.init) return; M.init = 1;
    const char *le = getenv("DM_MALI_LADDER"), *se = getenv("DM_MALI_WHITE_SIM"), *ea = getenv("DM_VK_B10_AS_RGBA16"), *eb = getenv("DM_VK_B10_NOCOMPRESS");
    int dck = nr_q(Q_MALI_WHITE_CHECK), dra = nr_q(Q_B10_STANDIN);
    M.on = mw_enabled(dck, 1, le, se); M.sim = se && *se && atoi(se) > 0;
    nr_qnote(Q_MALI_WHITE_CHECK, M.on != 0, le && *le ? nr_q_envsrc("DM_MALI_LADDER") : M.sim ? nr_q_envsrc("DM_MALI_WHITE_SIM") : 0);
    M.rules = mw_rules_default(); mw_rules_env(&M.rules);
    M.want = mw_default_route(dra, 1) ? MW_ROUTE_B : MW_ROUTE_NONE;   // (the table's route A: B here)
    static mw_state was; int reset = 0;
    if (M.on) {
        mw_path(M.path, sizeof M.path);
        const char *av = getenv("DM_APP_VERSION"); long app = av && *av ? atol(av) : -1;
        int have = mw_state_load(M.path, &M.st); was = M.st;
        mw_plan p = mw_ladder_start_code(&M.st, &M.rules, have, nr_driver_id(), N.props.driverVersion, app, MW_ROUTE_CODE_NR); reset = p.reset;
        if (p.reset) MWLOG("ladder started over: %s", !have ? (M.path[0] ? "no state file yet" : "no state file (DM_MALI_LADDER_FILE / DM_VK_PCACHE unset): this start's results stay in memory")
                                                       : "another driver, or the other renderer's fixes (MW_ROUTE_CODE), than the state file's");
        const char *lc = getenv("DM_LAST_CRASH_DEVICE"), *lg = getenv("DM_LAST_CRASH_GAME"); int mr = 0;
        int crashed = !(lc && atoi(lc) > 0) ? MW_CRASH_NONE : lg && atoi(lg) > 0 ? MW_CRASH_GAME : MW_CRASH_DEVICE;   // (android_main.c boot_guard)
        int mk = mw_marker_check(&M.st, &M.rules, crashed, &mr);
        if (mk == MW_MK_DETECTOR) MWLOG("the last start on route %s ended while making the check's own compute pass: the check's doing, not the route's (not counted)", mw_route_name(mr));
        else if (mk == MW_MK_GAME) MWLOG("the last start on route %s crashed in the game's own code: not the route's, nothing counted", mw_route_name(mr));
        else if (mk == MW_MK_LOADING) MWLOG("the last start on route %s ended at the loading stage, without a crash: not counted", mw_route_name(mr));
        else if (mk == MW_MK_EARLY) MWLOG("the last start on route %s ended before 20 s of play or a sample, without a crash: route %s again; a second such start in a row counts as the route closing the game", mw_route_name(mr), mw_route_name(mr));
        else if (mk == MW_MK_CRASHED) MWLOG("route %s closed the game at an earlier start: counted as failed (%d time%s with the crash flag, %d on early ends, on this driver)", mw_route_name(mr),
                                            M.st.crashes[mr], M.st.crashes[mr] == 1 ? "" : "s", M.st.ends[mr]);
        else if (mk == MW_MK_BOTH) MWLOG("route %s closed the game at an earlier start, and route %s had before it: both are checked again", mw_route_name(mr), mw_route_name(mr == MW_ROUTE_A ? MW_ROUTE_B : MW_ROUTE_A));
        if (M.st.res[MW_ROUTE_A] == MW_UNDECIDED) M.st.res[MW_ROUTE_A] = MW_BROKEN;   // (route A is not in this renderer: the ladder goes to B at once)
        p = mw_plan_of(&M.st, &M.rules);
        if (p.exhausted && M.st.panvk == MW_PANVK_NONE) { M.st.panvk = MW_PANVK_OFFER; p.offer = 1; }
        snprintf(M.st.gpu, sizeof M.st.gpu, "%s", N.props.deviceName);   // (MaliLadder.java's PanVK offer names it)
        M.plan = p; M.want = p.route == MW_ROUTE_B ? MW_ROUTE_B : MW_ROUTE_NONE; M.plan_check = M.want ? p.check : MW_CHECK_NONE;   // (exhausted on route A: no fix here)
        MWLOG("on (%s): %s, driver %d version %#x, app %ld; results so far B %s (closed the game %d + %d times, %d starts with no verdict), PanVK offer %s; this start: route %s, %s",
              M.on == 1 ? "Arm's own Mali driver with Sword / Shield" : le && *le && atoi(le) > 0 ? "DM_MALI_LADDER=1, a test" : "DM_MALI_WHITE_SIM=1: every sample counts as white",
              N.props.deviceName, nr_driver_id(), N.props.driverVersion, app, mw_res_name(M.st.res[MW_ROUTE_B]), M.st.crashes[MW_ROUTE_B], M.st.ends[MW_ROUTE_B], M.st.undecided[MW_ROUTE_B],
              M.st.panvk == MW_PANVK_OFFER ? "pending (the app shows it at its start)" : M.st.panvk == MW_PANVK_SHOWN ? "shown" : "none", mw_route_name(M.want),
              p.exhausted ? "not checked (the fix failed on this driver)" : M.plan_check == MW_CHECK_RE ? "re-checked once a minute (kept as fine)" : M.plan_check == MW_CHECK_NONE ? "not checked (kept as fine)" : "checked while playing");
    }
    int others = M.on ? mw_other_tests(M.others, sizeof M.others) : 0;
    snprintf(M.env_names, sizeof M.env_names, "%s%s%s", ea && *ea ? "DM_VK_B10_AS_RGBA16" : "", ea && *ea && eb && *eb ? "," : "", eb && *eb ? "DM_VK_B10_NOCOMPRESS" : "");
    route_set(ea, eb, others);
    if (M.on && M.route != M.want) MWLOG("env.txt sets%s%s: this start runs %s, not route %s%s", ea && *ea ? " DM_VK_B10_AS_RGBA16" : "", eb && *eb ? " DM_VK_B10_NOCOMPRESS" : "",
                                         mw_route_name(M.route), mw_route_name(M.want), M.record ? " (its verdict is kept for that route)" : " (its verdict is logged, not kept)");
    if (M.on && others) MWLOG("env.txt also sets other white-screen tests (%s): a white or broken verdict is kept, a fine one is not, nor a start without a verdict, and no start marker is left", M.others);
    if (M.on) {
        M.check = M.plan_check;
        int mk = M.record_fine && M.route == M.want && M.plan_check == MW_CHECK_FULL && M.route == MW_ROUTE_B ? MW_ROUTE_B : 0;
        if (M.check) {   // the compute pass first, under the marker's own stage (a driver that crashes making it is not taken for the route closing the game)
            mw_marker_set(&M.st, mk, MW_STAGE_DETECTOR);
            if ((reset || memcmp(&was, &M.st, sizeof was)) && M.path[0]) { mw_save(); was = M.st; reset = 0; }
            if (!gpu_init()) { M.check = MW_CHECK_NONE; mk = 0; }
        }
        mw_marker_set(&M.st, mk, MW_STAGE_LOADING); M.marker = mk != 0;
        if ((reset || memcmp(&was, &M.st, sizeof was)) && M.path[0]) mw_save();
        if (mk) MWLOG("start marker: route %s in the state file until 20 s of play on it or its first sample read back", mw_route_name(mk));
    }
    if (M.on || M.route) MWLOG("check %s (%s), route %s, state file %s", M.check ? "on" : "off",
                               M.on == 2 ? (M.sim ? "DM_MALI_WHITE_SIM: every sample counts as white" : "DM_MALI_LADDER=1") : M.on ? "Arm's own driver" : "-", mw_route_name(M.route), M.path[0] ? M.path : "none");
}
int nr_mw_route_b(void) { mw_init(); return (M.route & MW_ROUTE_B) != 0; }

// nr_exec.c pass_end_ / gr_vk.c gr_vk_pass_end: a pass's colour targets; an R11G11B10F one wide enough (single-sampled, readable) is a candidate for the frame's lit target
void nr_mw_pass_end(struct nr_img *const ax[9], const uint32_t cfmt[8], uint32_t draws) {
    if (!M.init) mw_init();
    if (M.check == MW_CHECK_NONE) return;
    pthread_mutex_lock(&M.mu);
    M.fdraws += draws;
    nr_img *best = NULL;
    for (int i = 0; i < 8; i++) { nr_img *x = ax[i];
        if (!x || !x->img || cfmt[i] != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || x->fmt != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || x->samples != 1 || x->is3d
            || !(x->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || x->w < (uint32_t)M.rules.min_w) continue;
        if (!best || (uint64_t)x->w * x->h > (uint64_t)best->w * best->h) best = x; }
    if (best && draws) {
        mw_cand *c = NULL; for (int i = 0; i < M.ncand; i++) if (M.cand[i].img == best->img) c = &M.cand[i];
        if (!c) {
            if (M.ncand == MW_CAND) { int k = 0; for (int i = 1; i < MW_CAND; i++) if (M.cand[i].draws < M.cand[k].draws) k = i;   // (full: the one with the fewest draws goes)
                if (M.cand[k].draws < draws) c = &M.cand[k]; }
            else c = &M.cand[M.ncand++];
            if (c) { c->img = best->img; c->fmt = best->fmt; c->w = best->w; c->h = best->h; c->draws = 0; } }
        if (c) c->draws += draws; }
    pthread_mutex_unlock(&M.mu);
}

static int gpu_init(void) {
    if (M.gpu) return M.gpu > 0;
    M.gpu = -1;
    char mk[1200]; int have_mk = mw_gpu_mark(mk, sizeof mk); const char *le = getenv("DM_MALI_LADDER");
    if (have_mk) { FILE *f = fopen(mk, "r"); if (f) { fclose(f); if (!(le && atoi(le) > 0)) { MWLOG("[RED] the check's compute shader closed the game on this driver at an earlier start: no check (DM_MALI_LADDER=1 tries again)"); M.check = MW_CHECK_NONE; return 0; } } }
    if (have_mk) { FILE *f = fopen(mk, "w"); if (f) { fputs("making the white-screen check's compute shader; if this file is still here the driver crashed doing so, and later starts go without the check\n", f); fclose(f); } }
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof mali_white_comp_spv, .pCode = mali_white_comp_spv };
    VkDescriptorSetLayoutBinding lb[3] = { { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }, { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
                                           { 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb };
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, MW_PC * 4 };
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * MW_SLOTS }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MW_SLOTS } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = MW_SLOTS, .poolSizeCount = 2, .pPoolSizes = ps };
    VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = N.qf };
    if (nrv.vkCreateShaderModule(N.dev, &mi, NULL, &M.sm) || nrv.vkCreateDescriptorSetLayout(N.dev, &li, NULL, &M.dsl) || nrv.vkCreateDescriptorPool(N.dev, &dpi, NULL, &M.dp)
        || nrv.vkCreateCommandPool(N.dev, &cpi, NULL, &M.cp)) goto fail;
    { VkPipelineLayoutCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &M.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
      if (nrv.vkCreatePipelineLayout(N.dev, &pi, NULL, &M.pl)) goto fail;
      VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = M.sm, .pName = "main" }, .layout = M.pl };
      if (nrv.vkCreateComputePipelines(N.dev, VK_NULL_HANDLE, 1, &ci, NULL, &M.cs)) goto fail; }
    { VkDescriptorSetLayout l[MW_SLOTS]; VkDescriptorSet ds[MW_SLOTS]; VkCommandBuffer cbs[MW_SLOTS];
      for (int i = 0; i < MW_SLOTS; i++) l[i] = M.dsl;
      VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = M.dp, .descriptorSetCount = MW_SLOTS, .pSetLayouts = l };
      VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = M.cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = MW_SLOTS };
      if (nrv.vkAllocateDescriptorSets(N.dev, &ai, ds) || nrv.vkAllocateCommandBuffers(N.dev, &cai, cbs)) goto fail;
      VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      for (int i = 0; i < MW_SLOTS; i++) { M.slot[i].ds = ds[i]; M.slot[i].cb = cbs[i]; if (nrv.vkCreateFence(N.dev, &fi, NULL, &M.slot[i].f)) goto fail; } }
    { VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)MW_SLOTS * MW_WORDS * 4, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
      if (nrv.vkCreateBuffer(N.dev, &bi, NULL, &M.buf)) goto fail;
      VkMemoryRequirements rq; nrv.vkGetBufferMemoryRequirements(N.dev, M.buf, &rq);
      uint32_t mt = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT); if (mt == ~0u) goto fail;
      VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = mt };
      void *p = NULL;
      if (nrv.vkAllocateMemory(N.dev, &mai, NULL, &M.bm) || nrv.vkBindBufferMemory(N.dev, M.buf, M.bm, 0) || nrv.vkMapMemory(N.dev, M.bm, 0, VK_WHOLE_SIZE, 0, &p) || !p) goto fail;
      M.map = (const uint32_t *)p; }
    M.gpu = 1;
    if (have_mk) remove(mk);
    MWLOG("the check's compute pass made");
    return 1;
fail:
    if (have_mk) remove(mk);
    MWLOG("[RED] the check's compute pass could not be made: no check this start");
    M.check = MW_CHECK_NONE;
    return 0;
}

static VkImageView view_of(VkImage img, VkFormat fmt) {
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v = VK_NULL_HANDLE; return nrv.vkCreateImageView(N.dev, &vi, NULL, &v) ? VK_NULL_HANDLE : v;
}
// the picture shown can be judged white: a normalised format (its white is 1.0) the shaders can read, as the older engine's mw_shown_ok
static int shown_ok(const nr_img *x) {
    if (!x || !x->img || x->samples != 1 || x->is3d || !(x->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(x->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || !x->w || !x->h) return 0;
    switch (x->fmt) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: return 1;
    default: return 0; }
}
static void slot_free(int k) {
    if (M.slot[k].v) nrv.vkDestroyImageView(N.dev, M.slot[k].v, NULL);
    if (M.slot[k].sv) nrv.vkDestroyImageView(N.dev, M.slot[k].sv, NULL);
    M.slot[k].v = M.slot[k].sv = VK_NULL_HANDLE; M.slot[k].busy = 0;
}
// one sample: the lit target c (whole) and the picture shown (its crop), after everything submitted so far (a full barrier first); read at a later present
static int sample(const mw_cand *c, uint64_t fd, const nr_img *shown, const int32_t sr[4]) {
    int k = -1; for (int i = 0; i < MW_SLOTS && k < 0; i++) if (!M.slot[i].busy) k = i;
    if (k < 0 || !gpu_init()) return 0;
    VkImageView v = view_of(c->img, c->fmt); if (!v) { NRED_ONCE(901, "[mali-white] no view of the lit target to check: not sampled"); return 0; }
    VkImageView sv = shown ? view_of(shown->img, shown->fmt) : VK_NULL_HANDLE;
    VkDescriptorImageInfo ii[2] = { { VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL }, { VK_NULL_HANDLE, sv ? sv : v, VK_IMAGE_LAYOUT_GENERAL } };   // (nr keeps its images in GENERAL)
    VkDescriptorBufferInfo bi = { M.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wd[3] = { { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = M.slot[k].ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &ii[0] },
                                   { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = M.slot[k].ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi },
                                   { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = M.slot[k].ds, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &ii[1] } };
    nrv.vkUpdateDescriptorSets(N.dev, 3, wd, 0, NULL);
    VkCommandBuffer cb = M.slot[k].cb;
    VkCommandBufferBeginInfo bgi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (nrv.vkBeginCommandBuffer(cb, &bgi)) goto fail;
    nr_barrier_all(cb);
    nrv.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, M.cs);
    nrv.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, M.pl, 0, 1, &M.slot[k].ds, 0, NULL);
    uint32_t pc[MW_PC] = { 0, 0, c->w, c->h, (uint32_t)(k * MW_WORDS), mw_float_bits((float)M.rules.level), mw_float_bits((float)M.rules.level_low), MW_DARK_BITS,
                           sv ? (uint32_t)sr[0] : 0, sv ? (uint32_t)sr[1] : 0, sv ? (uint32_t)sr[2] : 0, sv ? (uint32_t)sr[3] : 0, MW_SHOWN_BITS };
    nrv.vkCmdPushConstants(cb, M.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    nrv.vkCmdDispatch(cb, 1, MW_GY, 2);
    { VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
      nrv.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL); }
    if (nrv.vkEndCommandBuffer(cb)) goto fail;
    nrv.vkResetFences(N.dev, 1, &M.slot[k].f);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    pthread_mutex_lock(&g_nr_qmu); VkResult r = nrv.vkQueueSubmit(N.q, 1, &si, M.slot[k].f); pthread_mutex_unlock(&g_nr_qmu);
    if (r) { MWLOG("[RED] the check's submission failed (%d): the check stops", (int)r); M.check = MW_CHECK_NONE; goto fail; }
    M.slot[k].v = v; M.slot[k].sv = sv; M.slot[k].busy = 1; M.slot[k].shown = sv != VK_NULL_HANDLE; M.slot[k].present = M.presents;
    M.slot[k].draws = c->draws; M.slot[k].fdraws = fd; M.slot[k].w = c->w; M.slot[k].h = c->h; M.slot[k].t_ms = (int64_t)(mono_ns() / 1000000ull);
    return 1;
fail:
    nrv.vkDestroyImageView(N.dev, v, NULL); if (sv) nrv.vkDestroyImageView(N.dev, sv, NULL);
    return 0;
}
// the ladder moved by a failure (ev, mw_ladder_verdict's): logged, the state file written, the note over the game (MaliLadder.java's texts by key)
static void moved(int ev, int kept) {
    if (kept) { int saved = mw_save();
        const char *what = ev == MW_EV_RETRY ? "route B once more from the next start (it closed the game once)"
                         : ev == MW_EV_OFFER_PANVK ? "the fix did not take on this driver: no fix from the next start, not checked again; the app offers the PanVK driver at its next start"
                         : ev == MW_EV_EXHAUSTED ? "the fix did not take on this driver (the PanVK offer was made before)" : ev == MW_EV_TRY_B || ev == MW_EV_USE_B ? "route B from the next start" : "unchanged";
        MWLOG("ladder: %s (B %s; state file %s%s)", what, mw_res_name(M.st.res[MW_ROUTE_B]), M.path[0] ? M.path : "none: in memory only", M.path[0] && !saved ? ", NOT written" : ""); }
    const char *key = ev == MW_EV_OFFER_PANVK ? "mali-panvk" : !M.record || M.route != M.want ? "mali-env" : ev == MW_EV_RETRY ? "mali-retry" : NULL;
    if (!key) return;
    char k2[96]; if (!strcmp(key, "mali-env") && M.env_names[0]) { snprintf(k2, sizeof k2, "mali-env:%s", M.env_names); key = k2; }
    if (front_note) front_note(key);
    MWLOG("note over the game (%s): %s", front_note ? "shown" : "no screen here", key);
}
// a verdict (the judge's changed): FINE → counted by the ladder (kept after fine_starts starts), checked once a minute for the rest of the start; WHITE / BROKEN →
//   the ladder moves (when this start runs its route), the check stops
static void act(int v) {
    const mw_judge *j = &M.judge;
    if (v == MW_FINE) {
        M.check = MW_CHECK_RE;
        MWLOG("verdict after %d samples: route %s is FINE at this start (%d fine samples over %.0f s of play); checked once a minute for the rest of this start", j->samples,
              mw_route_name(M.route), j->fine_n, j->fine_ms / 1000.0);
        if (!M.record_fine) { MWLOG("this start runs %s%s: fine is not kept", mw_route_name(M.route), !M.record ? ", not the ladder's route" : " with other white-screen tests set in env.txt"); return; }
        int ev = mw_ladder_verdict(&M.st, &M.rules, M.route, MW_FINE), saved = mw_save();
        MWLOG("ladder: %s (state file %s%s)", ev == MW_EV_FINE_ONCE ? "fine at this start; the next start checks it again" : ev == MW_EV_FINE ? "route B kept as fine on this driver, re-checked in the next starts"
              : "route B was kept as fine already (a re-check start)", M.path[0] ? M.path : "none: in memory only", M.path[0] && !saved ? ", NOT written" : "");
        return; }
    M.check = MW_CHECK_NONE;
    MWLOG("[RED] verdict after %d samples: route %s is %s (rule %d)", j->samples, mw_route_name(M.route), v == MW_WHITE ? "WHITE" : "BROKEN", j->rule);
    int ev = MW_EV_NONE;
    if (M.record) ev = mw_ladder_verdict(&M.st, &M.rules, M.route, v);
    else MWLOG("this start runs %s (set in env.txt), not the ladder's route: the verdict is not kept", mw_route_name(M.route));
    moved(ev, M.record);
}
// a start that ends its check without a verdict (the cap): remembered for the route (undecided_starts such starts, or one mostly near black, make it broken); a
//   start spent mostly in bright scenes is not counted
static void undecided(void) {
    const mw_judge *j = &M.judge; int dark = mw_judge_mostly_empty(j), bright = !dark && mw_judge_mostly_bright(j);
    M.check = MW_CHECK_NONE;
    MWLOG("%d samples without a verdict (%s): the check stops for this start", j->samples, bright ? "mostly bright" : dark ? "mostly empty" : "undecided");
    if (bright) return;
    int ev = MW_EV_NONE, kept = 0;
    if (M.record_fine) { ev = mw_ladder_undecided(&M.st, &M.rules, M.route, dark); kept = 1; }
    else if (M.record && dark) { ev = mw_ladder_verdict(&M.st, &M.rules, M.route, MW_BROKEN); kept = 1; }
    if (!kept) MWLOG("this start runs %s outside the ladder: a start without a verdict is not counted", mw_route_name(M.route));
    else if (ev != MW_EV_NONE) { MWLOG("route %s is BROKEN: %s", mw_route_name(M.route), dark ? "its lit target was near black at most samples" : "no verdict at the starts it needed"); moved(ev, 1); }
    else { int saved = mw_save(); MWLOG("route %s: starts with no verdict %d of the %d that make it broken (state file %s%s)", mw_route_name(M.route), M.st.undecided[MW_ROUTE_B],
                                        M.rules.undecided_starts, M.path[0] ? M.path : "none: in memory only", M.path[0] && !saved ? ", NOT written" : ""); }
}
// finished samples (fence signalled; a slot still busy 6 presents on is waited for, its images are freed by nr_tex.c's grave 8 presents after they go)
static void poll(void) {
    for (int k = 0; k < MW_SLOTS; k++) { if (!M.slot[k].busy) continue;
        VkResult r = nrv.vkGetFenceStatus(N.dev, M.slot[k].f);
        if (r == VK_NOT_READY && M.presents - M.slot[k].present >= 6) r = nrv.vkWaitForFences(N.dev, 1, &M.slot[k].f, VK_TRUE, 2000000000ull);
        if (r != VK_SUCCESS) continue;
        const uint32_t *w = M.map + (size_t)k * MW_WORDS; uint32_t sat = 0, low = 0, dark = 0, inf = 0, nan = 0, sw = 0, mx = 0;
        for (int t = 0; t < MW_TEX; t++) { uint32_t f = w[2 * t]; sat += (f & 3) != 0; low += (f & 11) != 0; dark += (f & 16) != 0; inf += (f & 2) != 0; nan += (f & 4) != 0;
            if (w[2 * t + 1] > mx) mx = w[2 * t + 1]; }
        if (M.slot[k].shown) for (int t = 0; t < MW_TEX; t++) sw += (w[2 * (MW_TEX + t)] & 32) != 0;
        float fmx; memcpy(&fmx, &mx, 4);
        mw_obs o = { sat, nan, dark, MW_TEX, sw, M.slot[k].shown ? MW_TEX : 0 };
        if (M.sim) { o.sat = MW_TEX; o.nan = o.dark = 0; }   // (DM_MALI_WHITE_SIM: every sample counts as white)
        int before = M.judge.verdict, kind = mw_obs_kind(&M.rules, &o);
        int v = M.check != MW_CHECK_NONE || before == MW_FINE ? mw_judge_obs(&M.judge, &M.rules, &o, M.slot[k].t_ms) : before;
        M.nsamples++;
        if (M.marker) { M.marker = 0; mw_marker_clear(&M.st); mw_save(); MWLOG("route %s: the first sample came back (start marker cleared)", mw_route_name(M.route)); }
        if (M.nsamples <= 30 || v != before || kind == MW_K_WHITE || kind == MW_K_NAN || kind == MW_K_SHOWN)
            MWLOG("sample %d (present %llu, %ux%u, %llu of %llu draws): %u saturated, %u at %d+, %u near black, %u inf, %u NaN of %d texels, max %g; shown white %u of %d: %s%s",
                  M.nsamples, (unsigned long long)M.slot[k].present, M.slot[k].w, M.slot[k].h, (unsigned long long)M.slot[k].draws, (unsigned long long)M.slot[k].fdraws, sat, low,
                  M.rules.level_low, dark, inf, nan, MW_TEX, (double)fmx, sw, M.slot[k].shown ? MW_TEX : 0, mw_kind_name(kind), M.sim ? " (DM_MALI_WHITE_SIM: judged as white)" : "");
        slot_free(k);
        // a start that re-checks a route kept as fine: counted at its first sample
        if (M.plan_check == MW_CHECK_RE && !M.rechecked && M.record_fine && M.route == M.want && M.route == MW_ROUTE_B) {
            M.rechecked = 1; M.st.rechecks[MW_ROUTE_B]++; mw_save(); MWLOG("re-check start %d of %d on route B", M.st.rechecks[MW_ROUTE_B], M.rules.recheck_starts); }
        if (v != before) act(v);
        else if (mw_judge_capped(&M.judge, &M.rules) && M.check == MW_CHECK_FULL) undecided(); }
}
// the start marker at each present (lit: this frame drew lit_draws or more into a lit target): its stage becomes playing at the first lit frame, and it goes after
//   20 s of play from there (mark_n presents, or mark_min_n over mark_ms), or after mark_cap_ms with no lit frame
static void marker_tick(int lit) {
    if (!M.marker) return;
    uint64_t t = mono_ns(); const mw_rules *r = &M.rules;
    if (!M.first_ns) M.first_ns = t;
    if (!M.mark_ns && lit) { M.mark_ns = t;
        if (M.check && M.st.stage != MW_STAGE_PLAYING) { mw_marker_set(&M.st, M.st.started, MW_STAGE_PLAYING); mw_save();
            MWLOG("route %s: its first frame with a lit target, %.1f s into the start (start marker: playing)", mw_route_name(M.route), (t - M.first_ns) / 1e9); } }
    if (M.mark_ns) { uint64_t n = ++M.mark_n;
        if (n >= (uint64_t)r->mark_n || (n >= (uint64_t)r->mark_min_n && t - M.mark_ns >= (uint64_t)r->mark_ms * 1000000ull)) { M.marker = 0; mw_marker_clear(&M.st); mw_save();
            MWLOG("route %s: 20 s of play on it (%llu presents): start marker cleared", mw_route_name(M.route), (unsigned long long)n); } }
    else if (t - M.first_ns >= (uint64_t)r->mark_cap_ms * 1000000ull) { M.marker = 0; mw_marker_clear(&M.st); mw_save();
        MWLOG("route %s: no frame with a lit target in %.0f s of presents: start marker cleared", mw_route_name(M.route), (t - M.first_ns) / 1e9); }
}
// nr_api.c present_body / nr_golden.c nr_golden_frame_mark: the frame's end, its work submitted; shown: the picture handed to the present (crop: its part, NULL whole)
void nr_mw_frame(struct nr_img *shown, const int crop[4]) {
    if (!M.init) mw_init();
    if (!M.on) return;
    M.presents++;
    poll();
    pthread_mutex_lock(&M.mu);
    mw_cand best = { 0 }; for (int i = 0; i < M.ncand; i++) if (M.cand[i].draws > best.draws) best = M.cand[i];
    uint64_t fd = M.fdraws; M.ncand = 0; M.fdraws = 0;
    pthread_mutex_unlock(&M.mu);
    marker_tick(best.img && best.draws >= (uint64_t)M.rules.lit_draws);
    if (M.check == MW_CHECK_NONE || !best.img) return;
    uint64_t now = mono_ns(), every = (uint64_t)(M.check == MW_CHECK_RE ? M.rules.recheck_ms : M.rules.every_ms) * 1000000ull;
    if (M.last_ns && now - M.last_ns < every) return;
    int why = fd < (uint64_t)M.rules.min_draws ? 0 : best.draws < (uint64_t)M.rules.lit_draws ? 1 : -1;
    if (why >= 0) { if (M.nskip[why]++ < 3) MWLOG("frame not sampled: %s (%llu draws in the frame, %llu into the lit target %ux%u)", why ? "too few draws into the lit target" : "too few draws",
                                                     (unsigned long long)fd, (unsigned long long)best.draws, best.w, best.h); return; }
    int32_t sr[4] = { 0, 0, 0, 0 }; const nr_img *sx = shown_ok(shown) ? shown : NULL;
    if (sx) { sr[2] = (int32_t)sx->w; sr[3] = (int32_t)sx->h;
        if (crop && crop[2] > 0 && crop[3] > 0 && !sx->scaled) { sr[0] = crop[0]; sr[1] = crop[1]; sr[2] = crop[2]; sr[3] = crop[3]; } }
    if (sample(&best, fd, sx, sr)) M.last_ns = now;
}
