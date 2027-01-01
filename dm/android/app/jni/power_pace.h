// How much of a frame the phone is asked to finish its work in (android_main.c front_frame_work, the hint session's target), by what the last frames did. A
//   fixed three quarters (DM_HINT_TARGET) keeps the clocks up for a frame that needs none of it: a scene with 8 ms of CPU and 12 ms of GPU work in a 25 ms frame is
//   finished early and the phone then waits. The same work spread over more of the frame runs at a lower clock and voltage, which is where the power goes.
//   So: while frames come on time and the longer of the CPU's and the GPU's share stays under 78 % of the frame, the target grows 5 % at a time, to 90 %. Two late
//   frames in a window of 40, or a phone that already gave up picture or frame rate (limited), bring it back to 75 % at once, and the next try waits (4 windows,
//   doubled each time it goes wrong, 64 at most; halved again after 32 clean ones). The 78 %: the automatic resolution (nr_tex.c nr_res_frame) steps down at
//   90 % of the frame, or at 70 % when frames are shown unevenly, and the frame step's trials (nvn_fstep.h) want 85 %: lower clocks must not read as a slow phone.
//   The average alone hid the slow frames (12-24, Legends: Arceus at 30 and the full picture: GPU 24.9 ms in the middle but 28.6 for one in twenty; at 90 % the clock
//   fell until those came late, 126 of 275 uneven): a frame whose GPU or CPU part is over 84 % of it counts as tight. More than 1 in 40 and the target grows no
//   further, 4 and it goes a step back.
//   efficient: the threads may also be placed for efficiency (APerformanceHint_setPreferPowerEfficiency, Android 15): only at 85 % or more with the CPU under half
//   the frame. Pure functions, no clock of their own: tests/t_power_pace.c
// 50 fps and up (12-24, Legends: Arceus at 60 on a Galaxy S26+): the other way round. A frame there has 16.7 ms and a third more work than usual is late, and Samsung's
//   game service (IPM) learns the lowest clocks that still give about the rate and caps the cores there: 1.0-1.7 GHz of 4.7, 578-589 of 600 frames shown in 10 s, 30-80
//   of them uneven, on a phone that was not hot. So the target never grows over 75 %; 3 late frames in 300 bring it down 5 %, to 60 % at the least, and it comes back a
//   step after a minute without one (twice as long each time that goes wrong, 8 minutes at most). No efficiency placement, no eco cores (android_main.c eco_want)
#pragma once
#include <string.h>

