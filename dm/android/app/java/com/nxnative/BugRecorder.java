// Record a bug: ten seconds of play, written down while the problem shows, then put into the debug report (DebugBundle.java) with the GitHub issue filled in.
// <game folder>/recording/ (one recording is kept; the report takes it for two days):
//   summary.txt     frames a second, the slowest frames and when they came, heat, memory, and what the engine could not give
//   frames.txt      when each frame was handed to the screen, ms since the start, and the time since the one before (looked at every millisecond: about 1 ms exact)
//   samples.tsv     once a second: frames shown, memory, heat, battery, CPU clocks
//   threads.txt     the CPU time each thread used in the ten seconds
//   log.txt         the engine's log lines of those seconds
//   framegraph.txt  two frames' render passes with their GPU time (nvn/fg_rec.h), where the engine in use records them
//   shot-*.jpg      the picture near the start, in the middle and at the end, at half size
// After the ten seconds one whole frame is captured step by step (capture.req), as ☰ → Capture a frame does: last, as it stops the game for a moment.
// The engine is asked only through its request files, so nothing of it changes. All of it is written as it comes: when the game crashes during a recording, the next
//   report still has what was there.
package com.nxnative;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Bitmap;
import android.os.BatteryManager;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.Process;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.PixelCopy;
import android.view.View;
import android.widget.PopupWindow;
import android.widget.TextView;
import android.widget.Toast;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.locks.LockSupport;

final class BugRecorder {
    private BugRecorder() { }
    static final int SECONDS = 10;
    private static final long CAPTURE_MB = 700;   // the frame capture keeps the frame's pictures in memory: not on a phone that is already short of it
    private static volatile boolean busy;

    static File dir(Context c) { return new File(GameSettings.dir(c), "recording"); }
    static boolean running() { return busy; }

    // From the menu, which has just closed: three seconds to get back to the problem, then the recording. The line on the screen goes before it starts: a window over
    //   the game would change the frame times
    static void start(GameActivity a) {
        if (busy) return;
        if (frames() <= 0) { Toast.makeText(a, T.t(a, "The game is not drawing yet: start the recording while you play."), Toast.LENGTH_LONG).show(); return; }
        busy = true;
        PopupWindow w = line(a, T.t(a, "Recording 10 seconds in a moment: keep playing where the problem shows."));
        new Handler(Looper.getMainLooper()).postDelayed(() -> {
            if (w != null) try { w.dismiss(); } catch (RuntimeException e) { }
            go(a);
        }, 3000);
    }
    // The BUG CAPTURE button (at the top right of the game: touch_ui.c touch_ui_bug_place): recording at once, the problem is on the screen now
    static void tap(GameActivity a) {
        if (busy) return;
        if (frames() <= 0) { label("ERR", RED); H.postDelayed(IDLE, 2500); return; }
        busy = true; go(a);
    }
    private static void go(GameActivity a) {
        H.removeCallbacks(IDLE); label("REC " + SECONDS + "S", REC);
        new Thread(() -> {
            String err = null;
            try { record(a); } catch (Exception e) { err = String.valueOf(e); } finally { busy = false; }
            final String er = err;
            H.post(() -> label(er == null ? "SAVED!" : "ERR", er == null ? GREEN : RED)); H.postDelayed(IDLE, 2500);
            a.runOnUiThread(() -> {
                if (er != null) Toast.makeText(a, T.t(a, "The recording stopped early: %s", er), Toast.LENGTH_LONG).show();
                DebugBundle.run(a);
            });
        }, "bug recorder").start();
    }

