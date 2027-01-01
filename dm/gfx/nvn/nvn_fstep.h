// Frame step in whole vsyncs (pure function, shared by Mac / iOS; unit test tests/t_fstep.c). The rewriter's frame-step stubs (patch_nso.py FRAME_STEP: Tears of the Kingdom 1.4.3,
// Breath of the Wild 1.9.0) step the game by the vsyncs (1/60 s) the host hands them each frame, and the host keeps each frame on screen for k vsyncs (hle_nvn.c present_itv).
// At a steady rate the step is the time on screen: even motion, and only steps the games' own interval logic uses (60 / 30 / 20 fps). Real time the game falls behind (a late
// frame, a hitch) is a debt paid back one extra vsync per frame, so over time game time = real time. k follows the frames' cost: three late frames in a row step up to the cost
// (30 fps when 60 does not hold: no 40 fps steps on 120 Hz screens); 30 frames in a row whose cost would fit k − 1 try it, and a trial that fails waits twice as long before
// the next (1 s → 8 s), so a device on the edge does not flap.
// A rate that was lost after ten good seconds is tried twice without that (12-31): the clocks of a phone go down with the longer frame, and then every frame looks too long for the
// rate it had: one hitch, a load, and 60 never came back but in a light scene. First with the picture as it was (once = 2: the automatic resolution waits for it, nr_tex.c), then with
// the smaller one that it has come to by then. The clocks need a few frames to come up again, which do not count as late.
// And after a heavy scene: three light frames in a row are enough for a trial (the clocks are still up then; thirty of them never came), and where the scene got lighter bit by bit, a trial
// after 30 s, then 1, 2, 4, 8 and every 10 minutes. noonce: none of this.
#pragma once
#include <math.h>
#include <stdint.h>

#define FSTEP_SLOTS_MAX 4     // the longest hold in the host's own slots (Sword / Shield in 120 Hz slots: 30 fps = 4); callers that hand the step to a game pass kmax <= FSTEP_MAX
#define FSTEP_MAX 3           // the largest step: both games' own interval logic uses 1–3 (BotW clamps to [2, 3], TOTK picks 2 or 3), so their integer readers never see 4
#define FSTEP_LATE 0.1        // a frame is late when it or its GPU work took this many vsyncs (1.7 ms) more than k: 53 fps is not 60 (start-to-start jitter on time is well below)
#define FSTEP_FIT 0.85        // a frame would fit k − 1 when its cost is at most this share of it
#define FSTEP_RUN 30          // frames in a row that fit k − 1 before a trial, and frames a trial must hold
#define FSTEP_DEBT_MAX 15.0   // debt kept at most (0.25 s): the rest of a long stall (a load) is dropped, not replayed
#define FSTEP_HOLD0 60.0      // vsyncs since the last step up before a trial: 1 s, doubled after each failed trial up to 8 s
#define FSTEP_HOLD_MAX 480.0
#define FSTEP_GOOD 600.0      // vsyncs at the shortest hold (10 s) after which a step up is followed by two trials that ask for no fit
#define FSTEP_EVEN 20         // frames in a row on time at the longer hold before that trial
#define FSTEP_GRACE 6         // its first frames may be late: the clocks are on their way up
#define FSTEP_DIP 3           // frames in a row that fit k − 1, where a trial need not wait for FSTEP_RUN of them
#define FSTEP_BLIND0 1800.0   // vsyncs since the last step up after which a trial asks for nothing: 30 s, doubled each time
#define FSTEP_BLIND_MAX 36000.0

typedef struct {
    int k, step;              // vsyncs each frame stays on screen; the step handed to the game for the next frame (k, or k + 1 while paying back)
    int kmin;                 // the last call's kmin (a lower one takes effect at once)
    double debt;              // real time the game is behind, in vsyncs
    int late_run, fit_run, trial;   // late frames in a row; frames in a row whose cost fits k − 1; frames left of a trial at k − 1 (0 = none)
    double hold, since;       // vsyncs a trial waits for after a step up; vsyncs since the last step up
    double good, blind; int once, even_run, grace, noonce; uint64_t tries;   // vsyncs at the shortest hold; the wait for a trial that asks for nothing; trials without the fit that are left; frames in a row on time; frames of it left that may be late; noonce: never; how many
    uint64_t late, paid, ups, downs, failed; double dropped;   // statistics for the log
} nvn_fstep;

