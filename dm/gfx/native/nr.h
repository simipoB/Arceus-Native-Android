// Native renderer (dm/gfx/native, prefix nr_): a small, separate Vulkan renderer for the NVN games, built the way the Rayman Origins recomp's native renderer is
// (XDanfr/RaymanOriginsRecomp, tools/native_renderer/vk_renderer.h, GPL-3.0): the game's draw calls are captured at the API (hle_nvn.c writes them as command
// records, nvn_obj.h), and this renderer draws each one with Vulkan from the state the game set, with the game's own shaders compiled ahead of time to SPIR-V
// (shaders.pak / the golden recording's shaders). Nothing of the Switch's GPU is emulated.
//
// It implements the same backend API as the older replay (nvn_mtl.h, nvn_vk.c) under its own names (nr_*); nr_shim.c maps the mtl_* names onto them for builds that
// link this renderer alone (the PC golden player). Helpers it shares with the rest of the engine, as Rayman keeps xenos_texture.h / spirv_patch.h apart from its
// renderer: dm/gfx/tex (NVN formats → Vulkan, block-linear layout), dm/gfx/nvn/nvn_tex.c (texture layouts), dm/gfx/nvn/nvn_spv.c (SPIR-V reading and patches).
//
// Files: nr_core.c (Vulkan device, game memory, submissions), nr_tex.c (images, views, samplers, registrations), nr_shader.c (shaders, programs, pipelines),
//        nr_exec.c (the command records: state, passes, draws, copies), nr_golden.c (the PC player's picture and image fill), nr_shim.c (mtl_* names).
// Design choices (simple first, fast later): every image lives in VK_IMAGE_LAYOUT_GENERAL; dynamic rendering; a full memory barrier around anything outside a
// pass; pipelines bake all state except viewport, scissor, depth bias, blend constants and stencil masks / references; game memory pools are imported as Vulkan
// buffers (VK_EXT_external_memory_host), so the GPU reads and writes the game's memory where the game put it.
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>
#include "nvn_obj.h"
#include "nvn_spv.h"

// ---------- Vulkan functions (loaded at run time: nr_core.c) ----------
#define NR_VK_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceVersion)
#define NR_VK_INSTANCE(X) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFormatProperties2) \
    X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define NR_VK_DEVICE(X) \
    X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkQueuePresentKHR) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkDestroyFence) X(vkFreeCommandBuffers) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkBindBufferMemory) X(vkBindImageMemory) \
    X(vkGetBufferMemoryRequirements) X(vkGetImageMemoryRequirements) X(vkGetMemoryHostPointerPropertiesEXT) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkCreateBufferView) X(vkDestroyBufferView) \
    X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineCache) X(vkGetPipelineCacheData) \
    X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkCreatePipelineLayout) X(vkCreateDescriptorSetLayout) \
    X(vkDestroyPipeline) X(vkDestroyPipelineLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkResetFences) X(vkWaitForFences) X(vkGetFenceStatus) \
    X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdPushConstants) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindVertexBuffers) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) X(vkCmdDrawIndirectCount) X(vkCmdDrawIndexedIndirectCount) X(vkCmdDispatch) X(vkCmdDispatchIndirect) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) X(vkCmdBlitImage) X(vkCmdResolveImage) \
    X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) X(vkCmdClearAttachments) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetDepthBias) X(vkCmdSetBlendConstants) \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference) \
    X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass)
#define NR_X_DECL(n) PFN_##n n;
typedef struct { NR_VK_GLOBAL(NR_X_DECL) NR_VK_INSTANCE(NR_X_DECL) NR_VK_DEVICE(NR_X_DECL) PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr; PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR; } nr_vkfn;
extern nr_vkfn nrv;

// ---------- The older engine's driver rules (dm/gfx/nvn/vk_quirks.h, Q_*) for this device (nr_quirk.c) ----------
void nr_quirk_init(void);            // nr_core.c, before vkCreateDevice: the GPU's description (gpu_id), logged
void nr_quirk_g615(void);            // Q_G615_SAFE: DM_VK_UBO_SNAPSHOT / DM_VK_BC_TRANSCODE set as the older engine sets them (before the format table)
int nr_bc_decoded(void);             // vk_quirks.h gpu_bc_decoded: BC textures decoded to RGBA, not converted, on a GPU without them (the setup asks the same: tex_prefill.c)
void nr_bc_tell(int has_bc, int has_etc2);   // what this GPU's rule for BC textures is, told to the app (android_main.c dm_tex_note)
void nr_quirk_report(void);          // the rest of the table on Arm's driver, for the log
int nr_q(int q);                     // vk_quirks.h quirk_default for this GPU (0 before nr_quirk_init)
int nr_qnote(int q, int value, int from_env);   // vk_quirks.h quirk_note: the "[quirk]" line, once per rule
int nr_q_envsrc(const char *name);   // vk_quirks.h vkq_env_src: 0 unset, 1 the player, 2 the driver check
int nr_arm_rel(void), nr_arm_p(void), nr_arm_driver(void);   // Arm's own driver's release (0: another driver)
int nr_driver_id(void);              // the driver's VkDriverId where it reports one, else -1 (the Mali ladder's key, as the older engine's g_drv_id)
int nr_ubo_snap_on(void);            // DM_VK_UBO_SNAPSHOT (Q_G615_SAFE's): every uniform buffer bound as a copy taken when its draw is recorded (nr_exec.c, gr_vk.c)
void nr_ubo_snap_wrote(uint64_t addr, uint64_t n, const void *data);   // a uniform update recorded: also written into the game's memory now (later snapshots read it)
// the uniform snapshot of [addr, addr + m) for this submission (nr_exec.c: one copy, bound again until its range is written); NULL: no scratch memory
int nr_ubo_snap(uint64_t addr, VkDeviceSize m, VkDeviceSize align, VkBuffer *b, VkDeviceSize *o);
struct nr_img;
void nr_mw_pass_end(struct nr_img *const ax[9], const uint32_t cfmt[8], uint32_t draws);   // nr_mali.c: the white-screen check's view of each pass (nr_exec.c, gr_vk.c)
void nr_mw_frame(struct nr_img *shown, const int crop[4]);   // nr_mali.c: a frame's end (its picture), after its work was submitted
int nr_mw_route_b(void);             // nr_mali.c: DM_VK_B10_NOCOMPRESS (B10G11R11 targets made without the driver's compression)
void nr_pso_evict(void);             // nr_shader.c: Q_PIPE_KEEP, at each present

