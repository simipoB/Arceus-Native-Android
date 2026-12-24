package com.nxnative;

import android.app.AlertDialog;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

// "Test this phone" (menu, Performance; 12-24): every mode of Preset.java run for real where the player stands, one after the other, and what the phone made of each:
// the frames it showed, how many came late, the GPU's time, the power (off the charger) and the battery's temperature. A chip's name only says what it could do; case,
// heat, the maker's own clock limits (a Galaxy S26+ gives a game about 1 GHz of its 4.7) and the driver decide what it does.
// A mode "holds" with at least 97 % of its frame rate shown and at most 3 % of the frames late. The result is kept in device_check.txt ("<model> <Android build>", then
// "<mode> <rate> <fps> <late %> <GPU ms> <watts or -1> <°C> <holds: 1, 0, -1 held without its full picture>"), and Preset reads it: Performance is offered on any phone that held it, the cards say what was
// measured, and the recommendation follows it. Nothing of the player's settings is written unless they press the button at the end: the modes are set for the session
// (GameMenu.live) and their own come back after it, also when the game is left in the middle. A mode with loading screens in every try is left out (no row); a phone whose
// driver does not count the frames shown (no display timing) is told so
final class DeviceCheck {
    private static final int SETTLE = 8000, MEASURE = 20000, TRIES = 3, LOAD_MAX = 60;
    private static DeviceCheck running;
    private final GameActivity a; private final Handler h = new Handler(Looper.getMainLooper());
    private final String[] modes = { Preset.PERFORMANCE, Preset.GRAPHICS, Preset.BATTERY };
    private final List<String> rows = new ArrayList<>(), left = new ArrayList<>();   // left: the modes not measured
    private int at, tries; private boolean smooth, warm, moved, plain;   // moved: the counter of the frames shown has counted; plain: a mode ran without its full picture
    private double[] s0; private long t0; private float wSum, gSum; private int wN, gN;

    static native double[] nativeStats();   // android_main.c: frames shown, of them uneven, the last GPU time (ms), the loading screens so far, Android's heat status, the target rate

    private DeviceCheck(GameActivity a) { this.a = a; }
    static boolean running() { return running != null; }   // (Power and the low-battery saver wait for the end)
    static boolean start(GameActivity a) {
        if (running != null) return false;
        try { if (nativeStats() == null) return false; } catch (UnsatisfiedLinkError e) { return false; }
        running = new DeviceCheck(a); running.stage(); return true;
    }
    static void cancel() { DeviceCheck d = running; if (d == null) return; running = null; d.h.removeCallbacksAndMessages(null); d.own(); }

