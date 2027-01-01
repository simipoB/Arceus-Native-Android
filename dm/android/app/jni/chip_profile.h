// Device profiles: the chip's family from its model (ro.soc.manufacturer / ro.soc.model, Android 12+: SM8750, MT6989, s5e9945 ...), for android_main.c
//   device_profile (the defaults when the app handed none over) and quality_tier (the tier: quality_tier.h qt_tier). GameSettings.java profile() keeps the same
//   rules for the app's Auto. Pure (no system calls): tests/t_chip_profile.c pins the family of every chip players' logs named.
// Mali GPUs (MediaTek, Tensor, Exynos before the 2000 series) have no BC texture support: the game's textures are decoded on upload to 4 to 8 times their size, and the
// game's memory is mirrored for the GPU (nvn_vk.c memory pools), so their profiles keep textures at half size sooner than Adreno's
//   sd8   Snapdragon 8 series (SM8xxx)                                    nothing changed: the defaults these phones were tuned on (TV mode, 8x filtering, full textures)
//   sd8old older Snapdragon 8 series (SM8150-SM8475: 855, 865, 870, 888, 8 Gen 1, 8+ Gen 1)  TV mode, handheld mode while hot; 4x filtering; full textures
//   sd7   Snapdragon 7 series from 2021 (SM73xx and later)                TV mode, handheld mode while hot; 4x filtering; full textures
//   sd6   Snapdragon 6 and 4 series, 7 series before 2021 (SM4xxx-SM72xx) handheld mode (720p); 2x filtering; half textures
//   high  Dimensity 9000 series, Exynos 2000 series (Xclipse)             TV mode, handheld mode while hot; 4x filtering; full textures
//   mid   Dimensity 8000 series and 1000-1200, Google Tensor              handheld mode; 4x filtering; half textures
//   low   other MediaTek (Dimensity 7000 / 6000, Helio), Exynos 1000 series and older Exynos (Mali, or Xclipse 530-550 from the 1480: the Galaxy A55 / A56 / A57
//         held 27-29 fps at most, #115 #179 #324), Unisoc   handheld mode; 2x filtering; half textures
// Other chips get no profile (as before): HiSilicon (ro.soc.model only "Kirin", no number), an emulator, a phone that does not name its chip
#ifndef CHIP_PROFILE_H
#define CHIP_PROFILE_H
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifndef PROP_VALUE_MAX
#define PROP_VALUE_MAX 92   // (sys/system_properties.h's, for the PC test)
#endif

static const struct prof { const char *name, *what, *graphics, *aniso, *tex; } g_profiles[] = {
    { "sd8", "Snapdragon 8 series", NULL, NULL, NULL }, { "sd8old", "older Snapdragon 8 series (855 to 8+ Gen 1)", "auto", "4", "full" }, { "sd7", "Snapdragon 7 series", "auto", "4", "full" }, { "sd6", "Snapdragon 6 / 4 series or older 7 series", "low", "2", "half" },
    { "high", "Dimensity 9000 / Exynos 2000 series", "auto", "4", "full" }, { "mid", "Dimensity 8000 series / Google Tensor", "low", "4", "half" },
    { "low", "MediaTek Dimensity 7000 and below / Exynos 1000 series / Unisoc", "low", "2", "half" },
};
static const struct prof *profile_of(const char *maker, const char *model) {
    char m[PROP_VALUE_MAX]; size_t k = 0; for (; model[k] && k + 1 < sizeof m; k++) m[k] = (char)tolower((unsigned char)model[k]); m[k] = 0;
    const char *name = NULL; int num;
    if (!strncmp(m, "qcs8550", 7) || !strncmp(m, "cq8725s", 7)) name = "sd8";   // (the names two gaming handhelds give for the 8 Gen 2 and the 8 Elite: ro.soc.model is QCS8550 on an AYN Odin 2, CQ8725S on an Odin 3)
    else if ((!strncmp(m, "sm", 2) && isdigit((unsigned char)m[2])) || (!strncmp(m, "sdm", 3) && isdigit((unsigned char)m[3]))) {   // Qualcomm
        num = atoi(m + (m[1] == 'd' ? 3 : 2)); name = num >= 8000 && num < 8500 ? "sd8old" : num >= 8500 && num < 9000 ? "sd8" : num >= 7300 && num < 8000 ? "sd7" : num >= 4000 && num < 7300 ? "sd6" : num > 0 && num < 1000 ? "sd6" : NULL;   // (SDM845 and the like: before the SMxxxx names)
    } else if (!strncmp(m, "mt", 2) && isdigit((unsigned char)m[2])) {   // MediaTek: MT6983 / 6985 / 6989 Dimensity 9000-9300, MT699x 9400 and later (the 9600's MT6994 / MT6995 were "low" until 12-31); MT6889-6899 Dimensity 1000-1200 and 8000-8400
        num = atoi(m + 2); name = num == 6983 || num == 6985 || num == 6989 || (num >= 6990 && num < 7000) ? "high" : num >= 6889 && num <= 6899 ? "mid" : "low";
    } else if (!strncmp(m, "s5e", 3) || strstr(m, "exynos")) {   // Exynos: s5e99xx and "Exynos 2xxx" are the 2000 series (Xclipse); s5e88xx, Exynos 1xxx and 9xx Mali
        const char *d = m; while (*d && !isdigit((unsigned char)*d)) d++; if (!strncmp(m, "s5e", 3)) d = m + 3;
        num = atoi(d); name = (!strncmp(m, "s5e", 3) && num >= 9900 && num < 10000) || (strncmp(m, "s5e", 3) && num >= 2000 && num < 3000) ? "high" : "low";
    } else if (strstr(m, "tensor") || (!strncasecmp(maker, "google", 6) && *m)) name = "mid";
    // Unisoc (it names itself Spreadtrum: "T760", "UMS9230E"): Mali-G57 MC1-MC4, the GPU of the "low" MediaTek chips. Before 12-17, no profile: the tier came from
    //   memory and the Graphics level alone, so an 8 GB T760 got the mid tier. Both fell short of 30 at Graphics low: the T760 (Mali-G57 MC4, Arceus #79: "fps
    //   guard: 27.4 fps, short of 30") and the 4 GB UMS9230E (MC1, Arceus #95: 300 of 300 frames over 33 ms). The low tier's settings are the ones the MediaTek
    //   Mali-G57 phones run (Scarlet / Violet #33, MT6835: "quality tier low (chip profile low ...)"). Last, so no chip above changes family
    else if (!strncasecmp(maker, "spreadtrum", 10) || !strncasecmp(maker, "unisoc", 6) || !strncmp(m, "ums", 3)) name = "low";
    for (unsigned i = 0; name && i < sizeof g_profiles / sizeof *g_profiles; i++) if (!strcmp(g_profiles[i].name, name)) return &g_profiles[i];
    return NULL;
}
#endif