// ---------- Log ----------
void nr_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define NLOG(...) nr_log(__VA_ARGS__)
#define NRED_ONCE(id, ...) do { static int said_##id; if (!said_##id++) nr_log("[RED] " __VA_ARGS__); } while (0)

// ---------- Device (nr_core.c) ----------
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; uint32_t qf; VkQueue qpres;   /* qpres: presents (a 2nd queue of qf where there is one, else q) */
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties memp;
    int host_import;          // VK_EXT_external_memory_host: game pools imported as buffers
    VkDeviceSize import_align;
    int clip_control;         // VK_EXT_depth_clip_control: NVN's GL depth mode (z in [-w, w])
    int dtiming;              // VK_GOOGLE_display_timing (Android): frame pacing (nr_api.c nr_pace)
    int mdic;                 // vkCmdDraw(Indexed)IndirectCount (Vulkan 1.2 drawIndirectCount): the GPU reads a multi-draw's count
    int vrs;                  // VK_KHR_fragment_shading_rate's pipeline rate: the game's pipelines take it as dynamic state, every command buffer begins at 1x1 (nr_vrs_set; gr_vk.c DM_GR_VRS)
    int out_layer;            // vertex shaders may write gl_Layer (Vulkan 1.2 shaderOutputLayer + shaderOutputViewportIndex): gr_vk.c DM_GR_LAYERED
    int u8_index;             // VK_EXT_index_type_uint8
    int custom_border;        // VK_EXT_custom_border_color
    int astc8;                // VK_EXT_astc_decode_mode: ASTC in linear formats decoded to 8 bits a channel (nr_tex.c nr_view_get; DM_NR_ASTC_RGBA8)
    int divisor;              // VK_EXT_vertex_attribute_divisor
    uint32_t maxpush;         // VK_KHR_push_descriptor: a program with at most this many descriptors has them pushed into the command buffer, no set (0: none; DM_NR_PUSH=0)
    int dynren;               // dynamic rendering (Vulkan 1.3 or VK_KHR_dynamic_rendering, feature on); without it (Vulkan 1.0-1.2 GPUs) every pass is a render pass (nr_rp.c)
    int vstores;              // vertexPipelineStoresAndAtomics (transform feedback captures store from the vertex shader; else as points, nr_tfp.c)
    int fctl;                 // shaders may ask for SignedZeroInfNanPreserve on 32-bit floats (Vulkan 1.2, or VK_KHR_shader_float_controls enabled): nr_shader.c spv_norm
    int imageless;            // Vulkan 1.2 imagelessFramebuffer: render passes in place of dynamic rendering can be used (nr_rp.c)
    int store_none;           // VK_ATTACHMENT_STORE_OP_NONE: 1 Vulkan 1.3 or VK_KHR / VK_EXT_load_store_op_none (both pass kinds), 2 VK_QCOM_render_pass_store_ops only (render passes only), 0 none
    int load_none;            // VK_ATTACHMENT_LOAD_OP_NONE_EXT: VK_KHR / VK_EXT_load_store_op_none enabled (no core version before 1.4 has it); DM_GR_LOAD_NONE=0 / 1, unset: Qualcomm and PowerVR (gr_vk.c)
    int none_ext;             // VK_KHR / VK_EXT_load_store_op_none is listed, used or not: tells the newer PowerVRs (Tensor G5 and later; gr_vk.c hoist_on)
    int has_bc, aniso, dual_src, logic_op, depth_clamp, nonsolid, ind_blend, geom, tess;
    int origin_ll, depth_zero, tex_pool_n;   // NVN window origin (1 lower left), depth mode (1 near = 0), texture pool size
    VkBuffer zero_buf;        // 64 KB of zeros: unbound buffers and vertex attributes read 0, as on the Switch
    VkBuffer support_buf;     // the translator's support buffer (Ryujinx SupportBuffer.cs): render scale 1.0, no alpha test, no BGRA swaps
} nr_dev;
extern nr_dev N;

uint32_t nr_mem_type(uint32_t bits, VkMemoryPropertyFlags want);
VkBuffer nr_buf_make(VkDeviceSize n, VkBufferUsageFlags use, VkMemoryPropertyFlags props, void **map, VkDeviceMemory *mem);

// Game memory pools: an address (a host pointer: the game's own memory) → the Vulkan buffer holding it and the offset there; left = bytes from there to the pool's end
// ---- nr_memory.c: the GPU memory counted, and given back when the phone runs short
void nr_memory_install(void), nr_memory_log(void), nr_memory_frame(void), nr_mem_pressure(int why); int nr_memory_short(void); extern uint64_t g_nr_scratch, g_nr_scratch_most, g_nr_stage;   // the submissions' scratch chunks (now, at most), the upload-ahead worker's staging: bytes
int nr_scratch_keep(void);                                                  // nr_core.c: DM_NR_SCRATCH_KEEP=1, neither given back
 uint64_t nr_memory_live(uint64_t *peak, unsigned *n);
