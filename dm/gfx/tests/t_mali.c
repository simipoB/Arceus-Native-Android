// What the native renderer decides by the maker of the GPU and its driver, on lavapipe under another GPU's name (nr_test_gpu_ident, nr_quirk.c): how low the 3D's resolution may go on a Mali
//   (nr_tex.c mali_floor: 70 % on PanVK and on a phone that lost the GPU under it, none on Arm's own driver), its least
//   anisotropic filtering (nr_tex.c aniso_min, read off the sampler it makes) and its 16-bit fragment maths (nr_shader.c nr_fs_relaxed), at each quality tier and against the player's own values.
//   Each case is a process of its own.   bash t_mali.sh
#include "../native/nr_tex.c"
#include <sys/mman.h>
#include <sys/wait.h>
uint32_t gr_za_unmapped; int rsel_native(void) { return 1; } int gr_pool_del_try(void) { return 1; } void gr_pool_del_end(void) {}
#ifdef OLD
static int nr_fs_relaxed(void) { const char *e = getenv("DM_NR_FS_RELAXED"); return e ? atoi(e) : 0; }   // (before 12-31)
#else
int nr_fs_relaxed(void);
#endif
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
enum { ARM = 0x13B5, QCOM = 0x5143, SAMS = 0x144D, OWN = VK_DRIVER_ID_ARM_PROPRIETARY, PANVK = 20 /* VK_DRIVER_ID_MESA_PANVK */, QC = VK_DRIVER_ID_QUALCOMM_PROPRIETARY, XCL = VK_DRIVER_ID_SAMSUNG_PROPRIETARY };
#define TOP "DM_NR_RES_MIN=0.5", "DM_NR_ANISO_MIN=8", "DM_NR_ANISO_MIN_AUTO=8", "DM_NR_FS_RELAXED_MALI=2"   // (as quality_tier.h's tiers leave them; the floor of the lowest one)
#define MID "DM_NR_RES_MIN=0.6", "DM_NR_ANISO_MIN=4", "DM_NR_ANISO_MIN_AUTO=4", "DM_NR_FS_RELAXED=2"
#define LOW "DM_NR_RES_MIN=0.5", "DM_NR_ANISO_MIN=2", "DM_NR_ANISO_MIN_AUTO=2", "DM_NR_FS_RELAXED=2"
static const struct kase { const char *name; uint32_t vendor; int driver; const char *env[8]; float floor, held, aniso; int bits; } K[] = {   // floor: the automatic scale's; held: what a percentage of 50 becomes; bits: the 16-bit level
    { "Arm's own driver, top", ARM, OWN, { TOP }, 0.5f, 0.5f, 4, 2 },
    { "Arm's own driver, mid", ARM, OWN, { MID }, 0.6f, 0.5f, 2, 2 },
    { "Arm's own driver, low", ARM, OWN, { LOW }, 0.5f, 0.5f, 2, 2 },
    { "PanVK, top", ARM, PANVK, { TOP }, 0.7f, 0.7f, 4, 2 },
    { "a Mali that lost the GPU under 70 %", ARM, OWN, { LOW, "DM_NR_RES_MALI_MIN=0.7" }, 0.7f, 0.7f, 2, 2 },
    { "PanVK, the player's own floor", ARM, PANVK, { LOW, "DM_NR_RES_MALI_MIN=0.25" }, 0.5f, 0.5f, 2, 2 },
    { "a Mali that lost the GPU under 70 %, 40 % fixed in env.txt", ARM, OWN, { "DM_NR_RES_SCALE=0.4", "DM_NR_RES_MALI_MIN=0.7" }, 0.7f, 0.7f, 1, 0 },
    { "a Mali, the player's 8x and 32-bit maths", ARM, OWN, { "DM_NR_RES_MIN=0.5", "DM_NR_ANISO_MIN=8", "DM_NR_FS_RELAXED=0", "DM_NR_FS_RELAXED_MALI=2" }, 0.5f, 0.5f, 8, 0 },
    { "a Mali, 16x in place of the tier's", ARM, OWN, { "DM_NR_RES_MIN=0.5", "DM_NR_ANISO_MIN=16", "DM_NR_ANISO_MIN_AUTO=8", "DM_VK_MAX_ANISO=16" }, 0.5f, 0.5f, 16, 0 },
    { "a Mali without a tier (DM_QUALITY_TIER=0)", ARM, OWN, { "DM_NR_RES_MIN=0.5" }, 0.5f, 0.5f, 1, 0 },
    { "an Adreno, top", QCOM, QC, { TOP, "DM_NR_RES_MALI_MIN=0.7" }, 0.5f, 0.5f, 8, 0 },
    { "an Adreno, mid", QCOM, QC, { MID }, 0.6f, 0.5f, 4, 2 },
    { "an Xclipse, top", SAMS, XCL, { TOP }, 0.5f, 0.5f, 8, 0 },
};
static const struct kase *k;
void nr_test_gpu_ident(VkPhysicalDeviceProperties *p, int *driver_id, char *info, size_t n) { (void)info; (void)n; p->vendorID = k->vendor; *driver_id = k->driver;
    snprintf(p->deviceName, sizeof p->deviceName, "%s", k->vendor == ARM ? "Mali-G610 MC6" : k->vendor == SAMS ? "Samsung Xclipse 940" : "Adreno (TM) 840"); }
