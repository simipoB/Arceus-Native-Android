// The Vulkan driver package (DM_VK_DRIVER=<folder>/<library>, chosen on the setup screen: Mesa Turnip for Adreno, Mesa PanVK for Mali), opened the same way by every
//   renderer and by the driver check: the NVN->Vulkan engine (nvn_vk.c vk_open), the native renderer (dm/gfx/native/nr_core.c vk_load) and the probe library
//   (probe/jni/probe_vk.c). Kept here, outside nvn_vk.c, so a build without the engine (Makefile.host NATIVE_ONLY=1) opens driver packages as before.
//   Through libadrenotools (BSD-2-Clause, shipped in the app with its hook libraries) first; when that is missing or fails, the library itself, RTLD_GLOBAL (PanVK
//   talks to the Mali kernel driver, kbase, on its own and needs none of the Adreno hooks; its own libraries resolve against it); when that fails too, NULL: the
//   caller opens the system's libvulkan. The package's sha256 (DM_VK_DRIVER_SHA256, DriverPackages.java: PanVK builds) goes into the log line.
//   Header only (static): each user builds it into its own library. The caller includes the Vulkan headers first (PFN_vkGetInstanceProcAddr)
#pragma once
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*vkdrv_log_fn)(const char *fmt, ...);
static inline int vkdrv_custom(void) { const char *d = getenv("DM_VK_DRIVER"); return d && *d; }   // a driver package is chosen (this start may still fall back)
// the package opened, or NULL (none chosen, not Android, or it could not be opened: then logged, and the caller opens the system's driver); *how: what was done
static void *vkdrv_open_custom(vkdrv_log_fn log, const char **how) {
    static const char *dummy; if (!how) how = &dummy;
    *how = "the system driver";
#ifdef __ANDROID__
    const char *drv = getenv("DM_VK_DRIVER");
    if (!drv || !*drv) return NULL;
    const char *sha = getenv("DM_VK_DRIVER_SHA256"); char sh[48] = "";
    if (sha && *sha) snprintf(sh, sizeof sh, " (sha256 %.16s\xe2\x80\xa6)", sha);
    char libdir[1024] = "", dir[1024]; Dl_info di;
    if (dladdr((void *)vkdrv_open_custom, &di) && di.dli_fname) { snprintf(libdir, sizeof libdir, "%s", di.dli_fname); char *e = strrchr(libdir, '/'); if (e) e[1] = 0; }   // the app's native library folder (the hook libraries)
    snprintf(dir, sizeof dir, "%s", drv); char *name = strrchr(dir, '/');
    void *at = dlopen("libadrenotools.so", RTLD_NOW);
    typedef void *(*open_fn)(int, int, const char *, const char *, const char *, const char *, const char *, void **);
    open_fn op = at ? (open_fn)dlsym(at, "adrenotools_open_libvulkan") : NULL;
    if (op && name) {
        char *lib = name + 1; *name = 0;   // folder / library name
        char ddir[1030]; snprintf(ddir, sizeof ddir, "%s/", dir);
        void *h = op(RTLD_NOW, 1 /* ADRENOTOOLS_DRIVER_CUSTOM */, NULL, libdir, ddir, lib, NULL, NULL);
        if (h) { *how = "custom driver (libadrenotools)"; if (log) log("Vulkan driver %s (opened through libadrenotools)%s", drv, sh); return h; }
    }
    if (at) { dlclose(at); at = NULL; }   // (its hooks are not wanted by a library opened directly)
    void *h = dlopen(drv, RTLD_NOW | RTLD_GLOBAL);
    if (h) { *how = "custom driver (opened directly)"; if (log) log("Vulkan driver %s (opened directly; libadrenotools %s)%s", drv, op ? "failed" : "missing", sh); return h; }
    *how = "the system driver (the custom one could not be opened)";
    if (log) log("[RED] Vulkan driver %s could not be opened (libadrenotools %s, directly: %s): the system driver is used", drv, op ? "failed" : "missing", dlerror());
#else
    (void)log;
#endif
    return NULL;
}
// the library's entry point: vkGetInstanceProcAddr, or a Mesa driver's loader entry point when it was opened directly (vk_icdGetInstanceProcAddr)
static inline PFN_vkGetInstanceProcAddr vkdrv_gipa(void *lib) {
    if (!lib) return NULL;
    PFN_vkGetInstanceProcAddr g = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!g) g = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    return g;
}
// "<base>_package" with a driver package chosen, else <base>: a crash marker per driver kind, so a crash on a package does not change the phone's own driver's start
static inline const char *vkdrv_mark(char *out, size_t n, const char *base) { snprintf(out, n, "%s%s", base, vkdrv_custom() ? "_package" : ""); return out; }