typedef struct { uint64_t live, unread, big, bare; int n, nunread, big_flags, nbare; } nr_pool_stat;
void nr_pool_stats(nr_pool_stat *s);                                        // nr_core.c
void nr_img_stats(uint64_t *all, uint64_t *targets, uint64_t *ahead); int nr_img_drop_ahead(uint64_t *bytes);   // nr_tex.c
int nr_pool_has(uint64_t addr, VkDeviceSize *left);                         // nr_core.c: in a pool with GPU memory? (nr_pool_buf without counting it as read)
void nr_pool_add(const void *mem, uint64_t size);
void nr_pool_del(const void *mem);
int nr_pool_del_late(const void *mem); void nr_pool_del_pages(void), nr_pool_late_frame(void);   // (the same without waiting for the GPU, in two steps: nr_core.c)
int nr_pool_in(uint64_t addr);                      // in a pool with GPU memory at this moment? (nr_core.c; nr_pool_buf without handing anything out)
int nr_pool_buf(uint64_t addr, VkBuffer *b, VkDeviceSize *off, VkDeviceSize *left);
// what the GPU reads through a draw's addresses stays inside the pool (DM_NR_IND_BOUND=0: unchecked, as before): of max records of rec bytes, stride apart, in the
// left bytes from the first, how many fit (0: none, the draw is left out); of count indices of bpi bytes, how many fit
uint32_t nr_ind_fit(VkDeviceSize left, uint32_t max, uint32_t stride, uint32_t rec); uint32_t nr_idx_fit(VkDeviceSize left, uint32_t count, uint32_t bpi);
// Pools whose storage our code allocates (DM_NR_POOL_OWN=1, nr_core.c): plain host-visible Vulkan memory, mapped once, handed to the game in place of the block its
// own allocator would have given (gr's copies of the game functions that make a pool's storage: gr_pool_own_alloc). No import, no export, no dma-heap, no mmap over
// the game's pages. NULL: not used (switch off, no device, no coherent host-visible memory): the caller allocates as the game does
void *nr_pool_own_alloc(uint64_t size, const char *kind);
int nr_pool_own_free(void *p);                      // 1: p was ours (freed once the GPU and the game's deferred users are done with it); 0: not ours, the caller frees it
void nr_pool_own_alias(void *own, const void *at);  // the PC golden player: own memory stands for the pool recorded at `at` (the recording's addresses are fixed)
int nr_pool_own_on(void);                           // DM_NR_POOL_OWN=1

// ---- nr_pool_fd.c (owner: session 28): pools on drivers without host import (Adreno / Mali on Android): GPU memory mapped over the pool's pages ----
void nr_pool_fd_dev_exts(const char **dext, uint32_t *n);   // before vkCreateDevice (N.inst, N.pd, N.props set): picks the route, appends its extensions (up to 3)
int nr_pool_fd_route(void);                                  // 0 none, 1 the driver's memory exported, 2 dma-bufs from Android's heap imported
int nr_pool_fd_add(const void *mem, uint64_t size, VkBuffer *buf, VkDeviceMemory *dm, VkDeviceSize *shift);   // 1: backed (buffer bound; shift = mem - its start)
int nr_pool_fd_back(const void *mem, uint64_t size);   // its pages back as ordinary memory, the GPU side left to the caller; 0: they could not go back
void nr_pool_fd_del(const void *mem, uint64_t size, VkBuffer buf, VkDeviceMemory dm);   // the game freed it, the GPU is done: pages back as ordinary memory, then freed
// ---- end of nr_pool_fd.c's block ----

// Submissions: a command buffer for the work in order (cb) and one run before it for uploads and image set-up (pre); per-submission scratch memory (arena) and
// descriptor sets, reused once the submission's fence has passed
typedef struct nr_chunk { VkBuffer buf; VkDeviceMemory mem; uint8_t *map; VkDeviceSize size, used; struct nr_chunk *next; int idle; } nr_chunk;   // (idle: submissions of its slot in a row that did not touch it)
typedef struct { void *ptr; uint32_t mode, value; } nr_cpu_write;   // mode 0: write value (32-bit), 1: add value, 2: a counter report (16 bytes: value 0, timestamp in ns)
typedef struct {
    VkCommandPool pool; VkCommandBuffer cb, pre; VkFence fence; uint64_t value; int busy, pre_used;
    nr_chunk *arena;
    VkDescriptorPool dp[64]; int ndp, dpi;
    VkCommandBuffer cb0, pre0, spare[64]; int nspare, spi;   // split submissions (nr_sub_split): the first pair, and further command buffers from the same pool
    VkQueryPool pq; int npq, pq_open; struct { uint32_t w, h, cf, df, draws, comp; } pl[256];   // DM_NR_PASSGPU: a timestamp pair around each pass, and what the pass was
    VkQueryPool rq; int nrq, rq_pend;   // counter reports' GPU timestamps (nr_report_counter): one per report, the last query ends the submission
    VkQueryPool qp; int qon, nq; uint64_t frame;   // GPU time: a timestamp pair around each part of the submission (nr_sub_split), summed; the game's frame it belongs to   // GPU time: a timestamp at the start and the end of the submission (DM_NR_GPUTIME, on by default)
    nr_cpu_write *cw; int ncw, capcw;   // event writes done by the CPU once the GPU has passed this submission (add mode, memory outside pools)
} nr_sub;
extern nr_sub *g_nr_sub;      // the submission being recorded (NULL outside mtl_sub_begin .. mtl_sub_commit)
extern uint32_t g_nr_cbgen, g_nr_subgen;   // bumped at each command buffer begun for g_nr_sub and at each submission begun: what nr_exec.c bound or wrote before is gone
void *nr_arena(VkDeviceSize n, VkDeviceSize align, VkBuffer *b, VkDeviceSize *off);
VkDescriptorSet nr_desc_alloc(VkDescriptorSetLayout l);
VkCommandBuffer nr_pre_cb(void);     // the current submission's set-up command buffer (begun on first use)
void nr_barrier_all(VkCommandBuffer cb);
// nr_mt.c (DM_NR_MT=<workers>): the submission's commands recorded on worker threads; g_nr_sub->cb is then a stand-in that only nrv's functions take
extern int g_nr_mt;
void nr_mt_install(void); void nr_mt_slot_begin(int slot); VkCommandBuffer nr_mt_vcb(void); void nr_mt_stats(void);
PFN_vkCmdExecuteCommands nr_mt_exec_fn(PFN_vkCmdExecuteCommands real);
int nr_mt_fsr(VkCommandBuffer cb, uint32_t px); void nr_mt_fsr_fn(PFN_vkCmdSetFragmentShadingRateKHR f);   // (nr_vrs_set on the stand-in: a record, the workers set it)   // (gr_vk.c's own vkCmdExecuteCommands, wrapped the same way)
VkCommandBuffer nr_once_begin(void);   // a one-off command buffer (outside any submission), submitted and waited for by nr_once_end
void nr_once_end(VkCommandBuffer cb);
void nr_once_end_nowait(VkCommandBuffer cb);   // submitted, not waited for (same queue: ordered before every later submission); freed once done
void nr_sub_begin(void);
void nr_sub_split(void);
void nr_gpu_time_mark(void);                  // nr_core.c: behind a submission that waits for something outside the GPU (the window's copy): that wait is no frame's GPU time
void nr_vrs_set(VkCommandBuffer cb, uint32_t px);   // nr_core.c: the fragment shading rate (px x px pixels a fragment) from here on in cb; nothing without N.vrs
void nr_pre_uploaded(uint64_t bytes); uint64_t nr_upload_split_bytes(void);   // nr_core.c: texture uploads sent to the GPU in parts (DM_NR_UPLOAD_SPLIT_MB)
uint64_t nr_cur_frame(void); void nr_frame_gpu_pending(uint64_t f, int d);
void nr_device_lost(const char *where, int r) __attribute__((noreturn));   // nr_core.c: a lost device ends the run (crumbs, crash note)
void nr_pass_ts_begin(VkCommandBuffer cb, uint32_t w, uint32_t h, uint32_t cf, uint32_t df); int nr_comp_ts_begin(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z, uint32_t prog);   // DM_NR_PASSGPU: around each pass (nr_exec.c)
void nr_pass_ts_end(VkCommandBuffer cb, uint32_t draws);
void nr_exec_frame_end(void);       // nr_present: the frame's passes are numbered from 0 again   // what is recorded so far goes to the GPU now (no fence): the GPU starts while the rest of the submission is translated
void nr_exec_copy_b2t(const p_copy_b2t *c, int64_t row, int64_t img, int to_buffer);   // the game renderer's copies and texture clears through nr_exec.c's own (gr_vk.c)
void nr_exec_copy_t2t(const p_copy_t2t *c);
void nr_exec_clear_tex(const p_clear_tex *c);
uint64_t nr_sub_commit(void);
int nr_wait(uint64_t fence, uint64_t timeout_ns);
void nr_finish(void);
uint64_t nr_last_fence(void);
uint64_t nr_next_fence(void);   // the fence value the submission being recorded will get
void nr_cpu_write_at_end(void *ptr, uint32_t mode, uint32_t value);
void nr_report_counter(void *addr, uint32_t type, int in_pass);   // a counter report {value, timestamp}: the GPU's time where it was recorded (inside a pass: when it ends)
void nr_report_flush(VkCommandBuffer cb);                         // a pass ended: the timestamps of the reports recorded in it
void nr_init(void);

