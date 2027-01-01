// Native renderer: game memory pools on GPUs without VK_EXT_external_memory_host (Adreno's and Mali's Android drivers). Owner: session 28 (e4 owns the rest of
// dm/gfx/native). Ported from the older replay's routes (dm/gfx/nvn/nvn_vk.c, mtl_init's "memory pools" choice and pool_back's fd / heap routes), without their
// crash markers and per-driver quirk table, which stay to be ported where a phone shows they are needed.
//
// Two routes, both leaving one memory that the game's pointers and the GPU address alike, without copies:
// - export: the driver's own memory (a dedicated allocation, preferably cached and coherent) exported as an fd (a dma-buf where the driver exports one, else an opaque
//   fd), filled with what the pool holds, then mapped shared over the pool's pages in one step (mmap MAP_FIXED). The driver's own mapping is never touched (moving it
//   broke Adreno: freed mappings handed out again). The S25+ (Adreno 830) runs this one, as an opaque fd.
// - heap: a dma-buf from Android's heap (/dev/dma_heap/system-uncached, else system), imported into the driver and mapped over the pool: drivers that import dma-bufs
//   but export nothing (Mali-G615 / G720 / G57).
// A pool the route cannot back returns 0 (nr_core.c then leaves it as it was); a failure on the first pool switches the route off for the run, after the other route was
// tried once where there is one: the export after the heap (Xclipse 9xx), the heap after the export (12-31: g_heap_next).
// When the game frees the pool, nr_pool_fd_del gives the pages back as ordinary memory with the same content, in one step (pool_pages.h), then frees the GPU memory.
// Switches (env.txt): DM_VK_NO_FDMAP=1 neither route; DM_VK_DMAHEAP=1 the heap route first, 0 never (nor as the second choice); DM_VK_NO_DMABUF=1 no dma-buf export (opaque fd only).
#include "nr.h"
#include "vk_quirks.h"   // (Q_HOST_IMPORT_OFF)
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#ifdef __linux__
#include <sys/ioctl.h>
#include "pool_pages.h"
#endif

static const VkBufferUsageFlags POOL_USE = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
    VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;   // (as nr_core.c's BUF_ALL)

enum { RT_NONE, RT_EXPORT, RT_HEAP };
static int g_route;                     // decided by nr_pool_fd_dev_exts, before the device exists
static int g_proven;                    // a pool went through: later failures are that pool's alone
static int g_exp_next;                  // the heap route was taken first where the driver exports a dma-buf too: that route if the first pool fails on the heap
static int g_heap_next;                 // the export was taken first where the driver takes dma-bufs too and a heap is there: the heap if the first pool fails on the export
static int g_second;                    // ... and that is where the pools come from: no phone has been seen on it, so its first pool is read back by the GPU
static VkExternalMemoryHandleTypeFlagBits g_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
static int g_heapfd = -1; static const char *g_heapname;
static PFN_vkGetMemoryFdKHR p_getfd;
static PFN_vkGetMemoryFdPropertiesKHR p_fdprops;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int env_is(const char *k, int v) { const char *e = getenv(k); return e && *e && atoi(e) == v; }