    // the player's own settings again, with what this session put over them (low battery, Play for). Battery saver takes a 60 not chosen at the start to 30: before
    //   the rate where the player chose both (a 60 chosen while playing comes back), after it for an Auto rate and the low battery's saver
    private void own() {
        String pw = a.powerNow(); boolean first = pw.equals(GameSettings.get(a, "DM_POWER")) && !GameSettings.get(a, "DM_FPS_TARGET").isEmpty();
        if (first) GameMenu.live("DM_POWER", pw);
        for (String k : Preset.LIVE) if (!k.equals("DM_POWER")) GameMenu.live(k, GameSettings.get(a, k));
        if (!first) GameMenu.live("DM_POWER", pw);
        a.power().again(); a.displayMode();
    }
    private void stage() {
        if (running != this) return;
        if (at >= modes.length) { done(); return; }
        tries = 0; smooth = false; String fps = "", fg = GameSettings.get(a, "DM_FRAMEGEN");
        for (String[] kv : Preset.settings(a, modes[at], true)) for (String k : Preset.LIVE) if (k.equals(kv[0])) { GameMenu.live(kv[0], kv[1]);
            if (k.equals("DM_FRAMEGEN")) { fg = kv[1]; smooth = fg.equals("zerofg"); } else if (k.equals("DM_FPS_TARGET")) fps = kv[1]; }
        a.displayMode(fps, fg);   // (the panel as the mode would have it, not as the stored settings do)
        android.widget.Toast.makeText(a, T.t(a, "Testing this phone: %s, %s of %s. Keep walking around", Preset.name(a, modes[at]), String.valueOf(at + 1), String.valueOf(modes.length)), android.widget.Toast.LENGTH_LONG).show();
        h.postDelayed(this::begin, SETTLE);
    }
    // a mode's full picture (DM_PICTURE) is taken at a start only: true where this start runs without it
    private boolean plain(String mode) {
        String run = android.system.Os.getenv("DM_PICTURE");
        for (String[] kv : Preset.settings(a, mode, true)) if (kv[0].equals("DM_PICTURE") && !kv[1].isEmpty() && !kv[1].equals(run)) return true;
        return false;
    }
    private void leave() { left.add(modes[at]); android.util.Log.i("nxnative", "device check: " + modes[at] + " not measured"); at++; stage(); }
    // a loading screen came: measured again 3 s after it is over. nativeLoading counts it at every look (twice a second), so the count stands still only then
    private void loading(double was, int still, int n) {
        if (running != this) return;
        double l = nativeStats()[3]; still = l != was ? 0 : still + 1;
        if (still >= 3) begin(); else if (n >= LOAD_MAX) leave(); else { int s = still; h.postDelayed(() -> loading(l, s, n + 1), 1000); }
    }
    private void begin() { if (running != this) return; s0 = nativeStats(); t0 = SystemClock.elapsedRealtime(); wSum = gSum = 0; wN = gN = 0; h.postDelayed(this::sample, 1000); }
    private void sample() {
        if (running != this) return;
        double[] s = nativeStats(); float w = a.power().measuredWatts(); warm |= s[4] >= 2 || a.power().temperature() >= 40; moved |= s[0] != s0[0];
        if (w > 0) { wSum += w; wN++; } if (s[2] > 0) { gSum += (float) s[2]; gN++; }
        if (s[3] != s0[3]) { if (++tries < TRIES) loading(s[3], -1, 0); else leave(); return; }   // (never a window with a load in it)
        long dt = SystemClock.elapsedRealtime() - t0;
        if (dt < MEASURE) { h.postDelayed(this::sample, 1000); return; }
        if (!moved) { cannot(); return; }
        if (s[0] == s0[0]) { leave(); return; }
        double n = s[0] - s0[0], fps = n * 1000 / dt, late = (s[1] - s0[1]) * 100 / n, rate = s[5] > 0 ? s[5] : 30;
        if (smooth) rate *= 2;   // (Smooth motion shows a picture between every two)
        boolean holds = fps >= rate * 0.97 && late <= 3 && (at > 0 || rate >= 40);   // (Performance where the game itself stays at 30, a menu or a town: not judged a success)
        boolean pl = plain(modes[at]); plain |= pl;   // (held without its full picture: not said to hold; not held even so: that stands)
        rows.add(String.format(Locale.ROOT, "%s %.0f %.1f %.1f %.1f %.1f %.1f %d", modes[at], rate, fps, late, gN > 0 ? gSum / gN : -1, wN > 5 ? wSum / wN : -1, a.power().temperature(), holds ? pl ? -1 : 1 : 0));
        android.util.Log.i("nxnative", "device check: " + rows.get(rows.size() - 1));
        at++; stage();
    }
    // the driver counts no frames shown (nr_pace.c needs the display's own times): nothing to judge, nothing written
    private void cannot() {
        running = null; own(); android.util.Log.i("nxnative", "device check: no count of the frames shown");
        if (!a.isFinishing()) new AlertDialog.Builder(a).setTitle(T.t(a, "Test this phone")).setMessage(T.t(a, "This cannot be measured on this phone: it does not report when a frame is shown. Your settings are unchanged.")).setPositiveButton(T.t(a, "OK"), null).show();
    }
    private void done() {
        running = null; own();
        if (!rows.isEmpty()) try (FileWriter w = new FileWriter(new File(GameSettings.dir(a), "device_check.txt"))) { w.write(key() + "\n"); for (String r : rows) w.write(r + "\n"); } catch (IOException e) { }
        if (a.isFinishing()) return;
        StringBuilder m = new StringBuilder();
        for (String mode : modes) { String l = left.contains(mode) ? T.t(a, "Not measured: loading screens came in between") : said(a, mode); if (l != null) m.append(Preset.name(a, mode)).append("\n").append(l).append("\n\n"); }
        if (plain) m.append(T.t(a, "Graphics was tested without its full picture, which needs a restart. For a full test: choose Graphics, restart the game, test again.")).append("\n\n");
        if (warm) m.append(T.t(a, "The phone was warm during this test. Cool, it may hold more: test again later.")).append("\n\n");
        final String rec = Preset.recommended(a); m.append(T.t(a, "Recommended for this phone: %s", Preset.name(a, rec)));
        AlertDialog.Builder b = new AlertDialog.Builder(a).setTitle(T.t(a, "This phone, measured")).setMessage(m.toString()).setCancelable(false);
        if (rec.equals(Preset.current(a))) b.setPositiveButton(T.t(a, "OK"), null);
        else b.setPositiveButton(T.t(a, "Use %s", Preset.name(a, rec)), (d, w) -> {
            boolean[] later = { false }; Preset.apply(a, rec, (k, v) -> later[0] |= !GameMenu.set(a, k, v));   // (as the menu's own cards)
            if (later[0]) android.widget.Toast.makeText(a, T.t(a, "Part of it applies from the next start: restart the game"), android.widget.Toast.LENGTH_LONG).show(); }).setNegativeButton(T.t(a, "Keep my settings"), null);
        b.show();
    }

    private static String key() { return android.os.Build.MODEL.replace(' ', '_') + " " + android.os.Build.VERSION.INCREMENTAL; }
    // the row of a mode as measured on this phone and Android build, else null
    static String[] row(android.content.Context c, String mode) {
        try (BufferedReader r = new BufferedReader(new FileReader(new File(GameSettings.dir(c), "device_check.txt")))) {
            String l = r.readLine(); if (l == null || !l.equals(key())) return null;
            while ((l = r.readLine()) != null) { String[] v = l.split(" "); if (v.length == 8 && v[0].equals(mode)) return v; }
        } catch (IOException e) { }
        return null;
    }
    // 1 the mode held here, 0 it did not, -1 never measured, or held without its full picture
    static int held(android.content.Context c, String mode) { String[] v = row(c, mode); return v == null ? -1 : v[7].equals("1") ? 1 : v[7].equals("0") ? 0 : -1; }
    static String said(android.content.Context c, String mode) {
        String[] v = row(c, mode); if (v == null) return null;
        String s = T.t(c, "Measured here: %s of %s fps, %s %% late", v[2], v[1], v[3]);
        if (!v[4].startsWith("-")) s += ", GPU " + v[4] + " ms"; if (!v[5].startsWith("-")) s += ", " + v[5] + " W"; s += ", " + v[6] + " °C";
        return s + (v[7].equals("1") ? ". " + T.t(c, "Holds steady") : v[7].equals("-1") ? ". " + T.t(c, "Steady, but without the full picture") : ". " + T.t(c, "Not steady"));
    }
}