// ---------- Images (nr_tex.c) ----------
// One Vulkan image per piece of texture storage: textures over the same memory with the same shape share it (a render target and the texture that samples it are
// two NVN objects over one storage), each with its own views. cpu: the content comes from the game's memory (uploaded once, and again when the CPU rewrote it);
// gpu: something on the GPU wrote it, so its content lives in the image only
typedef struct { VkImageView v; uint32_t key[6]; } nr_view;
typedef struct nr_img {
    const uint8_t *mem; nvn_texdesc d; VkFormat fmt; VkImageAspectFlags aspect;
    uint32_t w, h, depth, layers, levels, samples; int is3d, cube_ok;
    VkImage img; VkDeviceMemory dmem; VkBuffer tbuf; VkBufferView bview;   // (buffer textures: a texel buffer over the pool instead)
    int gpu, uploaded; uint32_t nup;   // (nup: times uploaded, for the long-frame log: nr_upload_stats)
    int pre; uint64_t pre_bytes;   // (pre 1: the upload-ahead worker is making or uploading it, not usable until it is done; pre_bytes: uploaded ahead, not drawn yet: nr_tex.c)
    uint64_t stamp, seen; const void *span;   // (CPU-filled: the dirty-page generation of the uploaded content, the last check, its tracked range: nr_img_ready)
    VkImageUsageFlags usage; VkImageCreateFlags cflags; uint8_t fixed; VkFormat twin;   // (cflags: as made, for imageless framebuffers, nr_rp.c)
      // fixed: 1 not mutable, 2 views only in fmt / twin (a format list: keeps Adreno's UBWC, Mali's AFBC)
    uint64_t st_fr; int st_lastp; uint8_t st_n, st_kcur, wr_k; uint32_t st_id; uint8_t st_read, st_w1, st_w;   // (st_w1, st_w: this pass's / the last writer's store could have been left out by the place alone; only counted)
      // (st_read: what a pass drew into it was read at least once: always stored)   // (stores left out, nr_exec.c: this frame's count of passes drawing into it, the current one's k, the last writer's k)
    int wr_p; uint8_t wr_s, wr_skipped;   // the pass that last drew into it (its place in the frame + 1, 0 none), the attachment slot, whether its store was left out (nr_exec.c)
    nr_view *views; int nviews;
    struct nr_img *next;
    // Resolution scale (DM_NR_RES_SCALE, nr_res_scale): w / h are the image's own size; lw / lh the size the game gave it; scaled: they differ (a 3D render target
    // drawn at fewer pixels). twin_img: the image at the game's size, made at the first copy to or from memory, through which such copies go (blitted)
    uint32_t lw, lh; uint8_t scaled, elig; struct nr_img *twin_img;
    uint8_t sgsr_ok;    // (DM_NR_SGSR: the twin holds an upscale of the current content; cleared whenever the image is written)
    uint64_t bytes;   // (its image memory: nr_tex.c's count of the live images, the texture budget)
    uint8_t drop, nodrop;   // (DM_NR_TEX_LOD: the game's top level left out, the image a level smaller (scaled, w / lw = 0.5); nodrop: made whole again by a copy, never dropped again)
    uint32_t att_gen;   // (nr_exec.c narrow barriers: drawn into as an attachment since full barrier number att_gen)   // (elig: the rules let it be scaled; DM_NR_RES_SCALE=auto remakes these)
    uint64_t wgen;      // (names the image's content: a new number whenever anything but a remembered draw (gr_vk.c, the draw memo) writes, resets or remakes it; nr_img_touch)
    uint8_t half;       // (nr_img_half: kept at half the scale the other targets have, gr_vk.c DM_GR_HALF)
} nr_img;
void nr_tex_pool_gone(const void *base, uint64_t size);   // nr_tex.c: the game's pool at base went (nr_pool_del, the GPU idle): its plain textures' images freed
void nr_img_undrop(nr_img *x);               // DM_NR_TEX_LOD: a dropped texture made whole (its top level back), before a copy or clear touches it
float nr_res_scale(void);                     // DM_NR_RES_SCALE: 1 (off) or 0.25 .. 0.99 (auto: the current one)
float nr_res_floor(void);                     // the automatic scale's floor: DM_NR_RES_MIN, 70 % on Mali (DM_NR_RES_MALI_MIN)
int nr_res_on(void);
#define NR_LAYER_SPEC 0x4c59u                 // the gl_Layer variant's SpecId (nr_shader.c; the pipeline key's pad_[1] = layer + 1)
struct nr_shader;
int nr_vs_layer_ok(struct nr_shader *vs);           // its gl_Layer variant can be made (gr_vk.c DM_GR_LAYERED)
void nr_img_half(nr_img *x);                 // this target kept at half the 3D targets' scale from the frame's end on (gr_vk.c DM_GR_HALF: one costly full-screen pass's own target)
void nr_res_host(float s);                    // the settings' 3D render scale (0.25 .. 1), applied at a frame's end (native renderer)
// Upscaling at the scale's boundary (nr_sgsr.c, optional: weak here): a scaled image sampled by a pass drawing into full-size targets is read through its twin,
// filled by nr_sgsr_up outside any pass (it returns the twin, or NULL: the scaled image is bound as before). g_nr_sgsr_bind: set by nr_exec.c around such a draw's bindings
int nr_sgsr_on(void) __attribute__((weak));
nr_img *nr_sgsr_up(VkCommandBuffer cb, nr_img *scaled) __attribute__((weak));
int nr_sgsr_takes(const nr_img *scaled) __attribute__((weak));   // 1: nr_sgsr_up would upscale it (its format and shape); asked before a pass is ended for it
extern int g_nr_sgsr_bind;                          // a scale other than 1 is possible this run
void nr_res_frame(void);                      // each frame's end (nr_exec_frame_end): the automatic scale, and objects freed once no frame in flight uses them
// Reading the pixel under the one drawn (texelFetch at gl_FragCoord), at a resolution scale. The translated shaders take gl_FragCoord to the game's full size and the
//   coordinates back down, cut to whole numbers both times: at 70 % one column and one row in seven came out one short, so 27 % of the pixels of every full-screen
//   step (Legends: Arceus's lighting, shadow mask, post effects) read their neighbour. Their other mode, asked for by a negative scale, adds the rest of the
//   division back and lands on the pixel itself: used where the image is as large as the pass's targets. The scale a hair smaller (2e-6): a pixel centre that divides
//   to a whole number (3.5 / 0.7) stays past it on every GPU, whatever its division's last bit, and the texture's size, which the shaders divide by the same scale and
//   cut, stays the game's (a hair larger, until 12-31: 1919 for 1920, and the steps that find their pixel by the size, water reflections among them, were off by one
//   over most of the picture). DM_NR_PIXEL_EXACT=0: as before
int nr_pixel_exact(void);   // nr_exec.c
static inline float nr_px_scale(float s) { return s * 0.999998f; }
static inline float nr_img_sx(const nr_img *x) { return x && x->scaled ? (float)x->w / (float)x->lw : 1.0f; }
static inline float nr_img_sy(const nr_img *x) { return x && x->scaled ? (float)x->h / (float)x->lh : 1.0f; }
nr_img *nr_img_twin(nr_img *x);               // x at the game's size (x itself when it is not scaled; NULL: not made)
void nr_img_twin_sync(VkCommandBuffer cb, nr_img *x, uint32_t lvl, int to_twin);   // a level (all layers) blitted between x and its twin, barriers around
void nr_img_read(nr_img *x);        // nr_exec.c: x's content is used (sampled, copied, loaded, shown): the pass that drew it must keep its store
int nr_st_pass_next(void); int nr_st_skip_at(int pidx, int slot, const nr_img *x, uint32_t fmt); void nr_st_wrote(int pidx, int slot, nr_img *x, uint32_t fmt, int skipped);   // (the same for the game renderer's passes, gr_vk.c)
void nr_img_overwritten(nr_img *x); // written outside a pass (copy, clear, storage): as a read (it may be partial), and no pass is its writer now
int nr_bc_gpu_on(void);            // (nr_core.c: the BC layer converts BC textures on the GPU)
void nr_tex_pre_test_flush(void);   // (DM_NR_PREUPLOAD_TEST: nr_tex.c)
nr_img *nr_img_for(const tex_t *t);            // the image of a texture object (made on first use; NULL: the format or shape has no Vulkan image)
void nr_img_touch(nr_img *x);                   // its content is no longer what it was (wgen)
int nr_samp_params(int id, samp_par *out);      // registered sampler id's parameters (0: none)
void nr_img_gpu_write(nr_img *x);               // the GPU is about to write it: from now on its content lives in the image
void nr_img_ready(nr_img *x, const tex_t *t);   // before the GPU reads it: content from the game's memory where it comes from there
VkImageUsageFlags nr_view_usage(const nr_img *x, VkFormat fmt);   // a view's usages in format fmt (nr_view_get: a reinterpreting view has only its own format's)
#define NR_VT_SLICES 0x10000   // (nr_view_get: a 3D image's slices as 2D / 2D array: attachments)
VkImageView nr_view_get(nr_img *x, VkImageViewType vt, VkFormat fmt, uint32_t lvl, uint32_t nlvl, uint32_t lay, uint32_t nlay, const uint8_t swz[4], VkImageAspectFlags aspect);
VkFormat nr_vkfmt(int nvn_format, uint8_t swz[4]);
int nr_fmt_is_int(VkFormat f);                  // 0 float / normalized, 1 uint, 2 sint
int nr_fmt_depth(VkFormat f), nr_fmt_stencil(VkFormat f);
// ---------- Render passes in place of dynamic rendering (nr_rp.c; DM_NR_RENDERPASS, Adreno by default, only with imageless framebuffers) ----------
int nr_rp_on(void);
VkRenderPass nr_rp_compat(const uint32_t *cfmt, uint32_t ncolor, uint32_t dfmt, uint32_t samples);   // (pipelines and secondaries: load / store ops do not matter)
int nr_rp_begin(VkCommandBuffer cb, const VkRenderingInfo *ri, const uint32_t *cfmt, uint32_t dfmt, uint32_t samples, nr_img *const ax[9],
                const uint32_t aw[9], const uint32_t ah[9], const uint32_t al[9], VkSubpassContents contents);   // 0: not begun (begin dynamic rendering)