#ifdef __linux__
struct nr_heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };   // (linux/dma-heap.h)
#define NR_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct nr_heap_alloc)
static int heap_open(void) {   // uncached first: the GPU sees the game's writes without cache upkeep
    static const char *heaps[] = { "/dev/dma_heap/system-uncached", "/dev/dma_heap/system" };
    for (int i = 0; i < 2 && g_heapfd < 0; i++) if ((g_heapfd = open(heaps[i], O_RDONLY | O_CLOEXEC)) >= 0) g_heapname = heaps[i];
    return g_heapfd >= 0;
}
static int heap_there(void) { return !access("/dev/dma_heap/system-uncached", R_OK) || !access("/dev/dma_heap/system", R_OK); }
static int heap_alloc(size_t n) { struct nr_heap_alloc d = { .len = n, .fd_flags = O_RDWR | O_CLOEXEC }; return ioctl(g_heapfd, NR_HEAP_IOCTL_ALLOC, &d) < 0 ? -1 : (int)d.fd; }
static int pp_hook(void *addr, int is_write, void *uc) { (void)is_write; (void)uc; return pp_fault(addr); }
#include <sys/stat.h>
// Where the memory starts inside the exported file. Not always at 0: lavapipe keeps it a page in (its vkMapMemory pointer is 4 KB into its own mapping of the same
// memfd), and mapping the fd from 0 shifted every pool by a page (the GPU read zeros). Found from the driver's own mapping of the memory: the /proc/self/maps line
// holding it, when that line is the exported file (same inode), gives its file offset. Otherwise 0, as the Android drivers have it
static off_t fd_offset(VkDeviceMemory m, int fd) {
    static off_t known = -1; if (known >= 0) return known;   // (the same for every pool of a driver: found once; reading /proc/self/maps per pool cost the loader seconds)
    void *p = NULL; off_t o = 0; struct stat st;
    if (fstat(fd, &st) || nrv.vkMapMemory(N.dev, m, 0, VK_WHOLE_SIZE, 0, &p) || !p) return 0;
    FILE *mf = fopen("/proc/self/maps", "r"); char ln[512];
    while (mf && fgets(ln, sizeof ln, mf)) { unsigned long s0, e0, fo, ino; char pr[8]; unsigned mj, mn;
        if (sscanf(ln, "%lx-%lx %7s %lx %x:%x %lu", &s0, &e0, pr, &fo, &mj, &mn, &ino) == 7 && (uintptr_t)p >= s0 && (uintptr_t)p < e0) {
            if (ino == (unsigned long)st.st_ino && ino) o = (off_t)((uintptr_t)p - s0 + fo);
            break; } }
    if (mf) fclose(mf);
    PFN_vkUnmapMemory um = (PFN_vkUnmapMemory)nrv.vkGetDeviceProcAddr(N.dev, "vkUnmapMemory"); if (um) um(N.dev, m);
    if (o & (getpagesize() - 1)) { NRED_ONCE(fdoff, "memory pools: the memory starts %#llx bytes into its file, not on a page: mapped from 0", (unsigned long long)o); o = 0; }
    else if (o) { static int said; if (!said++) NLOG("memory pools: the driver's memory starts %#llx bytes into the exported file (lavapipe): mapped from there", (unsigned long long)o); }
    known = o;
    return o;
}
#endif
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) __attribute__((weak));

