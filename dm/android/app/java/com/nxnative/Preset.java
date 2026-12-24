package com.nxnative;

import android.app.Activity;
import android.content.Context;
import java.util.ArrayList;
import java.util.List;

// One choice for how the game runs (12-23), as the best Android ports of console games offer: a fixed picture at a frame rate the phone holds, not a picture that
// keeps changing. Graphics: the full picture at 30. Performance: 60 with the 3D at three quarters. Battery saver: 30, three quarters, low clocks.
// A mode is nothing but the ordinary settings below written together, so the menu shows what is in effect and each can still be changed one by one after it (the
// card then says Custom). The heat guard works in all of them. DM_PRESET in env.txt is only the start screen's note that the question was answered
final class Preset {
    static final String GRAPHICS = "graphics", PERFORMANCE = "performance", BATTERY = "battery", CUSTOM = "custom";

    // 2 top (Snapdragon 8 Gen 2 and later, Exynos 2200 and later), 1 mid, 0 low: the GPU by the phone's profile
    static int tier(Context c) {
        String n = GameSettings.profile(c)[0];
        return n.equals("sd8") || n.equals("high") ? 2 : n.equals("sd8old") || n.equals("sd7") || n.equals("mid") ? 1 : 0;
    }
    static boolean offered(Context c) { return GameSettings.galar(c) || GameSettings.arceus(c); }
    // (as measured here where the player ran "Test this phone", else by the chip)
    static String recommended(Context c) { return DeviceCheck.held(c, GRAPHICS) == 0 ? (DeviceCheck.held(c, PERFORMANCE) == 1 ? PERFORMANCE : BATTERY) : tier(c) == 0 && DeviceCheck.held(c, GRAPHICS) != 1 ? BATTERY : GRAPHICS; }
    // The chips whose GPU holds 60 with the 3D at three quarters (Adreno 750 / 825 / 830 / 840, Xclipse 940 and later, Immortalis G720 and later), as the best Android ports
    //   draw the line; the rest of the top tier (Adreno 735 / 740, Xclipse 920) gets 40 in Sword / Shield and a lighter 3D in Legends: Arceus, unless 60 was measured here
    static boolean sixty(Context c) {
        int m = DeviceCheck.held(c, PERFORMANCE); if (m == 1) return true;
        String s = android.os.Build.VERSION.SDK_INT >= 31 && android.os.Build.SOC_MODEL != null ? android.os.Build.SOC_MODEL.toLowerCase(java.util.Locale.ROOT) : "";
        return s.matches("sm8(6[5-9]|7[35]|[89]).*") || s.matches("s5e99[4-9].*") || s.matches("mt(6989|699).*");
    }
    // the settings that change while playing (DeviceCheck tries the modes with them)
    static final String[] LIVE = { "DM_POWER", "DM_FPS_TARGET", "DM_RES_CAP", "DM_FRAMEGEN" };
    // the modes this phone is offered: 60 only where the chip has the room for it
    static String[] modes(Context c) { return tier(c) == 2 || DeviceCheck.held(c, PERFORMANCE) == 1 ? new String[] { GRAPHICS, PERFORMANCE, BATTERY } : new String[] { GRAPHICS, BATTERY }; }

