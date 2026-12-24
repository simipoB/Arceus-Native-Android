// Changing one function of a running game's compiled code, for both games: one word of the game is replaced by a branch to an island of ours within 128 MB.
//   dt_replace   the function goes to our C; *orig calls the game's own (its first word moved to a trampoline and made right there)
//   dt_probe     a callback at ANY instruction, with every register to read or change, then the game goes on
//   dt_check     the running game's own test: every Nth call runs ours, puts the memory back, runs the game's, compares; the game's result is always the one kept.
//                A difference or a crash in ours sends that one function back to the game's for good. For test runs only: another thread can see ours half done, and a
//                function that allocates or leaves by a longjmp (the script engine's) must not be tested this way
// Why one word and not 16 bytes (LDR X16 / BR X16 / address): 29,328 of Shield's 108,719 functions and 28,872 of Arceus's 158,886 are shorter than 16 bytes, and 722 / 768 jump back
//   into bytes 4..15 of their own start (loops), which would land in the middle of the address. A jump back to the first word itself is the same as calling the function
//   again with new arguments (nothing has run before it), so one word is right for every function.
#ifndef DT_H
#define DT_H
#include <stdint.h>
#include <stddef.h>
typedef struct { uint8_t *p; uint32_t cap, used; } dt_area;                 // code space within 128 MB of the game's code; writable while hooks go in, then read + execute
typedef struct { uint64_t x[31], sp, nzcv, pc; __uint128_t q[32]; } dt_ctx;  // 0x000 x0.., 0x0f8 sp, 0x100 nzcv, 0x108 pc (where the probe is), 0x110 q0..
typedef struct { void *p; uint32_t n; } dt_span;                            // memory a function writes
typedef void (*dt_cb)(dt_ctx *c, void *user);
enum { DT_OK, DT_FULL, DT_FAR, DT_WORD, DT_EXCLUSIVE };                       // no room left; more than 128 MB away; a word that cannot be moved; between a LDXR and its STXR
enum { DT_GAME, DT_OURS, DT_CHECK };
enum { DT_GOOD, DT_DIFF_RET, DT_DIFF_MEM, DT_CRASH };
typedef struct dt_rec {
    uint32_t state;                                        // 0x00 DT_*
    uint32_t every;                                        // 0x04 DT_CHECK: one call in every (a power of two) is compared, the rest are the game's
    uint32_t calls, pad;                                   // 0x08
    void *ours, *orig;                                     // 0x10 0x18
    int (*spans)(const dt_ctx *c, dt_span *s, int max);    // what it writes, from its arguments
    uint8_t ret_x, ret_q, stack;                           // bytes of x0 / q0 that are its result; 16-byte units of arguments on the stack
    uint32_t checked, bad, bad_at; const char *name;       // compared; DT_DIFF_* / DT_CRASH; the first byte that differs
} dt_rec;
int dt_move(uint32_t w, uint64_t from, uint32_t *o, int inside);            // w, which stood at from, made to work at o, then on to from + 4; words written, 0 = cannot
int dt_replace(dt_area *a, void *fn, const void *ours, void **orig);
int dt_probe(dt_area *a, void *at, dt_cb cb, void *user);
int dt_check(dt_area *a, void *fn, dt_rec *r);             // r->ours, spans, ret_*, every, name, state set by the caller
int dt_fault(uint64_t *pc, uint64_t *sp, uint64_t *x0);    // crash.c, after every other fault hook has declined: 1 = the crash was in ours under test, the registers now go back to the test
void dt_bad(const dt_rec *r);                              // weak: told once when a function is given back to the game (log it, write its name to the list the next start reads)
int dt_open(dt_area *a, uint8_t *code, uint64_t len);       // room of its own near the game's code (not part of the game's image: its memory pool is worked out from that); 1 = there
int dt_seal(dt_area *a);                                    // hooks are in: read + execute
// wraps.c: what the two games get. ok: these words of the game may be changed (no trampoline of the setup's there). Returns the places changed
int dm_wraps(uint8_t *base, uint64_t text_end, dt_area *a, int game, int (*ok)(uint64_t off, uint32_t bytes));
#endif