// Which route, from the physical device (N.inst, N.pd, N.props set); appends the device extensions it needs to dext. Called before vkCreateDevice, only when the
// device has no host import
void nr_pool_fd_dev_exts(const char **dext, uint32_t *n) {
    g_route = RT_NONE;
#ifdef __linux__
    if (env_is("DM_VK_NO_FDMAP", 1)) { NLOG("memory pools: fd routes off (DM_VK_NO_FDMAP=1)"); return; }
    uint32_t ne = 0; nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep); nrv.vkEnumerateDeviceExtensionProperties(N.pd, NULL, &ne, ep);
    int has_fd = 0, has_dmabuf = 0, has_xmem = 0;
    for (uint32_t i = 0; i < ne; i++) { has_fd |= !strcmp(ep[i].extensionName, "VK_KHR_external_memory_fd"); has_dmabuf |= !strcmp(ep[i].extensionName, "VK_EXT_external_memory_dma_buf");
        has_xmem |= !strcmp(ep[i].extensionName, "VK_KHR_external_memory"); }
    int v10 = N.props.apiVersion < VK_API_VERSION_1_1;
    if (!has_fd || (v10 && !has_xmem)) { free(ep); NLOG("[RED] memory pools: no VK_KHR_external_memory_fd: no fd route (pools not drawn)"); return; }
    if (env_is("DM_VK_NO_DMABUF", 1)) has_dmabuf = 0;
    // (a Vulkan 1.0 GPU: the KHR name, VK_KHR_external_memory_capabilities (nr_core.c enables it); the core name there is a 1.1 call it does not have)
    PFN_vkGetPhysicalDeviceExternalBufferProperties xbp = v10 ? NULL : (PFN_vkGetPhysicalDeviceExternalBufferProperties)nrv.vkGetInstanceProcAddr(N.inst, "vkGetPhysicalDeviceExternalBufferProperties");
    if (!xbp) xbp = (PFN_vkGetPhysicalDeviceExternalBufferProperties)nrv.vkGetInstanceProcAddr(N.inst, "vkGetPhysicalDeviceExternalBufferPropertiesKHR");
    VkExternalMemoryFeatureFlags feat[2] = { 0, 0 };   // dma-buf, opaque fd
    for (int i = 0; i < 2 && xbp; i++) {
        if (i == 0 && !has_dmabuf) continue;
        VkPhysicalDeviceExternalBufferInfo xi = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = POOL_USE,
            .handleType = i ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT : VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
        VkExternalBufferProperties xp = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES };
        xbp(N.pd, &xi, &xp); feat[i] = xp.externalMemoryProperties.externalMemoryFeatures;
    }
    NLOG("memory pools: external buffer features: dma-buf %#x, opaque fd %#x", (unsigned)feat[0], (unsigned)feat[1]);
    int heap_want = env_is("DM_VK_DMAHEAP", 1), heap_never = env_is("DM_VK_DMAHEAP", 0), heap_auto = 0;
    int exp_dmabuf = feat[0] & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT, exp_opaque = feat[1] & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    int imp_dmabuf = has_dmabuf && (feat[0] & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
    // A Samsung GPU that lists host import (the Xclipse 940; nr_core.c leaves the import out there): the heap first, the route the older engine ran on that GPU
    //   (Galar #385: 29,400 frames, no failed submission; the driver had crashed exporting its memory there), and the export only if the heap can not be had. The 530 / 540 list no import and stay on the export, which they play on (#473, Paldea #30)
    if (nr_q(Q_HOST_IMPORT_OFF) && imp_dmabuf && !heap_want && !heap_never && !(getenv("DM_VK_DMAHEAP") && *getenv("DM_VK_DMAHEAP"))) {
        int himp = 0; for (uint32_t i = 0; i < ne; i++) himp |= !strcmp(ep[i].extensionName, "VK_EXT_external_memory_host");
        if (himp && heap_there()) heap_want = heap_auto = 1;
    }
    free(ep);
    if (!heap_want && (exp_dmabuf || exp_opaque || !xbp)) {   // (no query at all, a 1.0 instance: the opaque fd, tried)
        g_route = RT_EXPORT; g_type = exp_dmabuf ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    } else if (imp_dmabuf && !heap_never) {
        if (heap_open()) { g_route = RT_HEAP; g_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT; g_exp_next = heap_auto && exp_dmabuf; }
        else if (heap_auto && (exp_dmabuf || exp_opaque)) { g_route = RT_EXPORT; g_type = exp_dmabuf ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT; }
        else NLOG("[RED] memory pools: the driver imports dma-bufs but no dma-buf heap opens (errno %d)", errno);
    } else if (has_dmabuf && !heap_want) {   // Mali lists no exportable buffer, and an export tried anyway worked on some: tried, it falls back by itself
        g_route = RT_EXPORT; g_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    }
    if (g_route == RT_NONE) { NLOG("[RED] memory pools: the driver neither exports nor imports buffer memory: no fd route (pools not drawn)"); return; }
    // The export can fail where the driver offers it: MediaTek's for the PowerVR BXM-8-256 hands out memory that can not be mapped (errno 38, Galar #431 / #441), and the phone was
    //   sent to the older engine. A dma-buf from the heap can be mapped by any process that may open the heap: where the driver takes dma-bufs too it is tried once before that. Its
    //   extension has to be on from the start. Not on Qualcomm's and Samsung's GPUs, which play on the routes above
    g_heap_next = g_route == RT_EXPORT && imp_dmabuf && !heap_never && N.props.vendorID != 0x5143 && N.props.vendorID != 0x144D && heap_there();
    if (v10) dext[(*n)++] = "VK_KHR_external_memory";
    dext[(*n)++] = "VK_KHR_external_memory_fd";
    if (g_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT || g_heap_next) dext[(*n)++] = "VK_EXT_external_memory_dma_buf";
    NLOG("memory pools: %s%s", g_route == RT_HEAP ? "dma-bufs from Android's heap imported into the driver and mapped over the pools (to try)"
                          : g_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? "the driver's memory exported as a dma-buf and mapped over the pools (to try)"
                                                                                     : "the driver's memory exported as an opaque fd and mapped over the pools (to try)",
         g_heap_next ? "; if that fails on the first pool, dma-bufs from Android's heap (DM_VK_DMAHEAP=0: not)" : "");
#else
    (void)dext; (void)n;
#endif
}