    // the settings of a mode, in the order they are written ("" = the setting's own Auto)
    static String[][] settings(Context c, String mode) { return settings(c, mode, sixty(c)); }
    static String[][] settings(Context c, String mode, boolean sixty) {   // (sixty: Performance at 60, whatever the chip)
        boolean galar = GameSettings.galar(c), g = mode.equals(GRAPHICS), p = mode.equals(PERFORMANCE); int t = tier(c);
        String full = t == 2 ? "1.00" : t == 1 ? "0.85" : "0.65", less = t == 0 ? "0.55" : "0.75";
        List<String[]> l = new ArrayList<>();
        l.add(new String[] { "DM_GRAPHICS", "" }); l.add(new String[] { "DM_DISPLAY_MODE", "" });
        l.add(new String[] { "DM_POWER", mode.equals(BATTERY) ? "saver" : "" });
        if (galar) {
            l.add(new String[] { "DM_PICTURE", g && t == 2 ? "quality" : "" });   // (the full shadow filters and 16x texture filtering: picture_boot)
            l.add(new String[] { "DM_FRAMEGEN", g && t == 2 ? "zerofg" : "" });   // (Smooth motion on a held 30: an even 60 on the screen)
            l.add(new String[] { "DM_LSFG_MULT", "" });
            l.add(new String[] { "DM_FPS_TARGET", p ? (sixty || !GameSettings.displayDivides(c, 40) ? "dyn" : "40") : "30" });   // (dyn: up to 60 with the game's step following it, so its speed stays right)
            l.add(new String[] { "DM_RES_CAP", g ? full : less });
        } else {
            l.add(new String[] { "DM_ARC_RES", "" });
            l.add(new String[] { "DM_FPS_TARGET", p ? "60" : "30" });
            l.add(new String[] { "DM_RES_CAP", g ? full : p ? (sixty ? "0.70" : "0.60") : less });   // (0.70 with SGSR is what held a locked 60 on the S26+: quality_tier.h qt_arc60_settings)
        }
        return l.toArray(new String[0][]);
    }
    // the mode in effect: all of its settings as it wrote them; else Custom
    static String current(Context c) {
        for (String m : modes(c)) { boolean same = true;
            for (String[] s : settings(c, m)) if (!GameSettings.get(c, s[0]).equals(s[1])) { same = false; break; }
            if (same) return m; }
        return CUSTOM;
    }
    interface Setter { void set(String key, String value); }
    // writes the settings that differ through s (the menu's: live where the engine can)
    static void apply(Context c, String mode, Setter s) {
        for (String[] kv : settings(c, mode)) if (!GameSettings.get(c, kv[0]).equals(kv[1])) s.set(kv[0], kv[1]);
        GameSettings.set(c, "DM_PRESET", mode);
    }
    static String name(Context c, String m) {
        return T.t(c, m.equals(GRAPHICS) ? "Graphics" : m.equals(PERFORMANCE) ? "Performance" : m.equals(BATTERY) ? "Battery saver" : "Custom");
    }
    static String describe(Context c, String m) {
        String said = DeviceCheck.said(c, m); return about(c, m) + (said == null ? "" : ".\n" + said);
    }
    private static String about(Context c, String m) {
        boolean galar = GameSettings.galar(c), top = tier(c) == 2;
        if (m.equals(PERFORMANCE) && galar && !sixty(c) && GameSettings.displayDivides(c, 40)) return T.t(c, "A steady 40 fps, the 3D drawn a little softer. Uses more battery");
        if (m.equals(GRAPHICS)) return T.t(c, !top ? "The best picture this phone holds, at a steady 30 fps" : galar ? "Full 1080p always, at a steady 30 fps, with Smooth motion so it moves like 60"
            : "Full 1080p always, at a steady 30 fps");
        if (m.equals(PERFORMANCE)) return T.t(c, "Up to 60 fps, the 3D drawn a little softer. Uses the most battery");
        if (m.equals(BATTERY)) return T.t(c, "A steady 30 fps, the 3D a little softer, the phone cooler and the battery longer");
        return T.t(c, "Your own mix of the settings below");
    }

    // Before the first start with this version: one question, then never again. A start goes on whatever is chosen; Back keeps the settings as they are
    static void ask(Activity a, Runnable go) {
        if (!offered(a) || !GameSettings.get(a, "DM_PRESET").isEmpty()) { go.run(); return; }
        final String[] ms = modes(a); String rec = recommended(a);
        CharSequence[] items = new CharSequence[ms.length + 1];
        for (int i = 0; i < ms.length; i++) items[i] = line(name(a, ms[i]) + (ms[i].equals(rec) ? "  (" + T.t(a, "Recommended") + ")" : ""), describe(a, ms[i]));
        items[ms.length] = line(T.t(a, "Keep my settings"), T.t(a, "Nothing changes"));
        new android.app.AlertDialog.Builder(a).setTitle(T.t(a, "How should the game run?"))
            .setItems(items, (d, w) -> { if (w < ms.length) apply(a, ms[w], (k, v) -> GameSettings.set(a, k, v)); else GameSettings.set(a, "DM_PRESET", CUSTOM); go.run(); })
            .setOnCancelListener(d -> { GameSettings.set(a, "DM_PRESET", CUSTOM); go.run(); }).show();
    }
    private static CharSequence line(String title, String sub) {
        android.text.SpannableString s = new android.text.SpannableString(title + "\n" + sub);
        s.setSpan(new android.text.style.StyleSpan(android.graphics.Typeface.BOLD), 0, title.length(), 0);
        s.setSpan(new android.text.style.RelativeSizeSpan(0.8f), title.length() + 1, s.length(), 0);
        return s;
    }
}
