// Chip profile unit test (chip_profile.h): the family each chip gets, for every ro.soc.manufacturer / ro.soc.model pair players' logs showed ("boot: this phone:
//   ... (chip <maker> <model>; ...)" lines, galar-re issue logs), and the quality tier that follows (quality_tier.h). Expected values are hand-written: a change
//   to a chip's family shows here first. GameSettings.java profile() keeps the same rules: t_chip_profile.sh holds the two against each other over every chip number.
// Linux / WSL / macOS: cc -o /tmp/t_chip_profile t_chip_profile.c && /tmp/t_chip_profile
#include "../chip_profile.h"
#include "../quality_tier.h"
#include <stdio.h>

static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)

static const char *fam(const char *maker, const char *model) { const struct prof *p = profile_of(maker, model); return p ? p->name : "none"; }
static int is(const char *maker, const char *model, const char *want) {
    const char *got = fam(maker, model); int ok = !strcmp(got, want);
    if (!ok) printf("  %s %s: %s, expected %s\n", maker, model, got, want);
    return ok;
}

// every chip number and the names without one, "maker|model family", for t_chip_profile.sh
static int list(void) {
    char b[64]; static const char *const f[] = { "SM%d", "SDM%d", "MT%d", "s5e%d", "Exynos %d", "exynos%d", "SM%d-AC" };
    for (int k = 0; k < 7; k++) for (int i = 0; i < 10000; i++) { snprintf(b, sizeof b, f[k], i); printf("|%s %s\n", b, fam("", b)); }
    static const char *const o[] = { "", "sm", "mt", "s5e", "exynos", "SDM", "smx1", "Kirin", "ranchu", "GS201", "Tensor", "Tensor G5", "zuma", "T760", "T820", "UMS9230E", "ums9620", "QCS8550", "qcs8550-ab", "CQ8725S", "QCM6490" };
    static const char *const mk[] = { "", "QTI", "Google", "Samsung", "Mediatek", "Spreadtrum", "Unisoc", "Hisilicon" };
    for (unsigned k = 0; k < sizeof mk / sizeof *mk; k++) for (unsigned i = 0; i < sizeof o / sizeof *o; i++) printf("%s|%s %s\n", mk[k], o[i], fam(mk[k], o[i]));
    return 0;
}