int nr_pool_fd_route(void) { return g_route; }   // 0 none, 1 export, 2 heap

// Backs the pool at [mem, mem+size): its pages become GPU memory with the same content. *buf / *dm: the buffer (bound) and its memory; *shift: mem - the buffer's
// start (the buffer covers whole pages). 1 when it did, 0 when not (nothing changed then)
int nr_pool_fd_add(const void *mem, uint64_t size, VkBuffer *buf, VkDeviceMemory *dm, VkDeviceSize *shift) {
#ifdef __linux__
    if (g_route == RT_NONE || !N.dev || !mem || !size) return 0;
    pthread_mutex_lock(&g_mu);
    { static int hooked; if (!hooked++ && dm_fault_hook_register) dm_fault_hook_register(pp_hook); }
    if (!p_getfd) p_getfd = (PFN_vkGetMemoryFdKHR)nrv.vkGetDeviceProcAddr(N.dev, "vkGetMemoryFdKHR");
    if (!p_fdprops) p_fdprops = (PFN_vkGetMemoryFdPropertiesKHR)nrv.vkGetDeviceProcAddr(N.dev, "vkGetMemoryFdPropertiesKHR");
    uintptr_t pg = (uintptr_t)getpagesize(), a = (uintptr_t)mem & ~(pg - 1), b = ((uintptr_t)mem + size + pg - 1) & ~(pg - 1); size_t n = b - a;
    VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = g_type };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = n, .usage = POOL_USE };
    VkBuffer bf = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; int fd = -1; void *tmp = MAP_FAILED; const char *why = NULL; int err = 0; off_t fo = 0;
    VkResult r = nrv.vkCreateBuffer(N.dev, &bi, NULL, &bf);
    if (r) { why = "the driver refused an external buffer"; goto fail; }
    VkMemoryRequirements rq; nrv.vkGetBufferMemoryRequirements(N.dev, bf, &rq);
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = bf };   // a mapping of its own, never part of a bigger block
    void *dedp = N.props.apiVersion >= VK_API_VERSION_1_1 ? &ded : NULL;
    if (g_route == RT_EXPORT) {
        if (!p_getfd) { why = "no vkGetMemoryFdKHR"; goto fail; }
        VkExportMemoryAllocateInfo ex = { .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = dedp, .handleTypes = g_type };
        uint32_t t = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if ((N.memp.memoryTypes[t].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) != (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            t = nr_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = rq.size > n ? rq.size : n, .memoryTypeIndex = t };
        if ((r = nrv.vkAllocateMemory(N.dev, &ai, NULL, &m))) { why = "exportable memory not allocated"; goto fail; }
        VkMemoryGetFdInfoKHR gi = { .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = m, .handleType = g_type };
        if ((r = p_getfd(N.dev, &gi, &fd)) || fd < 0) { fd = -1; why = "the memory not exported"; goto fail; }
        fo = fd_offset(m, fd);
    } else {
        size_t hn = ((rq.size > n ? rq.size : n) + pg - 1) & ~(pg - 1);
        if ((fd = heap_alloc(hn)) < 0) { err = errno; why = "no dma-buf from the heap"; goto fail; }
        VkMemoryFdPropertiesKHR fp = { .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
        if (!p_fdprops || p_fdprops(N.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fp)) { why = "the dma-buf's memory types not readable"; goto fail; }
        uint32_t bits = rq.memoryTypeBits & fp.memoryTypeBits; if (!bits) { why = "no memory type both the buffer and the dma-buf accept"; goto fail; }
        int vfd = dup(fd); if (vfd < 0) { err = errno; why = "dup"; goto fail; }
        VkImportMemoryFdInfoKHR im = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .pNext = dedp, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = vfd };
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &im, .allocationSize = hn,
                                    .memoryTypeIndex = nr_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
        if ((r = nrv.vkAllocateMemory(N.dev, &ai, NULL, &m))) { close(vfd); m = VK_NULL_HANDLE; why = "the driver did not import the dma-buf"; goto fail; }   // (it owns vfd only on success)
    }
    if ((tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, fo)) == MAP_FAILED) { err = errno; why = "the fd not mappable"; goto fail; }
    memcpy(tmp, (const void *)a, n);   // what the pool holds, into the GPU memory (a pool just made: the game's own pages, readable); then its pages become that memory in one step
    if (mmap((void *)a, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, fo) != (void *)a) {
        // the pool's pages may already be gone (a refused MAP_FIXED can unmap first): the game gets its content back as ordinary memory
        err = errno; void *c = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (c != MAP_FAILED) { memcpy(c, tmp, n); pages_back(a, n, c); }
        why = "mapping it over the pool failed"; goto fail;
    }
    munmap(tmp, n); close(fd);
    if ((r = nrv.vkBindBufferMemory(N.dev, bf, m, 0))) NLOG("[RED] memory pool %p: vkBindBufferMemory %d", mem, r);   // (the pages are already the GPU memory's: kept)
    *buf = bf; *dm = m; *shift = (VkDeviceSize)((uintptr_t)mem - a);
    int try2 = g_second && !g_proven, same = !(try2 && r);
    if (same && (try2 || getenv("DM_NR_POOL_FD_CHECK"))) {   // the GPU reads what the CPU wrote through the pool's pages: the first and last 16 bytes, copied out by the GPU
        void *rm; VkBuffer rb = nr_buf_make(32, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &rm, NULL);
        uint8_t keep0 = *(uint8_t *)a, keep1 = *((uint8_t *)a + n - 1); *(volatile uint8_t *)a = 0xa5; *((volatile uint8_t *)a + n - 1) = 0x5a;   // (put back below)
        uint8_t want[32]; memcpy(want, (const void *)a, 16); memcpy(want + 16, (const uint8_t *)a + n - 16, 16);
        VkCommandBuffer cb = nr_once_begin();
        VkBufferCopy cp[2] = { { 0, 0, 16 }, { n - 16, 16, 16 } }; nrv.vkCmdCopyBuffer(cb, bf, rb, 2, cp);
        nr_once_end(cb);
        same = !memcmp(want, rm, 32);
        NLOG("memory pool %p+%#zx: GPU check %s (first bytes CPU %02x%02x%02x%02x GPU %02x%02x%02x%02x)", (void *)a, n, !same ? "[RED] DIFFERS" : "same",
             want[0], want[1], want[2], want[3], ((uint8_t *)rm)[0], ((uint8_t *)rm)[1], ((uint8_t *)rm)[2], ((uint8_t *)rm)[3]);
        *(uint8_t *)a = keep0; *((uint8_t *)a + n - 1) = keep1;
    }
    if (try2 && !same) {   // (the driver took the dma-buf, but the GPU does not read the game's memory: the pages back, no route)
        NLOG("[RED] memory pools: dma-bufs from Android's heap taken by the driver, but not the same memory for the GPU: off for this run");
        g_route = RT_NONE; pthread_mutex_unlock(&g_mu); nr_pool_fd_del(mem, size, bf, m); *buf = VK_NULL_HANDLE; *dm = VK_NULL_HANDLE; return 0; }
    if (!g_proven) { g_proven = 1; NLOG("memory pools: %s works (first pool %p, %zu KB)", g_route == RT_HEAP ? g_heapname : g_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? "dma-buf export" : "opaque-fd export", mem, n >> 10); }
    pthread_mutex_unlock(&g_mu);
    return 1;