enum { PP_LOW = 75, PP_TOP = 90, PP_WIN = 40, PP_WAIT0 = 4, PP_WAIT_MAX = 64 };
enum { PP_FAST_LOW = 60, PP_FAST_WIN = 300, PP_FAST_LATE = 3, PP_FAST_BACK = 12, PP_FAST_BACK_MAX = 96 };
typedef struct { int pct, efficient; int n, late, wait, back, clean; double cpu, gpu; int ngpu; int fn, flate, fclean, fback, fup; int tight; } power_pace;
static inline int pp_fast(double period) { return period > 0 && period < 20.5; }
// Battery saver: 85 % of the frame at once, whatever the room (12-31; in Legends: Z-A since 12-29). It was all of it: the clocks fell until a frame just fitted, and every one that weighed a
//   little more came a refresh late. At 50 fps and up the target of the others
enum { PP_SAVER = 85 };
static inline int pp_saver(double period, int pct, int eco) { return pp_fast(period) && eco && pct < PP_SAVER ? pct : PP_SAVER; }
static inline void pp_init(power_pace *p) { memset(p, 0, sizeof *p); p->pct = PP_LOW; p->back = p->wait = PP_WAIT0; p->fback = PP_FAST_BACK; }
// one frame: ms since the last present, the frame's own length, its CPU work and GPU time (gpu <= 0: not known), limited: picture or frame rate given up already.
//   Returns 1 when pct or efficient changed
static inline int pp_frame(power_pace *p, double took, double period, double cpu, double gpu, int limited) {
    if (!(period > 0) || took > 500) { p->n = p->late = p->ngpu = 0; p->cpu = p->gpu = 0; return 0; }   // (a load or a pause says nothing about the clocks)
    int pct0 = p->pct, eff0 = p->efficient;
    if (pp_fast(period)) {
        p->efficient = 0; if (p->pct > PP_LOW) p->pct = PP_LOW;
        p->n = p->late = p->ngpu = 0; p->cpu = p->gpu = 0; p->wait = p->back;
        p->flate += took > 1.2 * period;
        if (++p->fn >= PP_FAST_WIN || p->flate >= PP_FAST_LATE) {
            if (p->flate >= PP_FAST_LATE) {
                if (p->fup) { p->fback = p->fback * 2 > PP_FAST_BACK_MAX ? PP_FAST_BACK_MAX : p->fback * 2; p->fup = 0; }
                if (p->pct > PP_FAST_LOW) p->pct -= 5;
                p->fclean = 0;
            } else if (p->flate) p->fclean = 0;
            else if (++p->fclean >= p->fback) { p->fclean = 0; if (p->pct < PP_LOW) { p->pct += 5; p->fup = 1; } else if (p->fback > PP_FAST_BACK) p->fback /= 2; }
            p->fn = p->flate = 0; }
        return p->pct != pct0 || p->efficient != eff0;
    }
    if (p->pct < PP_LOW) p->pct = PP_LOW;
    if (!p->n) p->tight = 0;
    p->tight += cpu > 0.84 * period || gpu > 0.84 * period;
    p->fn = p->flate = p->fclean = p->fup = 0;
    p->n++; p->late += took > 1.2 * period; p->cpu += cpu / period; if (gpu > 0) { p->gpu += gpu / period; p->ngpu++; }
    if (p->late >= 2 || limited) {   // (at once, not at the window's end)
        if (p->late >= 2 && p->pct > PP_LOW) { p->back = p->back * 2 > PP_WAIT_MAX ? PP_WAIT_MAX : p->back * 2; p->clean = 0; }
        p->pct = PP_LOW; p->efficient = 0; p->wait = p->back; p->n = p->late = p->ngpu = 0; p->cpu = p->gpu = 0;
    } else if (p->n >= PP_WIN) {
        double c = p->cpu / p->n, g = p->ngpu ? p->gpu / p->ngpu : 1, m = c > g ? c : g;   // (no GPU time known: never raised)
        p->n = p->late = p->ngpu = 0; p->cpu = p->gpu = 0;
        if (++p->clean >= 32) { p->clean = 0; if (p->back > PP_WAIT0) p->back /= 2; }
        if ((m > 0.86 || p->tight >= 4) && p->pct > PP_LOW) { p->pct -= 5; p->wait = p->back; }
        else if (p->wait > 0) p->wait--;
        else if (m < 0.78 && p->tight <= 1 && p->pct < PP_TOP) { p->pct += 5; p->wait = 1; }
        p->efficient = p->pct >= 85 && c < (p->efficient ? 0.6 : 0.5);
    }
    return p->pct != pct0 || p->efficient != eff0;
}

// Nobody playing (DM_IDLE_FPS=0: off): no button, stick or touch for 2 minutes holds 30 fps; the first input brings the rate back at once
enum { PP_IDLE_S = 120 };
typedef struct { double since; int from; } power_idle;
// now: seconds; active: an input is held now; live: the live frame rate. Returns the rate to set, or 0 (nothing to do)
static inline int pp_idle(power_idle *i, double now, int active, int live) {
    if (active || !(i->since > 0)) i->since = now;
    if (i->from) {
        if (live != 30) i->from = 0;   // (changed by somebody else meanwhile: theirs stands)
        else if (active) { int r = i->from; i->from = 0; return r; }
        return 0;
    }
    if (live > 30 && now - i->since >= PP_IDLE_S) { i->from = live; return 30; }
    return 0;
}
