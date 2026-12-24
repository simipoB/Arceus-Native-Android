// The game may free or reuse a lock, condition variable or address as soon as the wait on it returns: hle_thread.c must not touch that memory after it told a waiting thread to
//   go on. With DM_SVC_RETAKE=1 the woken thread had to take the SVC lock G before it could return, which hid a key cleared after the wakes (0x1D); with 0 it returns at once.
// F1  one waiter, fixed: the hook sits in 0x1D after the waiters are told, G still held, and holds G until the waiter returned from 0x1C and refilled the memory (or 20 ms, when it
//     cannot return without G). The refilled words must stay as they are.
// F2  the key's value: 1 while a waiter is left, 0 when a signal takes the last ones (count 1 of 2, 1 of 1, 5 of 3, all of 2)
// F3  a signal of a key that is 0 returns while another thread holds G (the hook), and changes nothing
// F4  stress (T_SECS, default 5): waits on malloc'd memory freed by the waiter at once, woken through 0x1D, 0x1B and 0x35; the words are refilled first and looked at again before
//     free, and the thread sanitizer build sees any later access
// Builds: t_cv_free, and t_cv_free_late (-DDM_TEST_KEY_LATE: the key cleared after the wakes, as before), which must find the overwritten key in F1 with DM_SVC_RETAKE=0
#include "../dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
int svc_thread(int num, uint64_t *regs);
uint32_t svc_thread_main_init(void);
uint32_t dm_test_thread_register(int prio);
void (*dm_test_cv_after_release)(void);
void (*dm_test_cv_after_wake)(void);
#define WBIT 0x40000000u
#define R_TIMEOUT 0xEA01u
#define R_BAD_STATE 0xFA01u
#define FILL 0xA5A5A5A5u
typedef struct { _Atomic uint32_t mx, key, word, flag; } obj_t;
static __thread uint32_t my_tag;
static _Atomic int g_err;
static void err(const char *what) { if (atomic_fetch_add(&g_err, 1) < 20) printf("ERROR: %s\n", what); }
static uint64_t svc(int num, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) { uint64_t r[32] = { a0, a1, a2, a3 }; svc_thread(num, r); return r[0]; }
#define P(x) ((uint64_t)(uintptr_t)(x))
static uint64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void relax(int n) { for (volatile int k = 0; k < n; k++) {} }
static void mx_lock(_Atomic uint32_t *m) {
    for (;;) {
        uint32_t v = 0; if (atomic_compare_exchange_strong(m, &v, my_tag)) return;
        if (!(v & WBIT)) { uint32_t nv = v | WBIT; if (!atomic_compare_exchange_strong(m, &v, nv)) continue; v = nv; }
        svc(0x1A, v & ~WBIT, P(m), my_tag, 0);
        if ((atomic_load(m) & ~WBIT) == my_tag) return;
    }
}
static void mx_unlock(_Atomic uint32_t *m) { uint32_t v = my_tag; if (!atomic_compare_exchange_strong(m, &v, 0)) svc(0x1B, P(m), 0, 0, 0); }
static void refill(obj_t *o) { atomic_store(&o->mx, FILL); atomic_store(&o->key, FILL); atomic_store(&o->word, FILL); atomic_store(&o->flag, FILL); }
static int intact(obj_t *o) { return atomic_load(&o->mx) == FILL && atomic_load(&o->key) == FILL && atomic_load(&o->word) == FILL && atomic_load(&o->flag) == FILL; }

