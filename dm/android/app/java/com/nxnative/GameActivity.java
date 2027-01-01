// The game's activity: Android's NativeActivity (the engine, libnxnative.so) plus what only Java can see: which input devices are connected.
// A controller connected (Bluetooth / USB gamepad or joystick, e.g. a Joy-Con pair) hides the touch controls; disconnecting the last one shows them again.
// A touch on the screen still brings them back while a controller is connected (touch_ui.c).
package com.nxnative;

import android.app.NativeActivity;
import android.content.Intent;
import android.hardware.input.InputManager;
import android.os.Bundle;
import java.io.File;
import android.view.InputDevice;

public final class GameActivity extends NativeActivity implements InputManager.InputDeviceListener {
    static { System.loadLibrary("nxnative"); }   // loaded through this class's loader, so the native method below resolves (NativeActivity then opens the same library)
    private static native void nativePadConnected(boolean connected);
    private static native void nativeGyro(float yaw, float pitch);   // (android_main.c -> hle_hid.c dm_gyro_set: gyro aiming)
    private static native int nativeLoading();   // 1 while the game loads (android_main.c: a burst of its file reads)
    static native long nativeFrames();   // frames the engine has presented (android_main.c), -1 before it draws
    private static native void nativeTrimMemory(int level);
    private static native void nativeAudioGain(float g);   // (android_main.c -> aaudio_unit.c dm_audio_gain: the game's sound turned down while another app listens)
    private static native void nativeCallPause(boolean on);   // (android_main.c: the game paused, with its sound, while a call is on)   // (android_main.c -> nvn_vk.c nvn_vk_mem_pressure: the engine's caches given back)
    private InputManager im;
    static volatile boolean alive;   // the game runs in this process (SetupActivity: the app icon goes back to it rather than to the setup screen)
    static boolean viaSetup;   // this process started the game from the setup screen (SetupActivity.startGame)

