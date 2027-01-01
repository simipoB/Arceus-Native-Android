// Quality tier unit test (quality_tier.h): which phones get the lighter game-side settings at start, and which settings. Expected values are hand-written.
// Linux / WSL / macOS: cc -o /tmp/t_quality_tier t_quality_tier.c && /tmp/t_quality_tier
#include "../quality_tier.h"
#include <stdio.h>

static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)

static int has(int game, int tier, const char *env, const char *val) {
    struct qt_set s[8]; int n = qt_settings(game, tier, 1, s);
    for (int i = 0; i < n; i++) if (!strcmp(s[i].env, env)) return !strcmp(s[i].val, val);
    return 0;
}

int main(void) {
    // tiers
    CHECK(qt_tier("sd8", 11.2, NULL) == QT_TOP, "Galaxy S25+ (SM8750, 12 GB): top");
    CHECK(qt_tier("sd8", 11.2, "auto") == QT_TOP, "the same with Graphics Auto: top");
    CHECK(qt_tier(NULL, 11.2, NULL) == QT_TOP, "a chip not in the table, 12 GB: top (as before)");
    CHECK(qt_tier("sd8old", 7.8, NULL) == QT_MID, "Snapdragon 888, 8 GB: mid");
    CHECK(qt_tier("high", 11.2, NULL) == QT_MID, "Dimensity 9000 / Exynos 2000 series: mid");
    CHECK(qt_tier("mid", 7.8, NULL) == QT_MID, "Tensor: mid");
    CHECK(qt_tier("sd6", 7.8, NULL) == QT_LOW, "Snapdragon 6 series: low");
    CHECK(qt_tier("low", 11.2, NULL) == QT_LOW, "Dimensity 7000 with 12 GB: low");
    CHECK(qt_tier("sd8", 7.0, NULL) == QT_MID, "Snapdragon 8 series with 7 GB: mid (memory)");
    CHECK(qt_tier("sd8", 5.0, NULL) == QT_LOW, "Snapdragon 8 series with 5 GB: low (memory)");
    CHECK(qt_tier("sd8", 0, NULL) == QT_TOP, "memory unknown: the chip decides");
    CHECK(qt_tier("sd8", 11.2, "lowest") == QT_LOW, "Graphics Lowest: low");
    CHECK(qt_tier("sd8", 11.2, "low") == QT_MID, "Graphics Low on a top phone: mid");
    CHECK(qt_tier("sd6", 7.8, "low") == QT_LOW, "Graphics Low on a low phone: low");
    CHECK(qt_tier("sd6", 4.0, "high") == QT_TOP, "Graphics High: top whatever the phone");
    // DM_QUALITY_TIER
    CHECK(qt_force(NULL) == -2 && qt_force("") == -2 && qt_force("x") == -2, "unset or unknown: the phone's own");
    CHECK(qt_force("0") == -1 && qt_force("off") == -1, "0 / off: off");
    CHECK(qt_force("top") == QT_TOP && qt_force("mid") == QT_MID && qt_force("low") == QT_LOW, "forced tiers");
    // settings
    struct qt_set s[8];
    CHECK(qt_settings(QT_GALAR, QT_TOP, 1, s) == 2 && qt_settings(QT_ARCEUS, QT_TOP, 1, s) == 2 && qt_settings(QT_PALDEA, QT_TOP, 1, s) == 3, "top sd8: the anisotropy floor and the recording threads (and the fence lag in Scarlet / Violet)");
    CHECK(qt_settings(QT_GALAR, QT_TOP, 0, s) == 1 && qt_settings(QT_ARCEUS, QT_TOP, 0, s) == 1 && qt_settings(QT_PALDEA, QT_TOP, 0, s) == 1, "top, other chip: only the anisotropy floor");
    for (int g = QT_GALAR; g <= QT_PALDEA; g++) CHECK(has(g, QT_TOP, "DM_NR_ANISO_MIN", "8") && has(g, QT_MID, "DM_NR_ANISO_MIN", "4") && has(g, QT_LOW, "DM_NR_ANISO_MIN", "2"), "anisotropy floor: top 8, mid 4, low 2");
    for (int g = QT_GALAR; g <= QT_PALDEA; g++) CHECK(has(g, QT_TOP, "DM_NR_MT", "2") && !has(g, QT_MID, "DM_NR_MT", "2") && !has(g, QT_LOW, "DM_NR_MT", "2"), "recording threads: top sd8 only");
    CHECK(has(QT_PALDEA, QT_TOP, "DM_NVN_SYNC_LAG", "1") && !has(QT_PALDEA, QT_MID, "DM_NVN_SYNC_LAG", "1") && !has(QT_PALDEA, QT_LOW, "DM_NVN_SYNC_LAG", "1") && !has(QT_GALAR, QT_TOP, "DM_NVN_SYNC_LAG", "1") && !has(QT_ARCEUS, QT_TOP, "DM_NVN_SYNC_LAG", "1"), "fence lag: Scarlet / Violet, top sd8 only");
    CHECK(has(QT_GALAR, QT_MID, "DM_SHADOWS", "low") && has(QT_GALAR, QT_MID, "DM_DRAW_DIST", "85"), "Sword / Shield mid: shadows low, draw 85 %");
    CHECK(has(QT_GALAR, QT_LOW, "DM_SHADOWS", "lowest") && has(QT_GALAR, QT_LOW, "DM_DRAW_DIST", "75"), "Sword / Shield low: shadows lowest, draw 75 %");
    { struct qt_set e[8]; int nt = qt_engine_settings(QT_TOP, 0, e), nx = qt_engine_settings(QT_MID, 1, e), nl = qt_engine_settings(QT_LOW, 0, e);
      CHECK(nt == 7 && nl == 6 && nx == 5 && qt_xclipse("s5e8845") && qt_xclipse("s5e8855") && qt_xclipse("s5e8865") && qt_xclipse("s5e9945") && !qt_xclipse("s5e8835") && !qt_xclipse("s5e9840") && !qt_xclipse("SM8750") && !qt_xclipse("") && !strcmp(e[0].env, "DM_GR_LOADSKIP") && !strcmp(e[4].env, "DM_AUDIO_BATCH") && !strcmp(e[5].env, "DM_NR_FS_RELAXED") && !strcmp(e[5].val, "2"),
            "engine work-savers on every tier, lighter shadow filters added on top, 16-bit fragment maths on mid / low"); }
    { struct qt_set e[8]; int k = qt_engine_settings(QT_TOP, 0, e), mali = 0, all = 0; for (int i = 0; i < k; i++) { mali |= !strcmp(e[i].env, "DM_NR_FS_RELAXED_MALI") && !strcmp(e[i].val, "2"); all |= !strcmp(e[i].env, "DM_NR_FS_RELAXED"); }
      CHECK(mali && !all, "top: 16-bit fragment maths for a Mali alone (nr_shader.c nr_fs_relaxed asks the GPU's maker)"); }
    CHECK(has(QT_GALAR, QT_MID, "DM_SPAWN_DIST", "85") && has(QT_GALAR, QT_LOW, "DM_SPAWN_DIST", "70") && !has(QT_GALAR, QT_TOP, "DM_SPAWN_DIST", "85") && !has(QT_ARCEUS, QT_LOW, "DM_SPAWN_DIST", "70"), "Sword / Shield spawn distance: mid 85 %, low 70 %, not top, not the other games");
    CHECK(qt_settings(QT_ARCEUS, QT_MID, 1, s) == 6 && has(QT_ARCEUS, QT_MID, "DM_ARC_SSR", "0") && !has(QT_ARCEUS, QT_MID, "DM_ARC_CASCADES", "1"), "Arceus mid: SSR off (and the textures, lighter shaders, half-size shadow mask)");
    CHECK(has(QT_ARCEUS, QT_MID, "DM_GR_HALF", "1") && has(QT_ARCEUS, QT_LOW, "DM_GR_HALF", "1") && !has(QT_ARCEUS, QT_TOP, "DM_GR_HALF", "1") && !has(QT_GALAR, QT_LOW, "DM_GR_HALF", "1") && !has(QT_PALDEA, QT_LOW, "DM_GR_HALF", "1"), "Arceus's half-size shadow mask: mid / low only");
    CHECK(has(QT_ARCEUS, QT_LOW, "DM_ARC_SSR", "0") && has(QT_ARCEUS, QT_LOW, "DM_ARC_CASCADES", "1") && has(QT_ARCEUS, QT_LOW, "DM_ARC_SHADOW", "512"), "Arceus low: SSR off, 1 cascade, 512");
    CHECK(qt_settings(QT_PALDEA, QT_MID, 1, s) == 5 && has(QT_PALDEA, QT_MID, "DM_PAL_CASCADES", "1"), "Scarlet / Violet mid: one cascade (and the textures, lighter shaders)");
    for (int g = QT_GALAR; g <= QT_PALDEA; g++) {
        CHECK(has(g, QT_MID, "DM_NR_TEX_LOD", "1") && has(g, QT_MID, "DM_NR_TEX_LOD_MIN", "1024"), "mid: textures from the second level, 1024 up");
        CHECK(has(g, QT_LOW, "DM_NR_TEX_LOD", "1") && has(g, QT_LOW, "DM_NR_TEX_LOD_MIN", "512"), "low: textures from the second level, 512 up");
        CHECK(has(g, QT_MID, "DM_NR_LIGHT_SHADERS", "1") && has(g, QT_LOW, "DM_NR_LIGHT_SHADERS", "1") && !has(g, QT_TOP, "DM_NR_LIGHT_SHADERS", "1"), "lighter shaders on mid and low only");
        CHECK(qt_settings(g, QT_LOW, 1, s) <= 8, "at most 8 settings"); }
    CHECK(has(QT_PALDEA, QT_LOW, "DM_PAL_CASCADES", "1") && has(QT_PALDEA, QT_LOW, "DM_PAL_DYNRES_MIN", "0.5"), "Scarlet / Violet low: one cascade, dynres 0.5");
    // Legends: Arceus at 60
    { struct qt_set r[4]; int k;
      k = qt_arc60_settings(QT_TOP, 1, 60, r);
      CHECK(k == 3 && !strcmp(r[0].env, "DM_NVN_SYNC_LAG") && !strcmp(r[0].val, "1") && !strcmp(r[1].env, "DM_RES_CAP") && !strcmp(r[1].val, "0.70") && !strcmp(r[2].env, "DM_NR_SGSR"), "Arceus at 60, top sd8: fence lag, 70 %, SGSR");
      CHECK(qt_arc60_settings(QT_TOP, 1, 30, r) == 2 && !strcmp(r[0].env, "DM_NVN_SYNC_LAG") && !strcmp(r[1].env, "DM_NR_SGSR") && qt_arc60_settings(QT_TOP, 1, 0, r) == 2, "Arceus at 30 or Dynamic: ready for a live 60, the scale left alone");
      CHECK(qt_arc60_settings(QT_TOP, 0, 60, r) == 0 && qt_arc60_settings(QT_MID, 1, 60, r) == 0, "Arceus at 60 on another chip or a lower tier: nothing"); }
    // automatic resolution
    { struct qt_set r[4]; int k;
      k = qt_res_settings(QT_TOP, r); CHECK(k == 2 && !strcmp(r[0].val, "auto") && !strcmp(r[1].val, "0.75"), "top: auto, floor 75 %, no SGSR");
      k = qt_res_settings(QT_MID, r); CHECK(k == 2 && !strcmp(r[1].val, "0.6"), "mid: auto, floor 60 %, no SGSR");
      k = qt_res_settings(QT_LOW, r); CHECK(k == 2 && !strcmp(r[1].val, "0.5"), "low: auto, floor 50 %, no SGSR"); }
    // who wins
    CHECK(qt_may_set(NULL, 0, QT_MID) && qt_may_set("", 0, QT_MID), "unset: the tier sets it");
    CHECK(!qt_may_set("normal", 0, QT_LOW) && !qt_may_set("100", 0, QT_LOW), "the player's own value (Normal, 100 %): kept");
    CHECK(!qt_may_set("low", 1, QT_MID) && qt_may_set("low", 1, QT_LOW), "the fps guard's choice: only low goes past it");

    printf("t_quality_tier: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
