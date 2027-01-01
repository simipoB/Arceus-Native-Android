// Whether the textures are converted ahead (TexPrefill, asked by SetupActivity before every start) on a desktop JVM, against hand-written cases: each GPU by what the
//   engine says of it (gpu_textures.txt), the player's Texture format, the setup's marker, and a phone followed from its setup through several starts.
//   bash dm/android/tools/tests/t_tex_prefill_java.sh       (javac + java; ANDROID_JAR=<android.jar>)
package com.nxnative;

public final class TexPrefillTest {
    static int checks, fails;
    static void check(boolean ok, String what) { checks++; if (!ok) fails++; System.out.println((ok ? "PASS " : "FAIL ") + what); }
    static final String V = "4", OLD = "3 ok";
    static final String[] W = { "nothing", "convert", "remove" };
    // gpu: the engine's line; drv: "" the phone's own driver
    static int ask(String line, String drv, String format, String done, boolean snapdragon, boolean test) {
        boolean pkg = !drv.isEmpty(); return TexPrefill.decide(TexPrefill.known(line, pkg), pkg, format, done, V, snapdragon, test); }
    static void want(String line, String format, String done, int want, String what) {   // another maker's chip, its own driver
        int g = ask(line, "", format, done, false, false); check(g == want, what + ": " + W[g] + (g == want ? "" : ", " + W[want] + " expected")); }
    static void snap(String line, String drv, String format, String done, boolean test, int want, String what) {
        int g = ask(line, drv, format, done, true, test); check(g == want, "Snapdragon, " + what + ": " + W[g] + (g == want ? "" : ", " + W[want] + " expected")); }
    static final int N = TexPrefill.NOTHING, C = TexPrefill.CONVERT, R = TexPrefill.REMOVE;