static PFN_vkGetPhysicalDeviceProperties2 props2; static PFN_vkCreateSampler mksamp; static float got_aniso;
static void VKAPI_PTR my_props2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) {   // (nr_arm_own_driver asks the device itself)
    props2(pd, p); for (VkBaseOutStructure *s = p->pNext; s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) ((VkPhysicalDeviceDriverProperties *)s)->driverID = (VkDriverId)k->driver; }
static VkResult VKAPI_PTR my_samp(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *s) { got_aniso = ci->anisotropyEnable ? ci->maxAnisotropy : 1; return mksamp(d, ci, a, s); }
static void frames(int n) { for (int i = 0; i < n; i++) { nr_sub_begin(); nr_sub_commit(); nr_res_frame(); usleep(4000); } }
static float aniso_of(int minf, int cmp, float lod_max, float game) { samp_par p; memset(&p, 0, sizeof p); p.magf = 1; p.minf = (uint8_t)minf; p.cmp_mode = (uint8_t)cmp; p.cmp_func = 4; p.lod_max = lod_max; p.aniso = game; got_aniso = -1; samp_make(&p, 0); return got_aniso; }
static int one(void) {
    setenv("DM_NR_RES_SCALE", "auto", 1); for (int i = 0; i < 8 && k->env[i]; i++) putenv((char *)k->env[i]);
    nr_init(); if (!N.dev) { puts("FAIL: no device"); return 1; } props2 = nrv.vkGetPhysicalDeviceProperties2; nrv.vkGetPhysicalDeviceProperties2 = my_props2; mksamp = nrv.vkCreateSampler; nrv.vkCreateSampler = my_samp;
    uint8_t *p = mmap(NULL, 16 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); nr_pool_add(p, 16 << 20);
    tex_t t; memset(&t, 0, sizeof t); t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = NVN_FORMAT_RGBA8; t.d.width = 1920; t.d.height = 1080; t.d.depth = 1; t.d.levels = 1; t.mem = p; t.L.size = 1920 * 1080 * 4;
    nr_img *x = nr_img_for(&t); if (!x) { puts("FAIL: no image"); return 1; }
    CHECK(fabsf(nr_res_floor() - k->floor) < 0.001f, "%s: the automatic scale stops at %.0f %%", k->name, nr_res_floor() * 100);
    float cap = k->aniso > 8 ? 16 : 8, mip = aniso_of(5, 0, 15, 1), more = aniso_of(5, 0, 15, 16), cmp = aniso_of(5, 1, 15, 1), flat = aniso_of(1, 0, 0, 1);
    CHECK(mip == k->aniso && more == cap && cmp == 1 && flat == 1, "%s: at least %gx filtering (the game's own 16x: %gx; a shadow map %gx, no mip levels %gx)", k->name, mip, more, cmp, flat);
    int bits = nr_fs_relaxed(); CHECK(bits == k->bits, "%s: 16-bit fragment maths at level %d", k->name, bits);
    nr_res_auto(0); nr_res_host(0.5f); frames(60); x = nr_img_for(&t); CHECK(fabsf(nr_res_scale() - k->held) < 0.001f && x->w == (unsigned)(1920 * k->held + 0.5f), "%s: a held 50 %% is drawn at %.0f %%, %ux%u", k->name, nr_res_scale() * 100, x->w, x->h);
    nr_res_host(1); frames(60); CHECK(nr_res_scale() > 0.99f, "%s: 100 %% again", k->name);
    fflush(stdout); return fails != 0;
}
int main(void) {
    int bad = 0; for (k = K; k < K + sizeof K / sizeof *K; k++) { fflush(stdout); pid_t p = fork(); if (!p) _exit(one()); int st = 0; waitpid(p, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st)) { bad++; if (!WIFEXITED(st)) printf("FAIL: %s: ended by signal %d\n", k->name, WTERMSIG(st)); } }
    printf("SUMMARY: %d of %d cases right\n", (int)(sizeof K / sizeof *K) - bad, (int)(sizeof K / sizeof *K)); return bad != 0;
}