int main(int argc, char **argv) {
    (void)argv; if (argc > 1) return list();
    // Snapdragon: the S25+ (SM8750) is the phone everything was tuned on
    CHECK(is("QTI", "SM8750", "sd8") && is("QTI", "SM8650", "sd8") && is("QTI", "SM8635", "sd8") && is("QTI", "SM8550", "sd8") && is("QTI", "SM8735", "sd8") && is("QTI", "SM8850", "sd8"),
          "Snapdragon 8 Elite / 8 Gen 3 / 8s Gen 3 / 8 Gen 2 / 8s Gen 4 / 8 Elite Gen 5: sd8");
    CHECK(is("QTI", "SM8475", "sd8old") && is("QTI", "SM8450", "sd8old") && is("QTI", "SM8350", "sd8old") && is("QTI", "SM8250", "sd8old") && is("QTI", "SM8150", "sd8old"),
          "8+ Gen 1, 8 Gen 1, 888, 865 / 870, 855 / 860: sd8old");
    CHECK(is("QTI", "SM7675", "sd7") && is("QTI", "SM7635", "sd7") && is("QTI", "SM7550", "sd7") && is("QTI", "SM7450", "sd7") && is("QTI", "SM7435", "sd7") && is("QTI", "SM7325", "sd7"),
          "7+ Gen 3, 7s Gen 3, 7 Gen 3, 7 Gen 1, 7s Gen 2, 778G: sd7");
    CHECK(is("QTI", "SM6475", "sd6") && is("QTI", "SM6450", "sd6") && is("QTI", "SM6375", "sd6") && is("QTI", "SM6225", "sd6") && is("QTI", "SM6115", "sd6") && is("QTI", "SM4450", "sd6"),
          "6 Gen 3, 6 Gen 1, 695, 680, 662, 4 Gen 2: sd6");
    CHECK(is("QTI", "SDM845", "sd6"), "SDM845 (the older names): sd6, as before");
    CHECK(is("QTI", "QCS8550", "sd8") && is("QTI", "CQ8725S", "sd8") && is("QTI", "QCM6490", "none"), "the gaming handhelds AYN Odin 2 (QCS8550, the 8 Gen 2) and Odin 3 (CQ8725S, the 8 Elite): sd8");
    // MediaTek
    CHECK(is("Mediatek", "MT6991", "high") && is("Mediatek", "MT6989", "high") && is("Mediatek", "MT6983", "high") && is("Mediatek", "MT6993", "high"), "Dimensity 9400 / 9300 / 9000 / 9500: high");
    CHECK(is("Mediatek", "MT6994", "high") && is("Mediatek", "MT6995", "high") && is("Mediatek", "MT6990", "high") && is("Mediatek", "MT6999", "high") && is("Mediatek", "MT6985", "high") && is("Mediatek", "MT6900", "low"), "Dimensity 9600 (MT6994 / MT6995) and what else comes as 699x: high");
    CHECK(is("Mediatek", "MT6899", "mid") && is("Mediatek", "MT6897", "mid") && is("Mediatek", "MT6896", "mid") && is("Mediatek", "MT6895Z", "mid") && is("Mediatek", "MT6893", "mid"),
          "Dimensity 8400 / 8300 / 8200 / 8100 / 1200: mid");
    CHECK(is("Mediatek", "MT6886", "low") && is("Mediatek", "MT6878", "low") && is("Mediatek", "MT6877", "low") && is("Mediatek", "MT6855", "low") && is("Mediatek", "MT6835", "low")
          && is("Mediatek", "MT6833", "low") && is("Mediatek", "MT6789", "low") && is("Mediatek", "MT6768", "low") && is("Mediatek", "MT8775", "low"),
          "Dimensity 7200 / 7300 / 1080 / 7025 / 6100 / 6080, Helio G99 / G85, MT8775 tablet: low");
    // Exynos
    CHECK(is("Samsung", "s5e9945", "high") && is("Samsung", "s5e9925", "high") && is("Samsung", "s5e9955", "high") && is("Samsung", "Exynos2100", "high"), "Exynos 2400 / 2200 / 2500 / 2100: high");
    CHECK(is("Samsung", "s5e8865", "low") && is("Samsung", "s5e8855", "low") && is("Samsung", "s5e8845", "low") && is("Samsung", "s5e8835", "low") && is("Samsung", "s5e8825", "low")
          && is("Samsung", "s5e8535", "low"), "Exynos 1680 / 1580 / 1480 (Xclipse 5xx), 1380 / 1280 / 1330 (Mali): low");
    // Tensor
    CHECK(is("Google", "Tensor G4", "mid") && is("Google", "Tensor G5", "mid") && is("Google", "Tensor G6", "mid"), "Tensor G4 / G5 / G6: mid (as before)");
    // Unisoc (new 12-17): they name themselves Spreadtrum
    CHECK(is("Spreadtrum", "T760", "low") && is("Spreadtrum", "UMS9230E", "low") && is("Unisoc", "T820", "low") && is("", "ums9620", "low"), "Unisoc T760 / UMS9230E (Arceus #79 #95): low");
    // no profile: today's defaults
    CHECK(is("Hisilicon", "Kirin", "none"), "HiSilicon Kirin (no number in its model): no profile");
    CHECK(is("AOSP", "ranchu", "none"), "the emulator: no profile");
    CHECK(is("", "", "none") && is("?", "", "none"), "a phone that names no chip: no profile");
    CHECK(is("Google", "", "none"), "Google with no model: no profile");
    // the quality tier that follows (memory as /proc/meminfo's total, Graphics as Auto handed it over)
    CHECK(qt_tier(profile_of("Spreadtrum", "T760") ? profile_of("Spreadtrum", "T760")->name : NULL, 8.0, "low") == QT_LOW, "T760, 8 GB, Graphics Low: tier low (was mid)");
    CHECK(qt_tier(NULL, 8.0, "low") == QT_MID, "the same chip unknown: mid, as before");
    CHECK(qt_tier(profile_of("Hisilicon", "Kirin") ? "x" : NULL, 9.0, "auto") == QT_TOP, "Kirin, 9 GB, Graphics Auto: top, as before (no profile)");
    CHECK(qt_tier(profile_of("QTI", "SM8750")->name, 11.7, "auto") == QT_TOP, "S25+: top");
    CHECK(qt_tier(profile_of("Mediatek", "MT6835")->name, 8.0, "low") == QT_LOW, "MT6835 (Scarlet / Violet #33): low");

    printf("t_chip_profile: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
