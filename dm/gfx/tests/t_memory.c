// GPU memory counted and given back (native/nr_memory.c, nr_core.c's pool counts, nr_tex.c nr_img_drop_ahead), run for real on lavapipe with nr_tex.c itself:
//   - the total follows every allocation and free, from several threads too,
//   - a render-target pool gets no GPU memory, an ordinary one does; a pool counts as read once something asks for a buffer in it, a membership check is no read,
//   - short of memory: the textures uploaded ahead and not drawn go, the drawn ones and one still being uploaded stay, a registration forgets its image, the next use makes it again,
//   - the submissions' scratch: pieces of 8 MB, a burst's go back; DM_NR_SCRATCH_KEEP=1: 32 MB, all kept,
//   - at most every 10 s; not while another thread records (asked again next frame); DM_NR_MEM_PRESSURE=0: nothing,
//   - a GPU without BC that decodes (decode, as PowerVR does): textures uploaded ahead counted at what their images take, in the budget and in the batch; packed
//     (DM_NR_PRE_REAL=0): at the game's bytes; phone: as this GPU does by itself (BC sampled or transcoded: the game's bytes), also for run_simdev.sh.          t_memory.sh
#include "../native/nr_tex.c"
#include <sys/mman.h>
uint32_t gr_za_unmapped;
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); puts(""); fflush(stdout); fails += !ok_; } while (0)
int nr_pool_bare(const void *mem, uint64_t size, int flags); void nr_pool_flags(const void *mem, int flags);
static int g_native = 1, g_busy, g_taken; int rsel_native(void) { return g_native; }
int gr_pool_del_try(void) { if (g_busy) return 0; g_taken++; return 1; }
void gr_pool_del_end(void) { g_taken--; }
static uint8_t *pages(size_t n) { return mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }
static uint64_t live(void) { return nr_memory_live(NULL, NULL); }
static void *hammer(void *u) { (void)u; for (int i = 0; i < 400; i++) { VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 4096u * (1 + i % 7) }; VkDeviceMemory m; if (!nrv.vkAllocateMemory(N.dev, &ai, NULL, &m)) nrv.vkFreeMemory(N.dev, m, NULL); } return NULL; }
static tex_t tex(uint8_t *p, int w) { tex_t t; memset(&t, 0, sizeof t); t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = NVN_FORMAT_RGBA8; t.d.width = t.d.height = w; t.d.depth = 1; t.d.levels = 1; t.mem = p; t.L.size = (uint64_t)w * w * 4; return t; }
static nr_img *ahead(const tex_t *t) { nr_img *x = nr_img_for(t); if (!x) return NULL; x->uploaded = 1; x->pre_bytes = t->L.size; __atomic_add_fetch(&g_pre_unused, t->L.size, __ATOMIC_RELAXED); return x; }
static int known(const uint8_t *p) { for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->mem == p) return 1; return 0; }
static int keep(void) {   // DM_NR_SCRATCH_KEEP=1: as it was
    VkBuffer ab; VkDeviceSize ao; for (int i = 0; i < 8; i++) { nr_sub_begin(); nr_arena(1000, 16, &ab, &ao); nr_sub_commit(); } uint64_t s0 = g_nr_scratch; CHECK(s0 == 4u * (32u << 20), "DM_NR_SCRATCH_KEEP=1: four slots hold 32 MB each (%.0f MB)", s0 / 1048576.0);
    for (int i = 0; i < 4; i++) { nr_sub_begin(); for (int j = 0; j < 3; j++) nr_arena(15 << 20, 16, &ab, &ao); nr_sub_commit(); } uint64_t s1 = g_nr_scratch; for (int i = 0; i < 1000; i++) { nr_sub_begin(); nr_sub_commit(); }
    CHECK(s1 > s0 && g_nr_scratch == s1, "a burst takes more and keeps it (%.0f MB)", s1 / 1048576.0); printf("%s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
#define LD(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)   // (the worker's counters)
static _Atomic uint64_t g_most; static uint64_t g_handed; static PFN_vkQueueSubmit R_qs;   // (the staging at each submission: the worker alone submits here)
static VKAPI_ATTR VkResult VKAPI_CALL w_qs(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { if (g_nr_stage > g_most) g_most = g_nr_stage; return R_qs(q, n, s, f); }
static int settled(void) { for (int i = 0; i < 8000; i++) { if (LD(g_pre_done) + LD(g_pre_full) + LD(g_pre_skip) + LD(g_pre_gone) + LD(g_pre_big) + LD(g_pre_qfull) == g_handed) return 1; usleep(5000); } return 0; }
static nr_img *img_at(const uint8_t *p) { nr_img *r = NULL; pthread_mutex_lock(&g_tmu); for (int h = 0; h < IMG_HASH; h++) for (nr_img *x = g_imgs[h]; x; x = x->next) if (x->mem == p) r = x; pthread_mutex_unlock(&g_tmu); return r; }
static tex_t packaged(uint8_t *p, int f, int w, int h) { tex_t t; memset(&t, 0, sizeof t); t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = f; t.d.width = w; t.d.height = h; t.d.depth = 1; t.d.levels = 1; nvn_tex_layout(&t.d, &t.L); t.mem = p; t.has_layout = 1; return t; }
static int decode(const char *how) {
    int packed = !strcmp(how, "packed"), dec1 = nvn_fmt_vk_decode(NVN_FORMAT_RGBA_DXT1) && !nvn_fmt_vk_transcode(NVN_FORMAT_RGBA_DXT1); enum { NF = 7, NT = 64, POOL = 48 << 20 }; const double M = 1048576.0;
    static const int F[NF] = { NVN_FORMAT_RGBA_DXT1, NVN_FORMAT_RGBA_DXT5, NVN_FORMAT_RGTC1_UNORM, NVN_FORMAT_RGTC2_UNORM, NVN_FORMAT_BPTC_UNORM, NVN_FORMAT_BPTC_UFLOAT, NVN_FORMAT_RGBA8 };
    uint8_t *m = pages(POOL); nr_pool_add(m, POOL); size_t at = 0; static tex_t t[NF], u[NT]; uint64_t sum = 0; R_qs = nrv.vkQueueSubmit; nrv.vkQueueSubmit = w_qs;
    for (int i = 0; i < NF; i++) { t[i] = packaged(m + at, F[i], 256, 256); at += (t[i].L.size + 0xffff) & ~(size_t)0xffff; g_handed++; nr_tex_preupload(&t[i]); }
    CHECK(settled() && LD(g_pre_done) == NF, "%s: a texture of each kind uploaded ahead", how);
    for (int i = 0; i < NF; i++) { nr_img *x = img_at(t[i].mem); if (!x) { CHECK(0, "format %#x: no image", F[i]); continue; } int dec = nvn_fmt_vk_decode(F[i]) && !nvn_fmt_vk_transcode(F[i]); uint64_t want = dec && !packed ? x->bytes : t[i].L.size; sum += want;
        CHECK(x->pre_bytes == want, "format %#x %s: the game's %llu KB, its image %llu KB, counted %llu KB", F[i], dec ? "decoded" : nvn_fmt_vk_transcode(F[i]) ? "transcoded" : "as it is", (unsigned long long)t[i].L.size >> 10, (unsigned long long)x->bytes >> 10, (unsigned long long)x->pre_bytes >> 10); }
    CHECK(LD(g_pre_unused) == sum, "%.2f MB not drawn yet", LD(g_pre_unused) / M); for (int i = 0; i < NF; i++) nr_img_ready(img_at(t[i].mem), &t[i]); CHECK(!LD(g_pre_unused), "all drawn: none");
    {   // a texture the game initializes again and again before it draws it (a pool used anew): one image, counted once. Until 12-31 each time was counted, and the budget filled up for good
        for (int k = 0; k < 40; k++) { nr_tex_init(&t[6]); g_handed++; nr_tex_preupload(&t[6]); if (!settled()) break; } nr_img *x = img_at(t[6].mem); CHECK(x && x->pre_bytes == t[6].L.size && LD(g_pre_unused) == x->pre_bytes && !LD(g_pre_full), "made again 40 times before its first draw: %.2f MB counted for its %.2f", LD(g_pre_unused) / M, t[6].L.size / M);
        nr_img_ready(x, &t[6]); CHECK(!LD(g_pre_unused), "drawn: none"); }
    // 64 BC1 textures of 2 MB decoded, 256 KB packed, handed over at once; the budget is 64 MB
    g_most = 0; pthread_mutex_lock(&g_pre_mu); for (int i = 0; i < NT; i++) { u[i] = packaged(m + at, NVN_FORMAT_RGBA_DXT1, 1024, 512); at += (u[i].L.size + 0xffff) & ~(size_t)0xffff; g_preq[g_pre_head++ % PRE_N] = u[i]; } g_handed += NT; pthread_cond_signal(&g_pre_qcv); pthread_mutex_unlock(&g_pre_mu);
    CHECK(settled(), "64 of BC1"); uint64_t real = 0; int nu = 0; for (int i = 0; i < NT; i++) { nr_img *x = img_at(u[i].mem); if (x && x->pre_bytes) { real += x->bytes; nu++; } }
    if (packed || !dec1) CHECK(nu == NT && LD(g_pre_unused) == NT * u[0].L.size, "all %d ahead, counted %.0f MB (their images %.0f)", nu, LD(g_pre_unused) / M, real / M);
    else { CHECK(nu >= 28 && nu < NT && LD(g_pre_full) == (uint64_t)(NT - nu), "%d ahead, %llu over the budget of 64 MB", nu, (unsigned long long)LD(g_pre_full)); CHECK(LD(g_pre_unused) == real && real <= (64u << 20) + nr_upload_split_bytes(), "counted %.0f MB, their images %.0f MB (asked per batch: at most one batch over)", LD(g_pre_unused) / M, real / M); }
    if (dec1 && !nr_bc_gpu_on()) CHECK(packed ? g_most >= 96u << 20 : g_most <= 32u << 20, "at most %.0f MB of staging at a time", g_most / M);
    printf("SUMMARY: %s\n", fails ? "FAILED" : "all right"); return fails != 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && (!strcmp(argv[1], "decode") || !strcmp(argv[1], "packed") || !strcmp(argv[1], "phone"))) {
        setenv("DM_NR_PREUPLOAD_MB", "64", 1); setenv("DM_NR_PREUPLOAD_BIG_MS", "0", 1); setenv("DM_NR_PREUPLOAD_PLAY_MS", "0", 1);   // (a busy PC converts slower than 30 ms a texture: only the budget is judged here)
        if (strcmp(argv[1], "phone")) { setenv("DM_VK_NO_BC", "1", 1); setenv("DM_NR_BC_GPU", "0", 1); setenv("DM_VK_BC_TRANSCODE", "off", 1); } if (!strcmp(argv[1], "packed")) setenv("DM_NR_PRE_REAL", "0", 1);
        nr_init(); return N.dev ? decode(argv[1]) : 2; }
    if (argc > 1 && !strcmp(argv[1], "keep")) { setenv("DM_NR_SCRATCH_KEEP", "1", 1); nr_init(); return N.dev ? keep() : 2; }
    int off = argc > 1 && !strcmp(argv[1], "off"); if (off) setenv("DM_NR_MEM_PRESSURE", "0", 1);
    nr_init(); if (!N.dev) { puts("no device"); return 2; }
    uint64_t l0 = live(); CHECK(l0 > 0, "allocations of the start counted (%.1f MB)", l0 / 1048576.0);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 5 << 20 }; VkDeviceMemory m; nrv.vkAllocateMemory(N.dev, &ai, NULL, &m);
    CHECK(live() == l0 + (5 << 20), "5 MB more"); nrv.vkFreeMemory(N.dev, m, NULL); nrv.vkFreeMemory(N.dev, VK_NULL_HANDLE, NULL); CHECK(live() == l0, "and back");
    pthread_t th[4]; for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, hammer, NULL); for (int i = 0; i < 4; i++) pthread_join(th[i], NULL); CHECK(live() == l0, "4 threads at once: back to the same total");
    enum { P = 4 << 20 }; uint8_t *a = pages(P), *b = pages(P), *c = pages(P); nr_pool_stat s;
    l0 = live(); CHECK(nr_pool_bare(a, P, 0xa1) == 1 && live() == l0, "a render-target pool (0xa1): no GPU memory"); CHECK(!nr_pool_bare(b, P, 0x144) && !nr_pool_bare(b, P, 0x281), "an ordinary one and a virtual one are not left bare");
    g_native = 0; CHECK(!nr_pool_bare(c, P, 0xa1), "the older renderer drawing: every pool backed"); g_native = 1;
    nr_pool_add(b, P); nr_pool_flags(b, 0x144); nr_pool_stats(&s); CHECK(s.n == 1 && s.live == P && s.nunread == 1 && s.unread == P && s.big_flags == 0x144 && s.nbare == 1 && s.bare == P, "one pool of 4 MB never read, one bare");
    VkDeviceSize left = 0; CHECK(nr_pool_has((uint64_t)(uintptr_t)b + 4096, &left) && left == P - 4096 && !nr_pool_has((uint64_t)(uintptr_t)a, NULL), "the membership check"); nr_pool_stats(&s); CHECK(s.nunread == 1, "is no read");
    VkBuffer vb; VkDeviceSize vo; CHECK(nr_pool_buf((uint64_t)(uintptr_t)b, &vb, &vo, NULL) && !nr_pool_buf((uint64_t)(uintptr_t)a, &vb, &vo, NULL), "a buffer in the ordinary pool, none in the bare one"); nr_pool_stats(&s); CHECK(!s.nunread, "now it is read");
    tex_t t[4]; for (int i = 0; i < 4; i++) t[i] = tex(b + i * (P / 4), 256); nr_img *x0 = ahead(&t[0]), *x1 = ahead(&t[1]), *x2 = ahead(&t[2]), *x3 = nr_img_for(&t[3]);
    CHECK(x0 && x1 && x2 && x3, "four textures"); if (!x0 || !x1 || !x2 || !x3) return 1; x3->uploaded = 1; x1->pre = 1;   // (0, 2 waiting for their first draw, 1 in the worker's batch, 3 drawn)
    nr_reg_tex(7, &t[0], NULL); CHECK(nr_tex_img(7) == x0 && nr_tex_img(7) == x0 && g_treg[7].x == x0, "registered as 7, and bound");
    uint64_t all, tgt, ah; nr_img_stats(&all, &tgt, &ah); CHECK(ah == 3 * t[0].L.size && all >= 4 * t[0].L.size && !tgt, "counts: %.2f MB, %.2f MB ahead", all / 1048576.0, ah / 1048576.0);
    nr_memory_frame(); CHECK(known(t[0].mem), "nobody asked: nothing goes");
    g_busy = 1; nr_mem_pressure(1); nr_memory_frame(); CHECK(known(t[0].mem) && known(t[2].mem) && !nr_memory_short(), "another thread records: not now"); g_busy = 0; nr_memory_frame();
    if (off) { CHECK(known(t[0].mem) && known(t[2].mem) && !nr_memory_short(), "DM_NR_MEM_PRESSURE=0: nothing goes"); printf("%s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0; }
    CHECK(!known(t[0].mem) && !known(t[2].mem), "the frame after: the two waiting ones went"); CHECK(known(t[1].mem) && known(t[3].mem), "the one being uploaded and the drawn one stayed"); CHECK(!g_treg[7].x, "the registration forgot its image");
    CHECK(!g_taken, "the lock given back"); uint64_t all2; nr_img_stats(&all2, &tgt, &ah); CHECK(all2 < all && ah == t[1].L.size, "counted off: %.2f MB, %.2f MB ahead", all2 / 1048576.0, ah / 1048576.0); CHECK(nr_memory_short(), "less uploaded ahead for a while");
    x1->pre = 0; nr_mem_pressure(2); nr_memory_frame(); CHECK(known(t[1].mem), "asked again within 10 s: nothing"); nr_img *z = nr_tex_img(7); CHECK(z && z == img_at(t[0].mem), "a bind of 7 now: an image of the list, not the freed one (the registration, and what the binds keep)");
    nr_img *y = nr_img_for(&t[0]); CHECK(y && !y->uploaded && !y->pre_bytes, "the next use makes it again, to be uploaded");
    // the submissions' scratch: small, a burst goes back, what the GPU still reads never does
    { VkBuffer ab; VkDeviceSize ao; uint64_t s0 = 0; for (int i = 0; i < 8; i++) { nr_sub_begin(); uint8_t *p = nr_arena(1000, 16, &ab, &ao); CHECK(i || p, "scratch"); nr_sub_commit(); } s0 = g_nr_scratch; CHECK(s0 == 4u * (8u << 20), "four slots hold 8 MB each (%.0f MB)", s0 / 1048576.0);
      VkBuffer dst; void *dm; VkDeviceMemory dmem; dst = nr_buf_make(4 << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &dm, &dmem); uint64_t l1 = live(); int wrong = 0;
      nr_memory_frame(); extern uint64_t g_nr_scratch_most; uint64_t f = 0;
      for (int i = 0; i < 1400; i++) { nr_sub_begin(); int k = i < 4 ? 12 : 1; for (int j = 0; j < k; j++) { uint32_t *p = nr_arena(k > 1 ? 3 << 20 : 4 << 20, 16, &ab, &ao); if (!p) { wrong++; break; } p[0] = p[1000] = (uint32_t)(i * 100 + j); if (j == k - 1) { VkBufferCopy c = { ao, 0, 4096 }; nrv.vkCmdCopyBuffer(g_nr_sub->cb, ab, dst, 1, &c); } }
          if (i == 3) CHECK(g_nr_scratch > 150u << 20, "a burst: %.0f MB", g_nr_scratch / 1048576.0); f = nr_sub_commit(); if (i % 50 == 0) { nr_wait(f, UINT64_MAX); wrong += ((uint32_t *)dm)[1000] != (uint32_t)(i * 100 + k - 1); } }
      nr_wait(f, UINT64_MAX); CHECK(!wrong, "every copy read its own scratch"); CHECK(g_nr_scratch <= s0 + (8u << 20) && live() <= l1 + (8u << 20), "the burst went back: %.0f MB, at most %.0f", g_nr_scratch / 1048576.0, g_nr_scratch_most / 1048576.0);
      nrv.vkDestroyBuffer(N.dev, dst, NULL); nrv.vkFreeMemory(N.dev, dmem, NULL); }
    {   // the worker's staging
      static pre_stage st; VkBuffer sb; VkDeviceSize so; uint64_t l2 = live(); int all = 1; for (int i = 0; i < 5; i++) all &= pre_stage_get(20 << 20, 16, &sb, &so, &st) != NULL; CHECK(all && g_nr_stage == 160u << 20 && live() >= l2 + (160u << 20), "staging of five buffers");
      pre_stage_trim(&st); CHECK(g_nr_stage == 32u << 20 && st.n == 1, "after a batch: one"); pre_stage_drop(&st, 0); CHECK(!g_nr_stage && live() == l2, "idle: none"); CHECK(pre_stage_get(100, 16, &sb, &so, &st) != NULL && so == 0, "and again"); pre_stage_drop(&st, 0); }
    nr_memory_log(); nr_pool_del(b); nr_pool_del(a); nr_pool_stats(&s); CHECK(!s.n && !s.nbare, "pools gone");
    printf("%s\n", fails ? "SUMMARY: FAILED" : "SUMMARY: all right"); return fails != 0;
}
