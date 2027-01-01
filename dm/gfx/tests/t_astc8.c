// ASTC textures in linear formats are decoded to 8 bits, not to 16-bit floats, on Arm's Mali (VK_EXT_astc_decode_mode; nr_core.c, nr_tex.c nr_view_get, DM_NR_ASTC_RGBA8): every view the renderer
//   makes is looked at on its way to the driver. The games' own ASTC in all footprints, BC7 (made into ASTC on a GPU without BC), sRGB views of linear images and the other way round, and formats
//   that are none of it. What is wanted follows from what the driver lists, not from what the renderer says; t_astc8.sh runs it on the simulated phones, under the validation layer
#include "../native/nr_tex.c"
#include <sys/mman.h>
uint32_t gr_za_unmapped; int rsel_native(void) { return 1; } int gr_pool_del_try(void) { return 1; } void gr_pool_del_end(void) {}
static int fails, g_made; static VkFormat g_mode, g_f; static PFN_vkCreateImageView R_cv; static uint8_t *g_mem; static size_t g_at;
static VKAPI_ATTR VkResult VKAPI_CALL w_cv(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v) {
    g_f = ci->format; g_mode = VK_FORMAT_UNDEFINED; g_made++; for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_ASTC_DECODE_MODE_EXT) g_mode = ((const VkImageViewASTCDecodeModeEXT *)s)->decodeMode; return R_cv(d, ci, a, v); }
static int g_want, n8, nplain;   // (g_want: this driver lists it, and the GPU or the switch asks for it)
static void view(nr_img *x, VkFormat f, const char *what) {
    g_made = 0; VkImageView v = nr_view_get(x, VK_IMAGE_VIEW_TYPE_2D, f, 0, 0, 0, 1, NULL, 0); if (!v || g_made != 1) { printf("FAIL: %s: no view (format %d on %d)\n", what, f, x->fmt); fails++; return; }
    int lin = g_f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && g_f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK && (g_f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) % 2 == 0; VkFormat want = lin && g_want ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_UNDEFINED;
    if (g_mode != want) { if (fails++ < 6) printf("FAIL: %s: a view in format %d decoded to %s\n", what, g_f, g_mode == VK_FORMAT_R8G8B8A8_UNORM ? "8 bits" : g_mode ? "another format" : "16-bit floats"); } else if (want) n8++; else nplain++;
}
static void tex(int fmt, const char *what) {
    static tex_t T[64]; static int n; tex_t *t = &T[n++]; memset(t, 0, sizeof *t); t->d.target = NVN_TEXTURE_TARGET_2D; t->d.format = fmt; t->d.width = t->d.height = 240; t->d.depth = 1; t->d.levels = 1; nvn_tex_layout(&t->d, &t->L); t->has_layout = 1;
    t->mem = g_mem + g_at; g_at += (t->L.size + 0xffff) & ~(size_t)0xffff; nr_img *x = nr_img_for(t); if (!x) { printf("FAIL: %s: no image\n", what); fails++; return; }
    view(x, 0, what); if (x->twin && x->twin != x->fmt) { char s[80]; snprintf(s, sizeof s, "%s, its twin", what); view(x, x->twin, s); }
}
int main(void) {
    nr_init(); if (!N.dev) return 2; g_mem = mmap(NULL, 32 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); nr_pool_add(g_mem, 32 << 20); R_cv = nrv.vkCreateImageView; nrv.vkCreateImageView = w_cv;
    uint32_t n = 0; nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &n, NULL); VkExtensionProperties *e = calloc(n + 1, sizeof *e); nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &n, e); int listed = 0; for (uint32_t i = 0; i < n; i++) listed |= !strcmp(e[i].extensionName, "VK_EXT_astc_decode_mode");
    const char *s = getenv("DM_NR_ASTC_RGBA8"); g_want = listed && (s && *s ? atoi(s) > 0 : N.props.vendorID == 0x13B5);
    if (!N.has_bc) nvn_fmt_vk_etc(1, 1);   // (as on the phones: BC becomes ETC2 / ASTC. The simulation takes both off, lavapipe has neither)
    static const char *const FP[14] = { "4x4", "5x4", "5x5", "6x5", "6x6", "8x5", "8x6", "8x8", "10x5", "10x6", "10x8", "10x10", "12x10", "12x12" };
    nr_sub_begin(); for (int k = 0; k < 28; k++) { char w[40]; snprintf(w, sizeof w, "ASTC %s%s", FP[k % 14], k < 14 ? "" : " sRGB"); tex(NVN_FORMAT_RGBA_ASTC_4x4 + k, w); }
    tex(NVN_FORMAT_BPTC_UNORM, "BC7"); tex(NVN_FORMAT_BPTC_UNORM_SRGB, "BC7 sRGB"); tex(NVN_FORMAT_RGBA_DXT5, "BC3"); tex(NVN_FORMAT_RGTC2_UNORM, "BC5"); tex(NVN_FORMAT_RGBA8, "RGBA8"); tex(NVN_FORMAT_RGBA8_SRGB, "RGBA8 sRGB"); tex(NVN_FORMAT_RGBA16F, "RGBA16F"); nr_sub_commit();
    printf("%s: the driver %s the decode mode; %d views decoded to 8 bits, %d as they are, %d wrong\n", N.props.deviceName, listed ? "lists" : "does not list", n8, nplain, fails); if (g_want && n8 < (N.has_bc ? 14 : 15)) { puts("FAIL: not every footprint was looked at"); fails++; }
    printf("SUMMARY: %s\n", fails ? "FAILED" : "all right"); fflush(stdout); _exit(fails != 0);
}
