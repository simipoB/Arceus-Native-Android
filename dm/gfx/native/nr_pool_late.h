// A game memory pool given back without stopping the GPU (nr_core.c nr_pool_del_late, from hle_nvn.c nvnMemoryPoolFinalize; DM_NR_POOL_LATE=0: the wait as before)
//   The game's pages come back to it at once as ordinary memory with the same content (nr_pool_fd.c); from then on nothing the game writes there reaches the GPU's
//   memory. Only the GPU's side, the buffer and the memory under it, has to stay until the GPU is done with it: it waits here. Before 12-27 every pool waited for
//   the whole GPU to be idle, under the lock the drawing thread needs: Legends: Z-A frees 40 to 70 pools a second while the city is loaded around a walking player,
//   and the first phone play (S26+) lost 13-17 ms of each frame to it, 45-50 ms frames, the GPU's clock down and the automatic resolution with it; none while standing.
//   An entry goes when the submission that was open or next when it came is done, and 8 frames have passed (the same as nr_tex.c's grave), PL_TICK a frame at most.
//   Over PL_HELD bytes nothing more is taken: the caller waits for the GPU as before. Pure but for its lock; test: tests/t_pool_free.c
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
enum { PL_FRAMES = 8, PL_TICK = 24 };
#define PL_HELD (96ull << 20)
typedef struct { uint64_t buf, mem, bytes, fence, frame; } pl_ent;
typedef struct { pthread_mutex_t mu; pl_ent *e; int n, cap; uint64_t frame, held, peak, taken, bytes, refused; } pool_late;
#define POOL_LATE_INIT { .mu = PTHREAD_MUTEX_INITIALIZER }
static inline int pl_place(pool_late *p) {   // (under the lock) a place for one more; 0: no memory for the list
    if (p->n < p->cap) return 1;
    int c = p->cap ? 2 * p->cap : 256; pl_ent *q = realloc(p->e, (size_t)c * sizeof *q); if (!q) return 0;
    p->e = q; p->cap = c; return 1;
}
// room for one more of this size? (asked first: after pl_add there is no way back)
static inline int pl_room(pool_late *p, uint64_t bytes) {
    pthread_mutex_lock(&p->mu); int ok = bytes <= PL_HELD && p->held <= PL_HELD - bytes && pl_place(p);
    if (!ok) p->refused++;
    pthread_mutex_unlock(&p->mu); return ok;
}
// fence: the value the open submission will get, or the next one (nr_next_fence). 0: not taken, no memory for the list. A place is made here too: two threads can have been told
//   of the same last one, and the second then waited for the GPU without the lock the submissions are under (12-31)
static inline int pl_add(pool_late *p, uint64_t buf, uint64_t mem, uint64_t bytes, uint64_t fence) {
    pthread_mutex_lock(&p->mu); int ok = pl_place(p);
    if (ok) { p->e[p->n++] = (pl_ent){ buf, mem, bytes, fence, p->frame }; p->held += bytes; if (p->held > p->peak) p->peak = p->held; p->taken++; p->bytes += bytes; }
    pthread_mutex_unlock(&p->mu); return ok;
}
// once a frame: done, the newest submission known to be finished. gone() destroys one; oldest first, outside the lock
static inline int pl_tick(pool_late *p, uint64_t done, void (*gone)(uint64_t buf, uint64_t mem)) {
    pl_ent out[PL_TICK]; int n = 0, k = 0;
    pthread_mutex_lock(&p->mu); p->frame++;
    for (int i = 0; i < p->n; i++) { pl_ent *e = &p->e[i];
        if (n < PL_TICK && e->fence <= done && p->frame - e->frame > PL_FRAMES) { out[n++] = *e; p->held -= e->bytes; } else p->e[k++] = *e; }
    p->n = k; pthread_mutex_unlock(&p->mu);
    for (int i = 0; i < n; i++) gone(out[i].buf, out[i].mem);
    return n;
}
