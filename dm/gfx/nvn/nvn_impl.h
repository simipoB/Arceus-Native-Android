// What the NVN layer's files share for their implementations: hle_nvn.c (objects and command recording) and nvn_frame.c (the frame driver).
//   NVN(name, ret, ...) defines h_<name> and registers it in the swnvn section (hle_nvn.c nvn_init_slots fills the slot table from it, whichever file it is in);
//   NVN_FRAME(name) also lists an implementation in the game renderer's own table (the grnvn section, dm/gfx/gr/gr_nvn.c gr_impl): the frame driver the two
//   renderers share. NVN_WHERE marks the calling thread's slot for the load's wait profile; OLOG is DM_NVN_LOG's object log
#pragma once
#include "nvn_protos.h"

// The slot table (hle_nvn.c; the thunks in nvn_thunks.S index it by i*16) and what reads it: the per-frame call counts and DM_NVN_PROF's timing (nvn_frame.c)
#include "nvn_count.h"
typedef struct { _Atomic uint64_t cnt; void *fn; } nvn_slot_t;
extern nvn_slot_t nvn_slot[NVN_NFUNC];
extern const char *nvn_names[NVN_NFUNC];
extern void *nvn_real[NVN_NFUNC];
extern _Atomic uint64_t nvn_prof_ticks[NVN_NFUNC];
void nvn_cs_dump(void);     // DM_NVN_CMDSTAT's line, once a frame
void nvn_ft_poll(void);     // CPU-filled textures: uploads before a submission (tex_flush_upload profiles)

typedef struct { const char *name; void *fn; } nvn_impl;
#define NVN(name, ret, ...)                                                                       \
    static ret h_##name(__VA_ARGS__);                                                             \
    static const NVNT_##name chk_##name __attribute__((unused)) = h_##name;                       \
    __attribute__((used, section(DM_SECT("swnvn")))) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    static ret h_##name(__VA_ARGS__)
// Newer interfaces without prototypes: no signature check
#define NVN_NOPROTO(name, ret, ...)                                                               \
    static ret h_##name(__VA_ARGS__);                                                             \
    __attribute__((used, section(DM_SECT("swnvn")))) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    static ret h_##name(__VA_ARGS__)
// (after an NVN(name, ...) definition: the game renderer takes the same function; the entry has gr_nvn.c's gr_own_fn layout)
#define NVN_FRAME(name) __attribute__((used, section(DM_SECT("grnvn")))) static const nvn_impl gf_##name = {#name, (void *)h_##name}

extern int nvn_g_log;   // DM_NVN_LOG (hle_nvn.c nvn_init_slots)
#define OLOG(...) do { if (nvn_g_log) LOG("[nvn] " __VA_ARGS__); } while (0)

// Boolean parameters: Switch callers do not extend them, only look at the low 8 bits
#define B(x) ((x) & 0xff)

// The NVN call a thread is in (fable-loads.md I2, the load's wait profile in android_main.c): see hle_nvn.c nvn_where_enter
#ifdef __linux__
const char *nvn_where_enter(const char *nm);
void nvn_where_leave(const char **prev);
#define NVN_WHERE() const char *nvn_wprev_ __attribute__((cleanup(nvn_where_leave), unused)) = nvn_where_enter(__func__ + 2)   // (h_nvn... → nvn...)
#else
#define NVN_WHERE() do { } while (0)
#endif