    // ---------- the button's picture: drawn by the engine into the game's own frame (nr_ovl.c), as a window over the game costs evenness ----------
    private static final int RED = 0xAD8F0606, REC = 0xCCC71A1A, ZIP = 0xC2A66100, GREEN = 0xCC0F7A33;
    private static final Handler H = new Handler(Looper.getMainLooper());
    private static final Runnable IDLE = () -> { if (!busy) label("BUG CAPTURE", RED); };
    private static volatile boolean on, hidden; private static String last = ""; private static int lastColor;
    private static native void nativeBugButton(byte[] rgba, int w, int h);
    static void button(Context c) { on = !GameSettings.get(c, "DM_BUG_BUTTON").equals("off"); if (busy) push(); else label("BUG CAPTURE", RED); }   // (at the start and when its setting changes)
    static void hide(boolean h) { hidden = h; push(); }   // (a clean screenshot is being taken)
    private static synchronized void label(String s, int color) { last = s; lastColor = color; push(); }
    private static synchronized void push() {
        try {
            if (!on || hidden || last.isEmpty()) { nativeBugButton(null, 0, 0); return; }
            int h = 84; android.graphics.Paint p = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG); p.setColor(0xFFFFFFFF);
            p.setTypeface(android.graphics.Typeface.create(android.graphics.Typeface.MONOSPACE, android.graphics.Typeface.BOLD)); p.setTextSize(54);
            int w = Math.round(p.measureText(last)) + 68; Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888); android.graphics.Canvas c = new android.graphics.Canvas(b);
            c.drawColor(lastColor); android.graphics.Rect r = new android.graphics.Rect(); p.getTextBounds("BUG", 0, 3, r); c.drawText(last, 34, h / 2f - r.exactCenterY(), p);
            byte[] px = new byte[b.getByteCount()]; b.copyPixelsToBuffer(java.nio.ByteBuffer.wrap(px)); nativeBugButton(px, w, h); b.recycle();
        } catch (UnsatisfiedLinkError | RuntimeException e) { }
    }
    private static PopupWindow line(Activity a, String s) {
        TextView t = new TextView(a); t.setText(s); t.setTextColor(0xFFFFFFFF); t.setTextSize(13);
        android.graphics.drawable.GradientDrawable g = new android.graphics.drawable.GradientDrawable(); g.setColor(0xCC121419); g.setCornerRadius(40); t.setBackground(g);
        int p = Math.round(12 * a.getResources().getDisplayMetrics().density); t.setPadding(p * 2, p, p * 2, p);
        PopupWindow w = new PopupWindow(t, -2, -2, false); w.setTouchable(false);
        try { w.showAtLocation(a.getWindow().getDecorView(), Gravity.TOP | Gravity.CENTER_HORIZONTAL, 0, p * 2); return w; } catch (RuntimeException e) { return null; }
    }
    private static long frames() { try { return GameActivity.nativeFrames(); } catch (UnsatisfiedLinkError e) { return -1; } }

    private static void record(GameActivity a) throws IOException {
        File game = GameSettings.dir(a), d = dir(a), log = new File(game, "log.txt"), graph = new File(game, "framegraph.txt"), graphReq = new File(game, "framegraph.req");
        File cap = new File(game, "frame-capture.zip"), capReq = new File(game, "capture.req");
        File[] old = d.listFiles(); if (old != null) for (File f : old) f.delete();
        if (!d.isDirectory() && !d.mkdirs()) throw new IOException("no folder " + d);
        long logFrom = log.length(), graphWas = graph.lastModified();
        Map<String, Long> cpu0 = threads();
        int prio = Process.getThreadPriority(Process.myTid());
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_DISPLAY); } catch (RuntimeException e) { }   // (or the game's own threads would delay the looks)
        List<double[]> fr = new ArrayList<>(); long heatMax = 0; double lastAt = 0;
        long t0 = System.nanoTime(), end = t0 + SECONDS * 1000000000L, next = t0, seen = frames(), first = seen, last = seen; int sec = 0;
        try (FileWriter ft = new FileWriter(new File(d, "frames.txt")); FileWriter st = new FileWriter(new File(d, "samples.tsv"))) {
            ft.write("# ms since the start, ms since the frame before\n"); double before = -1;
            st.write("second\tframes\tapp MB\tapp swapped MB\tphone free MB\theat status\theadroom\tbattery C\tbattery %\tbattery mA\tCPU MHz\n");
            for (;;) {
                long now = System.nanoTime(), n = frames();
                for (; seen < n; seen++) { double ms = (now - t0) / 1e6;
                    ft.write(before < 0 ? String.format(Locale.ROOT, "%.1f\n", ms) : String.format(Locale.ROOT, "%.1f %.1f\n", ms, ms - before)); if (before >= 0) fr.add(new double[] { ms, ms - before }); before = lastAt = ms; }
                if (now >= next) {
                    st.write(sec + "\t" + (n - last) + "\t" + sample(a) + "\n"); last = n; st.flush(); ft.flush(); heatMax = Math.max(heatMax, heat(a));
                    if (sec == 1 || sec == 5 || sec == 9) shot(a, new File(d, "shot-" + sec + "s.jpg"));
                    if (sec == 2) write(graphReq, "2 1");
                    sec++; next += 1000000000L; final int left = SECONDS - sec + 1; if (left > 0 && left < SECONDS) H.post(() -> label("REC " + left + "S", REC));
                }
                if (now >= end) break;
                LockSupport.parkNanos(1000000);
            }
        } finally { try { Process.setThreadPriority(prio); } catch (RuntimeException e) { } }
        long took = System.nanoTime() - t0, shown = seen - first; H.post(() -> label("ZIP...", ZIP));
        slice(log, logFrom, new File(d, "log.txt"));
        writeThreads(cpu0, threads(), took, new File(d, "threads.txt"));
        String noGraph = "";
        if (graph.lastModified() != graphWas && graph.isFile()) copy(graph, new File(d, "framegraph.txt"));
        else { graphReq.delete(); noGraph = "No list of render passes: the engine in use did not write one.\n"; }   // (not left lying: it would be answered at some later start)
        String head = summary(fr, shown, took, heatMax, lastAt) + noGraph;
        write(new File(d, "summary.txt"), head);

        // one frame, step by step. Only while the game draws, and with memory to spare
        String c; long free = kb("/proc/meminfo", "MemAvailable:") / 1024;
        if (shown == 0 || took / 1e6 - lastAt > 2000) c = "No frame capture: the game showed no new frame at the end.\n";
        else if (free < CAPTURE_MB) c = "No frame capture: only " + free + " MB of memory free.\n";
        else {
            long was = cap.lastModified(); write(capReq, "1");
            for (int i = 0; i < 100 && cap.lastModified() == was; i++) SystemClock.sleep(250);   // (written under another name or in one go at the end: DebugBundle checks what it takes)
            boolean ok = cap.lastModified() != was;
            for (long z = -1; ok && z != cap.length(); ) { z = cap.length(); SystemClock.sleep(500); }
            if (!ok) capReq.delete();
            c = ok ? "The frame capture (frame-capture.zip) was made right after the ten seconds.\n" : "No frame capture: the engine did not write one within 25 s.\n";
        }
        write(new File(d, "summary.txt"), head + c);
    }

    // ---------- what is written down ----------
    static String summary(List<double[]> fr, long shown, long tookNs, long heat, double lastMs) {
        StringBuilder s = new StringBuilder("Bug recording, ").append(new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z", Locale.ROOT).format(new java.util.Date())).append('\n');
        double sec = tookNs / 1e9; s.append(String.format(Locale.ROOT, "%d frames in %.1f s: %.1f a second\n", shown, sec, shown / Math.max(sec, 0.001)));
        if (shown == 0) s.append("THE PICTURE STOOD STILL: no new frame in the whole recording.\n");
        else { double tail = tookNs / 1e6 - lastMs; if (tail > 500) s.append(String.format(Locale.ROOT, "THE PICTURE STOPPED at second %.2f and did not move again in the last %.1f s.\n", lastMs / 1000, tail / 1000)); }
        if (!fr.isEmpty()) {
            double[] t = new double[fr.size()]; for (int i = 0; i < t.length; i++) t[i] = fr.get(i)[1]; Arrays.sort(t);
            s.append(String.format(Locale.ROOT, "Time between frames: median %.1f ms, 95 of 100 under %.1f ms, 99 of 100 under %.1f ms, longest %.1f ms\n", at(t, 0.5), at(t, 0.95), at(t, 0.99), t[t.length - 1]));
            List<double[]> l = new ArrayList<>(fr); l.sort((x, y) -> Double.compare(y[1], x[1]));
            s.append("The longest waits (at second: ms):"); for (int i = 0; i < l.size() && i < 10; i++) s.append(String.format(Locale.ROOT, " %.2f: %.0f;", l.get(i)[0] / 1000, l.get(i)[1])); s.append('\n');
        }
        return s.append("Highest heat status (0 none .. 6 shutdown): ").append(heat).append('\n').toString();
    }
    static double at(double[] sorted, double q) { return sorted[Math.min(sorted.length - 1, (int) (q * sorted.length))]; }
    private static int heat(Context c) { PowerManager p = c.getSystemService(PowerManager.class); return p == null ? 0 : p.getCurrentThermalStatus(); }
    private static String sample(Context c) {
        PowerManager p = c.getSystemService(PowerManager.class); BatteryManager b = c.getSystemService(BatteryManager.class);
        Intent i = null; try { i = c.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED)); } catch (RuntimeException e) { }
        StringBuilder s = new StringBuilder();
        s.append(kb("/proc/self/status", "VmRSS:") / 1024).append('\t').append(kb("/proc/self/status", "VmSwap:") / 1024).append('\t').append(kb("/proc/meminfo", "MemAvailable:") / 1024).append('\t');
        s.append(heat(c)).append('\t').append(p == null ? "-" : String.format(Locale.ROOT, "%.2f", p.getThermalHeadroom(0))).append('\t');
        s.append(i == null ? "-" : String.format(Locale.ROOT, "%.1f", i.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) / 10f)).append('\t');
        s.append(b == null ? -1 : b.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)).append('\t').append(b == null ? 0 : b.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW) / 1000).append('\t');
        for (int n = 0; n < 16; n++) { String f = first(new File("/sys/devices/system/cpu/cpu" + n + "/cpufreq/scaling_cur_freq")); if (f.isEmpty()) break;
            try { s.append(n > 0 ? " " : "").append(Long.parseLong(f) / 1000); } catch (NumberFormatException e) { break; } }
        return s.toString();
    }
    // "<tid> <name>" -> the CPU time it has used, in clock ticks (user and system: fields 14 and 15 of stat; the name may hold spaces and brackets)
    private static Map<String, Long> threads() {
        Map<String, Long> m = new HashMap<>(); String[] ids = new File("/proc/self/task").list(); if (ids == null) return m;
        for (String id : ids) { String[] r = stat(first(new File("/proc/self/task/" + id + "/stat"))); if (r != null) m.put(id + " " + r[0], Long.parseLong(r[1])); }
        return m;
    }
    static String[] stat(String l) {
        int a = l.indexOf('('), b = l.lastIndexOf(')'); if (a < 0 || b < a || b + 2 > l.length()) return null;
        String[] f = l.substring(b + 2).split(" "); if (f.length < 13) return null;
        try { return new String[] { l.substring(a + 1, b), String.valueOf(Long.parseLong(f[11]) + Long.parseLong(f[12])) }; } catch (NumberFormatException e) { return null; }
    }
    private static void writeThreads(Map<String, Long> a, Map<String, Long> b, long ns, File to) throws IOException {
        long tick = Math.max(1, android.system.Os.sysconf(android.system.OsConstants._SC_CLK_TCK)); List<Map.Entry<String, Long>> l = new ArrayList<>(); long all = 0;
        for (Map.Entry<String, Long> e : b.entrySet()) { Long o = a.get(e.getKey()); long d = e.getValue() - (o == null ? 0 : o); if (d <= 0) continue; all += d; l.add(new java.util.AbstractMap.SimpleEntry<>(e.getKey(), d)); }
        l.sort((x, y) -> Long.compare(y.getValue(), x.getValue()));
        double per = 100.0 / tick / (ns / 1e9); StringBuilder s = new StringBuilder(String.format(Locale.ROOT, "CPU time of each thread (100 %% = one core all the time). Together: %.0f %%\n", all * per));
        for (Map.Entry<String, Long> e : l) s.append(String.format(Locale.ROOT, "%6.1f %%  %s\n", e.getValue() * per, e.getKey()));
        write(to, s.toString());
    }
    private static void shot(GameActivity a, File to) {
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            View v = a.getWindow().getDecorView(); int w = v.getWidth() / 2, h = v.getHeight() / 2; if (w <= 0 || h <= 0) return;
            Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            try { PixelCopy.request(a.getWindow(), b, r -> new Thread(() -> {
                if (r == PixelCopy.SUCCESS) try (OutputStream o = new FileOutputStream(to)) { b.compress(Bitmap.CompressFormat.JPEG, 82, o); } catch (IOException e) { }
                b.recycle(); }, "bug recorder picture").start(), new Handler(Looper.getMainLooper())); }
            catch (IllegalArgumentException e) { b.recycle(); }   // (no window to copy from: the game is in the background)
        });
    }

    // ---------- files ----------
    private static void write(File f, String s) throws IOException { try (FileWriter w = new FileWriter(f)) { w.write(s); } }
    private static void copy(File from, File to) throws IOException { try (InputStream i = new FileInputStream(from); OutputStream o = new FileOutputStream(to)) { byte[] b = new byte[1 << 16]; int k; while ((k = i.read(b)) > 0) o.write(b, 0, k); } }
    // what was added to the log since `from`, at most its last 4 MB
    static void slice(File log, long from, File to) throws IOException {
        long n = log.length(); if (from > n) from = 0; from = Math.max(from, n - (4L << 20));
        try (java.io.RandomAccessFile r = new java.io.RandomAccessFile(log, "r"); OutputStream o = new FileOutputStream(to)) {
            r.seek(from); byte[] b = new byte[1 << 16]; int k; long left = n - from; while (left > 0 && (k = r.read(b, 0, (int) Math.min(b.length, left))) > 0) { o.write(b, 0, k); left -= k; } }
        catch (java.io.FileNotFoundException e) { }
    }
    private static String first(File f) { try (BufferedReader r = new BufferedReader(new FileReader(f))) { String l = r.readLine(); return l == null ? "" : l.trim(); } catch (IOException e) { return ""; } }
    private static long kb(String f, String key) {
        try (BufferedReader r = new BufferedReader(new FileReader(f))) { String l; while ((l = r.readLine()) != null) if (l.startsWith(key)) return Long.parseLong(l.replaceAll("\\D+", "")); }
        catch (IOException | NumberFormatException e) { }
        return 0;
    }
}