fail:
    if (tmp != MAP_FAILED) munmap(tmp, n);
    if (fd >= 0) close(fd);
    if (m) nrv.vkFreeMemory(N.dev, m, NULL);
    if (bf) nrv.vkDestroyBuffer(N.dev, bf, NULL);
    if (!g_proven) { int h2 = g_heap_next && heap_open(); g_heap_next = 0;
        NLOG("%smemory pools: %s route failed on the first pool (%s; VkResult %d, errno %d): %s", g_exp_next || h2 ? "" : "[RED] ", g_route == RT_HEAP ? "the dma-buf heap" : "the export", why, r, err,
             g_exp_next ? "the export tried" : h2 ? "a dma-buf from Android's heap tried" : "off for this run");
        if (h2) {   // (the app hears of it before the driver gets the first one: a crash in there, or in the first minutes on it, goes to the older engine: nr_fallback.h)
            extern void dm_nr_heap_note(void) __attribute__((weak)); if (dm_nr_heap_note) dm_nr_heap_note();
            g_second = 1; g_route = RT_HEAP; g_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT; pthread_mutex_unlock(&g_mu); return nr_pool_fd_add(mem, size, buf, dm, shift); }
        if (g_exp_next) { g_exp_next = 0; g_route = RT_EXPORT; pthread_mutex_unlock(&g_mu); return nr_pool_fd_add(mem, size, buf, dm, shift); }   // (Xclipse with host import: heap_auto above)
        g_route = RT_NONE; }
    else NRED_ONCE(poolfd, "memory pool %p+%#llx: %s (VkResult %d, errno %d): this pool left as it is", mem, (unsigned long long)size, why, r, err);
    pthread_mutex_unlock(&g_mu);
    return 0;