int nr_rp_begin_fb(VkCommandBuffer cb, const VkRenderingInfo *ri, const uint32_t *cfmt, uint32_t dfmt, uint32_t samples, nr_img *const ax[9],
                   const uint32_t aw[9], const uint32_t ah[9], const uint32_t al[9], VkSubpassContents contents, uint32_t fbw, uint32_t fbh);   // (the framebuffer's size apart: a render area smaller than the targets)
void nr_rp_end(VkCommandBuffer cb);
void nr_tex_cpu_written(const tex_t *t);
void nr_tex_init(const tex_t *t);
void nr_tex_release(tex_t *t);
// registrations: texture / sampler ID → what the game registered there
void nr_reg_tex(int id, const tex_t *t, const view_t *v);
void nr_reg_samp(int id, const samp_par *p);
int nr_treg(int id, tex_t *t, view_t *v, int *has_v);
VkSampler nr_samp(int id, int nearest);
VkImageView nr_tex_view(int tid, const spv_res *r, int storage, VkSampler *smp, int sid);
nr_img *nr_tex_img(int tid);   // registered texture tid's image, no bookkeeping (NULL: none yet)   // a shader binding's view of registered texture tid (NULL: the dummy)
VkImageView nr_dummy_view(const spv_res *r, int storage);
VkBufferView nr_tex_bview(int tid, int sclass);
VkSampler nr_dummy_samp(void);
void nr_tex_setup(void);