// Once per frame. shown: real time since the previous frame's start, in vsyncs; cost: the frame's work, max(CPU, GPU), in vsyncs (a GPU that cannot keep up makes frames late too); kmin: 1 at a 60 fps cap, 2 at 30;
// kmax: the longest hold (FSTEP_MAX; 2 at a 30 fps cap, where the display link runs at 30 Hz and holds only even counts); fixed: a step the game has set itself (BotW's
// VFR override; 0 = none), which the host then holds as it is. Returns the step for the next frame; s->k is how long that frame stays on screen
static inline int nvn_fstep_next(nvn_fstep *s, double shown, double cost, int kmin, int kmax, int fixed) {
    if (kmin < 1) kmin = 1;
    if (kmax > FSTEP_SLOTS_MAX) kmax = FSTEP_SLOTS_MAX;
    if (kmax < kmin) kmax = kmin;
    if (!s->hold) s->hold = FSTEP_HOLD0;
    if (!s->blind) s->blind = FSTEP_BLIND0;
    if (fixed > 0) {   // the game's own step: speed is right by construction, nothing to pay back
        s->k = s->step = fixed < FSTEP_MAX ? fixed : FSTEP_MAX;
        s->debt = 0; s->late_run = s->fit_run = s->trial = 0;
        s->kmin = FSTEP_MAX + 1;   // when it ends, k starts again from kmin
        return s->step;
    }
    if (!s->k) { s->k = s->step = s->kmin = kmin; return s->step; }   // first frame: nothing measured yet
    int held = s->k;   // the frame that just ended stayed on screen this long
    s->debt += shown - s->step;
    if (s->debt > FSTEP_DEBT_MAX) { s->dropped += s->debt - FSTEP_DEBT_MAX; s->debt = FSTEP_DEBT_MAX; }
    if (s->debt < -1) s->debt = -1;   // ahead (a frame shorter than its step): nothing slows the game down, so at most one vsync is remembered
    s->since += shown;
    if (kmin < s->kmin || s->k < kmin) s->k = kmin;   // the cap rose (a movie or the game's own step ended) or fell
    if (s->k > kmax) s->k = kmax;
    if (kmin != s->kmin) { s->good = 0; s->once = 0; }
    s->kmin = kmin;
    int late = shown > held + FSTEP_LATE || cost > held + FSTEP_LATE;
    if (late) { s->late++; s->late_run++; s->fit_run = s->even_run = 0; } else { s->late_run = 0; s->even_run++; }
    if (s->grace > 0) { s->grace--; s->late_run = 0; }
    if (s->k == kmin && !s->trial) s->good += shown;
    if (s->once > 1 && s->since >= s->hold + FSTEP_HOLD0) s->once = 1;   // (late at the longer hold too: the picture first)
    if (s->late_run >= 3 && s->k < kmax) {   // step up to the cost, at least one vsync
        int want = (int)ceil(cost - 0.05);
        if (want < s->k + 1) want = s->k + 1;
        if (want > kmax) want = kmax;
        if (s->trial) { s->failed++; s->trial = 0; s->hold = s->hold * 2 < FSTEP_HOLD_MAX ? s->hold * 2 : FSTEP_HOLD_MAX; }
        if (!s->noonce && s->k == kmin && s->good >= FSTEP_GOOD) { s->once = 2; s->blind = FSTEP_BLIND0; }
        s->good = 0;
        s->k = want; s->ups++; s->late_run = s->fit_run = s->even_run = 0; s->since = 0;
    } else if (s->trial && !--s->trial) s->hold = FSTEP_HOLD0;   // the trial held
    if (!late) s->fit_run = s->k > kmin && cost <= FSTEP_FIT * (s->k - 1) ? s->fit_run + 1 : 0;
    int fits = s->fit_run >= (s->noonce ? FSTEP_RUN : FSTEP_DIP), once = !s->noonce && s->k > kmin && s->even_run >= FSTEP_EVEN && (s->once || s->since >= s->blind);
    if ((fits || once) && s->since >= s->hold && !s->trial) { s->k--; s->downs++; s->trial = FSTEP_RUN; s->fit_run = 0;
        if (!fits) { if (s->once) s->once--; else s->blind = s->blind * 2 < FSTEP_BLIND_MAX ? s->blind * 2 : FSTEP_BLIND_MAX; s->grace = FSTEP_GRACE; s->tries++; } }
    s->step = s->k + (s->debt >= 1 && s->k < FSTEP_MAX);
    s->paid += s->step > s->k;
    return s->step;
}