#else
    (void)mem; (void)size; (void)buf; (void)dm; (void)shift; return 0;
#endif
}

// The game freed the pool: its pages back as ordinary memory with the same content, in one step. 1: they are; 0: they stay mapped to the GPU memory, which must then be kept
int nr_pool_fd_back(const void *mem, uint64_t size) {
#ifdef __linux__
    uintptr_t pg = (uintptr_t)getpagesize(), a = (uintptr_t)mem & ~(pg - 1), b = ((uintptr_t)mem + size + pg - 1) & ~(pg - 1); size_t n = b - a;
    void *c = pages_copy(a, n);
    if (c == MAP_FAILED) NLOG("[RED] memory pool %p: no memory to give its pages back (errno %d): left mapped to the GPU memory, which is kept", mem, errno);
    else { int s = pp_begin(a, n); pages_back(a, n, c); pp_end(s); }
    return c != MAP_FAILED;
#else
    (void)mem; (void)size; return 0;
#endif
}
// (after the GPU is done with it: the caller waited) its pages back, then the buffer and the GPU memory go
void nr_pool_fd_del(const void *mem, uint64_t size, VkBuffer buf, VkDeviceMemory dm) {
    int back = nr_pool_fd_back(mem, size);
    nrv.vkDestroyBuffer(N.dev, buf, NULL);
    if (back) nrv.vkFreeMemory(N.dev, dm, NULL);
}