// ---------- Shaders and pipelines (nr_shader.c) ----------
enum { NW_NONE, NW_SUPPORT, NW_C1, NW_DRV0, NW_DRV2, NW_CBUF, NW_SSBO, NW_UBOP, NW_SBUFU, NW_TEX, NW_TEXU, NW_IMG, NW_TBUF };
enum { NS_NONE, NS_TEX, NS_SEP, NS_UBO, NS_ID };
typedef struct { uint8_t what, skind, rw; uint16_t reg, off, sreg, soff; } nr_how;
typedef struct nr_shader {
    uint8_t key[8]; char hex[17]; int stage;   // stage: 0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess eval, 5 compute (NVN's order)
    VkShaderStageFlagBits vkstage; VkShaderModule mod;
    uint32_t *code; size_t nw;                 // fragment shaders: kept for variants (inputs the vertex stage does not write)
    spv_res res[64]; nr_how how[64]; int nres;
    spv_input in[32]; int nin;
    uint64_t in_mask, out_mask;
    VkBuffer c1buf; VkDeviceSize c1off, c1len;
    uint32_t shift;                            // this stage's bindings start here in the program's one descriptor set
    uint8_t out_cls[8];
    uint8_t color_mask, color_known;           // fragment shaders: the colour outputs they write (reflection "colors")
    int tf[4][2]; uint16_t tf_stride[4];        // vertex shaders: transform feedback captures (reflection "tf"): per buffer { output location, components }, bytes a vertex
    VkShaderModule tfmod;                       // their capture variant (spv_tf_variant): the outputs stored into storage buffers NR_TF_BIND + b
    spv_input glin[32]; int nglin;              // (the GL-depth variant's own inputs: their types decide the vertex formats when it is used, pso_make)
    uint32_t *vcode, *glcode; size_t vnw, glnw;   // vertex shaders: their code (and the GL-depth variant's), kept for the integer-read variants below
    struct { uint32_t um, sm; int gl, lay, gone; uint64_t drop; VkShaderModule m; } vraw[16]; int nvraw;   // (lay: gl_Layer from SpecId NR_LAYER_SPEC, spv_layer_out)
    uint8_t lbias;                              // (its gl_Layer writes less SpecId SPV_LAYER_BIAS_SPEC_ID: spv_layer_bias, a layered pass drawn in groups (nr_layer_cap))
    int8_t lay_ok;                              // (vertex shaders: 0 not asked yet, 1 the gl_Layer variant can be made, -1 not: nr_vs_layer_ok)   // (vertex variants: 8 / 16-bit integer formats under float inputs read as integers and bitcast, spv_vin_raw (Arm GPUs); outputs the fragment stage never reads dropped, spv_drop_outputs)
    VkShaderModule glmod;                       // vertex shaders on a GPU without VK_EXT_depth_clip_control (Mali): the translator's GL-depth variant (<key>.gl.spv, z remapped from [-w, w]), used for GL-depth draws
    VkShaderModule ptsmod;                      // and as points (spv_tf_points_variant, nr_tfp.c), where vertex shaders cannot store
    int8_t sidx[64]; uint8_t nsidx;             // each texture / image binding's place among the support buffer's render scales (the translator's descriptor order: textures by
                                                // binding, then images; -1 none, 100 past the table) and how many there are (nr_exec.c sup_prepare: resolution scale)
    uint64_t fnv;                               // (fragment shaders: FNV-1a of the SPIR-V before DM_NR_FS_RELAXED, nr_mm.c's name for it when that is off; gr_vk.c DM_GR_HALF)
    // The code and modules above are there only while held (nr_code_hold / nr_code_let) or used in the last seconds; packed copies wait for the next pipeline that wants them
    uint8_t *pk, *gpk; uint32_t pkn, gpkn; int pins; uint32_t used; struct fvar *fv;   // (fv: a fragment shader's module variants)
    struct nr_shader *plain;                    // (nr_shader.c shader_plain: without the float rules, for a pipeline that crashed the driver; NULL until asked for)
} nr_shader;
int nr_code_hold(nr_shader *s); void nr_code_let(nr_shader *s);   // around any use of code / vcode / glcode / mod / glmod / vraw / fv (NULL: nothing to do); 0: no memory for it. Whether there is code at all: nw / vnw / glnw
void nr_code_stats(uint64_t *raw, uint64_t *packed, uint32_t *out, uint32_t *all);
enum { NR_TF_BIND = 320 };   // the capture buffers' bindings (past every stage's range)
typedef struct nr_prog {
    nr_shader *sh[6]; int compute, tf, push, stw, sup, dyn;   // dyn: its uniform buffers are dynamic ones (DM_NR_DYNUBO, nr_dyn_fix): that many, at bindings dynb (in order)
    uint16_t dynb[64];   // (stw: nr_exec.c prog_stw; sup: gr_vk.c gprog_sup)   // push: its set 0 is pushed (N.maxpush); tf: the vertex shader captures (its layout holds the capture buffers and 20 bytes of push constants)
    VkShaderStageFlags pcst;   // the stages of its push constant range (a capture program of the vertex stage alone under nr_tfc_on: vertex + compute, 64 bytes, and
                               //   every binding visible to compute, with the vertex streams at NR_TFC_VB); vkCmdPushConstants must name exactly these
    VkDescriptorSetLayout dsl; VkPipelineLayout pl;
    VkPipeline cpipe;                          // compute
    struct nr_prog *next;
} nr_prog;
// A dynamic-uniform-buffer program's writes (pr->dyn): each uniform buffer's offset taken out into offs (in binding order, as vkCmdBindDescriptorSets wants them)
//   and its descriptor made dynamic at offset 0; a binding the draw does not write (a capture writes the vertex stage's only) gets offset 0. Returns pr->dyn, the count
//   of offsets; -1 when a write is not in the layout (then nothing may be bound)
int nr_dynubo_on(void);   // (DM_NR_DYNUBO=1: descriptor pools hold dynamic uniform buffers too)
int nr_dyn_fix(const nr_prog *pr, VkWriteDescriptorSet *w, uint32_t n, uint32_t *offs);
nr_prog *nr_prog_get(const prog_t *const bst[6]);   // the programs bound per stage (NULL where none)
nr_prog *nr_prog_of_vs(nr_shader *vs);              // a transform feedback capture's program: the vertex stage alone
// A graphics pipeline's whole state (zeroed, then filled: it is hashed as bytes)
typedef struct {
    nr_prog *prog;
    uint32_t cfmt[8], dfmt; uint8_t samples, topo, poly, cull, front, clamp, discard, depth_zero, a2c, logic_en, logic_op, blend_en, dt, dw, dcmp, st;
    uint8_t sop[2][4];   // fail, pass, depth fail, compare: Vulkan values
    uint8_t tfcap, pad_[3];   // a transform feedback capture: 1 the vertex stage's capture variant alone, rasterizer discard, no attachments; 2 as points (nr_tfp.c:
                              //   the point variant + the copy-out fragment shader for pad_[0] RGBA32UI targets)
    uint32_t chmask; uint32_t aref;   // (aref: the alpha test's reference as bits, with pad_[2] its NVN function 1-7; 0: no test. It takes what was padding before blend)
    uint64_t blend[8];
    struct { uint8_t used, bind, inst, pad; uint32_t off, fmt, div; } attr[32];
    uint32_t stride[16];
} nr_pkey;
VkPipeline nr_pso_get(const nr_pkey *k);
uint32_t nr_pso_gen(void);   // moves when pipelines were destroyed (the cap): a remembered VkPipeline is void
int nr_alpha_test_on(void);   // NVN's alpha test drawn (nr_spv_alpha.h; DM_NR_ALPHA_TEST=0: left out, as before 12-10)
VkPipeline nr_cpso_get(nr_prog *p);
// Captures as points (nr_tfp.c): on drivers without working vertex shader stores (Arm's own Mali driver). tf_draw / gr_vk_tf_draw: nr_tfp_fit → nr_tfp_key →
//   the pipeline → nr_tfp_begin (targets, pass, viewport) → bind, push { first, rows }, draw → nr_tfp_end (pass end, compute copy into the capture buffers)
int nr_tfp_on(void);
int nr_arm_own_driver(void);   // Arm's own Mali driver (not PanVK): nr_tfp.c
// Layered passes in groups (nr_shader.c): Arm's own driver draws a layered pass's primitives into its first 8 layers only and drops the rest (12-15: the colour-
//   grading table's slices 8-31 stayed empty, every scene dark). A draw whose shaders pick the layer (nr_shader lbias) into a pass of more layers than nr_layer_cap()
//   is drawn once a group (nr_exec.c draw, gr_vk.c gr_vk_draw): g_nr_lsplit = group + 1 while it is, the attachments' views from the group's first layer (att_view)
//   and the pipeline key's pad_[1] = 0x80 | group (the shaders' layer less group x nr_layer_cap(), a specialization constant). 0: in one draw
int nr_layer_cap(void); extern uint32_t g_nr_lsplit;
#define NR_LSPLIT_VIEW(lay, nl) do { if (g_nr_lsplit) { uint32_t b_ = (g_nr_lsplit - 1) * (uint32_t)nr_layer_cap(); if (b_ >= (nl)) return VK_NULL_HANDLE; (lay) += b_; (nl) -= b_; if ((nl) > (uint32_t)nr_layer_cap()) (nl) = (uint32_t)nr_layer_cap(); } } while (0)
// Captures as compute (nr_tfc.c), on every GPU: the capture variant as a compute shader (spv_tf_compute) fetching the vertex inputs from the vertex streams bound as
//   storage buffers NR_TFC_VB + slot. tf_draw / gr_vk_tf_draw: nr_tfc_on → nr_prog_of_vs → nr_tfc_prep (the fetch list from the capture's pipeline key) → nr_tfc_pso →
//   bind, the capture buffers + nr_tfc_vb per slot, push { first, base[4], count, base_instance, vbase[4] } (pcst, 64 bytes), dispatch of NR_TFC_LOCAL-wide groups
enum { NR_TFC_VB = NR_TF_BIND + 4, NR_TFC_NVB = 2, NR_TFC_LOCAL = 64 };
typedef struct { spv_vfetch vf[32]; int nvf, nslot; uint8_t stream[NR_TFC_NVB], pad_[6]; } nr_tfc_fetch;   // (zeroed, then filled: compared as bytes)
int nr_tfc_on(void);
int nr_tfc_prep(const nr_pkey *k, nr_tfc_fetch *f);           // 0: not for this route (the vertex route then)
VkPipeline nr_tfc_pso(nr_prog *pr, const nr_tfc_fetch *f);    // nr_shader.c: made once per capture program and fetch list; VK_NULL_HANDLE: the vertex route
void nr_tfc_vb(uint64_t addr, VkDescriptorBufferInfo *bi, uint32_t *vbase);   // a vertex stream as bound, and where in that range it starts
uint32_t nr_tfp_width(void);
VkShaderModule nr_tfp_frag(int n);
int nr_tfp_fit(const nr_shader *vs, int count);   // targets needed (1-4), 0: this capture can't go as points
void nr_tfp_key(nr_pkey *k, int n);
int nr_tfp_begin(VkCommandBuffer cb, int n, int count, uint32_t *rows_out);
void nr_tfp_end(VkCommandBuffer cb, int n, int count, const nr_shader *vs, const VkBuffer *tb, const VkDeviceSize *to, const VkDeviceSize *tr, const uint32_t *base);
void nr_shader_seen(const uint8_t key[8], const void *control, const void *code, uint32_t ncode);
// nr_fg.c: frame generation (DM_FRAMEGEN=lsfg), used by nr_present
int nr_fg_on(void); int nr_fg_pictures(uint64_t refresh_ns, uint64_t frame_ns); int nr_fg_ready(VkFormat fmt, uint32_t cw, uint32_t ch);
int nr_fg_record(VkCommandBuffer cb, const nr_img *x, int32_t cx, int32_t cy, int npic); const nr_img *nr_fg_picture(int k); void nr_fg_counts(uint64_t *gen, uint64_t *plain); int nr_fg_history(void); int nr_fg_zero(void);
void nr_cache_save(void);   // the pipeline cache to disk if it grew (nr_shader.c: the app going to the background)