// ---------- F1 ----------
enum { F1_N = 60 };
static obj_t *_Atomic f1o; static _Atomic int f1_ret, f1_seen; static int f1_early, f1_bad;
static void f1_hook(void) {   // in the signaller's 0x1D, G held, the waiter told
    uint64_t t0 = mono(); while (!atomic_load(&f1_ret) && mono() - t0 < 20000000) relax(20);
    if (atomic_load(&f1_ret)) f1_early++;
}
static void *f1_waiter(void *p) {
    (void)p; my_tag = dm_test_thread_register(44);
    for (int i = 0; i < F1_N; i++) {
        while (atomic_load(&f1_seen) != i) sched_yield();
        static obj_t o; memset((void *)&o, 0, sizeof o); atomic_store(&f1_ret, 0);
        mx_lock(&o.mx); atomic_store(&f1o, &o);
        if (svc(0x1C, P(&o.mx), P(&o.key), my_tag, (uint64_t)-1)) err("F1: the wait failed");
        if ((atomic_load(&o.mx) & ~WBIT) != my_tag) err("F1: returned without the lock");
        refill(&o); atomic_store(&f1_ret, 1);
    }
    return NULL;
}
static void f1(void) {
    pthread_t t; pthread_create(&t, NULL, f1_waiter, NULL);
    for (int i = 0; i < F1_N; i++) {
        obj_t *o; while (!(o = atomic_load(&f1o))) relax(10);
        mx_lock(&o->mx); mx_unlock(&o->mx);   // (the waiter is inside 0x1C; the signal takes G, so it is on the list by then)
        dm_test_cv_after_wake = f1_hook; svc(0x1D, P(&o->key), 1, 0, 0); dm_test_cv_after_wake = NULL;
        while (!atomic_load(&f1_ret)) sched_yield();
        if (!intact(o)) f1_bad++;
        atomic_store(&f1o, NULL); atomic_store(&f1_seen, i + 1);
    }
    pthread_join(t, NULL);
}
// ---------- F2 ----------
static obj_t f2o; static _Atomic int f2_n;
static void *f2_waiter(void *p) {
    (void)p; my_tag = dm_test_thread_register(44);
    mx_lock(&f2o.mx); atomic_fetch_add(&f2_n, 1);
    if (svc(0x1C, P(&f2o.mx), P(&f2o.key), my_tag, (uint64_t)-1)) err("F2: the wait failed");
    mx_unlock(&f2o.mx); atomic_fetch_sub(&f2_n, 1); return NULL;
}
static void f2(int waiters, int count, uint32_t want) {
    pthread_t t[4]; atomic_store(&f2_n, 0); for (int i = 0; i < waiters; i++) pthread_create(&t[i], NULL, f2_waiter, NULL);
    while (atomic_load(&f2_n) != waiters) usleep(100);
    mx_lock(&f2o.mx); mx_unlock(&f2o.mx);
    if (waiters && atomic_load(&f2o.key) != 1) err("F2: key not 1 while threads wait");
    svc(0x1D, P(&f2o.key), (uint64_t)(int64_t)count, 0, 0);
    uint32_t k = atomic_load(&f2o.key); printf("= F2 %d waiting, signal %d: key %u\n", waiters, count, k); if (k != want) err("F2: key value");
    svc(0x1D, P(&f2o.key), (uint64_t)-1, 0, 0); for (int i = 0; i < waiters; i++) pthread_join(t[i], NULL);
    if (atomic_load(&f2o.key) || atomic_load(&f2o.mx)) err("F2: key or lock not 0 at the end");
}
// ---------- F3 ----------
static _Atomic int f3_reg, f3_in, f3_done; static int f3_ok;
static void f3_hook(void) { atomic_store(&f3_in, 1); uint64_t t0 = mono(); while (!atomic_load(&f3_done) && mono() - t0 < 2000000000ull) usleep(100); f3_ok = atomic_load(&f3_done); }
static void *f3_sig(void *p) {
    (void)p; my_tag = dm_test_thread_register(44); static _Atomic uint32_t key; atomic_store(&f3_reg, 1); while (!atomic_load(&f3_in)) usleep(50);
    uint64_t r = svc(0x1D, P(&key), 1, 0, 0) | svc(0x1D, P(&key), (uint64_t)-1, 0, 0); if (r || atomic_load(&key)) err("F3: a signal nobody waits for");
    atomic_store(&f3_done, 1); return NULL;
}
static void f3(void) {
    static _Atomic uint32_t left = 1;   // (a leftover key: a wait that timed out leaves 1, and the next signal takes G and clears it)
    pthread_t t; pthread_create(&t, NULL, f3_sig, NULL); while (!atomic_load(&f3_reg)) usleep(50);   // (registering a thread takes G)
    dm_test_cv_after_wake = f3_hook; svc(0x1D, P(&left), 1, 0, 0); dm_test_cv_after_wake = NULL; pthread_join(t, NULL);
    printf("= F3 signal of a 0 key while G is held: %s; leftover key now %u\n", f3_ok ? "returned" : "WAITED FOR G", atomic_load(&left)); if (!f3_ok || atomic_load(&left)) err("F3");
}
// ---------- F4 ----------
typedef struct { obj_t *_Atomic o; _Atomic int stop; uint64_t n, bad, to; int kind; } pair_t;
static void gone(pair_t *q, obj_t *o) { refill(o); relax(150); if (!intact(o)) q->bad++; free(o); }
static void *f4_wait(void *p) {
    pair_t *q = p; my_tag = dm_test_thread_register(40 + q->kind);
    for (uint32_t i = 0; !atomic_load(&q->stop); i++) {
        obj_t *o = calloc(1, sizeof *o); uint64_t r = 0;
        if (q->kind == 0) {        // condition: the signaller lets the lock go before it signals, so 0x1D itself hands the lock over
            mx_lock(&o->mx); atomic_store(&q->o, o);
            while (!atomic_load(&o->flag)) { r = svc(0x1C, P(&o->mx), P(&o->key), my_tag, (uint64_t)-1); if (r) err("F4: condition wait"); }
            while (atomic_load(&q->o)) relax(5);   // (the signaller's own last look at the object is behind it, except inside 0x1D)
        } else if (q->kind == 1) { // lock: held by the other thread, handed over by its 0x1B
            atomic_store(&q->o, o); while (!atomic_load(&o->flag)) relax(5);
            mx_lock(&o->mx);
        } else {                   // address: every fourth wait 20 us
            atomic_store(&q->o, o); r = svc(0x34, P(&o->word), 2, 0, i % 4 ? (uint64_t)-1 : 20000);
            if (r == R_TIMEOUT) q->to++; else if (r && r != R_BAD_STATE) err("F4: address wait");
            while (atomic_load(&q->o)) relax(5);
        }
        gone(q, o); q->n++;
    }
    return NULL;
}
static void *f4_sig(void *p) {
    pair_t *q = p; my_tag = dm_test_thread_register(44); uint32_t i = 0;
    for (;;) {
        obj_t *o = atomic_load(&q->o); if (!o) { if (atomic_load(&q->stop) == 2) return NULL; sched_yield(); continue; }
        if (q->kind == 0) {
            mx_lock(&o->mx); atomic_store(&o->flag, 1); mx_unlock(&o->mx);
            if (++i % 3 == 0) relax(200);
            atomic_store(&q->o, NULL); svc(0x1D, P(&o->key), i & 1 ? 1 : (uint64_t)-1, 0, 0);
        } else if (q->kind == 1) {
            mx_lock(&o->mx); atomic_store(&q->o, NULL); atomic_store(&o->flag, 1); while (!(atomic_load(&o->mx) & WBIT)) relax(5);
            relax((int)(++i % 5) * 100); svc(0x1B, P(&o->mx), 0, 0, 0);
        } else { relax((int)(++i % 7) * 60); atomic_store(&o->word, 1); atomic_store(&q->o, NULL); svc(0x35, P(&o->word), 0, 0, (uint64_t)-1); }
    }
}
static void f4(int secs) {
    static pair_t q[3]; pthread_t w[3], s[3];
    for (int i = 0; i < 3; i++) { q[i].kind = i; pthread_create(&w[i], NULL, f4_wait, &q[i]); pthread_create(&s[i], NULL, f4_sig, &q[i]); }
    sleep((unsigned)secs);
    for (int i = 0; i < 3; i++) atomic_store(&q[i].stop, 1);
    for (int i = 0; i < 3; i++) { pthread_join(w[i], NULL); atomic_store(&q[i].stop, 2); pthread_join(s[i], NULL); }
    static const char *const nm[3] = { "condition", "lock", "address" };
    for (int i = 0; i < 3; i++) { printf("  F4 %s: %llu waits on memory freed at once, %llu overwritten after the return\n", nm[i], (unsigned long long)q[i].n, (unsigned long long)q[i].bad); if (q[i].bad) err("F4: memory touched after the wait returned"); if (!q[i].n) err("F4: no waits"); }
}
static void *watchdog(void *p) { sleep((unsigned)(intptr_t)p); printf("FAILED: still running (a lost wakeup)\n"); fflush(stdout); _exit(1); }
int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setenv("DM_SVC_SPIN", "500", 0);   // (long enough awake for the signal to find the waiter there)
    const char *e = getenv("DM_SVC_RETAKE"), *ts = getenv("T_SECS"), *wk = getenv("DM_SVC_WAKE"); int retake = !(e && !strcmp(e, "0")), secs = ts && atoi(ts) > 0 ? atoi(ts) : 5;
    my_tag = svc_thread_main_init();
    pthread_t wd; pthread_create(&wd, NULL, watchdog, (void *)(intptr_t)(secs + 90)); pthread_detach(wd);
    f1();
    printf("  F1 DM_SVC_RETAKE=%d DM_SVC_WAKE=%s: of %d waits %d returned while the waker still held G, memory overwritten after the return %d times\n", retake, wk ? wk : "after", F1_N, f1_early, f1_bad);
#ifdef DM_TEST_KEY_LATE
    int ok = retake ? !f1_early : f1_early >= 5 && f1_bad == f1_early;
    printf(ok ? "all passed (negative control: the late clear %s)\n" : "FAILED: the negative control did not behave as expected (%s)\n", retake ? "is hidden by taking G again" : "is found");
    fflush(stdout); _exit(!ok);
#endif
    if (f1_bad) err("F1: memory touched after the wait returned");
    if (retake ? f1_early != 0 : f1_early < 5) err("F1: DM_SVC_RETAKE did not do what it says");
    f2(2, 1, 1); f2(1, 1, 0); f2(3, 5, 0); f2(2, -1, 0); f2(0, 1, 0);
    f3(); f4(secs);
    int n = atomic_load(&g_err); printf(n ? "FAILED: %d errors\n" : "all passed\n", n); fflush(stdout); _exit(n ? 1 : 0);
}
