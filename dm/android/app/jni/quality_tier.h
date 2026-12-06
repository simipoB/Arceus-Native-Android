// Quality tier at start: the game-side quality settings (the loader's start-up patches) chosen by the phone's tier, so a mid or low phone gets the lighter
// shadows / reflections / draw distance without anyone picking Lowest. Before, they were set only by hand (env.txt, Settings -> Graphics) or by the fps guard
// after a phone had already missed 30 (android_main.c lock30_lite).
//   The tier: the chip's profile (android_main.c profile_of: sd8 top; sd8old, sd7, high, mid: mid; sd6, low: low; an unknown chip top, as before), the memory
//   (under 5.5 GB: low, under 7.5 GB: at least mid, the same steps as device_profile) and the Graphics level (Lowest: low; Low: at least mid; High: top).
//   What each tier sets, per game (phone figures, Sword / Shield field on an S25+ 11-25: 16.4 ms of GPU a frame, of it the 1024 x 1024 shadow map 1.7 ms):
//     Sword / Shield     mid: shadows low (512 x 512 maps), draw distance 85 %     low: shadows lowest (512, the near cascade only), draw distance 75 %
//     Legends: Arceus    mid: screen-space reflections off                         low: also one shadow cascade and 512 shadow maps
//     Scarlet / Violet   mid: one shadow cascade                                   low: also the game's dynamic resolution down to 0.5 x 0.5
//     every game         mid: large packaged textures (long side 1024+) from their second mip level (DM_NR_TEX_LOD, nr: a quarter of their memory and reads)
//                        low: the same from 512 up
//   Each only where the setting is unset (the player's own value, from env.txt, wins; the Galar menu's Normal is written as "normal" for that reason), or, on the low
//   tier, where the fps guard set it (DM_LITE_AUTO=1). DM_QUALITY_TIER=0 turns this off; =top / mid / low forces a tier.
//   every tier: anisotropic filtering of at least 8x (top) / 4x (mid) / 2x (low) on mip-mapped textures (DM_NR_ANISO_MIN), and command recording on 2 worker
//   threads (DM_NR_MT=2)
//   The S25+ (SM8750, 12 GB) is top: no game-side setting changes there; only the anisotropy floor, the recording threads and the automatic resolution (qt_res_settings), which stays at 100 % while the GPU keeps up.
// Test: tests/t_quality_tier.c
#ifndef QUALITY_TIER_H
#define QUALITY_TIER_H
#include <string.h>

enum { QT_TOP, QT_MID, QT_LOW };
enum { QT_GALAR, QT_ARCEUS, QT_PALDEA };
static const char *const qt_names[] = { "top", "mid", "low" };

