// Thread roles by the phone's cores: host/cpu_roles.c (the plan: host/cpu_topo.h). Declared weak, so a build without cpu_roles.c (a PC test link) still links:
//   call through DM_CPU_ROLE / DM_CPU_ROLE_TID, which do nothing there
#ifndef CPU_ROLES_H
#define CPU_ROLES_H
#include <stdint.h>
enum { DM_ROLE_ANY = 0,      // all cores (a new thread made by a pinned one: not its creator's cores)
       DM_ROLE_WORKER = 1,   // shares a frame's work: the game's job threads, the render workers, the completion and frame-generation threads
       DM_ROLE_ASSIST = 2,   // work a frame may wait for: pipeline builds, texture uploads and transcodes
       DM_ROLE_BG = 3 };     // work nothing waits for: prewarm, the shader cache, the touch scans
int dm_cpu_roles_on(void) __attribute__((weak));
void dm_cpu_role(int role, int keep) __attribute__((weak));              // the calling thread; keep=1: it lives as long as the game (moved again when the frame's threads move)
void dm_cpu_role_tid(int tid, int role, int keep) __attribute__((weak));
void dm_cpu_roles_frame(uint32_t cpus) __attribute__((weak));            // android_main.c pin_update: the cores the frame's two threads are on now
int dm_cpu_role_cores(int role) __attribute__((weak));                   // a pool's size for <role> work: its cores
#define DM_CPU_ROLE(r, k) do { if (dm_cpu_role) dm_cpu_role((r), (k)); } while (0)
#define DM_CPU_ROLE_TID(t, r, k) do { if (dm_cpu_role_tid) dm_cpu_role_tid((t), (r), (k)); } while (0)
#endif
