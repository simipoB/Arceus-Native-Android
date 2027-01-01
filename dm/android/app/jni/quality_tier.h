// Quality tier at start: game-side quality settings chosen by the phone's tier (chip profile, memory, Graphics level), each only where the player left it unset.
//   mid / low: lighter shadows, reflections, draw distance and textures per game; every tier: an anisotropy floor and the automatic resolution.
//   Measured only on the S25+ (sd8): the recording threads and Scarlet / Violet's fence lag, so they go on there and nowhere else for now.
//   DM_QUALITY_TIER=0 turns this off; =top / mid / low forces a tier. Test: tests/t_quality_tier.c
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
// The settings for a game at a tier, into out (at most 8); returns how many. sd8: the chip's profile is sd8 (the only one the two measured settings ran on)
static int qt_settings(int game, int tier, int sd8, struct qt_set *out) {
    int n = 0;
    // anisotropic filtering at least 8x on top, 4x on mid, 2x on low (nr_tex.c DM_NR_ANISO_MIN: the games ask for little; distant ground and paths stay sharp;
    //   a Mali half of the first two: nr_tex.c aniso_min)
    out[n++] = (struct qt_set){ "DM_NR_ANISO_MIN", tier == QT_TOP ? "8" : tier == QT_MID ? "4" : "2" };
    // S25+ only so far: 2 recording threads (nr_mt.c DM_NR_MT) and, in Scarlet / Violet, the fence lag (hle_nvn.c DM_NVN_SYNC_LAG; battles not checked yet)
    if (sd8 && tier == QT_TOP) {
        out[n++] = (struct qt_set){ "DM_NR_MT", "2" };
        if (game == QT_PALDEA) out[n++] = (struct qt_set){ "DM_NVN_SYNC_LAG", "1" };
    }
    if (tier == QT_TOP) return n;
    int low = tier == QT_LOW;
    switch (game) {
    case QT_GALAR:
        out[n++] = (struct qt_set){ "DM_SHADOWS", low ? "lowest" : "low" };
        out[n++] = (struct qt_set){ "DM_DRAW_DIST", low ? "75" : "85" };
        out[n++] = (struct qt_set){ "DM_SPAWN_DIST", low ? "70" : "85" };   // (wild Pokémon spawners' reach, android_main.c galar_spawn: about half / 3 / 4 as many live at once)
        break;
    case QT_ARCEUS:
        out[n++] = (struct qt_set){ "DM_ARC_SSR", "0" };
        // the field's shadow mask at half resolution (gr_vk.c DM_GR_HALF, 12-08): PC model -8.6 ms of a G615-class frame, -38 ms on a G57-class one (2560x1440);
        //   the mask itself: 3.6 % of its pixels off by more than 2 / 255, all at shadow edges (softer); not phone-measured
        out[n++] = (struct qt_set){ "DM_GR_HALF", "1" };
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
    // lighter shadow filters (nr_shader.c DM_NR_LIGHT_SHADERS: half the taps; Sword / Shield's forward materials 10 -> 6 samples, Legends: Arceus's shadow mask and
    //   lit passes 16 -> 8), every game; only shadow edges a little coarser
    out[n++] = (struct qt_set){ "DM_NR_LIGHT_SHADERS", "1" };
    return n;
}
// Legends: Arceus at 60 fps on a top Snapdragon 8 phone (sd8, tier top; fps: the start's DM_FPS_TARGET, 0 for Dynamic): the fence lag (nvn_frame.c DM_NVN_SYNC_LAG:
//   the game's fence waits end a submission early, so CPU and GPU overlap instead of taking turns) and, where the 3D render scale slider is on Auto, 70 % with
//   SGSR at the scale's boundary. (Since 12-25 the wait is put off, not shortened, nvn_frame.c DM_NVN_LAG_SAFE: the numbers here are the plain lag's.) Galaxy S26+ (8 Elite Gen 5) 12-23, standing at the camp: 60 fps without it ~50 fps and uneven (GPU 15 ms, CPU threads a third
//   of a core each), with it a locked 600 frames in 10 s, 0 uneven, for 2.5 min (GPU 11.7 ms, 50 C); fields and battles not checked yet. Each only where unset
static int qt_arc60_settings(int tier, int sd8, int fps, struct qt_set *out) {
    int n = 0;
    if (!sd8 || tier != QT_TOP) return 0;
    out[n++] = (struct qt_set){ "DM_NVN_SYNC_LAG", "1" };   // (at every start since 12-24, 60 can be chosen while playing: nvn_frame.c leaves it out while the rate is 30)
    if (fps >= 60) out[n++] = (struct qt_set){ "DM_RES_CAP", "0.70" };
    out[n++] = (struct qt_set){ "DM_NR_SGSR", "1" };
    return n;
}
// The native renderer's automatic resolution (nr_tex.c DM_NR_RES_SCALE=auto: down in steps while the GPU is over the frame's budget, back up to 100 % with room),
//   every tier, with its floor by tier: top 75 %, mid 60 %, low 50 %. SGSR at the scale's boundary (DM_NR_SGSR=1, only does work while the scale is under 1) on
//   top and mid; low keeps the plain filter (SGSR's extra passes, as the app's own scaler choice: SGSR on a mid or top GPU). Not when the player fixed a
//   resolution (DM_NR_RES_SCALE, DM_RES_FIXED=1, or a percentage on the 3D render scale slider, DM_RES_CAP: held exactly, 12-12). Each setting only where unset. A strong, cool phone stays at 100 %;
//   over the frame's budget the shadow maps go to every other frame first (nr_tex.c nr_shadow_half), then the scale steps down
static int qt_res_settings(int tier, struct qt_set *out) {
    static const char *const floor_[] = { "0.75", "0.6", "0.5" };
    int n = 0;
    out[n++] = (struct qt_set){ "DM_NR_RES_SCALE", "auto" };
    out[n++] = (struct qt_set){ "DM_NR_RES_MIN", floor_[tier] };
    // (12-10: no SGSR by default: on the S25+ it turned Shield's whole scene white once the scale went under 100 %; DM_NR_SGSR=1 in env.txt still tries it)
    return n;
}
// The engine's own work-savers, every tier (12-07, the user: on by default): loads left out (gr_vk.c DM_GR_LOADSKIP), eco CPU placement (android_main.c
//   DM_CPU_ECO), pre-rotation (nr_api.c DM_NR_PRETRANSFORM), the swapchain at most 1080 rows (DM_NR_SC_LIMIT), 2 audio periods a batch (hle_audren.c
//   DM_AUDIO_BATCH); top tier also gets the lighter shadow filters (mid / low have them from qt_settings). Each only where the player left it unset
// An Exynos with Samsung's own GPU (Xclipse), by ro.soc.model: the 2200 and later (s5e99xx), the 1480, 1580 and 1680 (s5e8845, s5e8855, s5e8865). The others have a Mali
static int qt_xclipse(const char *soc) { return soc && (!strncasecmp(soc, "s5e99", 5) || !strncasecmp(soc, "s5e8845", 7) || !strncasecmp(soc, "s5e8855", 7) || !strncasecmp(soc, "s5e8865", 7)); }
static int qt_engine_settings(int tier, int xclipse, struct qt_set *out) {
    int n = 0;
    out[n++] = (struct qt_set){ "DM_GR_LOADSKIP", "1" };
    out[n++] = (struct qt_set){ "DM_CPU_ECO", "1" };
    out[n++] = (struct qt_set){ "DM_NR_PRETRANSFORM", "1" };
    out[n++] = (struct qt_set){ "DM_NR_SC_LIMIT", "1080" };
    out[n++] = (struct qt_set){ "DM_AUDIO_BATCH", "2" };
    if (tier == QT_TOP) out[n++] = (struct qt_set){ "DM_NR_LIGHT_SHADERS", "1" };
    // mid / low: fragment float maths at 16 bits where the range guard allows (nr_shader.c DM_NR_FS_RELAXED=2, nvn_spv.c spv_relaxed: positions, depth, coordinates,
    //   divisions and normalisations stay 32-bit). Mali and mid-range Adreno run 16-bit at about twice the rate; the Adreno 830 gained 1 % (11-24), so top stays as is
    // Not on Samsung's Xclipse: Pokemon in the overworld came out black by the angle seen from there (Galar #473, Xclipse 530), and its 16-bit maths is the suspect
    if (tier != QT_TOP && !xclipse) out[n++] = (struct qt_set){ "DM_NR_FS_RELAXED", "2" };
    // top: a Mali keeps it (12-31; Graphics High, and Sword / Shield's Auto on a Dimensity 9000 and later, took it away). Which GPU this is shows only once Vulkan runs:
    //   nr_shader.c nr_fs_relaxed takes this one on a Mali, where DM_NR_FS_RELAXED is not set (=0 in env.txt: 32-bit)
    if (tier == QT_TOP) out[n++] = (struct qt_set){ "DM_NR_FS_RELAXED_MALI", "2" };
    return n;
}
// Whether the tier may set a setting whose current value is cur (NULL: unset). lite: the fps guard set it (DM_LITE_AUTO=1, Sword / Shield's shadows low and draw
//   distance 75 %): only the low tier goes past that, as its values are as light or lighter; mid's draw distance 85 % would be heavier
static int qt_may_set(const char *cur, int lite, int tier) { return !cur || !*cur || (lite && tier == QT_LOW); }
#endif