    public static void main(String[] args) {
        // Mali, Xclipse: as before, by the marker alone, whether the engine has said anything yet or not
        for (String line : new String[] { "", "compact stock" }) { String s = line.isEmpty() ? "before the engine's word" : "converting GPU";
            want(line, "", "", C, s + ", no marker"); want(line, "", OLD, C, s + ", an older version's marker"); want(line, "", V + " ok", N, s + ", converted");
            want(line, "", V + " space", N, s + ", no room then"); want(line, "", V + " failed 1", N, s + ", failed then"); want(line, "", V + " notool", N, s + ", no tool in the app"); }
        want("compact stock", "off", "", N, "Full decode: nothing converted"); want("compact stock", "off", V + " ok", N, "Full decode: a pack from before stays");
        want("compact stock", "", "", C, "back from Full decode to Auto, never converted");
        // PowerVR, the Mali-G615 on r44: the engine decodes, a pack is never read
        want("decode stock", "", V + " ok", R, "decoding GPU with a pack from an earlier version"); want("decode stock", "", "", R, "decoding GPU, no marker");
        want("decode stock", "", OLD, R, "decoding GPU, an older version's marker");
        want("", "", V + " decode", N, "a new setup's first start: the setup's own answer was decode"); want("", "", V + " ok", N, "the first start after the update: nothing known yet, nothing touched");
        want("decode stock", "off", V + " ok", N, "Full decode chosen there: nothing converted, nothing taken away");
        // the player's Compact there: made once, kept while it is chosen, gone after
        want("decode stock", "on", "", C, "Compact on a decoding GPU, no pack"); want("decode stock", "on", V + " decode", C, "Compact on a decoding GPU the setup left out");
        want("decode stock", "on", V + " ok", N, "Compact on a decoding GPU, converted"); want("decode stock", "on", V + " space", N, "Compact on a decoding GPU, no room");
        want("", "on", V + " decode", C, "Compact chosen, the engine's word not there yet");
        // the driver changed what the GPU does (Arm's r49 on a G615; BC textures come with a newer driver)
        want("compact stock", "", V + " decode", C, "left out as decoding, converting since a driver update"); want("native stock", "", V + " ok", R, "BC textures since a driver update: the pack is never read");
        want("native stock", "", V + " bc", R, "BC textures all along"); want("native stock", "on", "", R, "Compact where the GPU has BC textures: nothing to convert");
        // a driver package (PanVK has BC textures): the pack is the phone's own driver's, and an answer for the other driver counts for nothing
        check(ask("native package", "/d/panvk.so", "", V + " ok", false, false) == N, "a package with BC textures: the pack stays for the phone's own driver");
        check(ask("decode stock", "/d/panvk.so", "", V + " ok", false, false) == N, "a package chosen since the last start: the word was the phone's own driver's, nothing removed");
        check(ask("native package", "", "", V + " ok", false, false) == N, "back on the phone's own driver: the package's word does not count");
        // ... and a package that converts where the phone's own driver decodes (PanVK on a G615 before r49): once, then never again (before 12-31: at every start)
        check(ask("compact package", "/d/panvk.so", "", V + " decode", false, false) == C, "a package that converts, the phone's own driver left them out: converted");
        check(ask("compact package", "/d/panvk.so", "", V + " ok", false, false) == N, "a package that converts, converted: not again");
        check(ask("compact package", "/d/panvk.so", "", V + " left", false, false) == N, "a package that converts, the setup's tool would not: not asked at every start");
        check(ask("decode stock", "", "", V + " left", false, false) == R, "back on the phone's own driver, which decodes: the pack's room given back");
        // the setting's other words: the engine converts with anything but off (vk_quirks.h gpu_bc_decoded)
        want("decode stock", "etc2", V + " ok", N, "ETC2 asked for on a decoding GPU: its pack stays"); want("decode stock", "1", "", C, "1 on a decoding GPU: converted");
        // Snapdragon with BC textures (nearly all): nothing converted, a pack left there goes once the driver was asked
        snap("", "", "", "", false, N, "nothing known"); snap("native stock", "", "", "", false, R, "BC textures, no pack"); snap("native stock", "", "", V + " bc", false, R, "BC textures, the setup's own answer");
        snap("native stock", "", "", V + " ok", false, R, "BC textures, a pack from another phone's folder"); snap("native stock", "", "on", "", false, R, "BC textures, Compact chosen: nothing to convert");
        // ... and an Adreno 619 / 650 / 660 whose older driver has none: a new setup's pack stays, a game set up before is left alone, the player's Compact converts
        snap("", "", "", V + " ok", false, N, "no BC textures, a new setup's pack at its first start"); snap("compact stock", "", "", V + " ok", false, N, "no BC textures, a new setup's pack from then on");
        snap("compact stock", "", "", "", false, N, "no BC textures, a game set up before: nothing started unasked"); snap("compact stock", "", "", OLD, false, N, "no BC textures, an older version's pack: nothing started unasked");
        snap("compact stock", "", "on", "", false, C, "no BC textures, Compact chosen"); snap("", "", "on", "", false, C, "Compact chosen, the engine's word not there yet: the tool asks the driver");
        snap("compact stock", "", "on", V + " ok", false, N, "Compact, converted"); snap("compact stock", "", "on", V + " space", false, N, "Compact, no room"); snap("compact stock", "", "off", V + " ok", false, N, "Full decode: the pack stays");
        snap("native package", "/d/turnip.so", "", V + " ok", false, N, "Turnip has BC textures: the pack stays for the phone's own driver"); snap("compact stock", "/d/turnip.so", "", V + " ok", false, N, "Turnip chosen since the last start");
        snap("native stock", "", "", "", true, C, "the engine's BC textures switched off for a test: converted as elsewhere"); snap("compact stock", "", "", V + " ok", true, N, "the same, converted");
        // odd lines
        check("".equals(TexPrefill.known("compact", false)) && "".equals(TexPrefill.known("", false)) && "".equals(TexPrefill.known(null, false)) && "compact".equals(TexPrefill.known(" compact stock\r", false)),
              "the engine's line: both words, or not known; blanks around them do not matter");
        System.out.println(checks + " checks, " + fails + " failed"); System.exit(fails == 0 ? 0 : 1);
    }
}
