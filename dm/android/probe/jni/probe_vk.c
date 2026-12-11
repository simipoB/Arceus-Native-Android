// probe_vk.h: the self-tests' Vulkan functions from the driver the game uses
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // (dladdr on glibc: the PC test harness)
#endif
#include "probe_vk.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define PV_DEF(f) PFN_##f pv_##f;
PV_PRE(PV_DEF) PV_INST(PV_DEF)
static PFN_vkGetInstanceProcAddr s_gipa;

// the driver the game uses, opened as the game opens it (dm/gfx/nvn/vk_driver_open.h: the same function the renderers call), else the system's
#include "vk_driver_open.h"
static void *pv_open(const char *drv, const char **how) {
    const char *was = getenv("DM_VK_DRIVER"); char keep[1024] = ""; if (was) snprintf(keep, sizeof keep, "%s", was);
    if (drv) setenv("DM_VK_DRIVER", drv, 1);   // (the driver asked for: the caller's, which is the game's)
    void *h = vkdrv_open_custom(NULL, how);
    if (drv) { if (was) setenv("DM_VK_DRIVER", keep, 1); else unsetenv("DM_VK_DRIVER"); }
    if (h) return h;
    h = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return h ? h : dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);   // (desktop Linux: the PC test harness)
}
int pv_load(const char *driver, const char **how) {
    static const char *dummy; if (!how) how = &dummy;
    void *h = pv_open(driver, how); if (!h) return -1;
    s_gipa = vkdrv_gipa(h); if (!s_gipa) return -1;   // (a Mesa driver opened directly: its loader entry point)
#define PV_G(f) pv_##f = (PFN_##f)s_gipa(VK_NULL_HANDLE, #f);
    PV_PRE(PV_G)
#undef PV_G
    return pv_vkCreateInstance ? 0 : -1;
}
void pv_load_instance(VkInstance inst) {
#define PV_I(f) pv_##f = (PFN_##f)s_gipa(inst, #f);
    PV_INST(PV_I)
#undef PV_I
}
PFN_vkVoidFunction pv_instance_proc(VkInstance inst, const char *name) { return s_gipa ? s_gipa(inst, name) : NULL; }