// The tier from the chip's profile name (NULL: not in the table), the memory in GB (0: unknown) and DM_GRAPHICS (NULL: unset)
static int qt_tier(const char *profile, double gb, const char *graphics) {
    int t = QT_TOP;
    if (profile) t = !strcmp(profile, "sd6") || !strcmp(profile, "low") ? QT_LOW : !strcmp(profile, "sd8") ? QT_TOP : QT_MID;
    if (gb > 0 && gb < 5.5) t = QT_LOW; else if (gb > 0 && gb < 7.5 && t < QT_MID) t = QT_MID;
    if (graphics) { if (!strcmp(graphics, "lowest")) t = QT_LOW; else if (!strcmp(graphics, "low") && t < QT_MID) t = QT_MID; else if (!strcmp(graphics, "high")) t = QT_TOP; }
    return t;
}
// DM_QUALITY_TIER: -1 off ("0"), a forced tier (top / mid / low), or -2: unset or anything else, the phone's own
static int qt_force(const char *e) {
    if (!e || !*e) return -2;
    if (!strcmp(e, "0") || !strcmp(e, "off")) return -1;
    for (int i = 0; i < 3; i++) if (!strcmp(e, qt_names[i])) return i;
    return -2;
}
struct qt_set { const char *env, *val; };
// The settings for a game at a tier, into out (at most 8); returns how many
static int qt_settings(int game, int tier, struct qt_set *out) {
    int n = 0;
    // anisotropic filtering at least 8x on top, 4x on mid, 2x on low (nr_tex.c DM_NR_ANISO_MIN: the games ask for little; distant ground and paths stay sharp)
    out[n++] = (struct qt_set){ "DM_NR_ANISO_MIN", tier == QT_TOP ? "8" : tier == QT_MID ? "4" : "2" };
    // the native renderer records the frame's commands on 2 worker threads (nr_mt.c DM_NR_MT): S25+ 12-06, Scarlet field 207 -> 298 frames in 10 s, GPU 28.4 -> 23.8 ms
    out[n++] = (struct qt_set){ "DM_NR_MT", "2" };
    // Scarlet / Violet: the game's fence waits end a submission early (hle_nvn.c DM_NVN_SYNC_LAG), so it builds the next frame while the GPU draws this one:
    //   S25+ 12-06, field 0/18 -> 18/18 windows locked at 30; walking and turning the camera showed nothing wrong. Battles not checked yet
    if (game == QT_PALDEA) out[n++] = (struct qt_set){ "DM_NVN_SYNC_LAG", "1" };
    if (tier == QT_TOP) return n;
    int low = tier == QT_LOW;
    switch (game) {
    case QT_GALAR:
        out[n++] = (struct qt_set){ "DM_SHADOWS", low ? "lowest" : "low" };
        out[n++] = (struct qt_set){ "DM_DRAW_DIST", low ? "75" : "85" };
        break;
    case QT_ARCEUS:
        out[n++] = (struct qt_set){ "DM_ARC_SSR", "0" };
        if (low) { out[n++] = (struct qt_set){ "DM_ARC_CASCADES", "1" }; out[n++] = (struct qt_set){ "DM_ARC_SHADOW", "512" }; }
        break;
    case QT_PALDEA:
        out[n++] = (struct qt_set){ "DM_PAL_CASCADES", "1" };
        if (low) out[n++] = (struct qt_set){ "DM_PAL_DYNRES_MIN", "0.5" };
        break;
    }
    // the native renderer's lighter textures (nr DM_NR_TEX_LOD, session 37 12-05; PC goldens clean in all 3 games, only softer), every game
    out[n++] = (struct qt_set){ "DM_NR_TEX_LOD", "1" };
    out[n++] = (struct qt_set){ "DM_NR_TEX_LOD_MIN", low ? "512" : "1024" };
    return n;
}
// The native renderer's automatic resolution (nr_tex.c DM_NR_RES_SCALE=auto: down in steps while the GPU is over the frame's budget, back up to 100 % with room),
//   every tier, with its floor by tier: top 75 %, mid 60 %, low 50 %. SGSR at the scale's boundary (DM_NR_SGSR=1, only does work while the scale is under 1) on
//   top and mid; low keeps the plain filter (SGSR's extra passes, as the app's own scaler choice: SGSR on a mid or top GPU). Only when the player set no
//   resolution (DM_RES_CAP, DM_NR_RES_SCALE unset: quality_tier checks), each setting only where unset. A strong phone stays at 100 %
static int qt_res_settings(int tier, struct qt_set *out) {
    static const char *const floor_[] = { "0.75", "0.6", "0.5" };
    int n = 0;
    out[n++] = (struct qt_set){ "DM_NR_RES_SCALE", "auto" };
    out[n++] = (struct qt_set){ "DM_NR_RES_MIN", floor_[tier] };
    if (tier != QT_LOW) out[n++] = (struct qt_set){ "DM_NR_SGSR", "1" };
    return n;
}
// Whether the tier may set a setting whose current value is cur (NULL: unset). lite: the fps guard set it (DM_LITE_AUTO=1, Sword / Shield's shadows low and draw
//   distance 75 %): only the low tier goes past that, as its values are as light or lighter; mid's draw distance 85 % would be heavier
static int qt_may_set(const char *cur, int lite, int tier) { return !cur || !*cur || (lite && tier == QT_LOW); }
#endif