    @Override protected void onCreate(Bundle b) {
        autoSettings();   // before super.onCreate: NativeActivity starts the engine there
        online();
        netWatch(true); callH.postDelayed(wifiPoll, 5000);
        // local play (hle_ldn.c) finds other phones by Wi-Fi broadcasts, which many phones drop without a multicast lock
        try { android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
              if (wm != null) { android.net.wifi.WifiManager.MulticastLock ml = wm.createMulticastLock("local play"); ml.setReferenceCounted(false); ml.acquire(); } } catch (Exception e) { }
        super.onCreate(b);
        callH.postDelayed(callPoll, 3000);
        callH.postDelayed(this::audioOthersOn, 3000);
        // Android brings the task back after the process ended (recents, the launcher icon) straight into this activity, past the setup screen that translates the
        // shaders the game captured last time: hand over to it before there is a window (the engine starts with the window, android_main.c)
        //   (alive only after this: set before it, the setup screen took this finishing activity for a running game and sent the player back to it, round and round;
        //   the game named, so the launcher of two games does not come in between)
        if (!viaSetup && (SetupActivity.pendingWork(this, GameSettings.dir(this)) || SetupActivity.shadersStale(this, GameSettings.dir(this)))) { startActivity(new Intent(this, SetupActivity.class).putExtra("game", GameSettings.game(this)[0])); finish(); return; }
        alive = true;
        im = getSystemService(InputManager.class);
        if (im != null) im.registerInputDeviceListener(this, null);
        check();
        liveShaders();
        handheld();
        if (GameSettings.get(this, "DM_PERF_OVERLAY").equals("on")) perfOverlay(true);
        BugRecorder.button(this);
        displayMode(); sustained(); loadH.postDelayed(loadPoll, 2000); loadH.postDelayed(pwPoll, 300); loadH.postDelayed(noticePoll, 1000);
    }
    // mods or cheats the engine switched off as this start began, the last run having crashed with them on (SetupActivity.startNotices): told now, for 15 s at most
    private int noticeTries;
    private final Runnable noticePoll = new Runnable() { @Override public void run() {
        if (!alive || SetupActivity.startNotices(GameActivity.this, GameSettings.dir(GameActivity.this)) || ++noticeTries >= 15) return;
        loadH.postDelayed(this, 1000);
    } };
    // ---------- the display matched to the game, always (no setting; DM_DISPLAY_RATE=phone in env.txt leaves the phone's own rate, for comparing) ----------
    // The lowest display mode of at least 60 Hz that the game's frames divide evenly: 60 Hz for a 30 fps game on a 120 Hz phone, which otherwise keeps its
    //   panel at 120 (more power, more heat, and a hot phone slows down) or drops it to 30 (a late frame then waits a whole 33 ms refresh). With frame
    //   generation on: 120 Hz, as android_main.c window_rate asks (each picture gets a timed slot). The engine reads the new rate within a second
    void displayMode() { displayMode(GameSettings.get(this, "DM_FPS_TARGET"), GameSettings.get(this, "DM_FRAMEGEN")); }
    void displayMode(String f, String fg) {   // (for these values: DeviceCheck tries each mode with its own)
        if (android.os.Build.VERSION.SDK_INT < 30) return;
        try {
            android.view.Display d = getDisplay(); if (d == null) return;
            int want = 0;
            if (!GameSettings.get(this, "DM_DISPLAY_RATE").equals("phone")) {
                boolean gen = GameSettings.frameGenDev(this) && !fg.isEmpty() && !fg.equals("off");   // (locked off for now)
                int fps = f.equals("60") && GameSettings.has60(this) ? 60 : 30;
                if (GameSettings.galar(this) && !f.equals("30") && GameSettings.maxRefresh(this) >= 119) fps = 120;   // (Sword / Shield: 40 / 60 in 120 Hz slots, android_main.c)
                android.view.Display.Mode cur = d.getMode(), best = null;
                for (android.view.Display.Mode m : d.getSupportedModes()) {
                    if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight()) continue;
                    int r = Math.round(m.getRefreshRate());
                    if (gen ? (r < 120 || r % 60 != 0) : (r < 60 || r % fps != 0)) continue;
                    if (best == null || m.getRefreshRate() < best.getRefreshRate()) best = m;
                }
                if (best != null) want = best.getModeId();
            }
            android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
            if (lp.preferredDisplayModeId != want) { lp.preferredDisplayModeId = want; getWindow().setAttributes(lp); }
        } catch (RuntimeException e) { }
    }
    // ---------- sustained performance (DM_SUSTAINED=on, on phones that offer it): clocks the phone can hold for hours instead of its peak, which it cannot hold
    //   once hot (a Galaxy S25+ fell from 4.47 to 1.4 GHz in a long session); steadier, a little slower at first ----------
    static boolean sustainedSupported(android.content.Context c) {
        android.os.PowerManager pm = c.getSystemService(android.os.PowerManager.class); return pm != null && pm.isSustainedPerformanceModeSupported();
    }
    void sustained() {
        try { getWindow().setSustainedPerformanceMode(GameSettings.get(this, "DM_SUSTAINED").equals("on") && sustainedSupported(this)); } catch (RuntimeException e) { }
    }
    // ---------- loading (android_main.c nativeLoading): told to Android 13+ (GameManager.setGameState), which can raise the clocks and storage speed for it ----------
    private final android.os.Handler loadH = new android.os.Handler(android.os.Looper.getMainLooper()); private int loadWas = -1;
    private final Runnable loadPoll = new Runnable() { @Override public void run() {
        int l; try { l = nativeLoading(); } catch (UnsatisfiedLinkError e) { return; }
        if (l != loadWas && android.os.Build.VERSION.SDK_INT >= 33) { loadWas = l;
            try { Api33.loading(GameActivity.this, l == 1); } catch (RuntimeException | LinkageError e) { } }
        if (alive) loadH.postDelayed(this, 500);
    } };
    // ---------- shaders built before the game starts (android_main.c nativePrewarm, nvn_vk.c DM_VK_PREWARM): a card with the count while the game waits ----------
    private static native long nativePrewarm();
    private android.app.Dialog pwDlg; private android.widget.TextView pwText; private android.widget.ProgressBar pwBar; private int pwIdle; private boolean pwSeen;
    private final Runnable pwPoll = new Runnable() { @Override public void run() {
        long v; try { v = nativePrewarm(); } catch (UnsatisfiedLinkError e) { return; }
        if (v >= 0) { pwSeen = true; prewarmShow((int) (v >>> 32), (int) v); if (alive) loadH.postDelayed(this, 250); return; }
        if (pwDlg != null) { try { pwDlg.dismiss(); } catch (RuntimeException e) { } pwDlg = null; }
        if (alive && !pwSeen && ++pwIdle < 240) loadH.postDelayed(this, 250);   // (until the engine's Vulkan start, at most a minute)
    } };
    private void prewarmShow(int done, int total) {
        if (pwDlg == null) {
            try {
                android.widget.LinearLayout c = new android.widget.LinearLayout(this); c.setOrientation(android.widget.LinearLayout.VERTICAL);
                float dp = getResources().getDisplayMetrics().density; int p = Math.round(16 * dp);
                android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable(); bg.setColor(0xE6202833); bg.setCornerRadius(16 * dp); c.setBackground(bg);
                c.setPadding(p, Math.round(12 * dp), p, Math.round(12 * dp));
                pwText = new android.widget.TextView(this); pwText.setTextColor(0xFFFFFFFF); pwText.setTextSize(15); c.addView(pwText);
                pwBar = new android.widget.ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal); pwBar.setMax(1000);
                android.widget.LinearLayout.LayoutParams lp = new android.widget.LinearLayout.LayoutParams(Math.round(280 * dp), -2); lp.topMargin = Math.round(8 * dp); c.addView(pwBar, lp);
                pwDlg = new android.app.Dialog(this); pwDlg.requestWindowFeature(android.view.Window.FEATURE_NO_TITLE); pwDlg.setContentView(c); pwDlg.setCancelable(false);
                android.view.Window w = pwDlg.getWindow();
                if (w != null) { w.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0)); w.clearFlags(android.view.WindowManager.LayoutParams.FLAG_DIM_BEHIND);
                    w.addFlags(android.view.WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | android.view.WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE); }
                pwDlg.show();
            } catch (RuntimeException e) { pwDlg = null; return; }
        }
        pwText.setText(T.t(this, "Building the shaders before the game starts: %d / %d", done, total));
        pwBar.setProgress(total > 0 ? (int) (1000L * done / total) : 0);
    }
    // Android 13's GameState in a class of its own, loaded only on 13+: inside the poller above, Android 12's verifier rejected the whole class over it and the app closed at
    //   the Game Freak logo (Arceus-Native-Android #19, a Snapdragon 865 on Android 12)
    private static final class Api33 { static void loading(android.content.Context c, boolean on) {
        android.app.GameManager gm = c.getSystemService(android.app.GameManager.class);
        if (gm != null) gm.setGameState(new android.app.GameState(on, android.app.GameState.MODE_GAMEPLAY_INTERRUPTIBLE)); } }
    // ---------- rumble (hle_hid.c → touch_ui.c dm_rumble): the game's motor strength 0..1, about every 100 ms while it lasts, on the engine's haptic thread ----------
    // the controller's own motor when the one in use has one, else the phone's (DM_RUMBLE: "" both, "pad" controllers only, "off" none); each call is a 150 ms pulse
    private volatile android.os.Vibrator padVib; private android.os.Vibrator phoneVib; private String rumbleMode; private long rumbleRead;
    private float rumbleK = 1;
    public void rumble(float amp) {
        long now = android.os.SystemClock.uptimeMillis();
        if (rumbleMode == null || now - rumbleRead > 3000) { rumbleMode = GameSettings.get(this, "DM_RUMBLE"); rumbleRead = now;
            float k = 1; try { String l = GameSettings.get(this, "DM_RUMBLE_LEVEL"); if (!l.isEmpty()) k = Math.max(0.1f, Math.min(1, Integer.parseInt(l) / 100f)); } catch (NumberFormatException e) { } rumbleK = k; }
        if (rumbleMode.equals("off")) return;
        android.os.Vibrator v = padVib;
        if (v == null && !rumbleMode.equals("pad")) { if (phoneVib == null) phoneVib = getSystemService(android.os.Vibrator.class); v = phoneVib; }
        if (v == null || !v.hasVibrator()) return;
        if (amp < 0.03f) { v.cancel(); return; }
        if (!v.hasAmplitudeControl() && amp < 0.3f) return;   // (an on / off motor: only the stronger rumbles, or it buzzes all the time)
        int a = v.hasAmplitudeControl() ? Math.max(1, Math.min(255, Math.round(amp * rumbleK * 255))) : android.os.VibrationEffect.DEFAULT_AMPLITUDE;
        try { v.vibrate(android.os.VibrationEffect.createOneShot(150, a)); } catch (RuntimeException e) { }
    }
    @SuppressWarnings("deprecation")
    private static android.os.Vibrator vibratorOf(InputDevice d) {
        android.os.Vibrator v = android.os.Build.VERSION.SDK_INT >= 31 ? d.getVibratorManager().getDefaultVibrator() : d.getVibrator();
        return v != null && v.hasVibrator() ? v : null;
    }
    // ---------- handhelds with built-in controls (GameSettings.handheld): the controls are a connected controller from the start, so the touch controls stay hidden;
    // told once how to reach the menu without them ----------
    private void handheld() {
        String h = GameSettings.handheld(); if (h == null || !GameSettings.get(this, "DM_HANDHELD_TOLD").isEmpty()) return;
        GameSettings.set(this, "DM_HANDHELD_TOLD", "1");
        hint(T.t(this, "%s: its built-in controls are used. Hold − and + together for 1 s for the menu.", h));
    }
    // a one-line hint at the top of the screen for a few seconds: not a pop-up (it takes no touch and no focus), the game keeps running and keeps its input
    private void hint(String s) {
        android.view.View root = getWindow().getDecorView();
        root.postDelayed(() -> {
            android.widget.TextView t = new android.widget.TextView(this); t.setText(s); t.setTextColor(0xFFFFFFFF); t.setTextSize(13);
            android.graphics.drawable.GradientDrawable g = new android.graphics.drawable.GradientDrawable(); g.setColor(0xCC121419); g.setCornerRadius(40); t.setBackground(g);
            int p = Math.round(12 * getResources().getDisplayMetrics().density); t.setPadding(p * 2, p, p * 2, p);
            android.widget.PopupWindow w = new android.widget.PopupWindow(t, -2, -2, false); w.setTouchable(false);
            try { w.showAtLocation(root, android.view.Gravity.TOP | android.view.Gravity.CENTER_HORIZONTAL, 0, p * 2); } catch (RuntimeException e) { return; }
            root.postDelayed(() -> { try { w.dismiss(); } catch (RuntimeException e) { } }, 5000);
        }, 3000);
    }
    // ---------- the performance overlay (☰ → Performance overlay): fps, temperature, GPU, free memory, battery, once a second at the top left ----------
    // The native renderer draws the line into the game's own frame (android_main.c nativePerfText, nr_ovl.c): a popup window is a second layer that the compositor drew
    //   with the GPU every refresh, and under the game renderer half the frames then reached the screen a refresh late (S25+, 12-05). The popup is kept for the
    //   other renderers: shown only when the engine draws and the native renderer has not taken the line for 2 s
    private android.widget.PopupWindow perf; private android.os.Handler perfH; private long perfFrames = -1, perfT; private boolean perfOn; private int perfMiss;
    private static native int nativePerfText(byte[] rgba, int w, int h, int x, int y);   // 1: the native renderer draws the line (android_main.c)
    void perfOverlay(boolean on) {
        runOnUiThread(() -> {
            if (!on) { perfOn = false; if (perf != null) perf.dismiss(); perf = null; try { nativePerfText(null, 0, 0, 0, 0); } catch (UnsatisfiedLinkError e) { } return; }
            if (perfOn) return;
            perfOn = true; perfMiss = 0;
            android.widget.TextView t = new android.widget.TextView(this); t.setTextColor(0xFFFFFFFF); t.setTextSize(11); t.setShadowLayer(3, 0, 0, 0xFF000000);
            t.setBackgroundColor(0x66000000); t.setPadding(12, 4, 12, 4);
            if (perfH == null) perfH = new android.os.Handler(android.os.Looper.getMainLooper());
            perfH.post(new Runnable() { public void run() {
                if (!perfOn) return;
                if (shooting) { perfH.postDelayed(this, 300); return; }   // (a clean screenshot is being taken: shot)
                String line = perfLine(); t.setText(line);
                int drawn = 0;
                try { android.graphics.Bitmap b = perfBitmap(line); byte[] px = new byte[b.getByteCount()]; b.copyPixelsToBuffer(java.nio.ByteBuffer.wrap(px));
                      drawn = nativePerfText(px, b.getWidth(), b.getHeight(), perfLeft(b.getHeight()), PERF_Y); b.recycle(); } catch (UnsatisfiedLinkError | RuntimeException e) { }
                if (drawn == 1) { perfMiss = 0; if (perf != null) { perf.dismiss(); perf = null; } }
                else if (perfFrames >= 0 && ++perfMiss >= 2 && perf == null) {   // (the engine draws, and not the line: an older renderer)
                    perf = new android.widget.PopupWindow(t, android.view.ViewGroup.LayoutParams.WRAP_CONTENT, android.view.ViewGroup.LayoutParams.WRAP_CONTENT, false);
                    perf.setTouchable(false);
                    android.view.View root = getWindow().getDecorView();
                    try { perf.showAtLocation(root, android.view.Gravity.TOP | android.view.Gravity.START, perfLeft(t.getLineHeight() + 8), PERF_Y); } catch (RuntimeException e) { perf = null; } }
                perfH.postDelayed(this, 1000); } });
        });
    }
    // A clean screenshot (the menu's Game page): the touch controls and the performance line left out for a moment, then the window's picture as the game drew it,
    //   saved to Pictures/<the app's name> (MediaStore: no permission). Only the game's own picture: what Android draws over it (the status bar) is not in the window
    private static native void nativeShotPrep();   // android_main.c → touch_ui_hide
    private volatile boolean shooting;
    static volatile android.net.Uri lastShot;   // the last screenshot saved (the menu's Game page: share it)
    void shot() {
        runOnUiThread(() -> {
            shooting = true; BugRecorder.hide(true); try { nativeShotPrep(); if (perfOn) nativePerfText(null, 0, 0, 0, 0); } catch (UnsatisfiedLinkError e) { }
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> {
                android.view.View v = getWindow().getDecorView(); int w = v.getWidth(), h = v.getHeight();
                if (w <= 0 || h <= 0) { shooting = false; BugRecorder.hide(false); return; }
                android.graphics.Bitmap b = android.graphics.Bitmap.createBitmap(w, h, android.graphics.Bitmap.Config.ARGB_8888);
                android.view.PixelCopy.request(getWindow(), b, r -> {
                    shooting = false; BugRecorder.hide(false);
                    if (r != android.view.PixelCopy.SUCCESS) { android.widget.Toast.makeText(this, T.t(this, "Screenshot failed (%d)", r), android.widget.Toast.LENGTH_SHORT).show(); b.recycle(); return; }
                    new Thread(() -> {
                        String name = "Screenshot_" + new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.ROOT).format(new java.util.Date()) + ".png"; boolean ok = false;
                        try { android.content.ContentValues cv = new android.content.ContentValues();
                              cv.put(android.provider.MediaStore.Images.Media.DISPLAY_NAME, name); cv.put(android.provider.MediaStore.Images.Media.MIME_TYPE, "image/png");
                              cv.put(android.provider.MediaStore.Images.Media.RELATIVE_PATH, android.os.Environment.DIRECTORY_PICTURES + "/" + getApplicationInfo().loadLabel(getPackageManager()));
                              android.net.Uri u = getContentResolver().insert(android.provider.MediaStore.Images.Media.EXTERNAL_CONTENT_URI, cv);
                              if (u != null) try (java.io.OutputStream o = getContentResolver().openOutputStream(u)) { ok = o != null && b.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, o); }
                              if (ok) lastShot = u; }
                        catch (Exception e) { ok = false; }
                        b.recycle(); final boolean done = ok;
                        runOnUiThread(() -> android.widget.Toast.makeText(this, done ? T.t(this, "Screenshot saved to Pictures. To share it: ☰ → Quick.") : T.t(this, "Screenshot could not be saved"), android.widget.Toast.LENGTH_SHORT).show());
                    }).start();
                }, new android.os.Handler(android.os.Looper.getMainLooper()));
            }, 400);   // (the menu gone and a few frames drawn without the controls)
        });
    }
    // the line as the popup shows it (11 sp white with a shadow, on 40 % black, 12 x 4 px padding), premultiplied RGBA (ARGB_8888's bytes in memory)
    // Where the line starts: past the screen's rounded corner, which hid the fps on a Poco X8 Pro Max (#221: the line always started 16 px from the edge), and past
    //   a camera hole in that corner. Asked every second, so it follows a turned phone
    private static final int PERF_X = 16, PERF_Y = 16, PERF_PAD_X = 12, PERF_PAD_Y = 4;   // (the padding is perfBitmap's)
    private int perfLeft(int h) {
        android.view.View v = getWindow().getDecorView(); android.view.WindowInsets in = v.getRootWindowInsets(); if (in == null || v.getWidth() <= 0) return PERF_X;
        android.view.RoundedCorner c = in.getRoundedCorner(android.view.RoundedCorner.POSITION_TOP_LEFT);
        int r = Math.min(v.getWidth(), v.getHeight()) / 12;   // (the phone names no corner: a usual one, as it may be round all the same)
        int x = c != null ? cornerLeft(c.getCenter().x, c.getCenter().y, c.getRadius()) : cornerLeft(r, r, r);
        android.view.DisplayCutout dc = in.getDisplayCutout();
        if (dc != null) for (android.graphics.Rect q : dc.getBoundingRects())
            if (q.top < PERF_Y + h && q.bottom > PERF_Y && q.right > x && q.right < v.getWidth() / 4) x = q.right + 8;
        return x;
    }
    // the first x at which the text's top left is inside a corner of radius r around cx, cy (window pixels), with an eighth of r to spare: phones' corners are a little
    //   fuller than a circle
    static int cornerLeft(int cx, int cy, int r) {
        int dy = cy - (PERF_Y + PERF_PAD_Y); if (r <= 0 || dy <= 0) return PERF_X;
        double in = dy < r ? Math.sqrt((double) r * r - (double) dy * dy) : 0;
        return Math.max(PERF_X, (int) Math.ceil(cx - in + r / 8.0) - PERF_PAD_X);
    }
    private android.graphics.Bitmap perfBitmap(String line) {
        android.text.TextPaint p = new android.text.TextPaint(android.graphics.Paint.ANTI_ALIAS_FLAG); p.setColor(0xFFFFFFFF);
        p.setTextSize(android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP, 11, getResources().getDisplayMetrics())); p.setShadowLayer(3, 0, 0, 0xFF000000);
        android.graphics.Paint.FontMetricsInt fm = p.getFontMetricsInt();
        int w = (int) Math.ceil(p.measureText(line)) + 24, h = fm.descent - fm.ascent + 8;
        android.graphics.Bitmap b = android.graphics.Bitmap.createBitmap(Math.min(w, 2048), Math.min(h, 158), android.graphics.Bitmap.Config.ARGB_8888);
        android.graphics.Canvas c = new android.graphics.Canvas(b); c.drawColor(0x66000000); c.drawText(line, 12, 4 - fm.ascent, p);
        return b;
    }
    private String gpuName;
    // the menu's own short line (GameMenu's header, once a second while it is open), counted apart from the overlay's
    private long menuFrames = -1, menuT;
    String menuLine() {
        long f = -1, now = android.os.SystemClock.uptimeMillis(); try { f = nativeFrames(); } catch (UnsatisfiedLinkError e) { }
        String fps = f >= 0 && menuFrames >= 0 && now > menuT && now - menuT < 3000 ? Math.round((f - menuFrames) * 1000.0 / (now - menuT)) + " fps · " : ""; menuFrames = f; menuT = now;
        Intent bat = registerReceiver(null, new android.content.IntentFilter(Intent.ACTION_BATTERY_CHANGED)); if (bat == null) return fps;
        return fps + String.format(java.util.Locale.ROOT, "%.0f °C · %d%%", bat.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, 0) / 10f,
            bat.getIntExtra(android.os.BatteryManager.EXTRA_LEVEL, -1) * 100 / Math.max(1, bat.getIntExtra(android.os.BatteryManager.EXTRA_SCALE, 100))) + power().line();
    }
    private String perfLine() {
        long f = -1, now = android.os.SystemClock.uptimeMillis(); try { f = nativeFrames(); } catch (UnsatisfiedLinkError e) { }
        String fps = "–"; if (f >= 0 && perfFrames >= 0 && now > perfT) fps = String.valueOf(Math.round((f - perfFrames) * 1000.0 / (now - perfT))); perfFrames = f; perfT = now;
        Intent bat = registerReceiver(null, new android.content.IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        float temp = bat != null ? bat.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, 0) / 10f : 0;
        int level = bat != null ? bat.getIntExtra(android.os.BatteryManager.EXTRA_LEVEL, -1) * 100 / Math.max(1, bat.getIntExtra(android.os.BatteryManager.EXTRA_SCALE, 100)) : -1;
        android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo(); getSystemService(android.app.ActivityManager.class).getMemoryInfo(mi);
        // (gpu.txt as this run's engine wrote it: the last run's may name another driver, and the line then said "Turnip" over the phone's own, Paldea #48)
        if (gpuName == null || gpuName.isEmpty()) { gpuName = ""; File gf = new File(GameSettings.dir(this), "gpu.txt");
            long began = System.currentTimeMillis() - (android.os.SystemClock.elapsedRealtime() - android.os.Process.getStartElapsedRealtime());
            if (gf.lastModified() >= began - 2000) try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(gf))) { String l = r.readLine(); if (l != null) gpuName = l.trim(); } catch (java.io.IOException e) { } }
        android.os.PowerManager pm = getSystemService(android.os.PowerManager.class); String heat = "";
        if (pm != null) { int s = pm.getCurrentThermalStatus(); heat = s >= android.os.PowerManager.THERMAL_STATUS_SEVERE ? " " + T.t(this, "hot") : s >= android.os.PowerManager.THERMAL_STATUS_MODERATE ? " " + T.t(this, "warm") : ""; }
        return String.format(java.util.Locale.ROOT, "%s fps · %.0f °C%s · %s · %s %.1f GB · %d%%", fps, temp, heat, gpuName.isEmpty() ? "GPU" : gpuName, T.t(this, "free"), mi.availMem / 1e9, level) + power().line();
    }
    // Shaders the game saves while it runs (a mod's new effect, nvn_vk.c mtl_shader_seen): translated now in the background into the folder the engine watches
    // (setup_game.py --captures --live, nvn_vk.c live_check), so they draw a few seconds later instead of after a restart. Kept out of the game's way on every phone, nothing
    // to set: the small cores only, the lowest priority, killed before the game when memory runs short (setup_game.py live_yield); one worker under 8 GB, two above;
    // none while the phone is hot, low on battery off the charger, or short of free memory (then the shader waits for the next start, as before)
    private volatile boolean liveOn = true;
    // The performance calibration's result (android_main.c dm_calib_window writes calibrate.done: "<tier before> <tier> <fps> <cpu> <gpu> <frame> <gpu known> <cpu bound>",
    //   tiers 0 high, 1 medium, 2 low): said in a dialog, with a restart when the quality changes (it is set at start)
    private void calibrationDone(File dir) {
        File f = new File(dir, "calibrate.done"); if (!f.exists()) return;
        String l = null; try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(f))) { l = r.readLine(); } catch (java.io.IOException e) { }
        f.delete(); if (l == null) return;
        String[] v = l.trim().split("\\s+"); if (v.length < 8) return;
        int was, now, fps; double cpu, gpu; boolean gk, cb;
        try { was = Integer.parseInt(v[0]); now = Integer.parseInt(v[1]); fps = Integer.parseInt(v[2]); cpu = Double.parseDouble(v[3]); gpu = Double.parseDouble(v[4]); gk = v[6].equals("1"); cb = v[7].equals("1"); }
        catch (NumberFormatException e) { return; }
        String[] q = { T.t(this, "High"), T.t(this, "Medium"), T.t(this, "Low") }; if (was < 0 || was > 2 || now < 0 || now > 2) return;
        StringBuilder m = new StringBuilder();
        if (gk) m.append(T.t(this, "Each frame took %s ms of CPU and %s ms of GPU time (a frame has 33 ms at 30 fps).", String.format(java.util.Locale.ROOT, "%.0f", cpu), String.format(java.util.Locale.ROOT, "%.0f", gpu)));
        else m.append(T.t(this, "This phone's GPU doesn't report its own time, so only frames that ran late could be judged."));
        m.append("\n\n");
        if (now > was) m.append(T.t(this, "Quality goes from %s to %s at the next start, for a steadier 30 fps.", q[was], q[now]));
        else if (now < was) m.append(T.t(this, "This phone has room: quality goes from %s to %s at the next start.", q[was], q[now]));
        else m.append(T.t(this, "%s quality suits this phone: nothing changes.", q[now]));
        if (cb) m.append("\n\n").append(T.t(this, "The CPU is the limit on this phone, so lower graphics settings help it little."));
        else if (gk && fps > 30) m.append("\n\n").append(T.t(this, "It could also hold about %d fps (Frame rate in the menu).", fps));
        String g = GameSettings.get(this, "DM_GRAPHICS");
        if (now != was && g != null && !g.isEmpty() && !g.equals("auto")) m.append("\n\n").append(T.t(this, "Your Graphics setting is your own choice and stays: set Graphics to Auto to use this."));
        boolean restart = now != was;
        runOnUiThread(() -> { if (isFinishing()) return;
            android.app.AlertDialog.Builder b = new android.app.AlertDialog.Builder(this).setTitle(T.t(this, "Calibration done")).setMessage(m.toString());
            if (restart) b.setPositiveButton(T.t(this, "Restart now"), (d, w) -> GameMenu.restartNow(this)).setNegativeButton(T.t(this, "Later"), null);
            else b.setPositiveButton(T.t(this, "OK"), null);
            // it pops up mid-play: a touch on the controls outside it must not close it unread (S25+ 12-12: the stick swipes did)
            b.setCancelable(false); b.show(); });
    }
    private void liveShaders() {
        File dir = GameSettings.dir(this), live = new File(dir, "live"), cap = new File(dir, "nvn_capture"); java.util.Set<String> tried = new java.util.HashSet<>();
        Thread t = new Thread(() -> {
            while (liveOn) {
                try { Thread.sleep(10000); } catch (InterruptedException e) { return; }
                calibrationDone(dir);
                java.util.List<String> todo = SetupActivity.pendingCaptures(dir); todo.removeAll(tried); if (todo.isEmpty()) continue;
                if (!liveRoom()) continue;
                tried.addAll(todo);   // (once a run: a failure is left to the setup screen's next start)
                try {
                    Process p = SetupActivity.startTool(this, java.util.Arrays.asList("--captures", cap.getPath(), "--live", live.getPath()), GameSettings.memoryGb(this) < 7.5 ? 1 : 2); if (p == null) return;
                    try (java.io.InputStream in = p.getInputStream()) { byte[] b = new byte[4096]; while (in.read(b) >= 0) { } }
                    if (p.waitFor() == 0) try (java.io.FileWriter w = new java.io.FileWriter(new File(dir, "captures_done"), true)) { for (String n : todo) w.write(n + "\n"); }
                    // (the native renderer loads shaders only at start, nr_shader.c nr_shader_seen: it says so in .native, and the player hears a restart brings them in)
                    if (p.exitValue() == 0 && new File(cap, ".native").delete()) { int n = todo.size(); runOnUiThread(() -> android.widget.Toast.makeText(this, T.t(this, "Added %d shader(s) the game makes itself: restart the game to see everything", n), android.widget.Toast.LENGTH_LONG).show()); }
                } catch (Exception e) { }
            }
        }, "live shaders");
        t.setPriority(Thread.MIN_PRIORITY); t.setDaemon(true); t.start();
    }
    @Override protected void onResume() { super.onResume(); check(); displayMode(); gyro(); batteryOn(); osSaver(); calibTipArm(); power().start(); }
    // the battery's power and the menu's Play for goal (Power.java)
    private Power power; Power power() { if (power == null) power = new Power(this); return power; }
    // the last screenshot to another app (Android's share sheet); the picture is the app's own MediaStore entry, read permission handed over with it
    void shareShot() {
        android.net.Uri u = lastShot; if (u == null) return;
        android.content.Intent i = new android.content.Intent(android.content.Intent.ACTION_SEND).setType("image/png").putExtra(android.content.Intent.EXTRA_STREAM, u)
            .addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivity(android.content.Intent.createChooser(i, T.t(this, "Share the screenshot"))); }
        catch (Exception e) { android.widget.Toast.makeText(this, T.t(this, "No app here can take the picture"), android.widget.Toast.LENGTH_SHORT).show(); }
    }
    // A controller hotkey (android_main.c pad_combo: − and Y, − and X), on the UI thread: a clean screenshot, the performance overlay on / off (kept, as the menu's)
    static void hotkey(android.app.Activity a, String key) {
        if (!(a instanceof GameActivity)) return; GameActivity g = (GameActivity) a;
        g.runOnUiThread(() -> {
            if ("shot".equals(key)) g.shot();
            else if ("overlay".equals(key)) { boolean on = !"on".equals(GameSettings.get(g, "DM_PERF_OVERLAY")); GameSettings.set(g, "DM_PERF_OVERLAY", on ? "on" : ""); g.perfOverlay(on); }
        });
    }
    // Calibrate, offered once (players asked for presets and said settings did nothing, Galar #315 #412 #459, when Calibrate was in the menu all along): after 10
    //   minutes of play on Graphics Auto with no calibration made, a note says where it is. Once per game folder (calib_tip), and only while the game is in front
    private final android.os.Handler tipH = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable tipR = () -> {
        File d = GameSettings.dir(this), mark = new File(d, "calib_tip");
        if (mark.exists() || new File(d, "calibration.txt").exists() || !GameSettings.get(this, "DM_GRAPHICS").isEmpty()) return;
        try { mark.createNewFile(); } catch (java.io.IOException e) { }
        android.widget.Toast.makeText(this, T.t(this, "Game slow or the phone hot? ☰ → Performance → Calibrate performance picks the quality this phone holds."), android.widget.Toast.LENGTH_LONG).show();
    };
    private void calibTipArm() { tipH.removeCallbacks(tipR); if (!new File(GameSettings.dir(this), "calib_tip").exists()) tipH.postDelayed(tipR, 10 * 60 * 1000L); }
    // The phone's own battery saver (Android's, not the menu's Power setting): makers cap the CPU and GPU clocks under it, and nothing told the player (Galar #458:
    //   a Dimensity 8300's three Cortex-A715s held under the little cores' clock, 15 fps). Said once a session, when the game comes to the front with it on
    private boolean osSaverSaid;
    private void osSaver() {
        if (osSaverSaid) return; android.os.PowerManager pm = getSystemService(android.os.PowerManager.class);
        if (pm == null || !pm.isPowerSaveMode()) return; osSaverSaid = true;
        android.widget.Toast.makeText(this, T.t(this, "The phone's battery saver is on: it slows the CPU and GPU, so the game runs slower. Turn it off for full speed"), android.widget.Toast.LENGTH_LONG).show();
    }
    // Calls (Keep playing in the background is the default, so a call did not pause the game): the audio mode, read every second without any permission; ringing,
    //   in a call or a voice / video call in another app pause the game and its sound until it ends
    private boolean callWas; private final android.os.Handler callH = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable callPoll = new Runnable() { @Override public void run() {
        android.media.AudioManager am = getSystemService(android.media.AudioManager.class); int m = am != null ? am.getMode() : 0;
        boolean call = m == android.media.AudioManager.MODE_RINGTONE || m == android.media.AudioManager.MODE_IN_CALL || m == android.media.AudioManager.MODE_IN_COMMUNICATION;
        if (call != callWas) { callWas = call; try { nativeCallPause(call); } catch (UnsatisfiedLinkError e) { } }
        callH.postDelayed(this, 1000); } };
    // Another app listening for speech (the voice assistant, voice typing: a recording from the VOICE_RECOGNITION source, which Android lists for every app without a
    //   permission): the game's sound is muted while it listens, so the assistant hears the player over the speaker, then held at 30 % for 6 s while it answers.
    //   Recordings already on when the game started, and any that goes on for over a minute, are an always-on listener's: left alone, never a muted game. A screen
    //   recording (media or the mic) is left alone too, so recordings keep the game's sound. Calls pause the game as before (callPoll). DM_AUDIO_OTHERS=0: off
    private final java.util.Set<Integer> recOld = new java.util.HashSet<>(); private final java.util.Map<Integer, Long> recSince = new java.util.HashMap<>();
    private float gainWas = 1; private long gainLow;
    private void audioOthersOn() {
        android.media.AudioManager am = getSystemService(android.media.AudioManager.class);
        if (am == null || isFinishing() || recCb != null || "0".equals(GameSettings.get(this, "DM_AUDIO_OTHERS"))) return;
        for (android.media.AudioRecordingConfiguration r : am.getActiveRecordingConfigurations()) recOld.add(r.getClientAudioSessionId());
        am.registerAudioRecordingCallback(recCb = new android.media.AudioManager.AudioRecordingCallback() {
            @Override public void onRecordingConfigChanged(java.util.List<android.media.AudioRecordingConfiguration> l) { audioOthers(); } }, callH);
    }
    private android.media.AudioManager.AudioRecordingCallback recCb;
    private final Runnable audioOthersR = this::audioOthers;
    private void audioOthers() {
        android.media.AudioManager am = getSystemService(android.media.AudioManager.class); if (am == null) return;
        long now = android.os.SystemClock.elapsedRealtime(); boolean listen = false; java.util.Set<Integer> on = new java.util.HashSet<>();
        for (android.media.AudioRecordingConfiguration r : am.getActiveRecordingConfigurations()) {
            int id = r.getClientAudioSessionId(); on.add(id);
            if (r.isClientSilenced() || r.getClientAudioSource() != android.media.MediaRecorder.AudioSource.VOICE_RECOGNITION || recOld.contains(id)) continue;
            Long t = recSince.get(id); if (t == null) recSince.put(id, t = now);
            if (now - t > 60_000) { recOld.add(id); continue; }   // (an always-on listener after all)
            listen = true; }
        recSince.keySet().retainAll(on); recOld.retainAll(on);
        if (listen) gainLow = now + 6000;
        float g = listen ? 0f : now < gainLow ? 0.3f : 1f;
        if (g != gainWas) { gainWas = g; try { nativeAudioGain(g); } catch (UnsatisfiedLinkError e) { } }
        callH.removeCallbacks(audioOthersR);
        if (listen) callH.postDelayed(audioOthersR, 5000);   // (to see a minute go by)
        else if (g < 1) callH.postDelayed(audioOthersR, gainLow - now + 50);   // (back to full after the answer)
    }
    @Override protected void onPause() { DeviceCheck.cancel(); gyroOff(); batteryOff(); tipH.removeCallbacks(tipR); if (power != null) power.stop(); super.onPause(); }
    // Low battery (once a session, off the charger): at 15 % a note to save soon, and battery-saver pacing for the rest of this session (as the menu's Power: Battery
    //   saver, not stored; Legends: Arceus, which has no Power setting: the note only). A player who chose Battery saver or plugs in sees nothing
    private boolean lowSaid; boolean lowSaver;   // lowSaver: that saver is on; the menu's Power setting ends it
    String powerNow() { return lowSaver ? "saver" : GameSettings.get(this, "DM_POWER"); }   // DM_POWER as this session has it
    private android.content.BroadcastReceiver batRx;
    private void batteryOn() {
        if (batRx != null || lowSaid) return;
        batRx = new android.content.BroadcastReceiver() { @Override public void onReceive(android.content.Context c, Intent i) {
            int lv = i.getIntExtra(android.os.BatteryManager.EXTRA_LEVEL, -1) * 100 / Math.max(1, i.getIntExtra(android.os.BatteryManager.EXTRA_SCALE, 100));
            boolean plugged = i.getIntExtra(android.os.BatteryManager.EXTRA_PLUGGED, 0) != 0;
            if (lowSaid || plugged || lv < 0 || lv > 15) return;
            lowSaid = true; boolean saver = "saver".equals(GameSettings.get(GameActivity.this, "DM_POWER")) || GameSettings.arceus(GameActivity.this);   // (Legends: Arceus: no Power setting, none switched on)
            if (!saver) { lowSaver = true; if (!DeviceCheck.running()) GameMenu.live("DM_POWER", "saver"); }   // (a test puts it on at its end)
            android.widget.Toast.makeText(GameActivity.this, saver ? T.t(GameActivity.this, "Battery at %d %%: save in the game soon", lv)
                : T.t(GameActivity.this, "Battery at %d %%: save in the game soon. Battery saver is on until the game closes", lv), android.widget.Toast.LENGTH_LONG).show();
            batteryOff(); } };
        registerReceiver(batRx, new android.content.IntentFilter(Intent.ACTION_BATTERY_CHANGED));
    }
    private void batteryOff() { if (batRx != null) { try { unregisterReceiver(batRx); } catch (IllegalArgumentException e) { } batRx = null; } }
    // Android short of memory, or the game off the screen: the engine gives back what it keeps only as a cache (nvn_vk.c mp_serve), so Android is less likely to end
    //   the game to get memory (4 / 6 GB phones). Since Android 14 only TRIM_MEMORY_UI_HIDDEN and _BACKGROUND reach an app; the engine also watches the phone's
    //   available memory itself (android_main.c log_mirror)
    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (level == TRIM_MEMORY_RUNNING_LOW || level == TRIM_MEMORY_RUNNING_CRITICAL || level >= TRIM_MEMORY_UI_HIDDEN) try { nativeTrimMemory(level); } catch (UnsatisfiedLinkError e) { }
    }
    // Gyro aiming (the menu's Gyro aiming, DM_GYRO aim / on): the gyroscope's rates turned to the screen as it is held, yaw (turning right positive) and pitch
    //   (the top edge going away positive), to the engine (hle_hid.c, which adds them to the camera while aiming or always). Listened to only while it is on
    private android.hardware.SensorEventListener gyroL;
    void gyro() {
        String m = GameSettings.get(this, "DM_GYRO"); boolean want = m.equals("aim") || m.equals("on");
        if (!want) { gyroOff(); return; }
        if (gyroL != null) return;
        android.hardware.SensorManager sm = getSystemService(android.hardware.SensorManager.class); if (sm == null) return;
        android.hardware.Sensor s = sm.getDefaultSensor(android.hardware.Sensor.TYPE_GYROSCOPE); if (s == null) return;
        gyroL = new android.hardware.SensorEventListener() {
            int rot = -1; long rotT;
            @Override public void onSensorChanged(android.hardware.SensorEvent e) {
                if (rot < 0 || e.timestamp - rotT > 500_000_000L) { android.view.Display d = getDisplay(); rot = d != null ? d.getRotation() : 1; rotT = e.timestamp; }
                float x = e.values[0], y = e.values[1], sx, sy;   // device axes to the screen's (x right, y up)
                switch (rot) { case android.view.Surface.ROTATION_90: sx = -y; sy = x; break; case android.view.Surface.ROTATION_180: sx = -x; sy = -y; break;
                               case android.view.Surface.ROTATION_270: sx = y; sy = -x; break; default: sx = x; sy = y; }
                nativeGyro(-sy, -sx);   // turning right is negative about the screen's up axis; the top edge going away is negative about its x axis
            }
            @Override public void onAccuracyChanged(android.hardware.Sensor s, int a) { }
        };
        sm.registerListener(gyroL, s, android.hardware.SensorManager.SENSOR_DELAY_GAME);
    }
    private void gyroOff() {
        if (gyroL == null) return;
        android.hardware.SensorManager sm = getSystemService(android.hardware.SensorManager.class); if (sm != null) sm.unregisterListener(gyroL);
        gyroL = null; nativeGyro(0, 0);
    }
    // am start ... --es menu <page>: the settings panel (testing over adb; 1 = the controller buttons)
    @Override protected void onNewIntent(Intent i) { super.onNewIntent(i); String m = i.getStringExtra("menu"); if (m != null) GameMenu.show(this, m.equals("1") ? 1 : 0); }
    @Override protected void onActivityResult(int req, int res, Intent data) { if (!GameMenu.onResult(this, req, res, data)) super.onActivityResult(req, res, data); }   // the in-game menu's file pickers
    private boolean liveRoom() {
        android.os.PowerManager pm = getSystemService(android.os.PowerManager.class);
        if (pm != null && pm.getCurrentThermalStatus() >= android.os.PowerManager.THERMAL_STATUS_MODERATE) return false;
        android.os.BatteryManager bm = getSystemService(android.os.BatteryManager.class);
        if (bm != null && !bm.isCharging() && bm.getIntProperty(android.os.BatteryManager.BATTERY_PROPERTY_CAPACITY) < 20) return false;
        android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo(); getSystemService(android.app.ActivityManager.class).getMemoryInfo(mi);
        return !mi.lowMemory && mi.availMem - mi.threshold > (700L << 20);   // (room for a translator above Android's own low-memory line)
    }
    @Override protected void onStart() { super.onStart(); GameHold.hold(this, "game", true); }   // (the fast cores while on screen: GameHold)
    // (held until the game ends, not only while on screen: the game keeps playing in the background by default (android_main.c bg_play), and without the
    //   service Android counts it a cached app and kills it for its CPU use: S25+ 12-10, "EXCESSIVE CPU USAGE" a few minutes after another app came up)
    @Override protected void onDestroy() { if (recCb != null) { android.media.AudioManager am = getSystemService(android.media.AudioManager.class); if (am != null) am.unregisterAudioRecordingCallback(recCb); recCb = null; } callH.removeCallbacks(audioOthersR);
        netWatch(false); callH.removeCallbacks(wifiPoll); wifiFast(false);
        if (isFinishing()) OnlineBridge.quit();   // (the game closed: out of the room at once)
        GameHold.hold(this, "game", false); liveOn = false; alive = false; if (im != null) im.unregisterInputDeviceListener(this); super.onDestroy(); }
    @Override public void onInputDeviceAdded(int id) { check(); }
    @Override public void onInputDeviceRemoved(int id) { check(); }
    @Override public void onInputDeviceChanged(int id) { check(); }

    // What this phone is (GameSettings.profile: CPU, GPU and memory tiers, the display's refresh rates), handed to the engine as the Auto defaults; the player's
    // own choices (env.txt) win over them (android_main.c device_profile)
    private void autoSettings() {
        try {
            String[] p = GameSettings.profile(this);
            android.system.Os.setenv("DM_AUTO_GRAPHICS", p[2], true); android.system.Os.setenv("DM_AUTO_TEX", p[3], true);
            android.system.Os.setenv("DM_AUTO_ANISO", p[4], true); android.system.Os.setenv("DM_AUTO_FPS", p[5], true); android.system.Os.setenv("DM_AUTO_WHAT", p[1], true);
            android.system.Os.setenv("DM_AUTO_SCALER", p[6], true); android.system.Os.setenv("DM_AUTO_SHADOWS", p[7], true); android.system.Os.setenv("DM_AUTO_LOWSPEC", p[8], true);
            android.system.Os.setenv("DM_AUTO_HD", p[9], true);   // (HD texture packs on Auto: android_main.c mod_root)
            // Sword / Shield: no split submissions (nvn_vk.c sub_split): they need none (3-5 ms of work a frame on a Galaxy S25+) and with them Sword flashed white
            //   (v0.40, pulled); Scarlet / Violet and Legends: Arceus keep them (heavy scenes: Scarlet outdoors 70 to 33 ms a frame). env.txt's own DM_VK_SPLIT wins
            if (!GameSettings.paldea(this) && !GameSettings.arceus(this) && GameSettings.get(this, "DM_VK_SPLIT").isEmpty()) android.system.Os.setenv("DM_VK_SPLIT", "0", true);
            StringBuilder hz = new StringBuilder(); for (float r : GameSettings.refreshRates(this)) hz.append(hz.length() > 0 ? "," : "").append(Math.round(r));
            android.system.Os.setenv("DM_DISPLAY_HZ", hz.toString(), true);
        } catch (Exception e) { }
        // the app's version code: a safe start level (android_main.c safe_start) belongs to the version that crashed; an update starts at the normal settings again
        try { android.system.Os.setenv("DM_APP_VERSION", String.valueOf(getPackageManager().getPackageInfo(getPackageName(), 0).getLongVersionCode()), true); } catch (Exception e) { }
        // the app's name and where its official releases are (the profile's app_name / app_repo, assets/app): the log's first lines name them (android_main.c)
        try { String[] app = GameSettings.app(this); android.system.Os.setenv("DM_APP_NAME", app[0], true); android.system.Os.setenv("DM_APP_REPO", app[1], true); } catch (Exception e) { }
        // The Chinese / Korean shared-font stand-in (hle_sdk16.c, #62: a game set to Chinese drew none of its text) into the game's font/, for setups made before it
        //   shipped; the APK carries it (build_apk.py), copied when missing or of another size
        try {
            File fd = new File(GameSettings.dir(this), "font"); File cjk = new File(fd, "cjk.ttf");
            android.content.res.AssetFileDescriptor afd = null; long want = -1;
            try { afd = getAssets().openFd("cjk_fallback.ttf"); want = afd.getLength(); } catch (java.io.IOException ignored) { } finally { if (afd != null) afd.close(); }
            if (fd.isDirectory() && (!cjk.isFile() || (want > 0 && cjk.length() != want))) {
                File tmp = new File(fd, "cjk.ttf.part");
                try (java.io.InputStream in = getAssets().open("cjk_fallback.ttf"); java.io.OutputStream out = new java.io.FileOutputStream(tmp)) {
                    byte[] b = new byte[1 << 16]; int n; while ((n = in.read(b)) > 0) out.write(b, 0, n); }
                if (!tmp.renameTo(cjk)) tmp.delete();
            }
        } catch (Exception e) { }
        // Why Android ended the previous run (Android 11+): a game that vanished with no crash in its log was killed from outside (memory, heat, the phone's own
        //   game manager: #57's log simply stops). Said at the top of the new log (android_main.c boot lines)
        if (android.os.Build.VERSION.SDK_INT >= 30) try {
            android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
            java.util.List<android.app.ApplicationExitInfo> ex = am.getHistoricalProcessExitReasons(null, 0, 1);
            if (!ex.isEmpty()) { android.app.ApplicationExitInfo e = ex.get(0);
                String why = "reason " + e.getReason() + ", status " + e.getStatus() + ", importance " + e.getImportance() + ", " + (e.getPss() >> 10) + " MB" + (e.getDescription() != null ? ", " + e.getDescription() : "");
                android.system.Os.setenv("DM_LAST_EXIT", why.replace('\n', ' '), true); }
        } catch (Exception e) { }
    }
    // Online play (OnlineBridge.java, ☰ → Online): with a room server set, the bridge's loopback address joins the friends' addresses that local play announces to
    //   (DM_LDN_PEERS, hle_zald.c peer_targets). At start it is set before the engine reads env.txt (it keeps a value already set); a server saved while playing
    //   is handed to the running engine instead (nativeSetting), so no restart is needed. The older online room (DM_RELAY_ROOM) is off while this one is set
    private void online() {
        GameMenu.tellMods(this);   // (the others in a session hear which mods: hle_zald.c TP_ALIVE)
        if (GameSettings.get(this, "DM_ONLINE_SERVER").isEmpty()) return;
        String pe = onlinePeers(this); if (pe == null) return;
        try { android.system.Os.setenv("DM_LDN_PEERS", pe, true); android.system.Os.setenv("DM_RELAY_ROOM", "", true); } catch (Exception e) { return; }
        String room = GameSettings.get(this, "DM_ONLINE_ROOM");
        if (!room.isEmpty()) new Thread(() -> { GameMenu.modsNow(this); runOnUiThread(() -> { if (!isFinishing() && OnlineBridge.get().state() == OnlineBridge.State.OFF && room.equals(GameSettings.get(this, "DM_ONLINE_ROOM"))) GameMenu.onlineJoin(this, room, GameMenu.onlinePass(this)); }); }, "online-start").start();
    }
    static String onlinePeers(android.content.Context c) {   // the player's own friends' addresses and the bridge's; null: no loopback socket
        OnlineBridge.log = s -> android.util.Log.i("online", s);   // (logcat: the debug report carries it)
        String pe = GameSettings.get(c, "DM_LDN_PEERS"); if (GameSettings.get(c, "DM_ONLINE_SERVER").isEmpty()) return pe;
        int port = OnlineBridge.get().start(); if (port <= 0) return null;
        return (pe.isEmpty() ? "" : pe + ",") + "127.0.0.1:" + port;
    }
    // The phone moves to another network (Wi-Fi to mobile data and back): the room's connection is checked at once (OnlineBridge.networkChanged), not when it times out
    private android.net.ConnectivityManager.NetworkCallback netCb;
    private void netWatch(boolean on) {
        android.net.ConnectivityManager cm = getSystemService(android.net.ConnectivityManager.class); if (cm == null) return;
        try {
            if (!on) { if (netCb != null) cm.unregisterNetworkCallback(netCb); netCb = null; return; }
            netCb = new android.net.ConnectivityManager.NetworkCallback() { @Override public void onAvailable(android.net.Network n) { OnlineBridge.networkChanged(); } };
            cm.registerDefaultNetworkCallback(netCb);
        } catch (RuntimeException e) { netCb = null; }
    }
    // While in a room or a session with others the Wi-Fi radio does not doze between packets (each doze holds a battle's or raid's packets up to a tenth of a second)
    private android.net.wifi.WifiManager.WifiLock wifiL;
    private final Runnable wifiPoll = new Runnable() { public void run() { wifiFast(OnlineBridge.get().state() == OnlineBridge.State.IN_ROOM || GameMenu.inSession()); callH.postDelayed(this, 5000); } };
    private void wifiFast(boolean on) {
        if (on == (wifiL != null && wifiL.isHeld())) return;
        try {
            if (wifiL == null) { android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE); if (wm == null) return;
                wifiL = wm.createWifiLock(android.net.wifi.WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "nx:session"); wifiL.setReferenceCounted(false); }
            if (on) wifiL.acquire(); else wifiL.release();
        } catch (RuntimeException e) { }
    }
    private void check() {
        boolean pad = false; android.os.Vibrator pv = null;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id); if (d == null || d.isVirtual()) continue;
            int s = d.getSources();
            if ((s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) { pad = true; if (pv == null) pv = vibratorOf(d); }
        }
        padVib = pv;   // (a handheld's built-in controls usually have no motor of their own: its body's, the phone vibrator, rumbles instead)
        try { nativePadConnected(pad); } catch (UnsatisfiedLinkError e) { }
    }
}