// ---------- Command records (nr_exec.c) ----------
void nr_exec(const uint8_t *handle);
void nr_exec_rest(const uint64_t *handles, int n);
void nr_sub_index(const uint64_t *h, int n);
void nr_exec_flush(void);    // the open pass ended (before a submission ends)

// ---------- Window and the rest of the backend API (nr_api.c) ----------
void nr_set_origin_lower_left(int on);
void nr_set_depth_zero(int on);
void nr_set_tex_pool_n(int n);
uint64_t nr_present(const tex_t *t, double period_s, const int crop[4]);
int nr_golden_shot(const tex_t *t, const int crop[4], const char *path);   // nr_golden.c: the texture as a PNG (golden_play; DM_NR_SHOT on the phone)
int nr_sc_rot(void);   // nr_api.c: the swapchain's pre-rotation in quarter turns (DM_NR_PRETRANSFORM=1), 0: the system turns the picture
int nr_scale_ready(VkFormat fmt);   // nr_scale.c: 1 when the upscaler's plain pipeline can be made for fmt (a turned swapchain needs it: a blit cannot turn)
int nr_ovl_draw(VkCommandBuffer cb, VkImage img, VkFormat fmt, VkExtent2D ext);
int nr_ovl_prep(VkCommandBuffer cb, VkFormat fmt, VkExtent2D ext); int nr_ovl_draw_in(VkCommandBuffer cb, VkExtent2D ext);   // nr_ovl.c: the controls' uploads outside a pass, then their draws inside the caller's (dynamic rendering)
extern int nr_scale_merge, nr_scale_merged;   // nr_scale.c: the present's clear and controls in the upscaler's pass (1 clear, 2 controls)
void nr_scale_sc_drop(void); void nr_ovl_sc_drop(void);   // nr_scale.c / nr_ovl.c: their kept swapchain views dropped (the swapchain is going, the queues idle)   // nr_ovl.c: the touch controls over a swapchain image in TRANSFER_DST layout (left so)
int nr_scale_draw(VkCommandBuffer cb, nr_img *src, int32_t cx, int32_t cy, int32_t cw, int32_t ch, int flip, VkImage dst, VkFormat fmt, VkExtent2D ext, const int32_t box[4], int set);   // nr_scale.c: the menu's upscaler (sharp / SGSR) from src's crop into box of a swapchain image in TRANSFER_DST layout (left so); 0: not drawn, blit
void nr_window_term(void);   // the window went away (Android's main thread): the swapchain goes with it
extern pthread_mutex_t g_nr_qmu;   // the queue: submissions and presents from different threads
VkResult nr_queue_present(const VkPresentInfoKHR *pi);   // nr_core.c: on N.qpres under its own lock (a present blocked in the window system never holds up submits)
void nr_queue_idle_all(void);
// Frame capture (nr_exec.c; the in-game menu's "Capture a frame" writes capture.req in the game's folder, holding how many frames to wait first): one frame, pass by
//   pass, each pass's colour targets as small pictures and notes on the pass, written as frame-capture.zip in the game's folder and in Download, as the older engine
//   (nvn_vk.c) does. g_nr_cap 2: the frame being recorded (both renderers' pass ends call nr_cap_pass then)
extern int g_nr_cap;
void nr_cap_pass(VkCommandBuffer cb, nr_img *const ax[9], const uint32_t cfmt[8], uint32_t dfmt, const uint32_t aw[9], uint32_t w, uint32_t h, uint32_t draws, const char *who);
void nr_cap_present(uint64_t present);   // nr_api.c, at each present: arms, starts, ends and writes the capture
