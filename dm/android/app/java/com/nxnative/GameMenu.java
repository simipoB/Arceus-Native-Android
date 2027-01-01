// The in-game settings: one panel that slides in from the right over the dimmed game (opened by the touch controls' ☰ button, touch_ui.c; by holding − and + together on
// a controller for 1 s; or by holding − for 3 s, which opens it on the controller buttons: android_main.c front_open_menu). Tabs with a drawing down its left side (Game
// first: what a player reaches for while playing), each page rows in rounded blocks: the value at the right, its choices opened in place, On / Off a switch; what hardly
// anyone needs is apart, under Performance → Advanced. Mods, the graphics driver, the controller buttons and the online room are pages inside the panel. Nothing pops up
// over the game: a setting that applies from the next start says so on its row, other news goes to the panel's status line. A controller moves through all of it (navKey).
// Every change is written to env.txt (GameSettings); the picture, the touch controls, the controller buttons, rumble and the performance overlay change at once
// (nativeSetting). Every text goes through T.t
package com.nxnative;

import android.app.Activity;
import android.app.Dialog;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Looper;
import android.os.SystemClock;
import android.text.InputType;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

public final class GameMenu {
    private GameMenu() { }
    private static native boolean nativeSetting(String key, String value);
    static void live(String key, String value) { try { nativeSetting(key, value); } catch (UnsatisfiedLinkError e) { } }   // a setting for this session only (GameActivity: low battery)
    private static native void nativeEditTouch();
    private static native byte[] nativeRoom();   // hle_zald.c dm_ldn_room: the local play session as lines (Together.parse)
    private static native boolean nativeKick(int node);   // the host removes a player
    private static native String nativeTouchLayout();   // android_main.c → touch_ui.c touch_ui_probe: "name x y radius shown" lines
    private static native String nativeTouchTarget(float x, float y);   // touch_ui.c: what a finger landing there would hold
    private static native String nativeInEffect();   // android_main.c: what this start runs with, "key=value" lines
    private static native boolean nativeDenLobby();   // android_main.c → hle_ldn.c: in a solo den lobby
    private static native boolean nativeDenReroll();
    private static native int nativeQuick(int what, int set);   // android_main.c: 0 turbo, 1 auto egg-walk, 2 hide the HUD, 3 photo mode; set -1 reads, 0 / 1 sets; returns the state   // the one-tap den reroll (dm_den_reroll)
    private static native String nativeLsfgImport(byte[] dll, String dir);
    private static native byte[] nativeCheatInfo();   // android_main.c → cheats.c dm_cheats_info
    private static native String nativeFramegenNote();   // android_main.c: "" making pictures (or off), "paused:<fps>", "slow:<ms>", "cost:<fps>", "off"
    // why frame generation makes no pictures right now, for the player; null when it does (or the engine is not running)
    private static String framegenNote(Activity a) {
        String n; try { n = nativeFramegenNote(); } catch (UnsatisfiedLinkError e) { return null; }
        if (n == null || n.isEmpty()) return null;
        if (n.equals("ours")) return t(a, "Lossless Scaling's frame generation can't run on this phone, so the app's own frame generation is used instead (see the log for why).");
        if (n.equals("need60")) return t(a, "Off at 30 fps: frame generation needs the game at a locked 60 fps (Performance → Frame rate: 60).");
        if (n.startsWith("paused:")) return t(a, "Paused: the game runs at %s fps here, under its own frame rate. Frame generation comes back on by itself once the game holds it again.", n.substring(7));
        if (n.startsWith("cost:")) return t(a, "Off: even at its lightest it cost the game its own frames here (down to %s fps). Switch it off and on to try again.", n.substring(5));
        if (n.startsWith("slow:")) return t(a, "Off: this GPU needs %s ms for each picture, more than the game can spare. Switch it off and on to try again.", n.substring(5));
        return t(a, "Off until the next start (see the log for why).");
    }   // lsfg_import.cpp: null when done, else why not

    // ---------- look ----------
    private static final int BG = 0xF0121419, CARD = 0xFF1C1F26, CARD_LINE = 0xFF2A2E37, TEXT = 0xFFF2F3F5, SUB = 0xFF9AA0AB, CHIP = 0xFF262A33, WARN = 0xFFFFB74D, VALUE = 0xFFC9CED8;
    private static int accent(Activity a) {   // the game's colour: Sword blue, Shield magenta, Violet purple, Scarlet red, Legends: Arceus gold
        String id = GameSettings.game(a)[0].toUpperCase(java.util.Locale.ROOT);
        return id.startsWith("0100ABF") ? 0xFF2E9BFF : id.startsWith("01008DB") ? 0xFFE0306E : id.startsWith("01008F6") ? 0xFF9B5CFF : id.startsWith("0100A3D") ? 0xFFFF4D3D : id.startsWith("01001F5") ? 0xFFD9B45A : 0xFF3DDC97;
    }
    private static int dp(Activity a, float v) { return Math.round(v * a.getResources().getDisplayMetrics().density); }
    private static GradientDrawable round(int color, float r, int stroke, int strokeColor) {
        GradientDrawable g = new GradientDrawable(); g.setColor(color); g.setCornerRadius(r); if (stroke > 0) g.setStroke(stroke, strokeColor); return g;
    }
    private static TextView text(Activity a, String s, float sp, int color, boolean bold) {
        TextView t = new TextView(a); t.setText(s); t.setTextSize(sp); t.setTextColor(color); if (bold) t.setTypeface(Typeface.DEFAULT_BOLD); return t;
    }
    private static String t(Activity a, String en, Object... args) { return T.t(a, en, args); }
    private static boolean za(Activity a) { return "0100F43008C44000".equalsIgnoreCase(GameSettings.game(a)[0]); }   // Pokémon Legends: Z-A (Lumiose Native; this file is the same in every app)

    // ---------- the panel ----------
    private static Sheet dlg; private static Activity act; private static LinearLayout rail, body; private static ScrollView scroll; private static TextView status;
    private static String page = "game"; private static final Set<String> RESTART = new HashSet<>();   // settings changed that apply from the next start
    private static final String[][] TABS = { { "game", "Game" }, { "perf", "Performance" }, { "display", "Display" }, { "controls", "Controls" }, { "mods", "Mods" }, { "cheats", "Cheats" }, { "saves", "Saves" },
                                             { "online", "Online" }, { "system", "System" } };
    private static final Map<String, Set<String>> MODFILES = new HashMap<>();   // each mod's game files, read once while the menu is open
    private static LinearLayout block, last;   // the rounded block the next row goes into (heading / section end it), and the row a note belongs to
    private static String openRow;             // the row whose choices are shown under it
    private static View opened;                // that row's view, scrolled into sight as it opens
    private static TextView live;              // the header's line: fps, heat, battery, once a second
    // the page a page was opened from; null for a tab's own
    private static String parent(String p) {
        switch (p) {
            case "remap": return "controls"; case "backups": case "files": return "saves"; case "driver": case "about": return "system";
            case "advanced": return "perf"; case "order": return "mods"; case "cheatadd": return "cheats"; default: return null;
        }
    }

    // android_main.c: what 0 = the menu, 1 = the controller buttons
    public static void show(Activity a, int what) {
        if (what == 2) { if (a instanceof GameActivity) a.runOnUiThread(() -> BugRecorder.tap((GameActivity) a)); return; }   // (the BUG CAPTURE button on the screen, touch_ui.c)
        a.runOnUiThread(() -> open(a, what == 1 ? "remap" : null)); }

    // ---------- movement ----------
    // Nothing on a page jumps: the panel slides in and out, the mark on the tabs slides to the one chosen, a page fades in, a row's choices push the rows under them
    //   down, a switch glides. A page is always made and measured whole before anything moves (compose), so no work falls into the movement itself; a changed page is
    //   made anew and put in the place of the old one within one frame, and what differs moves from where it was (redraw). With the phone's animations off: at once
    private static final android.view.animation.Interpolator EASE = new android.view.animation.PathInterpolator(0.2f, 0f, 0f, 1f), LEAVE = new android.view.animation.PathInterpolator(0.35f, 0f, 1f, 1f);
    private static final int IN_MS = 260, OUT_MS = 180, PAGE_OUT_MS = 60, PAGE_IN_MS = 180, ROW_MS = 220;
    private static boolean moves() { return android.animation.ValueAnimator.areAnimatorsEnabled(); }
    private static int between(int from, int to, float f) { return Math.round(from + (to - from) * f); }
    private static void high(View v, int h) { ViewGroup.LayoutParams lp = v.getLayoutParams(); if (lp.height != h) { lp.height = h; v.requestLayout(); } }

    // the panel's window: all of the screen, the game dimmed by a view of ours, so the dimming, the panel and a tap beside it are one movement
    private static final class Sheet extends Dialog {
        final FrameLayout all; View veil, panel; boolean leaving;
        Sheet(Activity a) { super(a); requestWindowFeature(Window.FEATURE_NO_TITLE); all = new FrameLayout(a); }
        void gone() { try { super.dismiss(); } catch (IllegalArgumentException e) { } }   // (its activity went first)
        @Override public void dismiss() {
            if (leaving || panel == null || !isShowing() || !moves() || act == null || act.isFinishing() || act.isDestroyed() || Looper.myLooper() != Looper.getMainLooper()) { gone(); return; }
            leaving = true; veil.animate().cancel(); panel.animate().cancel();
            veil.animate().alpha(0).setDuration(OUT_MS).setInterpolator(LEAVE).start();
            panel.animate().translationX(panel.getWidth()).setDuration(OUT_MS).setInterpolator(LEAVE).withLayer().withEndAction(this::gone).start();
        }
        void enter() {
            if (!moves()) return;
            panel.setTranslationX(panel.getLayoutParams().width); veil.setAlpha(0);
            before(panel, () -> { if (leaving) return;
                veil.animate().alpha(1).setDuration(IN_MS).setInterpolator(EASE).start(); panel.animate().translationX(0).setDuration(IN_MS).setInterpolator(EASE).withLayer().start(); });
        }
        @Override public boolean dispatchTouchEvent(android.view.MotionEvent e) {
            if (leaving) return true;
            if (e.getActionMasked() == android.view.MotionEvent.ACTION_DOWN) { tapX = e.getRawX(); tapY = e.getRawY(); tapAt = 0; held = true; View v = ask == null ? under(all, tapX, tapY) : null; tapped = v == null ? null : v.getTag(); }
            if (e.getActionMasked() == android.view.MotionEvent.ACTION_UP) { tapAt = SystemClock.uptimeMillis(); held = false; }
            if (e.getActionMasked() == android.view.MotionEvent.ACTION_CANCEL) held = false;
            return super.dispatchTouchEvent(e);
        }
        @Override public boolean dispatchKeyEvent(KeyEvent e) { return leaving || super.dispatchKeyEvent(e); }
    }
    private static float tapX, tapY; private static long tapAt; private static Object tapped; private static boolean held;   // the last touch, and the row it was on
    private static boolean tap() { return tapped != null && tapAt != 0 && SystemClock.uptimeMillis() - tapAt < 400; }
    private static View under(View v, float x, float y) {   // the innermost thing to press there
        if (v.getVisibility() != View.VISIBLE) return null; int[] at = new int[2]; v.getLocationOnScreen(at);
        if (x < at[0] || y < at[1] || x >= at[0] + v.getWidth() || y >= at[1] + v.getHeight()) return null;
        if (v instanceof ViewGroup) for (int i = ((ViewGroup) v).getChildCount() - 1; i >= 0; i--) { View f = under(((ViewGroup) v).getChildAt(i), x, y); if (f != null) return f; }
        return v.isClickable() && v.getTag() instanceof String ? v : null;
    }
    private static void tick(View v) { v.performHapticFeedback(android.view.HapticFeedbackConstants.CONTEXT_CLICK); }   // (as the phone's own touch feedback is set)
    private static void before(View v, Runnable r) {   // once, laid out and not yet drawn
        v.getViewTreeObserver().addOnPreDrawListener(new android.view.ViewTreeObserver.OnPreDrawListener() {
            public boolean onPreDraw() { android.view.ViewTreeObserver o = v.getViewTreeObserver(); o.removeOnPreDrawListener(this); r.run(); return true; } });
        v.invalidate();
    }
    // a strip at the panel's foot (the status line, Restart now) comes and goes by its height: the page over it gives way evenly
    private static void strip(View v, boolean show) {
        if (show == (v.getTag() == Boolean.TRUE)) return; v.setTag(show); int w = panelWidth;
        if (!moves() || dlg == null || !dlg.isShowing()) { high(v, -2); v.setVisibility(show ? View.VISIBLE : View.GONE); return; }
        int from = v.getVisibility() == View.VISIBLE ? v.getHeight() : 0; v.setVisibility(View.VISIBLE); high(v, -2);
        v.measure(View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
        int to = show ? v.getMeasuredHeight() : 0; high(v, from);
        android.animation.ValueAnimator m = android.animation.ValueAnimator.ofFloat(0, 1).setDuration(ROW_MS); m.setInterpolator(EASE);
        m.addUpdateListener(x -> { if ((v.getTag() == Boolean.TRUE) != show) return; float f = (float) x.getAnimatedValue(); if (f < 1) high(v, between(from, to, f)); else { high(v, -2); if (!show) v.setVisibility(View.GONE); } }); m.start();
    }

    private static int panelWidth, pageWidth; private static View mark, ask; private static LinearLayout restart;   // the mark behind the chosen tab; a question over the panel; the Restart now strip
    private static void open(Activity a, String start) {
        if (dlg != null && dlg.isShowing()) { if (!dlg.leaving && act == a) { if (start != null) go(start); return; } dlg.gone(); }
        act = a; openRow = null; if (start != null) page = start; else if (parent(page) != null) page = parent(page);
        if (start == null && !(a instanceof GameActivity) && page.equals("game")) page = "perf";   // (over the setup screen: no game to go back to)
        MODFILES.clear(); Sheet d = new Sheet(a);
        int sw = a.getResources().getDisplayMetrics().widthPixels; panelWidth = Math.min(sw, Math.max(dp(a, 560), (int) (sw * 0.6f))); pageWidth = panelWidth - dp(a, 166);
        d.veil = new View(a); d.veil.setBackgroundColor(0x73000000); d.veil.setOnClickListener(v -> d.dismiss()); d.veil.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO); d.veil.setFocusable(false);
        d.all.addView(d.veil, new FrameLayout.LayoutParams(-1, -1));
        LinearLayout panel = new LinearLayout(a); panel.setOrientation(LinearLayout.VERTICAL); panel.setClickable(true); d.panel = panel;
        GradientDrawable pbg = new GradientDrawable(); pbg.setColor(BG); pbg.setCornerRadii(new float[] { dp(a, 22), dp(a, 22), 0, 0, 0, 0, dp(a, 22), dp(a, 22) }); panel.setBackground(pbg);
        // header: the game, a close button
        LinearLayout head = new LinearLayout(a); head.setGravity(Gravity.CENTER_VERTICAL); head.setPadding(dp(a, 20), dp(a, 8), dp(a, 8), dp(a, 4));
        View dot = new View(a); dot.setBackground(round(accent(a), dp(a, 6), 0, 0)); head.addView(dot, new LinearLayout.LayoutParams(dp(a, 10), dp(a, 10)));
        LinearLayout tx = new LinearLayout(a); tx.setOrientation(LinearLayout.VERTICAL); tx.setPadding(dp(a, 10), 0, 0, 0); tx.addView(text(a, GameSettings.game(a)[1], 17, TEXT, true));
        live = text(a, "", 12, SUB, false); live.setSingleLine(); live.setVisibility(View.GONE); tx.addView(live, new LinearLayout.LayoutParams(-1, -2)); head.addView(tx, new LinearLayout.LayoutParams(0, -2, 1));
        TextView close = text(a, "✕", 20, SUB, false); close.setGravity(Gravity.CENTER); close.setContentDescription(t(a, "Close")); touchable(a, close, 22); springy(close); close.setOnClickListener(v -> d.dismiss()); head.addView(close, new LinearLayout.LayoutParams(dp(a, 44), dp(a, 44)));
        panel.addView(head);
        LinearLayout mid = new LinearLayout(a); mid.setOrientation(LinearLayout.HORIZONTAL);
        FrameLayout tabs = new FrameLayout(a); mark = new View(a); mark.setBackground(round((accent(a) & 0x00FFFFFF) | 0x30000000, dp(a, 12), 0, 0)); mark.setVisibility(View.INVISIBLE);
        FrameLayout.LayoutParams ml = new FrameLayout.LayoutParams(-1, 0); ml.leftMargin = dp(a, 10); ml.rightMargin = dp(a, 6); tabs.addView(mark, ml);
        rail = new LinearLayout(a); rail.setOrientation(LinearLayout.VERTICAL); rail.setPadding(dp(a, 10), dp(a, 4), dp(a, 6), dp(a, 10)); tabs.addView(rail, new FrameLayout.LayoutParams(-1, -2));
        for (String[] tb : TABS) {
            LinearLayout r = new LinearLayout(a); r.setGravity(Gravity.CENTER_VERTICAL); r.setPadding(dp(a, 12), dp(a, 7), dp(a, 8), dp(a, 7)); r.setTag("tab:" + tb[0]);
            r.addView(new MenuArt(a, tb[0], SUB, false), new LinearLayout.LayoutParams(dp(a, 20), dp(a, 20)));
            TextView n = text(a, t(a, tb[1]), 14, SUB, false); n.setSingleLine(); n.setEllipsize(android.text.TextUtils.TruncateAt.END); n.setPadding(dp(a, 12), 0, 0, 0); r.addView(n, new LinearLayout.LayoutParams(0, -2, 1));
            touchable(a, r, 12); r.setOnClickListener(v -> toTab(tb[0])); rail.addView(r, new LinearLayout.LayoutParams(-1, -2));
        }
        ScrollView rs = new ScrollView(a); smooth(a, rs); rs.addView(tabs); mid.addView(rs, new LinearLayout.LayoutParams(dp(a, 166), -1));
        scroll = new ScrollView(a); smooth(a, scroll); mid.addView(scroll, new LinearLayout.LayoutParams(0, -1, 1));
        panel.addView(mid, new LinearLayout.LayoutParams(-1, 0, 1));
        status = text(a, "", 13, TEXT, false); status.setPadding(dp(a, 20), dp(a, 8), dp(a, 20), dp(a, 12)); status.setVisibility(View.GONE); panel.addView(status, new LinearLayout.LayoutParams(-1, -2));
        restart = new LinearLayout(a); restart.setGravity(Gravity.CENTER_VERTICAL); restart.setBaselineAligned(false); restart.setPadding(dp(a, 20), dp(a, 6), dp(a, 10), dp(a, 8)); restart.setVisibility(View.GONE); panel.addView(restart, new LinearLayout.LayoutParams(-1, -2));
        restart.addView(text(a, t(a, "Some changes apply from the next start"), 13, WARN, false), new LinearLayout.LayoutParams(0, -2, 1));
        TextView again = button(a, restart, t(a, "Restart now"), true, () -> confirm(a, t(a, "Restart the game? Progress you have not saved in the game is lost, as on the console."), t(a, "Restart"), () -> restartNow(a))); ((LinearLayout.LayoutParams) again.getLayoutParams()).topMargin = 0;
        d.all.addView(panel, new FrameLayout.LayoutParams(panelWidth, -1, Gravity.RIGHT));
        // the camera's hole at that side, and the keyboard under a text field
        if (android.os.Build.VERSION.SDK_INT >= 30) d.all.setOnApplyWindowInsetsListener((v, in) -> {
            int hole = in.getInsets(android.view.WindowInsets.Type.displayCutout()).right, keys = in.getInsets(android.view.WindowInsets.Type.ime()).bottom;
            panel.setPadding(0, 0, hole, keys); if (panel.getLayoutParams().width != panelWidth + hole) { panel.getLayoutParams().width = panelWidth + hole; panel.requestLayout(); }
            return in; });
        d.setContentView(d.all, new ViewGroup.LayoutParams(-1, -1));
        Window w = d.getWindow();
        w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT)); w.getDecorView().setPadding(0, 0, 0, 0);
        w.setLayout(-1, -1); w.clearFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND); w.setWindowAnimations(0); w.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        if (android.os.Build.VERSION.SDK_INT >= 28) { WindowManager.LayoutParams lp = w.getAttributes();
            lp.layoutInDisplayCutoutMode = android.os.Build.VERSION.SDK_INT >= 30 ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES; w.setAttributes(lp); }
        hideBars(w);
        d.setOnKeyListener((x, kc, e) -> remapKey(kc, e) || navKey(kc, e));
        d.setOnDismissListener(x -> { if (dlg != d) return; dlg = null; RESTART.clear(); capture = null; openRow = null; live = null; ask = null; if (moving != null) moving.cancel(); moving = null; scroll = null; mark = null; restart = null; });
        dlg = d; ask = null; shownOpen = closeRow = null; light(false); compose(a); put(); foot(a); d.enter(); d.show(); hideBars(w); focusPage();
        if (a instanceof GameActivity) { final TextView mine = live; new Runnable() { public void run() {
            if (live != mine) return; mine.setText(((GameActivity) a).menuLine()); mine.setVisibility(View.VISIBLE); mine.postDelayed(this, 1000); } }.run(); }
    }
    private static void smooth(Activity a, ScrollView s) { s.setVerticalScrollBarEnabled(false); s.setVerticalFadingEdgeEnabled(true); s.setFadingEdgeLength(dp(a, 16)); s.setFocusable(false); }
    // the tabs as the page asks: colours at once, the mark sliding to the chosen one
    private static void light(boolean slide) {
        Activity a = act; String up = parent(page), top = up == null ? page : up; View to = null;
        for (String[] tb : TABS) {
            LinearLayout r = rail.findViewWithTag("tab:" + tb[0]); boolean on = tb[0].equals(top); if (on) to = r;
            ((MenuArt) r.getChildAt(0)).to(on, on ? accent(a) : SUB, false); TextView n = (TextView) r.getChildAt(1); n.setTextColor(on ? TEXT : SUB); n.setTypeface(on ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
            String s = t(a, tb[1]); if (!s.contentEquals(n.getText())) n.setText(s); r.setSelected(on);   // (the language may have changed)
        }
        final View at = to; if (at == null) return;
        Runnable set = () -> { if (mark == null) return; high(mark, at.getHeight()); mark.setVisibility(View.VISIBLE); mark.animate().cancel();
            if (slide && moves()) mark.animate().translationY(at.getTop()).setDuration(PAGE_IN_MS).setInterpolator(EASE).start(); else mark.setTranslationY(at.getTop());
            at.requestRectangleOnScreen(new android.graphics.Rect(0, 0, at.getWidth(), at.getHeight()), !slide); };
        if (at.getHeight() > 0) set.run(); else before(rail, set);
    }
    // a controller in the menu: the D-pad or stick and A as on any Android page, L and R from tab to tab, B back from a page to its tab, then out
    private static void toTab(String p) { if (scroll == null) return; say(""); capture = null; if (p.equals(page) && openRow == null && scroll.getScrollY() > 0) { scroll.smoothScrollTo(0, 0); return; } openRow = null; go(p); View v = rail.findViewWithTag("tab:" + p); if (v != null) v.requestFocus(); }
    private static boolean navKey(int kc, KeyEvent e) {
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN; String up = parent(page);
        if (kc == KeyEvent.KEYCODE_BUTTON_L1 || kc == KeyEvent.KEYCODE_BUTTON_R1) {
            if (down && e.getRepeatCount() == 0 && ask == null) {
                String top = up != null ? up : page; int i = 0; while (i < TABS.length && !TABS[i][0].equals(top)) i++;
                toTab(TABS[(i + (kc == KeyEvent.KEYCODE_BUTTON_L1 ? TABS.length - 1 : 1)) % TABS.length][0]);
            }
            return true;
        }
        if (kc == KeyEvent.KEYCODE_BACK && (ask != null || openRow != null || up != null)) {
            if (!down) { if (ask != null) answered(); else if (openRow != null) { openRow = null; redraw(); } else toTab(up); }
            return true;
        }
        return false;
    }
    @SuppressWarnings("deprecation")
    private static void hideBars(Window w) {   // the game stays full screen behind the panel (Immersive.java's flags on the panel's own window)
        w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }
    private static void say(String s) {   // the status line (in place of toasts over the game)
        if (status == null || dlg == null) return;
        if (!s.isEmpty()) status.setText(s); strip(status, !s.isEmpty());
    }
    // Settings changed this time that apply from the next start: a strip at the foot of every page with Restart now (players closed and opened the app by hand, or
    //   thought the setting did nothing). Only over the game (the panel over the setup screen has no game to restart)
    private static void foot(Activity a) {
        if (restart == null) return;
        if (RESTART.isEmpty() || !(a instanceof GameActivity) || page.equals("remap") || page.equals("cheatadd")) strip(restart, false); else strip(restart, true);
    }

    // ---------- a page ----------
    private static final List<LinearLayout> rows = new ArrayList<>(); private static final List<Object[]> parts = new ArrayList<>();   // the made page's rows; what of them comes or goes: { view, name, stays }
    private static final Map<String, Integer> partHeight = new HashMap<>();   // (its full height, by name)
    private static String shownOpen, closeRow;   // the row whose choices are on the screen, and one whose choices are closing
    private static void fresh(Activity a) {
        body = new LinearLayout(a); body.setOrientation(LinearLayout.VERTICAL); body.setPadding(dp(a, 8), dp(a, 4), dp(a, 18), dp(a, 22)); rows.clear(); parts.clear(); opened = null; section(a);
    }
    // the page, made and measured, not shown yet
    private static void compose(Activity a) {
        String p = page, up = parent(p); fresh(a); GameSettings.reading(true); try {
        if (up != null) for (String[] tb : TABS) if (tb[0].equals(up)) {
            TextView b = text(a, "‹  " + t(a, tb[1]), 14, accent(a), true); b.setPadding(dp(a, 10), dp(a, 8), dp(a, 16), dp(a, 8)); touchable(a, b, 10); b.setTag("up");
            b.setOnClickListener(v -> toTab(up)); body.addView(b, new LinearLayout.LayoutParams(-2, -2)); }
        switch (p) {
            case "game": game(a); break;
            case "advanced": advanced(a); break;
            case "display": display(a); break;
            case "perf": perf(a); break;
            case "controls": controls(a); break;
            case "remap": remap(a); break;
            case "mods": mods(a); break;
            case "order": order(a); break;
            case "cheats": cheats(a); break;
            case "cheatadd": cheatAdd(a); break;
            case "saves": saves(a); break;
            case "backups": backups(a); break;
            case "files": files(a); break;
            case "online": online(a); break;
            case "driver": driver(a); break;
            case "about": about(a); break;
            default: system(a);
        } } finally { GameSettings.reading(false); }
        measure(false);
    }
    // first with everything that comes or goes at its full height, then as the page ends up
    private static void measure(boolean asIs) {
        int w = scroll.getWidth() > 0 ? scroll.getWidth() : pageWidth;
        for (int i = asIs ? 1 : 0; i < 2; i++) {
            body.measure(View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
            if (i == 0) { partHeight.clear(); boolean any = false; for (Object[] p : parts) { partHeight.put((String) p[1], ((View) p[0]).getMeasuredHeight()); if (!(boolean) p[2]) { any = true; ((View) p[0]).setVisibility(View.GONE); } } if (!any) i++; }
        }
        body.layout(0, 0, w, body.getMeasuredHeight());
    }
    private static void put() {
        View was = scroll.getChildAt(0); if (was != body) { scroll.removeAllViews(); scroll.addView(body, new FrameLayout.LayoutParams(-1, -2)); }
        shownOpen = openRow; closeRow = null; shownRows.clear(); shownRows.addAll(rows); shownParts.clear(); shownParts.addAll(parts);
    }
    private static final List<LinearLayout> shownRows = new ArrayList<>(); private static final List<Object[]> shownParts = new ArrayList<>();
    private static void focusPage() { View f = parent(page) != null ? body.getChildAt(0) : rail.findViewWithTag("tab:" + page); if (f != null) f.requestFocus(); }   // (with a controller; a touch leaves no focus)
    private static void still() {   // whatever was moving is where it was going
        if (moving != null) { moving.cancel(); moving = null; } scroll.animate().cancel(); scroll.setAlpha(1); scroll.setTranslationX(0); scroll.setTranslationY(0);
    }
    private static android.animation.ValueAnimator moving;
    private static void go(String p) {
        Activity a = act; if (a == null || scroll == null) return; if (ask != null) answered();
        if (p.equals(page)) { redraw(); return; }
        String from = page; page = p; float seen = scroll.getAlpha(); still(); if (tap()) { tick(scroll); tapped = null; }
        shownOpen = closeRow = null; compose(a); light(true); foot(a);
        // to a page inside the tab: from the right, and back from the left; to another tab: up a little
        int x = from.equals(parent(p)) ? 1 : p.equals(parent(from)) ? -1 : 0;
        if (!moves() || dlg == null || !dlg.isShowing()) { put(); scroll.scrollTo(0, 0); focusPage(); return; }
        scroll.setAlpha(seen); final View made = body;
        scroll.animate().alpha(0).setDuration(PAGE_OUT_MS).setInterpolator(LEAVE).withLayer().withEndAction(() -> {
            if (scroll == null || body != made) return; put(); scroll.scrollTo(0, 0); focusPage();
            scroll.setTranslationX(x * dp(a, 28)); scroll.setTranslationY(x == 0 ? dp(a, 14) : 0);
            scroll.animate().alpha(1).translationX(0).translationY(0).setDuration(PAGE_IN_MS).setInterpolator(EASE).withLayer().start();
        }).start();
    }
    private static int topOf(View v) { int y = 0; for (View x = v; x != null && x != body && x.getParent() instanceof View; x = (View) x.getParent()) y += x.getTop(); return y; }
    private static MenuArt switchOf(LinearLayout row) {
        View t = row.getChildCount() == 0 ? null : row.getChildAt(0);
        if (t instanceof LinearLayout) for (int i = 0; i < ((LinearLayout) t).getChildCount(); i++) { View v = ((LinearLayout) t).getChildAt(i); if (v instanceof MenuArt && ((MenuArt) v).isSwitch()) return (MenuArt) v; }
        return null;
    }
    // The same page with what changed: made anew and put in the old one's place, the row that was pressed staying where it is on the screen, with a controller the
    //   same row chosen. A row's choices open or close, rows that grew, shrank or came do so evenly, a switch glides over
    private static void redraw() {
        Activity a = act; if (a == null || scroll == null) return;
        boolean onScreen = scroll.getChildAt(0) == body, tap = tap(); if (tap) tick(scroll);
        if (!onScreen) { still(); compose(a); put(); foot(a); return; }   // (a page on its way in)
        View f = body.findFocus(); Object at = f == null ? null : f.getTag(); int y = scroll.getScrollY();
        Map<String, int[]> old = new HashMap<>(); Map<String, Float> glide = new HashMap<>(); Map<String, Integer> had = new HashMap<>(), side = new HashMap<>();
        for (LinearLayout r : shownRows) if (r.getParent() != null && nameOf(r.getTag()) != null) { old.putIfAbsent(nameOf(r.getTag()), new int[] { topOf(r), r.getHeight() }); MenuArt s = switchOf(r); if (s != null) glide.putIfAbsent(nameOf(r.getTag()), s.at()); }
        for (Object[] p : shownParts) if (((View) p[0]).getVisibility() == View.VISIBLE) had.put((String) p[1], ((View) p[0]).getHeight());
        sides(body, side, false); final View was = body; still();
        closeRow = moves() && shownOpen != null && !shownOpen.equals(openRow) ? shownOpen : null;
        compose(a); foot(a); sides(body, side, true);
        int h = scroll.getHeight(), end = body.getMeasuredHeight(); LinearLayout keep = null; String name = page.equals("order") ? null : tap ? rowOf(was, (String) tapped) : at instanceof String ? rowOf(was, (String) at) : null;
        for (LinearLayout r : rows) if (name != null && name.equals(nameOf(r.getTag())) && old.containsKey(name)) { keep = r; break; }
        int keepEnd = keep == null ? 0 : topOf(keep), openTop = opened == null ? 0 : topOf(opened), openEnd = opened == null ? 0 : openTop + opened.getHeight();
        // what moves: { view, from, to, fades }; a height of its own only while it does
        List<Object[]> mv = new ArrayList<>(); Set<View> in = new HashSet<>(); int fresh = 0; for (LinearLayout r : rows) if (nameOf(r.getTag()) != null && !old.containsKey(nameOf(r.getTag()))) fresh++;
        if (moves()) {
            for (Object[] p : parts) { View v = (View) p[0]; boolean stays = (boolean) p[2]; int full = partHeight.getOrDefault((String) p[1], 0), from = had.getOrDefault((String) p[1], stays ? 0 : full), to = stays ? full : 0;
                if (from != to) { mv.add(new Object[] { v, from, to, true }); for (View q = v; q != body && q.getParent() instanceof View; q = (View) q.getParent()) in.add(q); } }
            for (LinearLayout r : rows) if (nameOf(r.getTag()) != null && !in.contains(r)) { int[] o = old.get(nameOf(r.getTag())); if (o == null && fresh > rows.size() / 2) continue;
                int from = o == null ? 0 : o[1], to = r.getHeight(); if (from != to) mv.add(new Object[] { r, from, to, o == null }); }
            for (Object[] m : mv) { View v = (View) m[0]; v.setVisibility(View.VISIBLE); high(v, (int) m[1]); if ((boolean) m[3]) v.setAlpha((int) m[2] > (int) m[1] ? 0 : 1); }
            if (!mv.isEmpty()) measure(true);
            for (LinearLayout r : rows) { Float g = glide.get(nameOf(r.getTag())); MenuArt s = g == null ? null : switchOf(r); if (s != null) s.from(g); }
        }
        int y0 = y, y1 = y; if (keep != null) { y0 = y + topOf(keep) - old.get(name)[0]; y1 = y0 + keepEnd - topOf(keep); }
        if (opened != null) { if (openEnd > y1 + h - dp(a, 14)) y1 = openEnd - h + dp(a, 14); if (openTop - dp(a, 10) < y1) y1 = openTop - dp(a, 10); }
        y1 = Math.max(0, Math.min(y1, end - h)); y0 = Math.max(0, y0); final int s0 = y0, s1 = y1;
        // the order of the mods: a row moved up or down goes there
        if (moves() && page.equals("order")) for (LinearLayout r : rows) { int[] o = old.get(nameOf(r.getTag())); int now = topOf(r); if (o != null && o[0] != now) { r.setTranslationY(o[0] - now); r.animate().translationY(0).setDuration(ROW_MS).setInterpolator(EASE).start(); } }
        put(); scroll.scrollTo(0, s0);
        if (at instanceof String) { View v = body.findViewWithTag(at); if (v == null || !v.isShown() && mv.isEmpty()) v = body.findViewWithTag(((String) at).split("\n")[0]); if (v != null) v.requestFocus(); }
        final Object press = tap && (opened == null || !opened.getTag().equals(tapped)) ? tapped : null; tapped = null; final float px = tapX, py = tapY;
        before(scroll, () -> { if (scroll == null) return; if (mv.isEmpty()) scroll.scrollTo(0, s1); else if (moving != null) scroll.scrollTo(0, s0);
            View v = press == null ? null : body.findViewWithTag(press); if (v == null || !v.isShown()) return;   // (the press seen on the row that took the pressed one's place)
            int[] l = new int[2]; v.getLocationOnScreen(l); v.drawableHotspotChanged(px - l[0], py - l[1]); v.setPressed(true); v.setPressed(false); });
        if (mv.isEmpty()) return;
        android.animation.ValueAnimator m = android.animation.ValueAnimator.ofFloat(0, 1).setDuration(ROW_MS); m.setInterpolator(EASE); moving = m; final int[] by = { s0 };
        m.addUpdateListener(x -> {
            if (moving != m || scroll == null) return; float g = (float) x.getAnimatedValue(); boolean done = x.getAnimatedFraction() >= 1;
            for (Object[] q : mv) { View v = (View) q[0]; int from = (int) q[1], to = (int) q[2];
                if (done) { if (to == 0) v.setVisibility(View.GONE); high(v, -2); v.setAlpha(1); }
                else { high(v, between(from, to, g)); if ((boolean) q[3]) v.setAlpha(to > from ? g : 1 - g); } }
            if (held) by[0] = -1;   // (a finger on the page scrolls it itself)
            if (by[0] >= 0) { int to = between(s0, s1, g); if (done) before(scroll, () -> { if (scroll != null) scroll.scrollTo(0, s1); }); else scroll.scrollTo(0, to); }
            if (done) moving = null;
        });
        m.start();
    }
    private static String rowOf(View page, String tag) {   // the row a pressed thing is in, by its name
        View v = page.findViewWithTag(tag); while (v != null && !shownRows.contains(v)) v = v.getParent() instanceof View ? (View) v.getParent() : null;
        return nameOf(v != null && v.getTag() instanceof String ? v.getTag() : tag.split("\n")[0]);
    }
    private static String nameOf(Object tag) { return !(tag instanceof String) ? null : page.equals("order") ? ((String) tag).replaceFirst("^\\d+\\. ", "") : (String) tag; }   // (in the mods' order the name has its place before it)
    // where a line that scrolls sideways (the modes) was
    private static void sides(View v, Map<String, Integer> at, boolean set) {
        if (v instanceof HorizontalScrollView && v.getTag() instanceof String) { Integer x = at.get(v.getTag()); if (!set) at.put((String) v.getTag(), v.getScrollX()); else if (x != null) before(scroll, () -> v.scrollTo(x, 0)); return; }
        if (v instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) v).getChildCount(); i++) sides(((ViewGroup) v).getChildAt(i), at, set);
    }

    // ---------- building blocks ----------
    // A page is headings over rounded blocks of rows, a hairline between the rows: the name at the left, the value at the right, what it does under it. A row with
    //   choices opens them in place, On / Off is a switch, a note belongs to the row above it
    private static void section(Activity a) { block = last = null; }   // the next row starts a new block
    private static void heading(Activity a, String s) {
        section(a);
        TextView h = text(a, s, 13, accent(a), true); h.setPadding(dp(a, 14), dp(a, 6), 0, dp(a, 6)); if (android.os.Build.VERSION.SDK_INT >= 28) h.setAccessibilityHeading(true); body.addView(h);
    }
    private static void flow(View v) {   // a view of its own between the blocks (a line of buttons)
        block = last = null; LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2); lp.bottomMargin = dp(act, 12); body.addView(v, lp);
    }
    // pressed: a ripple from the finger; focused, with a controller: a frame in the game's colour
    private static void touchable(Activity a, View v, float r) {
        android.graphics.drawable.StateListDrawable st = new android.graphics.drawable.StateListDrawable();
        st.addState(new int[] { android.R.attr.state_focused }, round(0x14FFFFFF, dp(a, r), dp(a, 2), accent(a))); st.addState(new int[0], new ColorDrawable(Color.TRANSPARENT));
        v.setForeground(new android.graphics.drawable.RippleDrawable(android.content.res.ColorStateList.valueOf(0x18FFFFFF), st, round(Color.WHITE, dp(a, r), 0, 0)));
    }
    private static void springy(View v) {   // a button gives a little under the finger
        android.animation.StateListAnimator s = new android.animation.StateListAnimator();
        for (int i = 0; i < 2; i++) { float k = i == 0 ? 0.96f : 1; android.animation.ObjectAnimator o = android.animation.ObjectAnimator.ofPropertyValuesHolder(v, android.animation.PropertyValuesHolder.ofFloat(View.SCALE_X, k), android.animation.PropertyValuesHolder.ofFloat(View.SCALE_Y, k));
            o.setDuration(i == 0 ? 70 : 170); o.setInterpolator(EASE); s.addState(i == 0 ? new int[] { android.R.attr.state_pressed } : new int[0], o); }
        v.setStateListAnimator(s);
    }
    private static LinearLayout card(Activity a) {   // a row in the block
        if (block == null) {
            block = new LinearLayout(a); block.setOrientation(LinearLayout.VERTICAL); block.setBackground(round(CARD, dp(a, 16), 1, CARD_LINE)); block.setClipToOutline(true);
            GradientDrawable ln = new GradientDrawable(); ln.setColor(CARD_LINE); ln.setSize(0, Math.max(1, dp(a, 1)));
            block.setDividerDrawable(new android.graphics.drawable.InsetDrawable(ln, dp(a, 16), 0, dp(a, 16), 0)); block.setShowDividers(LinearLayout.SHOW_DIVIDER_MIDDLE);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2); lp.bottomMargin = dp(a, 12); body.addView(block, lp);
        }
        LinearLayout c = new LinearLayout(a); c.setOrientation(LinearLayout.VERTICAL); c.setPadding(dp(a, 16), dp(a, 11), dp(a, 16), dp(a, 11)); touchable(a, c, 14);
        block.addView(c, new LinearLayout.LayoutParams(-1, -2)); rows.add(c); last = c; return c;
    }
    private static TextView under(Activity a, LinearLayout c, String s) {   // the small text under a row's name
        TextView n = text(a, s, 13, SUB, false); n.setPadding(0, dp(a, 3), 0, 0); c.addView(n); return n;
    }
    // "High: TV mode, 1080p" under the value High: without the name the row already shows
    private static String bare(String label, String d) {
        if (d.equals(label)) return ""; if (!d.startsWith(label)) return d;
        String r = d.substring(label.length()).trim(); if (!r.startsWith(":") && !r.startsWith("：")) return d;
        r = r.substring(1).trim(); return r.isEmpty() ? "" : r.substring(0, 1).toUpperCase(java.util.Locale.ROOT) + r.substring(1);
    }
    private static LinearLayout titleRow(Activity a, LinearLayout c, String title, String tag) {
        LinearLayout r = new LinearLayout(a); r.setGravity(Gravity.CENTER_VERTICAL);
        r.addView(text(a, title, 15, TEXT, true), new LinearLayout.LayoutParams(0, -2, 1));
        if (tag != null && !tag.isEmpty()) { TextView tg = text(a, tag, 11, accent(a), true);   // (no tag: no empty pill, the den card outside a lobby)
            tg.setBackground(round(0, dp(a, 10), dp(a, 1), accent(a))); tg.setPadding(dp(a, 8), dp(a, 2), dp(a, 8), dp(a, 2)); r.addView(tg); }
        c.setTag(title); c.addView(r); return r;
    }
    private static TextView pill(Activity a, String label, boolean on) {
        TextView p = text(a, label, 13, on ? Color.WHITE : SUB, true); p.setPadding(dp(a, 14), dp(a, 5), dp(a, 14), dp(a, 5));
        p.setBackground(on ? round(accent(a), dp(a, 14), 0, 0) : round(CHIP, dp(a, 14), 1, CARD_LINE)); return p;
    }
    // a choice: { value, name, what it does }. Off and On: a switch; more: the value at the right, a tap opens the choices under it. Applied at once when the engine
    //   can (nativeSetting), else the row says that it applies from the next start
    private static void choice(Activity a, String key, String title, String[][] opts) {
        String cur = GameSettings.get(a, key); String[] sel = opts[0]; for (String[] o : opts) if (o[0].equals(cur)) sel = o;
        final String[] now = sel; String off = t(a, "Off"), on = t(a, "On");
        LinearLayout c = card(a); LinearLayout row = titleRow(a, c, title, null);
        if (opts.length == 2 && (opts[0][1].equals(off) && opts[1][1].equals(on) || opts[0][1].equals(on) && opts[1][1].equals(off))) {
            String[] yes = opts[0][1].equals(on) ? opts[0] : opts[1], no = yes == opts[0] ? opts[1] : opts[0]; boolean is = now == yes;
            sw(a, row, is); String d = bare(on, yes.length > 2 ? yes[2] : ""); if (d.isEmpty() && no.length > 2) d = no[2]; if (!d.isEmpty()) under(a, c, d);
            c.setContentDescription(title + ", " + (is ? on : off)); c.setOnClickListener(v -> { set(a, key, is ? no[0] : yes[0]); redraw(); });
        } else {
            boolean open = key.equals(openRow), shut = key.equals(closeRow); TextView val = text(a, now[1], 14, VALUE, true); val.setPadding(dp(a, 12), 0, dp(a, 8), 0); row.addView(val); arrow(a, row, open, key);
            c.setOnClickListener(v -> { openRow = open ? null : key; redraw(); }); c.setContentDescription(title + ", " + now[1]);
            if (!open || !key.equals(shownOpen) && moves()) { String d = bare(now[1], now.length > 2 ? now[2] : ""); if (!d.isEmpty()) { TextView n = under(a, c, d); n.setMaxLines(2); n.setEllipsize(android.text.TextUtils.TruncateAt.END); parts.add(new Object[] { n, key + "/what", !open }); } }   // (in full with the choices)
            if (open || shut) { if (open) opened = c; LinearLayout ls = new LinearLayout(a); ls.setOrientation(LinearLayout.VERTICAL); ls.setPadding(0, dp(a, 6), 0, 0); c.addView(ls, new LinearLayout.LayoutParams(-1, -2)); parts.add(new Object[] { ls, key + "/list", open });
              for (String[] o : opts) {
                boolean is = o == now; LinearLayout l = new LinearLayout(a); l.setGravity(Gravity.CENTER_VERTICAL); l.setPadding(dp(a, 6), dp(a, 9), dp(a, 8), dp(a, 9)); l.setTag(title + "\n" + o[1]);
                l.addView(new MenuArt(a, MenuArt.RADIO, is ? accent(a) : SUB, is), new LinearLayout.LayoutParams(dp(a, 22), dp(a, 22)));
                LinearLayout tx = new LinearLayout(a); tx.setOrientation(LinearLayout.VERTICAL); tx.setPadding(dp(a, 12), 0, 0, 0); tx.addView(text(a, o[1], 14, TEXT, is));
                String d = bare(o[1], o.length > 2 ? o[2] : ""); if (!d.isEmpty()) tx.addView(text(a, d, 12.5f, SUB, false)); l.addView(tx, new LinearLayout.LayoutParams(0, -2, 1));
                l.setBackground(is ? round((accent(a) & 0x00FFFFFF) | 0x20000000, dp(a, 12), 0, 0) : null); touchable(a, l, 12);
                if (open) l.setOnClickListener(v -> { openRow = null; if (!o[0].equals(GameSettings.get(a, key))) set(a, key, o[0]); redraw(); });
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2); lp.topMargin = dp(a, 2); ls.addView(l, lp);
            } }
        }
        if (RESTART.contains(key)) under(a, c, t(a, "Applies next start")).setTextColor(WARN);
    }
    private static void arrow(Activity a, LinearLayout row, boolean open, String name) {   // turns over as the row opens and closes
        TextView v = go(a, row); v.setRotation(open ? -90 : 90); boolean was = name.equals(shownOpen); if (was == open || !moves() || !open && !name.equals(closeRow)) return;
        v.setRotation(was ? -90 : 90); before(v, () -> v.animate().rotation(open ? -90 : 90).setDuration(ROW_MS).setInterpolator(EASE).start());
    }
    private static TextView go(Activity a, LinearLayout row) {   // the › at a row's end
        TextView ar = text(a, "›", 20, SUB, false); ar.setIncludeFontPadding(false); ar.setGravity(Gravity.CENTER); row.addView(ar, new LinearLayout.LayoutParams(dp(a, 20), dp(a, 20))); return ar;
    }
    private static void sw(Activity a, LinearLayout row, boolean on) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(a, 40), dp(a, 23)); lp.leftMargin = dp(a, 12); row.addView(new MenuArt(a, MenuArt.SWITCH, accent(a), on), lp);
    }
    private static void toggle(Activity a, String title, String sub, boolean on, Runnable flip) {   // a switch that is not a setting (Turbo)
        LinearLayout c = card(a); sw(a, titleRow(a, c, title, null), on); under(a, c, sub); c.setContentDescription(title + ", " + (on ? t(a, "On") : t(a, "Off"))); c.setOnClickListener(v -> flip.run());
    }
    // a helper with a long explanation: folded to its name; open, how it works and its button
    private static void fold(Activity a, String title, String value, String how, String label, Runnable r) {
        boolean open = title.equals(openRow), shut = title.equals(closeRow); LinearLayout c = card(a); LinearLayout row = titleRow(a, c, title, null);
        if (!value.isEmpty()) { TextView v = text(a, value, 14, VALUE, true); v.setPadding(dp(a, 12), 0, dp(a, 8), 0); row.addView(v); }
        arrow(a, row, open, title); c.setOnClickListener(v -> { openRow = open ? null : title; redraw(); });
        if (open || shut) { if (open) opened = c; LinearLayout in = new LinearLayout(a); in.setOrientation(LinearLayout.VERTICAL); c.addView(in, new LinearLayout.LayoutParams(-1, -2)); parts.add(new Object[] { in, title + "/list", open });
            under(a, in, how); LinearLayout l = new LinearLayout(a); in.addView(l); button(a, l, label, true, r); }
    }
    // the Game page's first row: big buttons with a drawing
    private static LinearLayout tiles(Activity a) {
        LinearLayout l = new LinearLayout(a); section(a); LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2); lp.topMargin = dp(a, 4); lp.bottomMargin = dp(a, 12); body.addView(l, lp); return l;
    }
    private static void tile(Activity a, LinearLayout l, String icon, String label, Runnable r) {
        LinearLayout c = new LinearLayout(a); c.setOrientation(LinearLayout.VERTICAL); c.setGravity(Gravity.CENTER_HORIZONTAL); c.setPadding(dp(a, 4), dp(a, 12), dp(a, 4), dp(a, 10));
        c.setBackground(round(CARD, dp(a, 16), 1, CARD_LINE)); touchable(a, c, 16); springy(c); c.setTag(label);
        boolean first = l.getChildCount() == 0; c.addView(new MenuArt(a, icon, first ? accent(a) : TEXT, false), new LinearLayout.LayoutParams(dp(a, 24), dp(a, 24)));
        TextView n = text(a, label, 12, TEXT, true); n.setGravity(Gravity.CENTER); n.setPadding(0, dp(a, 6), 0, 0); n.setMaxLines(2); c.addView(n); c.setOnClickListener(v -> r.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -1, 1); if (!first) lp.leftMargin = dp(a, 8); l.addView(c, lp);
    }
    // the modes (Preset.java): one tap writes a mode's settings together; Custom once any of them was changed by hand
    private static void presets(Activity a) {
        if (!Preset.offered(a)) return;
        String cur = Preset.current(a); boolean later = false; for (String[] s : Preset.settings(a, Preset.GRAPHICS)) later |= RESTART.contains(s[0]);
        LinearLayout c = card(a); titleRow(a, c, t(a, "How the game runs"), later ? t(a, "Applies next start") : null);
        HorizontalScrollView hs = new HorizontalScrollView(a); hs.setHorizontalScrollBarEnabled(false); hs.setTag("modes"); hs.setHorizontalFadingEdgeEnabled(true); hs.setFadingEdgeLength(dp(a, 20)); hs.setFocusable(false);
        LinearLayout chips = new LinearLayout(a); chips.setPadding(0, dp(a, 10), 0, dp(a, 6)); hs.addView(chips); c.addView(hs);
        String[] ms = Preset.modes(a); String rec = Preset.recommended(a);
        for (int i = 0; i <= ms.length; i++) {
            final String m = i < ms.length ? ms[i] : Preset.CUSTOM; boolean on = m.equals(cur); if (i == ms.length && !on) break;   // (Custom: shown only while it is so)
            TextView ch = text(a, Preset.name(a, m), 14, on ? Color.WHITE : TEXT, on); ch.setPadding(dp(a, 13), dp(a, 8), dp(a, 13), dp(a, 8)); touchable(a, ch, 18); springy(ch); ch.setTag(m);
            ch.setBackground(on ? round(accent(a), dp(a, 18), 0, 0) : round(CHIP, dp(a, 18), 1, CARD_LINE));
            if (i < ms.length) ch.setOnClickListener(v -> { if (!m.equals(Preset.current(a))) { Preset.apply(a, m, (k, x) -> set(a, k, x)); RESTART.add("DM_GRAPHICS"); } redraw(); });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2); lp.rightMargin = dp(a, 8); chips.addView(ch, lp);
            if (on) before(hs, () -> hs.requestChildRectangleOnScreen(chips, new android.graphics.Rect(ch.getLeft() - dp(a, 24), 0, ch.getRight() + dp(a, 24), ch.getHeight()), true));
        }
        under(a, c, Preset.describe(a, cur) + (cur.equals(rec) ? " (" + t(a, "Recommended") + ")" : ""));
    }
    private static void action(Activity a, String title, String sub, Runnable r) {
        LinearLayout c = card(a); LinearLayout row = titleRow(a, c, title, null);
        go(a, row);
        if (sub != null && !sub.isEmpty()) { TextView s = text(a, sub, 13, SUB, false); s.setPadding(0, dp(a, 4), 0, 0); c.addView(s); }
        c.setOnClickListener(v -> r.run());
    }
    private static void slider(Activity a, String title, String key, int min, int max, int def, java.util.function.IntFunction<String> fmt) {
        slider(a, title, key, min, max, def, fmt, String::valueOf, s -> { try { return Integer.parseInt(s); } catch (NumberFormatException e) { return def; } });
    }
    // a slider whose positions map to the stored values (store) and back (load): the 3D render scale keeps its fractions ("0.80") and Auto ("")
    private static void slider(Activity a, String title, String key, int min, int max, int def, java.util.function.IntFunction<String> fmt,
                               java.util.function.IntFunction<String> store, java.util.function.ToIntFunction<String> load) {
        LinearLayout c = card(a); LinearLayout row = titleRow(a, c, title, null);
        int v = load.applyAsInt(GameSettings.get(a, key));
        v = Math.max(min, Math.min(max, v));
        TextView val = text(a, fmt.apply(v), 14, 0xFFF2F2F5, true); row.addView(val);
        SeekBar sb = new SeekBar(a); sb.setMax(max - min); sb.setProgress(v - min); sb.setPadding(dp(a, 10), dp(a, 10), dp(a, 10), dp(a, 4));
        // neutral, not the game's accent all over (a purple bar and knob on Paldea were too much): a thin rounded grey track, the filled part near-white, a white knob with a soft ring
        android.graphics.drawable.GradientDrawable track = new android.graphics.drawable.GradientDrawable(); track.setColor(0x33FFFFFF); track.setCornerRadius(dp(a, 3)); track.setSize(0, dp(a, 4));
        android.graphics.drawable.GradientDrawable fill = new android.graphics.drawable.GradientDrawable(); fill.setColor(0xFFE6E6EB); fill.setCornerRadius(dp(a, 3)); fill.setSize(0, dp(a, 4));
        android.graphics.drawable.LayerDrawable bar = new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[] { track,
            new android.graphics.drawable.ClipDrawable(fill, android.view.Gravity.START, android.graphics.drawable.ClipDrawable.HORIZONTAL) });
        bar.setId(0, android.R.id.background); bar.setId(1, android.R.id.progress);
        bar.setLayerHeight(0, dp(a, 4)); bar.setLayerHeight(1, dp(a, 4)); bar.setLayerGravity(0, android.view.Gravity.CENTER_VERTICAL); bar.setLayerGravity(1, android.view.Gravity.CENTER_VERTICAL);
        sb.setProgressDrawable(bar); sb.setMinHeight(dp(a, 4)); sb.setMaxHeight(dp(a, 4));
        android.graphics.drawable.GradientDrawable knob = new android.graphics.drawable.GradientDrawable(); knob.setShape(android.graphics.drawable.GradientDrawable.OVAL);
        knob.setColor(0xFFFFFFFF); knob.setStroke(dp(a, 3), 0x40FFFFFF); knob.setSize(dp(a, 20), dp(a, 20));
        sb.setThumb(knob); sb.setThumbOffset(dp(a, 10)); sb.setSplitTrack(false); sb.setBackground(null);
        final int[] wrote = { v }, now = { v }; final long[] at = { 0 }; final boolean[] drag = { false };
        final Runnable write = () -> { if (now[0] == wrote[0]) return; wrote[0] = now[0]; at[0] = SystemClock.uptimeMillis(); set(a, key, store.apply(now[0])); foot(a); };
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {   // (written a few times a second while the finger moves, and where it stops)
            public void onProgressChanged(SeekBar b, int p, boolean user) { val.setText(fmt.apply(p + min)); if (!user) return; now[0] = p + min; if (!drag[0] || SystemClock.uptimeMillis() - at[0] >= 80) write.run(); }
            public void onStartTrackingTouch(SeekBar b) { drag[0] = true; }
            public void onStopTrackingTouch(SeekBar b) { drag[0] = false; write.run(); }
        });
        touchable(a, sb, 10); sb.setTag(title + "\nbar"); c.setForeground(null); c.addView(sb);
    }
    private static void note(Activity a, String s) {
        if (last != null) { under(a, last, s); return; }
        TextView n = text(a, s, 13, SUB, false); n.setPadding(dp(a, 14), dp(a, 2), dp(a, 6), dp(a, 10)); body.addView(n);
    }
    private static TextView button(Activity a, LinearLayout parent, String label, boolean primary, Runnable r) {
        TextView b = text(a, label, 14, primary ? Color.WHITE : TEXT, true); b.setGravity(Gravity.CENTER); b.setPadding(dp(a, 16), dp(a, 9), dp(a, 16), dp(a, 9));
        b.setBackground(primary ? round(accent(a), dp(a, 18), 0, 0) : round(CHIP, dp(a, 18), 1, CARD_LINE)); touchable(a, b, 18); springy(b); b.setTag(label); b.setOnClickListener(v -> r.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2); lp.rightMargin = dp(a, 8); lp.topMargin = dp(a, 8); parent.addView(b, lp); return b;
    }
    private static EditText field(Activity a, LinearLayout parent, String hint) {
        EditText e = new EditText(a); e.setHint(hint); e.setSingleLine(); e.setTextColor(TEXT); e.setHintTextColor(SUB); e.setTextSize(15);
        e.setBackground(round(CHIP, dp(a, 12), 1, CARD_LINE)); e.setPadding(dp(a, 12), dp(a, 10), dp(a, 12), dp(a, 10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2); lp.topMargin = dp(a, 8); parent.addView(e, lp); return e;
    }

    static boolean set(Activity a, String key, String value) {   // false: from the next start
        String was = GameSettings.get(a, key);
        GameSettings.set(a, key, value);
        // the float-target choices: this menu's "1" is the player's On. An older version's menu wrote "1" for its only choice, which the engine takes out once per
        //   env.txt (android_main.c, mali_white.h mw_env_migrate) unless this marker is there
        if (key.startsWith("DM_VK_B10_")) GameSettings.set(a, "DM_MALI_ENV", "2");
        boolean now;
        if (a instanceof GameActivity && (key.equals("DM_FRAMEGEN") || key.equals("DM_FPS_TARGET"))) ((GameActivity) a).displayMode();
        if (a instanceof GameActivity && key.equals("DM_POWER")) ((GameActivity) a).lowSaver = false;   // (the player's choice over the low battery's)
        if (a instanceof GameActivity && key.equals("DM_GYRO")) ((GameActivity) a).gyro();
        if (key.equals("DM_SAVE_SHARED") && value.equals("1") && android.os.Build.VERSION.SDK_INT >= 30 && !android.os.Environment.isExternalStorageManager())   // (save_place needs it)
            try { a.startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, android.net.Uri.parse("package:" + a.getPackageName()))); } catch (Exception e) { }   // (the sensor listened to only while it is on)   // (the screen's rate follows the pictures shown)
        if (key.equals("DM_BUG_BUTTON")) { if (a instanceof GameActivity) BugRecorder.button(a); now = true; }
        else if (key.equals("DM_PERF_OVERLAY")) { if (a instanceof GameActivity) ((GameActivity) a).perfOverlay(value.equals("on")); now = true; }
        else if (key.equals("DM_SUSTAINED")) { if (a instanceof GameActivity) ((GameActivity) a).sustained(); now = true; }
        else if (key.equals("DM_LANG")) now = true;
        else if (key.equals("DM_PLAY_FOR")) { if (a instanceof GameActivity) ((GameActivity) a).power().goal(); now = true; }   // (Power.java: the goal's end from now)
        else if (key.equals("DM_RUMBLE")) {   // (controller / phone: at once; off and back on: the game's motors, from the next start)
            now = !value.equals("off") && !was.equals("off");
            try { nativeSetting(key, value); } catch (UnsatisfiedLinkError e) { }   // (the touch buttons' click follows Rumble unless set apart: touch_ui.c)
        }
        else { try { now = nativeSetting(key, value); } catch (UnsatisfiedLinkError e) { now = false; } }
        // Widescreen (loader.c wide_patch): the camera is widened as the game loads, to this screen's own aspect (its long side over its short), so from the next
        //   start; to or from it, the picture's box changes at once but the camera only then
        if (key.equals("DM_ASPECT")) {
            if (value.equals("wide")) { android.util.DisplayMetrics dm = new android.util.DisplayMetrics(); a.getWindowManager().getDefaultDisplay().getRealMetrics(dm);
                int l = Math.max(dm.widthPixels, dm.heightPixels), s = Math.min(dm.widthPixels, dm.heightPixels);
                if (s > 0) GameSettings.set(a, "DM_WIDE_RATIO", String.format(java.util.Locale.ROOT, "%.4f", (double) l / s)); }
            if (value.equals("wide") || was.equals("wide")) now = false; }
        if (!now) RESTART.add(key);
        return now;
    }

    // "Now in effect" on the Performance page (android_main.c nativeInEffect): what Auto picked for this start, so a player sees what a setting changed
    private static String inEffect(Activity a) {
        String raw; try { raw = nativeInEffect(); } catch (UnsatisfiedLinkError e) { return null; }
        if (raw == null || raw.isEmpty()) return null;
        Map<String, String> v = new HashMap<>(); for (String l : raw.split("\n")) { int k = l.indexOf('='); if (k > 0) v.put(l.substring(0, k), l.substring(k + 1)); }
        List<String> out = new ArrayList<>(); String tier = v.getOrDefault("tier", "-1");
        if (tier.equals("0")) out.add(t(a, "quality tier: top")); else if (tier.equals("1")) out.add(t(a, "quality tier: middle")); else if (tier.equals("2")) out.add(t(a, "quality tier: low"));
        String r = v.getOrDefault("renderer", ""); if (r.equals("new")) out.add(t(a, "the new renderer")); else if (r.equals("older")) out.add(t(a, "the older engine"));
        String m = v.getOrDefault("mode", ""); if (m.equals("tv")) out.add(t(a, "TV mode (docked)")); else if (m.equals("handheld")) out.add(t(a, "handheld mode"));
        String fps = v.getOrDefault("fps", "30"), cap = v.getOrDefault("cap", "");
        out.add(v.getOrDefault("dyn", "0").equals("1") ? t(a, "up to %s fps", cap.isEmpty() ? fps : cap) : t(a, "%s fps", fps));
        if (v.getOrDefault("saver", "0").equals("1")) out.add(t(a, "Battery saver"));
        if (v.getOrDefault("heat", "0").equals("1")) out.add(t(a, "a lighter picture while the phone is hot"));
        return t(a, "Now in effect: %s", String.join(" · ", out));
    }
    // the performance calibration (android_main.c dm_calib_window, calib.h): calibrate.req starts it at the engine's next timing window; GameActivity shows the result
    private static void calibrate(Activity a) {
        android.os.PowerManager pm = a.getSystemService(android.os.PowerManager.class);   // (the phone's battery saver caps the clocks: measured under it, the phone would look slower than it is, Galar #458)
        if (pm != null && pm.isPowerSaveMode()) { android.widget.Toast.makeText(a, t(a, "Turn off the phone's battery saver first: it slows the phone, and the calibration would pick a lower quality than this phone needs."), android.widget.Toast.LENGTH_LONG).show(); return; }
        File d = GameSettings.dir(a); new File(d, "calibrate.done").delete();
        try (java.io.FileWriter w = new java.io.FileWriter(new File(d, "calibrate.req"))) { w.write("1"); } catch (IOException e) { }
        android.widget.Toast.makeText(a, t(a, "Calibrating: close the menu and play normally for about two minutes. The result shows when it's done."), android.widget.Toast.LENGTH_LONG).show();
    }
    private static String calibSub(Activity a) { return t(a, "Play normally for about two minutes: the game measures how this phone handles it (loading screens and a hot phone don't count) and picks the quality that holds 30 fps steadily, from the next start. With Graphics on Auto."); }

    // ---------- the pages ----------
    private static void display(Activity a) {
        heading(a, t(a, "Screen"));
        choice(a, "DM_ASPECT", t(a, "Picture"), new String[][] { { "", "16:9", t(a, "16:9, as the game is made") }, { "fill", t(a, "Fill"), t(a, "Fill the screen (stretched)") },
                                                                    { "20:9", "20:9", t(a, "20:9, for a widescreen mod") },
            { "wide", t(a, "Widescreen"), GameSettings.arceus(a) ? t(a, "Widescreen: the game's camera made as wide as your screen, nothing stretched; the HUD stays 16:9 in the middle") : t(a, "Widescreen: the game's camera made as wide as your screen, nothing stretched (Sword / Shield 1.3.2; the HUD is stretched)") } });
        // the picture's colour, graded in the upscaler's last shader (nvn_vk.c color_mode): live
        choice(a, "DM_COLOR", t(a, "Colour"), new String[][] { { "", t(a, "Natural"), t(a, "Natural: the colours as the game draws them") },
            { "vibrant", t(a, "Vibrant"), t(a, "Vibrant: muted colours lifted, a touch more contrast (less grey haze)") }, { "cinematic", t(a, "Cinematic"), t(a, "Cinematic: stronger contrast, a slightly warm tone") } });
        // HD textures: the player's own retexture mods (Mods), on Auto only on phones with the memory for them (GameSettings.profile, android_main.c mod_root);
        //   offered once such a mod is in the mods folder
        if (GameSettings.hasTexturePack(a)) {
            boolean hdAuto = GameSettings.profile(a)[9].equals("on");
            choice(a, "DM_HD_TEXTURES", t(a, "HD textures"), new String[][] {
                { "", t(a, "Auto"), hdAuto ? t(a, "Auto: on for this phone") : t(a, "Auto: off for this phone (HD texture mods need 12 GB of memory)") },
                { "on", t(a, "On"), t(a, "On: your HD texture mods load (more memory, slower area loads)") },
                { "off", t(a, "Off"), t(a, "Off: the game's own textures (your HD texture mods stay installed)") } });
        }
        heading(a, t(a, "Sharpness and edges"));
        String rec = GameSettings.profile(a)[6].equals("sgsr") ? "SGSR" : t(a, "Sharp");
        choice(a, "DM_SCALER", t(a, "Upscaling"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: this phone gets %s", rec) },
            { "sharp", t(a, "Sharp"), t(a, "Sharp: the picture upscaled with sharpening (lighter settings keep their detail)") },
            { "sgsr", "SGSR", t(a, "Snapdragon Game Super Resolution (Qualcomm's upscaler)") },
            { "fsr", "FSR", t(a, "AMD FidelityFX Super Resolution 1: edge-aware upscaling, then sharpening (Sharpness sets how much)") }, { "smooth", t(a, "Smooth"), t(a, "Smooth: a plain stretch") } });
        // Sharpness (DM_SCALER_SHARPNESS, nr_scale.c / nvn_vk.c scale_sharpness: 0 to 2, 0.7 the default): for Sharp and FSR, the upscalers that sharpen. Live.
        //   Positions 0..40 = 0 % to 200 % in steps of 5; stored "" at the default, else the fraction ("0.45")
        { String sc = GameSettings.get(a, "DM_SCALER"); boolean sharp = (sc.equals("sharp") || sc.equals("fsr") || (sc.isEmpty() && !rec.equals("SGSR"))) && GameSettings.get(a, "DM_SCALER_AA").isEmpty();
          if (sharp) { slider(a, t(a, "Sharpness"), "DM_SCALER_SHARPNESS", 0, 40, 14, v -> v == 14 ? t(a, "70 % (default)") : (v * 5) + " %",
                              v -> v == 14 ? "" : String.format(java.util.Locale.ROOT, "%.2f", v * 0.05),
                              st -> { try { return Math.max(0, Math.min(40, (int) Math.round(Double.parseDouble(st) * 20))); } catch (RuntimeException e) { return 14; } });
                       note(a, t(a, "How much the upscaler sharpens the picture. Lower: softer, less shimmer on edges and grass. Higher: crisper detail.")); } }
        // Edge smoothing (DM_SCALER_AA, scale.frag smooth_edges; nvn_vk.c / nr_scale.c scale_aa): FXAA-style, along each edge, for every picture; it takes the sharpening's
        //   place (the slider above hides). For players the shimmer of grass, fences and hair bothers (a player with strabismus, 12-16). Live
        choice(a, "DM_SCALER_AA", t(a, "Edge smoothing"), new String[][] { { "", t(a, "Off"), t(a, "Off: edges as the game draws them") },
            { "light", t(a, "Light"), t(a, "Light: jagged, shimmering edges softened a little") },
            { "strong", t(a, "Strong"), t(a, "Strong: the least shimmer on grass, fences and hair; the picture is softer") } });
        note(a, t(a, "Easier on the eyes if flickering edges bother you. While it is on, it takes the place of the sharpening."));
        // Steady picture (DM_STEADY, overlay/steady.frag; nvn_vk.c / nr_scale.c steady_*): a spot that swaps between two looks every frame is shown as their average, and
        //   the log notes where (for the bug behind it). Live
        choice(a, "DM_STEADY", t(a, "Steady picture"), new String[][] { { "", t(a, "Off"), t(a, "Off: every frame as the game draws it") }, { "on", t(a, "On"), t(a, "On: spots that flicker every frame are held steady") } });
        note(a, t(a, "For spots that flicker every frame (a shadow, a light or a texture that comes and goes): they are shown steady, and the log notes where they were, for bug reports. A little more work for the GPU."));
    }
    private static void perf(Activity a) {
        String[] p = GameSettings.profile(a);
        boolean galarMode = GameSettings.isShield(a) || "0100ABF008968000".equalsIgnoreCase(GameSettings.game(a)[0]);
        note(a, t(a, "This phone: %s", p[1]));
        presets(a);
        { String ie = inEffect(a); if (ie != null) note(a, ie); }
        if (Preset.offered(a) && a instanceof GameActivity) action(a, t(a, "Test this phone"), t(a, "About a minute and a half: runs each mode where you stand and measures the frame rate, late frames, power and heat, then says which one this phone holds. Walk around meanwhile. Your settings come back after it."), () -> {
            android.os.PowerManager pm = a.getSystemService(android.os.PowerManager.class);
            if (pm != null && pm.isPowerSaveMode()) { say(t(a, "Turn off the phone's battery saver first: it slows the phone.")); return; }
            if (dlg != null) dlg.dismiss(); if (!DeviceCheck.start((GameActivity) a)) android.widget.Toast.makeText(a, t(a, "Not possible with the older engine"), android.widget.Toast.LENGTH_LONG).show(); });
        heading(a, t(a, "Frame rate"));
        if (GameSettings.has60(a) && GameSettings.galar(a)) choice(a, "DM_FPS_TARGET", t(a, "Frame rate"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: 40 fps (30 on a screen without 120 Hz)") },
            { "30", "30 fps", t(a, "30 fps, as the game is made") },
            { "40", "40 fps", t(a, "40 fps, held steady; game speed stays right (needs a 120 Hz screen)") },
            { "dyn", "60 fps", t(a, "Up to 60 fps: 60 / 40 / 30 as the phone holds them; game speed stays right") } });   // (no fixed 60: it slowed the game on phones under 60)   // (no fixed 60: it slowed the game on phones under 60)
        else if (GameSettings.has60(a)) choice(a, "DM_FPS_TARGET", t(a, "Frame rate"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: this phone gets %s fps", p[5]) },
            { "30", "30 fps", t(a, "30 fps, as the game is made") }, { "60", "60 fps", GameSettings.paldea(a) ? t(a, "Up to 60 fps: smoother where the phone can, the game keeps its real speed")
                                                                                               : t(a, "60 fps: smoother; drops to 720p when needed to hold 60 (with Graphics on Auto or Adaptive)") },
            { "dyn", t(a, "Dynamic"), t(a, "Dynamic: 60 where the phone can, 30 where it cannot, at the full picture; game speed stays right") } });
        // Frame generation (nvn_vk.c, nvn_fgen.h): off unless the player turns it on, on any GPU; takes effect at once
        //   Lossless Scaling's (nvn_lsfg.h): offered once the player has imported their own Lossless.dll (its shaders, converted, in files/lsfg)
        String[][] fgc = { { "", t(a, "Off"), "" },
            { "on", t(a, "On"), t(a, "On: a picture is made between each two of the game's frames, so 30 fps moves like 60. Only while the game holds its own frame rate; your input shows a little later") },
            { "lsfg", "Lossless Scaling", t(a, "Lossless Scaling: the in-between picture made by your own copy of Lossless Scaling's frame generation (sharper motion, needs a faster GPU)") },
            { "zerofg", "ZeroFG", t(a, "ZeroFG: frame generation that comes with the app (no Lossless.dll needed); Vulkan 1.3 GPUs") } };
        // (ZeroFG, dm/third_party/zerofg: always offered; Lossless Scaling only once its DLL is imported. The list without it: Off, On, ZeroFG)
        String[][] fgz = { fgc[0], fgc[1], fgc[3] };
        if (GameSettings.frameGenDev(a)) {   // (locked off for now: android_main.c)
        choice(a, "DM_FRAMEGEN", t(a, "Frame generation (experimental)"), GameSettings.hasLsfg(a) ? fgc : fgz);
        { String fn = framegenNote(a); if (fn != null) note(a, fn); }   // (paused under 25 fps, or cut off for the GPU's time: said here, not only in the log)
        // the pictures a game frame, Lossless Scaling's and ZeroFG's (nr_fg.c nr_fg_pictures); Auto: as many as the display's rate divides evenly
            choice(a, "DM_LSFG_MULT", t(a, "Frame generation pictures"), new String[][] {
                { "", t(a, "Auto"), t(a, "Auto: as many as the screen's rate allows (a 30 fps game: 4x at 120 Hz, 3x at 90 Hz, 2x at 60 Hz)") },
                { "2", "2x", t(a, "2x: one picture between each two of the game's frames (30 fps moves like 60)") },
                { "3", "3x", t(a, "3x: two pictures between each two frames (like 90 fps; even on a 90 Hz screen only)") },
                { "4", "4x", t(a, "4x: three pictures between each two frames (like 120 fps; needs a 120 Hz screen and a fast GPU)") } });
        if (!GameSettings.hasLsfg(a)) {   // (the player's own copy: Lossless Scaling is a paid app, nothing of it comes with this one)
            note(a, t(a, "Own Lossless Scaling? Import its Lossless.dll (in the program's folder) to use its frame generation here."));
            LinearLayout lr = new LinearLayout(a); flow(lr);
            button(a, lr, t(a, "Import Lossless.dll"), false, () -> pick(a, Intent.ACTION_OPEN_DOCUMENT, null, REQ_LSFG)); } }
        if (GameSettings.galar(a)) {
            // 30 fps while nobody plays (android_main.c idle_frame, DM_IDLE_FPS): live
            choice(a, "DM_IDLE_FPS", t(a, "When nobody plays"), new String[][] { { "", t(a, "30 fps"), t(a, "30 fps after 2 minutes without a button or touch, your own frame rate again at the first input") },
                { "0", t(a, "No change"), t(a, "No change: always your own frame rate") } });
        }
        heading(a, t(a, "Picture"));
        // a slider (the user, 2026-11-19): the leftmost position Auto, then 35 % (Sword / Shield: budget GPUs such as the Adreno 610 / 613 or Mali-G52; Legends: Arceus
        //   from 50 %, as low as its own setting goes) to 100 % in steps of 5; stored as before ("" Auto, "0.85"), so env.txt and the engine are unchanged
        // Scarlet / Violet: only on the native renderer (its own target scale, nr_res_host; the older engine has no scale for them). Legends: Arceus from 35 % there too
        final String rnd = GameSettings.get(a, "DM_RENDERER"); final boolean nrs = rnd == null || rnd.isEmpty() || "native".equals(rnd);   // (native is the default: android_main.c)
        if (!GameSettings.paldea(a) || nrs) {
            final int lo = GameSettings.arceus(a) && !nrs ? 10 : 7, auto = lo - 1;   // (position v = v * 5 %)
            slider(a, t(a, "3D render scale"), "DM_RES_CAP", auto, 20, auto, v -> v == auto ? t(a, "Auto") : (v * 5) + " %",
                   v -> v == auto ? "" : String.format(java.util.Locale.ROOT, "%.2f", v * 5 / 100.0),
                   st -> { try { double d = Double.parseDouble(st); return Math.max(lo, Math.min(20, (int) Math.round(d * 20))); } catch (RuntimeException e) { return auto; } });
            note(a, GameSettings.arceus(a) || GameSettings.paldea(a) ? t(a, "Left: Auto, the game's own resolution. Lower: cooler and faster, the 3D softer; text and menus stay sharp.")
                                           : t(a, "Left: Auto, what the Graphics setting gives, lowered by itself when the phone is hot. Lower: cooler and faster, the 3D softer; text and menus stay sharp."));
        }
        // Sword / Shield: the TV-mode window size (loader.c galar_res_patch), from the next start
        if (galarMode) choice(a, "DM_GALAR_RES", t(a, "Resolution"), new String[][] {
            { "720", "720p", t(a, "720p: lightest, for phones that cannot hold 30 (from the next start)") },
            { "", "1080p", t(a, "1080p, as the game is made") },
            { "1440", "1440p", t(a, "1440p: sharper, but heavier on the GPU (fewer fps, a warmer phone; from the next start)") } });
        // Legends: Arceus's TV-mode render size (loader.c arc_res): 1080p as the game is made, or 1440p (sharper, heavier); from the next start
        // Legends: Arceus: the TV-mode render size (loader.c arc_res; the GPU memory grows with it), from the next start
        if (GameSettings.arceus(a)) choice(a, "DM_ARC_RES", t(a, "Resolution"), new String[][] {
            { "720", "720p", t(a, "720p: lightest, for phones that cannot hold 30 (from the next start)") },
            { "", "1080p", t(a, "1080p, as the game is made") },
            { "1440", "1440p", t(a, "1440p: sharper, but heavier on the GPU (fewer fps, a warmer phone; from the next start)") } });
        // Sword / Shield: shadow maps and the terrain detail layers' draw distance (loader.c galar_shadow_patch / galar_draw_patch), from the next start
        if (galarMode) {
            choice(a, "DM_SHADOWS", t(a, "Shadows"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: as the game is made on a fast phone, lighter on the others (from the next start)") },
                { "normal", t(a, "Normal"), t(a, "Normal: as the game is made") },
                { "low", t(a, "Low"), t(a, "Low: blockier shadows up close (most visible on hair and faces), lighter on the GPU (from the next start)") },
                { "lowest", t(a, "Lowest"), t(a, "Lowest: blockier shadows near you only, far shadows off: the lightest (from the next start)") } });
            slider(a, t(a, "Draw distance"), "DM_DRAW_DIST", 50, 200, 100, v -> v == 100 ? t(a, "the game's own (100 %)") : v + " %");
            note(a, t(a, "How far grass and field details are drawn (from the next start). Lower: lighter and cooler. Higher: more detail in the distance, heavier on the GPU."));
        }
        // Legends: Arceus: shadow maps 512 instead of the game's 1024 (loader.c DM_ARC_SHADOW; the quality tier's on low phones, with one cascade). "0": the game's own,
        //   kept over the tier's, its cascades too (android_main.c own_shadows), from the next start
        else if (GameSettings.arceus(a))
            choice(a, "DM_ARC_SHADOW", t(a, "Shadows"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: as the game is made on a fast phone, lighter on the others (from the next start)") },
                { "0", t(a, "Normal"), t(a, "Normal: as the game is made (from the next start)") },
                { "512", t(a, "Low"), t(a, "Low: softer shadow edges, lighter on the GPU (from the next start)") } });
        // Scarlet / Violet: one shadow cascade instead of two (loader.c pal_quality DM_PAL_CASCADES; no longer the quality tier's, 12-16: blocky hair). "0": the game's own two,
        //   kept over any tier (quality_tier.h qt_may_set keeps any value the player set), from the next start. Not for a Switch 2 program (title ID 04...)
        else if (GameSettings.paldea(a) && !GameSettings.game(a)[0].toUpperCase(java.util.Locale.ROOT).startsWith("04"))
            choice(a, "DM_PAL_CASCADES", t(a, "Shadows"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: as the game is made, on every phone (from the next start)") },
                { "0", t(a, "Normal"), t(a, "Normal: as the game is made, shadows far into the distance (from the next start)") },
                { "1", t(a, "Low"), t(a, "Low: one shadow cascade, lighter on the GPU: shadows end nearer you and can look blocky up close (from the next start)") } });
        // Legends: Z-A: the shadow maps' size (loader.c za_quality DM_ZA_SHADOW; the game's own 2048, the quality tier's 1024 on mid and low phones, which on low also
        //   set 2 cascades). "0": the game's own, kept over the tier's, its cascades too (android_main.c own_shadows), from the next start
        else if (za(a))
            choice(a, "DM_ZA_SHADOW", t(a, "Shadows"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: as the game is made on a fast phone, lighter on the others (from the next start)") },
                { "0", t(a, "Normal"), t(a, "Normal: as the game is made, sharp shadows far into the distance (from the next start)") },
                { "1024", t(a, "Low"), t(a, "Low: softer shadow edges, lighter on the GPU (from the next start)") } });
        // Legends: Arceus: how far trees, terrain detail and animation reach (android_main.c draw_distance: the player's own config files, changed at start)
        // Legends: Arceus: how far trees, terrain detail, people and Pokémon reach (android_main.c draw_distance: the player's own config files, changed at start)
        if (GameSettings.arceus(a)) slider(a, t(a, "Draw distance"), "DM_DRAW_DIST", 50, 200, 100, v -> v == 100 ? t(a, "the game's own (100 %)") : v + " %");
        if (GameSettings.arceus(a)) choice(a, "DM_LOWSPEC", t(a, "Lower specs"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: this phone gets %s", t(a, p[8].isEmpty() ? "Off" : "On")) },
            { "0", t(a, "Off"), t(a, "Off: the world as the game draws it") },
            { "1", t(a, "On"), t(a, "On: shorter draw distance for Pokémon, people and trees, lighter shadows") }, { "2", t(a, "Lowest"), t(a, "Lowest: shorter draw distance and no shadows") } });
        // Legends: Arceus: the POTATO mod's draw distance and shadows (android_main.c lowspec, DM_LOWSPEC 1 / 2), for phones that cannot hold its frame rate
        // Legends: Arceus: flat normal maps on the field's ground and tree bark (setup_game.py flat_normals): on this engine their detail lights shadowed ground purple
        if (GameSettings.arceus(a)) choice(a, "DM_FLAT_NORMALS", t(a, "No reflections"), new String[][] { { "", t(a, "On"), t(a, "On: smooth ground lighting, no purple shadows") },
            { "0", t(a, "Off"), t(a, "Off: the ground's full lighting detail (purple shadows in places)") } });
        // Legends: Arceus: the strong / agile style moves' start effects (android_main.c style_fx, the No More Styles 1.2 mod): off by default, they covered the screen with grey boxes
        if (GameSettings.arceus(a)) choice(a, "DM_ARC_STYLE_FX", t(a, "Style move effects"), new String[][] { { "", t(a, "Off"), t(a, "Off: no full-screen animation as a strong or agile style move starts (it left grey boxes on many phones); the moves work as before") },
            { "1", t(a, "On"), t(a, "On: the game's own animation (grey boxes on some phones)") } });
        if (!GameSettings.arceus(a)) heading(a, t(a, "Battery"));
        // Play for (Power.java, after Peanuts Native's battery target): the phone's measured power kept under what the battery left gives for that long, by itself
        if (!GameSettings.arceus(a)) {
            choice(a, "DM_PLAY_FOR", t(a, "Play for"), new String[][] { { "", t(a, "Off"), t(a, "Off: your own Power and 3D render scale, always") },
                { "60", "1 h", t(a, "Keeps the battery going for an hour from now: Battery saver, then a lower 3D scale, only when needed; back up when there is room") },
                { "120", "2 h", t(a, "Keeps the battery going for 2 hours from now: Battery saver, then a lower 3D scale, only when needed; back up when there is room") },
                { "180", "3 h", t(a, "Keeps the battery going for 3 hours from now: Battery saver, then a lower 3D scale, only when needed; back up when there is room") },
                { "240", "4 h", t(a, "Keeps the battery going for 4 hours from now: Battery saver, then a lower 3D scale, only when needed; back up when there is room") } });
            if (a instanceof GameActivity) note(a, ((GameActivity) a).power().summary());
        }
        // the game's own 3D render scale, capped (android_main.c DM_RES_CAP, hle_resscale.c): Sword / Shield, at once. The HUD and text stay sharp; only the 3D is drawn smaller
        // Battery saver (android_main.c power_saver, #333): live
        if (!GameSettings.arceus(a)) choice(a, "DM_POWER", t(a, "Power"), new String[][] { { "", t(a, "Balanced"), t(a, "Balanced: the best picture this phone holds at a steady frame rate") },
            { "saver", t(a, "Battery saver"), t(a, "Battery saver: a cooler phone and a longer battery: 30 fps on Auto, a lighter picture, and it eases off sooner when the phone warms up") } });
        section(a);
        action(a, t(a, "Advanced"), t(a, "Engine, memory, calibration and tools for bug reports. Nothing here needs changing on most phones"), () -> go("advanced"));
    }
    // the settings hardly anyone needs, apart from the others: how the engine draws, memory, the calibration, captures and tests
    private static void advanced(Activity a) {
        String[] p = GameSettings.profile(a);
        boolean galarMode = GameSettings.isShield(a) || "0100ABF008968000".equalsIgnoreCase(GameSettings.game(a)[0]);
        heading(a, t(a, "Engine"));
        String g = t(a, p[2].equals("high") ? "High" : p[2].equals("auto") ? "Adaptive" : "Low");
        String[][] gfx = { { "", t(a, "Auto"), t(a, "Auto: this phone gets %s", g) }, { "high", t(a, "High"), t(a, "High: TV mode, 1080p, full effects") },
            { "low", t(a, "Low"), t(a, GameSettings.paldea(a) ? "Low: handheld mode, 720p, lighter" : "Low: 3D at about 600p, lighter") }, { "auto", t(a, "Adaptive"), t(a, "Adaptive: High, a lighter picture while the phone is hot or slow") },
            // Lowest: handheld mode with the game's 3D render scale capped (Pokémon Sword / Shield: the engine's hle_resscale.c; Scarlet / Violet have no such scale)
            { "lowest", t(a, "Lowest"), t(a, GameSettings.paldea(a) ? "Lowest: handheld mode, 3D at 960x540, coolest" : "Lowest: 3D at 960x540, coolest") } };
        choice(a, "DM_GRAPHICS", t(a, "Graphics"), GameSettings.paldea(a) || GameSettings.arceus(a) ? java.util.Arrays.copyOf(gfx, 4) : gfx);   // (Lowest: Sword / Shield's render scale only)
        // Quality (docked) or Performance (handheld), live (android_main.c DM_DISPLAY_MODE); Sword / Shield keep TV mode and draw the 3D at 720p for Performance
        choice(a, "DM_DISPLAY_MODE", t(a, "Mode"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: as the Graphics setting decides") },
            { "quality", t(a, "Quality"), t(a, "Quality: docked: 1080p and the game's full effects") },
            { "performance", t(a, "Performance"), galarMode ? t(a, "Performance: the 3D at 720p: cooler and steadier (the HUD and text stay sharp)")
                                                             : t(a, "Performance: handheld: 720p and the game's lighter settings: cooler and steadier") } });
        // which engine draws (android_main.c: DM_RENDERER, read once at start; "" = native unless nr_fallback.h's marker switched this phone to the older engine).
        //   A player's pick stays in env.txt through updates, where the automatic switch is cleared by an update (a player's report, 12-14).
        //   Sword / Shield and Scarlet / Violet only, and not for a Switch 2 program (title ID 04...): the older engine has never run Switch 2 Scarlet
        if (GameSettings.galar(a) || (GameSettings.paldea(a) && !GameSettings.game(a)[0].toUpperCase(java.util.Locale.ROOT).startsWith("04")))
        choice(a, "DM_RENDERER", t(a, "Graphics engine"), new String[][] {
            { "", t(a, "Auto"), t(a, "Auto: the new renderer, or the older engine if the new one fails on this phone (from the next start)") },
            { "native", t(a, "New"), t(a, "New: always the new renderer (from the next start)") },
            { "old", t(a, "Older"), t(a, "Older: the engine from before the new renderer. Try it if the picture flickers or the game crashes with the new one. Some settings change with it (from the next start)") } });
        if (GameActivity.sustainedSupported(a)) choice(a, "DM_SUSTAINED", t(a, "Sustained performance"), new String[][] {
            { "", t(a, "Off"), t(a, "Off: the phone's full speed, which drops when it gets hot") }, { "on", t(a, "On"), t(a, "On: a speed the phone can hold for hours, fewer slowdowns when hot") } });
        // the shaders this phone knows, built before the game starts (nvn_vk.c DM_VK_PREWARM): from the next start
        if (oldEngine(a)) choice(a, "DM_VK_PREWARM", t(a, "Shaders at start"), new String[][] {
            { "", t(a, "All before playing"), t(a, "Every shader this phone has used is built before the game starts, on all cores: a short wait, then nothing missing or stuttering") },
            { "background", t(a, "While playing"), t(a, "The game starts at once and builds them as it goes: objects can be missing or stutter for the first minutes") } });
        // the replay on its own thread (hle_nvn.c DM_NVN_ASYNC): the game's thread hands each frame's graphics work over instead of translating it itself (about a quarter
        //   of a frame on a slow CPU, #99). Off by default until players have run it on many phones
        // (not for Legends: Arceus: with it the game crashed at loading screens, Arceus-Native-Android#3; android_main.c / hle_nvn.c keep it off there)
        if (!GameSettings.arceus(a)) choice(a, "DM_NVN_ASYNC", t(a, "Faster rendering"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: on for Adreno, Mali, PowerVR and Xclipse GPUs, off for others") },
            { "1", t(a, "On"), t(a, "On: the graphics work runs on its own thread, next to the game's. Not tested on every phone yet: if the game misbehaves, turn it off and tell us on GitHub") },
            { "0", t(a, "Off"), t(a, "Off: the graphics work runs on the game's own thread") } });
        // barriers between the game's draw passes (nvn_vk.c barrier_relaxed, DM_VK_BARRIER): Auto = fewer on Adreno, a full one before each pass elsewhere, where shadows
        //   flickered with fewer (#20 #31 #32). A full barrier leaves the GPU idle between passes, which cost Xclipse 530 players their frame rate (#48): their choice. From the next start
        if (GameSettings.arceus(a)) choice(a, "DM_VK_BARRIER", t(a, "Barriers between passes"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: fewer on Adreno, one before every pass on other GPUs") },
            { "relaxed", t(a, "Fewer"), t(a, "Fewer: faster, the GPU stays busy; on Xclipse, Mali and PowerVR shadows may flicker") },
            { "full", t(a, "Every pass"), t(a, "Every pass: the safest picture, slower") } });
        heading(a, t(a, "Memory"));
        choice(a, "DM_VK_TEX_QUALITY", t(a, "Textures"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: this phone gets %s", t(a, p[3].equals("half") ? "Half" : "Full")) },
            { "full", t(a, "Full"), t(a, "Full: the game's textures as they are") }, { "half", t(a, "Half"), t(a, "Half: large textures at half size, less memory and GPU work") } });
        // how the game's textures are read where the graphics chip can not read them itself (DM_VK_BC_TRANSCODE, vk_quirks.h gpu_bc_decoded). Compact works on PowerVR too, which decodes
        //   by itself (Arceus #32: wrong colours on a Tensor G5), so that its owners can try it; the next start makes the pack then (TexPrefill). Not offered on a Mali that decodes: a
        //   G615 on Arm's driver before r49 closed the game with it within seconds (#110)
        String[] tfAuto = { "", t(a, "Auto"), t(a, "Auto: what suits this phone's graphics chip. Most Snapdragons read the game's textures as they are; most other chips get Compact, PowerVR and some Mali-G615 phones Full decode") },
                 tfKeep = { "on", t(a, "Compact"), t(a, "Compact: converted once and kept, less memory while you play. On PowerVR it is a trial: if colours look wrong, go back to Auto. No effect on most Snapdragons") },
                 tfFull = { "off", t(a, "Full decode"), t(a, "Full decode: nothing is converted, but the game needs more memory. No effect on most Snapdragons") };
        boolean g615 = DriverPackages.gpu(a).contains("mali") && SetupActivity.bcWord(GameSettings.dir(a)).equals("decode");
        choice(a, "DM_VK_BC_TRANSCODE", t(a, "Texture format"), g615 ? new String[][] { tfAuto, tfFull } : new String[][] { tfAuto, tfKeep, tfFull });
        heading(a, t(a, "Calibration"));
        action(a, t(a, "Calibrate performance"), calibSub(a), () -> calibrate(a));
        heading(a, t(a, "Bug reports"));
        action(a, t(a, "Capture a frame"), t(a, "Close this menu within 3 seconds and stay where the problem shows: the next frame is saved, step by step, as pictures and notes in Download (a ZIP ending in frame-capture.zip). Attach it to your issue."),
               () -> { try (java.io.FileWriter w = new java.io.FileWriter(new File(GameSettings.dir(a), "capture.req"))) { w.write("90"); } catch (IOException e) { }
                       android.widget.Toast.makeText(a, t(a, "Capturing in 3 seconds: close the menu."), android.widget.Toast.LENGTH_LONG).show(); });
        // a frame graph for a performance report (nvn/fg_rec.h, the renderer's frame recorder): framegraph.req holds "<frames> <frames to wait>"; the text goes to Download
        action(a, t(a, "Record the frame's passes"), t(a, "For slow scenes: close this menu within 3 seconds and stay where the game is slow. Three frames' render passes, with their GPU time where the phone gives it, are saved in Download (a file ending in framegraph.txt). Attach it to your issue."),
               () -> { try (java.io.FileWriter w = new java.io.FileWriter(new File(GameSettings.dir(a), "framegraph.req"))) { w.write("3 90"); } catch (IOException e) { }
                       android.widget.Toast.makeText(a, t(a, "Recording in 3 seconds: close the menu."), android.widget.Toast.LENGTH_LONG).show(); });
        // GPU crash tracing (vk_crumbs.h, DM_VK_BREADCRUMBS): the GPU marks each pass it finishes, so a device lost names the pass it stopped in. Slower: off by default
        choice(a, "DM_VK_BREADCRUMBS", t(a, "GPU crash tracing"), new String[][] { { "", t(a, "Off"), "" },
            { "1", t(a, "On"), t(a, "On: the GPU notes each step it finishes, so when the graphics crash the log says where. A little slower: turn it on only to reproduce a crash, then make a debug report") } });
        // the Vulkan 1.1 floor (vk_quirks.h, DM_VK_BASELINE): what an old driver runs, on this phone; for reproducing a problem only phones with old drivers have
        choice(a, "DM_VK_BASELINE", t(a, "Old-driver mode (Vulkan 1.1)"), new String[][] { { "", t(a, "Off"), "" },
            { "1", t(a, "On"), t(a, "On: the game draws the way it does on phones with older graphics drivers (slower). For testing a problem other players have; turn it off afterwards") } });
        // Mali's white scenes (#47 #53 #64 #68 #69 #72 #75): switches the engine has for narrowing it down, which players could only set by editing env.txt; each one a
        //   tester tries (with a capture) rules a cause in or out. Shown on Mali phones only
        if (DriverPackages.gpu(a).contains("mali")) {
            heading(a, t(a, "White screen tests (Mali)"));
            note(a, t(a, "Try one at a time, restart the game, and tell us on GitHub whether the picture changed (a capture helps)."));
            // (Auto: mtl_init turns it on for a Mali-G615 on ARM's driver before r49; "0" is a real Off there, for the invisible-models tests of Arceus-Native-Android#6)
            choice(a, "DM_VK_UBO_SNAPSHOT", t(a, "Copy the game's uniform data"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: on for a Mali-G615 on ARM's driver older than r49, which needed it to start") },
                { "0", t(a, "Off"), t(a, "Off: the GPU reads the game's uniform data directly (a test for invisible characters and Pokémon; if the game then closes at start, set Auto again)") },
                { "1", t(a, "On"), t(a, "On: each draw's uniform data is copied when it is recorded, instead of the GPU reading the game's memory directly") } });
            // transform feedback captures (nvn_vk.c tf_selftest.h): Auto = the start-up test on ARM's driver decides
            if (GameSettings.arceus(a) && oldEngine(a)) choice(a, "DM_VK_TF_ATT", t(a, "Animated models: a render target for their capture"), new String[][] {
                { "", t(a, "Auto"), t(a, "Auto: a quick test at each start on ARM's driver decides (the log says which)") },
                { "0", t(a, "Off"), t(a, "Off: as before v0.35") },
                { "1", t(a, "On"), t(a, "On: for a driver that skips the work of a pass with nothing to draw into (invisible characters and Pokémon)") } });
            choice(a, "DM_VK_FLOAT_CONTROLS", t(a, "Exact infinities in shaders"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: on with ARM's driver (v0.52)") },
                { "0", t(a, "Off"), t(a, "Off: the shaders as before v0.52") } });
            choice(a, "DM_VK_NAN_MINMAX", t(a, "Min / max as on the Switch"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: on with ARM's driver (v0.57)") },
                { "0", t(a, "Off"), t(a, "Off: the shaders as before v0.57") } });
            if (oldEngine(a)) choice(a, "DM_VK_FMZ", t(a, "Multiply by zero as on the Switch"), new String[][] { { "", t(a, "Auto"), t(a, "Auto: on with PanVK (black patches), off with the phone's own Mali driver") },
                { "1", t(a, "On"), t(a, "On: a multiply with a zero gives zero even when the other value is infinite, as the Switch's GPU does (a test for white or glowing surfaces; a little slower)") },
                { "0", t(a, "Off"), t(a, "Off: plain multiplies, as before v0.74") } });
            // the white-screen probe (nvn_spv.c spv_probe, #215): one kind of value clamped in every fragment shader; the run where the white goes names the kind
            if (oldEngine(a)) choice(a, "DM_VK_PROBE", t(a, "White-screen probe"), new String[][] { { "", t(a, "Off"), "" },
                { "samples", t(a, "Textures"), t(a, "Textures: every texture read is limited to a sane range. If the white goes away, tell us: a texture is read wrong") },
                { "inputs", t(a, "Inputs"), t(a, "Inputs: every value the vertex shader hands over is limited. If the white goes away, tell us") },
                { "div", t(a, "Divisions"), t(a, "Divisions: every division is limited. If the white goes away, tell us") },
                { "output", t(a, "Output"), t(a, "Output: what each shader writes is limited. If the white goes away, tell us") },
                { "mul", t(a, "Multiplies"), t(a, "Multiplies: every multiply result is limited. If the white goes away, tell us") },
                { "add", t(a, "Additions"), t(a, "Additions: every add / subtract result is limited. If the white goes away, tell us") },
                { "fma", t(a, "Multiply-adds"), t(a, "Multiply-adds: every fused multiply-add result is limited. If the white goes away, tell us") },
                { "nanfix", t(a, "NaN fix"), t(a, "NaN fix: broken values the shaders write become 0 instead of turning the picture white. Tell us how it looks") },
                { "nanfix,nantex", t(a, "NaN fix + textures"), t(a, "NaN fix + textures: the same, and broken values read from textures become 0 too. Tell us how it looks") },
                { "f16target", t(a, "Float target"), t(a, "Float target: the lit scene stored in a 16-bit float picture instead of the packed one. If the white goes away, tell us") } });
            if (oldEngine(a)) choice(a, "DM_VK_DEPTH_DISCARD", t(a, "Keep unused depth in tile memory"), new String[][] { { "", t(a, "Off"), "" },
                { "1", t(a, "On"), t(a, "On: depth that nothing reads afterwards is not written back to memory (faster on Mali; a test: tell us if anything flickers)") } });
            // the float-target routes (nvn_vk.c b10_on), Sword / Shield's white lit scene. Auto = the white-screen check's (mali_white_vk.inc: route A by default on ARM's
            //   own driver with Sword / Shield, route B when the check found A white, then the PanVK offer); On / Off are set in env.txt and win over it. Not offered for
            //   Legends: Arceus (its lit scene is not white on Arm's driver, and it draws its G-buffer and bloom in R11G11B10F, which the wider format makes twice the
            //   size) nor Scarlet / Violet (not known to use the format). One alone does not tell the format from the compression (RGBA16F may get none on some GPUs):
            //   the check tries both in turn by itself, so the note above them asks players for nothing (there are no testers)
            if (GameSettings.galar(a)) {
                note(a, t(a, "Bright scenes: two fixes for the white screen on ARM's own Mali driver. Auto lets the game pick one and check the picture by itself."));
                choice(a, "DM_VK_B10_AS_RGBA16", t(a, "Bright scenes in a wider format"), new String[][] {
                    { "", t(a, "Auto"), t(a, "Auto: on with ARM's own Mali driver for Sword / Shield; the game checks the picture while you play and moves to the second fix if it stays white") },
                    { "1", t(a, "On"), t(a, "On: the lit scene is drawn in a format with more room (RGBA16F instead of R11G11B10F), a test for white or flickering pictures; uses a little more memory") },
                    { "0", t(a, "Off"), t(a, "Off: the lit scene in its own packed format (R11G11B10F)") } });
                // the other float-target route (nvn_vk.c tex_new, DM_VK_B10_NOCOMPRESS): R11G11B10F kept, its render targets without framebuffer compression (Arm's AFBC)
                choice(a, "DM_VK_B10_NOCOMPRESS", t(a, "Bright scenes without compression"), new String[][] {
                    { "", t(a, "Auto"), t(a, "Auto: used when the game finds that the first fix did not take on ARM's own Mali driver") },
                    { "1", t(a, "On"), t(a, "On: the lit scene keeps its format but is stored without the GPU's framebuffer compression (AFBC), a test for white pictures; uses more memory bandwidth") },
                    { "0", t(a, "Off"), t(a, "Off: the framebuffer compression the driver chooses") } });
            }
            if (oldEngine(a)) choice(a, "DM_VK_NO_PASS_MERGE", t(a, "Merge render passes"), new String[][] { { "", t(a, "On"), "" },
                { "1", t(a, "Off"), t(a, "Off: every render target change starts a new pass") } });
        }
        // Exploding polygons on older Adreno drivers (#34 #46: Adreno 710, storage buffers aligned to 64): a storage buffer the game places off that alignment is
        //   given to the GPU as a copy taken when the draw is recorded (nvn_vk.c, "bound as a snapshot"), which misses what the GPU wrote earlier in the frame.
        //   On: copied on the GPU, in order, after those writes (DM_VK_SSBO_GPU_COPY). A test until players confirm it; shown on Adreno phones
        if (DriverPackages.gpu(a).contains("adreno") && oldEngine(a)) {   // (its one test is the older engine's)
            heading(a, t(a, "Model tests (Adreno)"));
            note(a, t(a, "For stretched or exploding polygons. Restart the game after changing it, and tell us on GitHub whether they're gone."));
            if (oldEngine(a)) choice(a, "DM_VK_SSBO_GPU_COPY", t(a, "Copy shared data on the GPU"), new String[][] { { "", t(a, "Off"), "" },
                { "1", t(a, "On"), t(a, "On: data the game places off the driver's alignment is copied on the GPU, after what the GPU wrote before it, instead of on the CPU (a test for exploding polygons on older Adreno phones)") } });
        }
    }
    // settings only the older engine reads (nvn_vk.c): hidden while the native renderer draws, where they changed nothing (roadmap S5)
    // Closes the app and opens it again a moment later (an alarm, as the process that asks for the start is the one that ends): the menu's Restart, and
    //   android_main.c's restart_main when a start finds the native renderer cannot run on this phone (#452: the older engine from the next start, at once)
    static void restartNow(Activity a) {
        Intent i = a.getPackageManager().getLaunchIntentForPackage(a.getPackageName());
        if (i != null) {
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            android.app.PendingIntent pi = android.app.PendingIntent.getActivity(a, 317, i, android.app.PendingIntent.FLAG_IMMUTABLE | android.app.PendingIntent.FLAG_CANCEL_CURRENT);
            android.app.AlarmManager am = (android.app.AlarmManager) a.getSystemService(android.content.Context.ALARM_SERVICE);
            if (am != null) am.set(android.app.AlarmManager.RTC, System.currentTimeMillis() + 400, pi);
        }
        OnlineBridge.quit(); a.finishAndRemoveTask(); android.os.Process.killProcess(android.os.Process.myPid());
    }
    static boolean oldEngine(Activity a) { String r = GameSettings.get(a, "DM_RENDERER"); return r != null && !r.isEmpty() && !"native".equals(r); }
    private static void controls(Activity a) {
        heading(a, t(a, "Controller"));
        choice(a, "DM_PAD_LAYOUT", t(a, "Controller buttons"), new String[][] { { "", t(a, "By position"), t(a, "By position, as on a Switch pad") },
                                                                                 { "labels", t(a, "By label"), t(a, "By label (the button marked A is A)") } });
        action(a, t(a, "Remap controller buttons"), t(a, "Or hold − for 3 s on a controller. Hold − and + together for 1 s to open this menu."), () -> go("remap"));
        note(a, t(a, "Controller shortcuts: hold − and press Y for a screenshot, or X to show or hide the performance overlay."));
        choice(a, "DM_RUMBLE", t(a, "Rumble"), new String[][] { { "", t(a, "On"), t(a, "On: the controller's motor, else the phone's") }, { "pad", t(a, "Controllers only"), "" },
                                                                 { "off", t(a, "Off"), "" } });
        slider(a, t(a, "Vibration strength"), "DM_RUMBLE_LEVEL", 2, 20, 20, v -> (v * 5) + " %", v -> v == 20 ? "" : String.valueOf(v * 5),
               st -> { try { return Math.max(2, Math.min(20, Math.round(Integer.parseInt(st.trim()) / 5f))); } catch (RuntimeException e) { return 20; } });
        heading(a, t(a, "Camera"));
        // the right stick / camera, touch and controller alike (hle_hid.c rsens)
        // a slider (the user, 2026-11-20: every % setting is a slider): positions 10..40 = 50 % to 200 % in steps of 5; stored as before ("" = 100 %, else the percent)
        slider(a, t(a, "Camera sensitivity"), "DM_RSTICK_SENS", 10, 40, 20, v -> v == 20 ? t(a, "100 % (as on the Switch)") : (v * 5) + " %",
               v -> v == 20 ? "" : String.valueOf(v * 5),
               st -> { try { return Math.max(10, Math.min(40, Math.round(Integer.parseInt(st.trim()) / 5f))); } catch (RuntimeException e) { return 20; } });
        note(a, t(a, "How fast the right stick and the touch camera turn. Lower: slower and finer. Higher: full speed with less of the stick."));
        // the touch camera's Drag / Stick (touch_ui.c cam_stick, every game; Paldea-Native-Android #26): Legends: Arceus has it in its own block below, with the lock-on note
        if (!GameSettings.arceus(a))
            choice(a, "DM_TOUCH_CAMERA", t(a, "Touch camera"), new String[][] { { "", t(a, "Drag"), t(a, "Drag: the camera follows the finger's movement and stops when it stops") },
                { "stick", t(a, "Stick"), t(a, "Stick: where the finger lands is the centre; hold it away to keep turning, faster the further") } });
        if (GameSettings.arceus(a)) {   // (Legends: Arceus's own: the movement stick, the touch camera, the on-screen right stick, gyro aiming; the engine has them for every game)
            // the left stick / movement, touch and controller alike (hle_hid.c lsens): full speed with less of the stick (Arceus-Native-Android#9: running needs a near-full push)
            slider(a, t(a, "Movement stick sensitivity"), "DM_LSTICK_SENS", 100, 200, 100, v -> v + " %");   // (drag: at 150 % full speed and running come with less of the stick)
            // the touch camera (touch_ui.c cam_pct / cam_stick, Arceus-Native-Android #28): its own speed, apart from the right stick's, and how a finger turns it
            slider(a, t(a, "Touch camera sensitivity"), "DM_TOUCH_CAM_SENS", 25, 300, 100, v -> v + " %");
            choice(a, "DM_TOUCH_CAMERA", t(a, "Touch camera"), new String[][] { { "", t(a, "Look"), t(a, "Look: drag anywhere and the view turns with your finger, exactly as far as it moves. Throw with the throw button") },
                { "drag", t(a, "Drag"), t(a, "Drag: the camera follows the finger's movement and stops when it stops") },
                { "stick", t(a, "Stick"), t(a, "Stick: where the finger lands is the centre; hold it away to keep turning, faster the further (hold-to-lock-on is off)") } });
            choice(a, "DM_TOUCH_RSTICK", t(a, "Right stick on screen"), new String[][] { { "", t(a, "Show"), "" }, { "off", t(a, "Hide"), t(a, "Hide: the camera is turned with a finger only") } });
            // gyro aiming (GameActivity.gyro, hle_hid.c): the phone's gyroscope turns the camera, at the camera sensitivity above
            choice(a, "DM_GYRO", t(a, "Gyro aiming"), new String[][] { { "", t(a, "Off"), t(a, "Off: moving the phone does nothing") },
                { "aim", t(a, "While aiming"), t(a, "While aiming (ZL held): turn and tilt the phone to aim") }, { "on", t(a, "Always"), t(a, "Always: turning the phone turns the camera") } });
            slider(a, t(a, "Gyro sensitivity"), "DM_GYRO_SENS", 4, 80, 20, v -> (v * 5) + " %", v -> String.valueOf(v * 5),
                   st -> { try { return Math.max(4, Math.min(80, Math.round(Integer.parseInt(st.trim()) / 5f))); } catch (RuntimeException e) { return 20; } });
            // the camera while aiming (ZL held), on top of the camera's own speed: the finger, the stick and a controller alike (hle_hid.c dm_cam_aim_pct)
            slider(a, t(a, "Aiming sensitivity"), "DM_AIM_SENS", 4, 40, 20, v -> (v * 5) + " %", v -> v == 20 ? "" : String.valueOf(v * 5),
                   st -> { try { return Math.max(4, Math.min(40, Math.round(Integer.parseInt(st.trim()) / 5f))); } catch (RuntimeException e) { return 20; } });
        }
        choice(a, "DM_INVERT_CAM", t(a, "Invert camera"), new String[][] { { "", t(a, "Off"), "" }, { "y", t(a, "Up / down"), t(a, "Up / down: push up to look down") },
            { "x", t(a, "Left / right"), t(a, "Left / right: push left to look right") }, { "xy", t(a, "Both"), "" } });
        heading(a, t(a, "Touch controls"));
        // the sticks (touch_ui.c float_on): fixed where the layout puts them, or floating (the left one comes to the thumb; the right half drags the camera)
        choice(a, "DM_TOUCH_STICKS", t(a, "Sticks"), new String[][] { { "", t(a, "Fixed"), t(a, "Fixed: the sticks stay where they are drawn, as on Joy-Cons") },
            { "floating", t(a, "Floating"), t(a, "Floating: touch anywhere on the left half to move (the stick comes to your thumb); drag on the right half to turn the camera") } });
        // L3 / R3 (pressing the sticks, touch_ui.c): off by default, Sword and Shield hardly use them (the left stick whistles in the Wild Area)
        choice(a, "DM_TOUCH_L3R3", t(a, "L3 / R3 buttons"), new String[][] { { "", t(a, "Off"), t(a, "Off: no L3 / R3 on screen (a controller's stick buttons still work)") },
                                                                             { "on", t(a, "On"), t(a, "On: L3 and R3 above the sticks (move them with Move the touch controls)") } });
        // ZL / ZR on screen (touch_ui.c zlzr_pref, Galar #356 #410): the game's default, or always shown / hidden whatever the layout editor kept. Live
        choice(a, "DM_TOUCH_ZLZR", t(a, "ZL / ZR buttons"), new String[][] { { "", t(a, "Default"), t(a, "Default: as the game uses them (shown in Legends: Arceus and Scarlet / Violet), or as you set them in Move the touch controls") },
            { "on", t(a, "Show"), t(a, "Show: ZL and ZR above L and R") }, { "off", t(a, "Hide"), t(a, "Hide: no ZL / ZR on screen (a controller's still work)") } });
        // the short click when a touch button is pressed (touch_ui.c): by default it goes with Rumble, so Rumble Off silences the phone entirely (#114)
        choice(a, "DM_TOUCH_HAPTIC", t(a, "Vibrate on press"), new String[][] { { "", t(a, "Like rumble"), t(a, "Like rumble: off when Rumble is Off") },
                                                                                { "on", t(a, "On"), "" }, { "off", t(a, "Off"), "" } });
        slider(a, t(a, "Opacity"), "DM_TOUCH_OPACITY", 20, 100, 100, v -> v + " %");
        slider(a, t(a, "Button size"), "DM_TOUCH_SIZE", 80, 130, 100, v -> v + " %");
        // the world's touch gestures (touch_ui.c field_gest, Arceus-Native-Android#5): the games with touch menus only
        if (GameSettings.arceus(a)) choice(a, "DM_TOUCH_GESTURES", t(a, "Touch gestures"), new String[][] {
            { "", t(a, "On"), t(a, "On: tap = A, swipe up = throw, left / right = L / R, down = X, taps on the item bubbles and on a battle's moves") },
            { "off", t(a, "Off"), t(a, "Off: the screen only turns the camera; use the buttons (a battle's moves take no taps either)") } });   // (touch_ui.c size_k: every control, the moved ones too)
        // which of the game's menus take taps (touch_menu.c tmode): a battle's moves by default; taps on the other menus picked the wrong items
        if (GameSettings.arceus(a)) choice(a, "DM_TOUCH_MENU", t(a, "Menu taps"), new String[][] {
            { "", t(a, "Moves only"), t(a, "Moves only: in a battle a tap picks a move; other menus take no taps") },
            { "a", t(a, "A elsewhere"), t(a, "A elsewhere: a tap on any other menu presses A (as in 1.1.14)") },
            { "all", t(a, "Every menu"), t(a, "Every menu: a tap picks what is under the finger in any menu (it can pick the wrong item)") } });
        // Legends: Arceus's own moves on the controls (touch_ui.c edge_run / ride_swipe): the buttons from the game's own help text and HUD guide table
        if (GameSettings.arceus(a)) choice(a, "DM_TOUCH_EDGE_RUN", t(a, "Edge-run"), new String[][] {
            { "", t(a, "On"), t(a, "On: push the stick past its ring to dash") },
            { "off", t(a, "Off"), t(a, "Off: the stick only walks and runs") } });
        if (GameSettings.arceus(a)) choice(a, "DM_TOUCH_RIDE_SWIPE", t(a, "Ride button"), new String[][] {
            { "", t(a, "Tap or swipe"), t(a, "Tap + to call a ride Pokémon, swipe it left / right to change Pokémon") },
            { "off", t(a, "Tap only"), t(a, "+ works as on the console") } });
        slider(a, t(a, "Fade after"), "DM_TOUCH_FADE", 0, 10, 3, v -> v == 0 ? t(a, "never fade") : t(a, "%d s without a touch", v));
        action(a, t(a, "Move the touch controls"), t(a, "Drag a control to move it. To resize one, touch it, then pinch with two fingers anywhere. Double-tap to hide. Hold − for 2 s to save (hold + and − together to reset)."), () -> {
            if (dlg != null) dlg.dismiss(); try { nativeEditTouch(); } catch (UnsatisfiedLinkError e) { } });
        if (a instanceof GameActivity) action(a, t(a, "Touch test"), t(a, "See where the phone says your fingers are and which control each one presses: for buttons that press by themselves or stop responding"), () -> touchTest(a));
    }
    // Remapping (PadMapping.java, DM_PAD_MAPPING): tap a Switch button, then press the controller key for it (the panel takes the key: remapKey)
    private static String capture;
    private static void remap(Activity a) {
        Map<String, Integer> map = PadMapping.parse(GameSettings.get(a, "DM_PAD_MAPPING"));
        heading(a, t(a, "Remap controller buttons"));
        note(a, t(a, "Tap a button, then press the controller key you want for it."));
        for (String[] btn : PadMapping.BUTTONS) {
            LinearLayout c = card(a); LinearLayout row = titleRow(a, c, btn[1], null);
            Integer kc = map.get(btn[0]); boolean wait = btn[0].equals(capture);
            row.addView(text(a, wait ? t(a, "Press a key…") : kc != null ? PadMapping.keyName(kc) : t(a, "default"), 14, wait ? accent(a) : SUB, wait));
            if (wait) c.setBackgroundColor((accent(a) & 0x00FFFFFF) | 0x24000000);
            c.setOnClickListener(x -> { capture = btn[0]; redraw(); });
        }
        LinearLayout r = new LinearLayout(a); flow(r);
        button(a, r, t(a, "Reset all"), false, () -> { set(a, "DM_PAD_MAPPING", ""); capture = null; say(t(a, "Controller buttons reset.")); redraw(); });
        button(a, r, t(a, "Done"), true, () -> { capture = null; go("controls"); });
    }
    private static boolean remapKey(int kc, KeyEvent e) {
        if (capture == null || e.getAction() != KeyEvent.ACTION_DOWN || !PadMapping.isPadKey(e)) return false;
        Map<String, Integer> map = PadMapping.parse(GameSettings.get(act, "DM_PAD_MAPPING"));
        map.values().removeIf(v -> v == kc);   // a key drives one Switch button
        map.put(capture, kc); set(act, "DM_PAD_MAPPING", PadMapping.serialize(map)); capture = null;
        redraw(); return true;
    }

    // ---------- mods ----------
    // <files>/mods/<mod>/romfs (files that replace the game's) and <mod>/exefs/*.pchtxt (code patches for this game version), as the Switch emulators lay them out;
    // loose .pchtxt files in mods/ work too. Switching one on or off renames its folder (a leading "-" switches it off, android_main.c / loader.c); applies at the next start.
    // Load order: mods/order.txt, one name a line (without the "-"), first = wins where two mods replace the same file (android_main.c mods_romfs); mods it does not list
    // come after, by name. Notes: <mod>/notes.txt (the mod's own readme when the zip has one, or what the player writes)
    private static File modsDir(Activity a) { return new File(GameSettings.dir(a), "mods"); }
    private static String plain(File f) { String n = f.getName(); return n.startsWith("-") ? n.substring(1) : n; }
    private static List<String> order(File dir) {
        List<String> o = new ArrayList<>();
        try (BufferedReader r = new BufferedReader(new FileReader(new File(dir, "order.txt")))) { String l; while ((l = r.readLine()) != null) if (!l.trim().isEmpty()) o.add(l.trim()); } catch (IOException e) { }
        return o;
    }
    private static void saveOrder(Activity a, List<File> ms) {
        try (FileWriter w = new FileWriter(new File(modsDir(a), "order.txt"))) { for (File f : ms) w.write(plain(f) + "\n"); } catch (IOException e) { }
    }
    private static List<File> modList(Activity a) {
        File[] fs = modsDir(a).listFiles(); List<File> all = new ArrayList<>(); if (fs == null) return all;
        Arrays.sort(fs); for (File f : fs) if (f.isDirectory() && !f.getName().startsWith(".") && !f.getName().equals("romfs")) all.add(f);
        List<File> out = new ArrayList<>();
        for (String n : order(modsDir(a))) for (File f : all) if (plain(f).equals(n) && !out.contains(f)) out.add(f);
        for (File f : all) if (!out.contains(f)) out.add(f);
        return out;
    }
    private static void files(File root, File d, Set<String> out) {
        File[] fs = d.listFiles(); if (fs == null) return;
        for (File f : fs) { if (f.isDirectory()) files(root, f, out); else out.add(root.toURI().relativize(f.toURI()).getPath().toLowerCase(java.util.Locale.ROOT)); }
    }
    // for each mod that is on: the other mods that are on and replace some of the same game files, with how many
    private static Map<File, Map<File, Integer>> conflicts(List<File> ms) {
        Map<File, Set<String>> fs = new HashMap<>();
        for (File m : ms) if (!m.getName().startsWith("-")) { fs.put(m, MODFILES.computeIfAbsent(plain(m), k -> { Set<String> s = new HashSet<>(); File r = new File(m, "romfs"); files(r, r, s); return s; })); }
        Map<File, Map<File, Integer>> out = new HashMap<>();
        for (File x : fs.keySet()) for (File y : fs.keySet()) {
            if (x == y) continue; int n = 0; for (String p : fs.get(x)) if (fs.get(y).contains(p)) n++;
            if (n > 0) out.computeIfAbsent(x, k -> new HashMap<>()).put(y, n);
        }
        return out;
    }
    // the loader's word on each mod's .pchtxt code patches at the last start (loader.c pchtxt_status_write): <mod>/... path, ok / version / nobid / partly,
    //   patches applied, lines skipped. A patch for another game version used to be left out without a word
    private static Map<String, List<String[]>> pchtxtStatus(Activity a) {
        Map<String, List<String[]>> out = new HashMap<>();
        try (BufferedReader r = new BufferedReader(new FileReader(new File(modsDir(a), ".pchtxt_status")))) { String l;
            while ((l = r.readLine()) != null) { String[] f = l.split("\t"); if (f.length < 4 || f[1].equals("ok")) continue;
                int sl = f[0].indexOf('/'); if (sl <= 0) continue;
                out.computeIfAbsent(f[0].substring(0, sl), k -> new ArrayList<>()).add(f); } } catch (IOException e) { }
        return out;
    }
    private static void mods(Activity a) {
        List<File> ms = modList(a); Map<File, Map<File, Integer>> cf = conflicts(ms); Map<String, List<String[]>> ps = pchtxtStatus(a);
        heading(a, t(a, "Mods (%d)", ms.size()));
        if (RESTART.contains("mods")) note(a, t(a, "Mods change from the next start."));
        LinearLayout top = new LinearLayout(a); flow(top);
        button(a, top, t(a, "Import a mod (.zip)"), true, () -> pick(a, Intent.ACTION_OPEN_DOCUMENT, null, REQ_MOD));
        if (ms.size() > 1) button(a, top, t(a, "Order and notes"), false, () -> go("order"));
        if (ms.isEmpty()) { note(a, t(a, "No mods yet.") + " " + where(a)); return; }
        for (File m : ms) {
            boolean on = !m.getName().startsWith("-");
            LinearLayout c = card(a); LinearLayout row = titleRow(a, c, plain(m), null); sw(a, row, on); c.setContentDescription(plain(m) + ", " + (on ? t(a, "On") : t(a, "Off")));
            if (cf.containsKey(m)) { TextView w = text(a, "⚠ " + t(a, "shares files with %d other mod(s)", cf.get(m).size()), 13, WARN, false); w.setPadding(0, dp(a, 4), 0, 0); c.addView(w); }
            if (on && ps.containsKey(plain(m))) for (String[] f : ps.get(plain(m))) {
                String fn = new File(f[0]).getName();
                String msg = f[1].equals("version") ? t(a, "its code patch %s is made for another game version: not applied", fn)
                           : f[1].equals("nobid") ? t(a, "its code patch %s names no game version (@nsobid): not applied", fn)
                           : t(a, "its code patch %s went in only partly (%s lines skipped): the mod may not work, or may crash the game", fn, f[3]);
                TextView w = text(a, "⚠ " + msg, 13, WARN, false); w.setPadding(0, dp(a, 4), 0, 0); c.addView(w); }
            c.setOnClickListener(v -> { if (m.renameTo(new File(m.getParentFile(), on ? "-" + plain(m) : plain(m)))) RESTART.add("mods"); redraw(); });
        }
        note(a, where(a));
    }
    private static String gameFolder(Activity a) { File d = GameSettings.dir(a); return d.equals(GameSettings.root(a)) ? "files" : "files/" + d.getName(); }   // (as Android/data/<package>/ sees it)
    private static String where(Activity a) {
        return t(a, "Put each mod in its own folder in Android/data/%s/%s/mods/ — <mod>/romfs for files, <mod>/exefs for .pchtxt code patches (they must be made for %s %s).",
                 a.getPackageName(), gameFolder(a), GameSettings.game(a)[1], GameSettings.version(a));
    }
    // ---------- cheats ----------
    // <files>/cheats/*.txt in the Atmosphère format the Switch emulators read ([Name], then 8-digit hex codes; {Name} = a master code, always on); which are on is
    // cheats/toggles.txt ("[Name]" then "true"). The engine (cheats.c) runs the switched-on ones 12 times a second; a switch applies at once (nativeSetting DM_CHEATS).
    // A file named after a build ID (16 hex digits) is only used by that game version.
    private static File cheatsDir(Activity a) { File d = new File(GameSettings.dir(a), "cheats"); d.mkdirs(); return d; }
    private static final class Cheat { String file, name, state; boolean master, on; }
    private static String cheatBuild = "";
    private static List<Cheat> cheatList() {
        List<Cheat> out = new ArrayList<>(); byte[] b; try { b = nativeCheatInfo(); } catch (UnsatisfiedLinkError e) { b = null; } if (b == null) return out;
        String[] ls = new String(b, java.nio.charset.StandardCharsets.UTF_8).split("\n"); cheatBuild = ls.length > 0 ? ls[0].trim() : "";
        for (int i = 1; i < ls.length; i++) { String[] f = ls[i].split("\t", -1); if (f.length < 5) continue;
            Cheat c = new Cheat(); c.file = f[0]; c.name = f[1]; c.master = f[2].equals("1"); c.on = f[3].equals("1"); c.state = f[4]; out.add(c); }
        return out;
    }
    private static void reloadCheats() { nativeSetting("DM_CHEATS", "reload"); }
    // toggles.txt rewritten from the switches as they are, with the names in names switched on (or off)
    private static void saveToggles(Activity a, List<Cheat> cs, Set<String> names, boolean on) {
        StringBuilder sb = new StringBuilder(); Set<String> done = new HashSet<>();
        for (Cheat c : cs) if (!c.master && done.add(c.name)) sb.append('[').append(c.name).append("]\n").append(names.contains(c.name) ? on : c.on).append("\n\n");
        for (String n : names) if (done.add(n)) sb.append('[').append(n).append("]\n").append(on).append("\n\n");
        try (OutputStream o = new FileOutputStream(new File(cheatsDir(a), "toggles.txt"))) { o.write(sb.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8)); } catch (IOException e) { }
    }
    private static Set<String> cheatNames(String text) {   // the [Name]s in a cheat file's text
        Set<String> n = new java.util.LinkedHashSet<>();
        for (String l : text.split("\n")) { l = l.trim(); int e = l.lastIndexOf(']'); if (l.startsWith("[") && e > 1) n.add(l.substring(1, e)); }
        return n;
    }
    private static void cheats(Activity a) {
        List<Cheat> cs = cheatList(); int on = 0; for (Cheat c : cs) if (c.on && !c.master && !c.state.equals("bad")) on++;
        heading(a, t(a, "Cheats (%d on)", on));
        LinearLayout top = new LinearLayout(a); flow(top);
        button(a, top, t(a, "Add cheats"), true, () -> go("cheatadd"));
        button(a, top, t(a, "Import a cheat file (.txt)"), false, () -> pick(a, Intent.ACTION_OPEN_DOCUMENT, null, REQ_CHEAT));
        if (cs.isEmpty()) { note(a, t(a, "No cheats yet.") + " " + cheatWhere(a)); return; }
        String file = null;
        for (Cheat c : cs) {
            if (!c.file.equals(file)) { file = c.file; final String f = file;
                LinearLayout r = new LinearLayout(a); r.setGravity(Gravity.CENTER_VERTICAL); flow(r);
                TextView h = text(a, f, 13, SUB, true); h.setPadding(dp(a, 6), dp(a, 12), 0, dp(a, 4)); r.addView(h, new LinearLayout.LayoutParams(0, -2, 1));
                button(a, r, t(a, "Delete"), false, () -> confirm(a, t(a, "Delete %s from the phone?", f), () -> { new File(cheatsDir(a), f).delete(); reloadCheats(); go("cheats"); })); }
            LinearLayout k = card(a); LinearLayout row = titleRow(a, k, c.name, c.master ? t(a, "Always on") : null);
            if (!c.master) { sw(a, row, c.on); k.setContentDescription(c.name + ", " + (c.on ? t(a, "On") : t(a, "Off"))); }
            String w = c.state.equals("bad") ? t(a, "Uses a code the cheat engine does not know: left out.") : c.state.equals("fail") ? t(a, "Reached outside the game's memory: it may be made for another version.") : null;
            if (w != null) { TextView x = text(a, "⚠ " + w, 13, WARN, false); x.setPadding(0, dp(a, 4), 0, 0); k.addView(x); }
            if (!c.master) k.setOnClickListener(v -> { saveToggles(a, cs, java.util.Collections.singleton(c.name), !c.on); reloadCheats(); redraw(); });
        }
        note(a, cheatWhere(a));
    }
    private static String cheatWhere(Activity a) {
        String b = cheatBuild.isEmpty() ? "" : " " + t(a, "This game's build ID: %s.", cheatBuild.toUpperCase(java.util.Locale.ROOT));
        return t(a, "Cheats in the Atmosphère format ([Name], then its codes), made for %s %s. Files go in Android/data/%s/%s/cheats/.",
                 GameSettings.game(a)[1], GameSettings.version(a), a.getPackageName(), gameFolder(a)) + b;
    }
    private static String cheatFile() { return cheatBuild.length() == 16 ? cheatBuild.toUpperCase(java.util.Locale.ROOT) + ".txt" : "cheats.txt"; }
    // add by typing or pasting: a name and its codes, or a whole file's text with its own [Name]s; the new ones switched on
    private static void cheatAdd(Activity a) {
        heading(a, t(a, "Add cheats"));
        LinearLayout c = card(a); EditText name = field(a, c, t(a, "Name (when the codes have no [Name] line)"));
        EditText codes = field(a, c, "04000000 01234567 00000063"); codes.setSingleLine(false); codes.setMinLines(6); codes.setTypeface(Typeface.MONOSPACE);
        codes.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        note(a, t(a, "Paste codes from a cheat list for %s %s. Each code is 8 hex digits.", GameSettings.game(a)[1], GameSettings.version(a)));
        LinearLayout r = new LinearLayout(a); flow(r);
        button(a, r, t(a, "Save"), true, () -> {
            String txt = codes.getText().toString().replace("\r", "").trim(); if (txt.isEmpty()) { say(t(a, "No codes to save.")); return; }
            if (!txt.startsWith("[") && !txt.startsWith("{")) { String n = name.getText().toString().replaceAll("[\\[\\]{}\\n]", "").trim(); if (n.isEmpty()) n = t(a, "My cheat"); txt = "[" + n + "]\n" + txt; }
            List<Cheat> before = cheatList();
            try (OutputStream o = new FileOutputStream(new File(cheatsDir(a), cheatFile()), true)) { o.write(("\n" + txt + "\n").getBytes(java.nio.charset.StandardCharsets.UTF_8)); }
            catch (IOException e) { say(t(a, "Could not save the cheats: %s", e.getMessage())); return; }
            saveToggles(a, before, cheatNames(txt), true); reloadCheats(); go("cheats"); say(t(a, "Cheats saved and switched on."));
        });
        button(a, r, t(a, "Cancel"), false, () -> go("cheats"));
    }
    private static String importCheats(Activity a, Uri u) throws IOException {
        java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
        try (InputStream in = a.getContentResolver().openInputStream(u)) { byte[] b = new byte[1 << 16]; int k; long tot = 0;
            while ((k = in.read(b)) > 0) { bo.write(b, 0, k); if ((tot += k) > (1L << 20)) throw new IOException("the file is too large for a cheat file"); } }
        String txt = new String(bo.toByteArray(), java.nio.charset.StandardCharsets.UTF_8);
        if (cheatNames(txt).isEmpty() && !txt.contains("{")) throw new IOException("no [Name] lines: not a cheat file in the Atmosphère format");
        String name = displayName(a, u).replaceAll("[^A-Za-z0-9 ._()\\[\\]-]", "_").trim(); if (!name.toLowerCase(java.util.Locale.ROOT).endsWith(".txt")) name += ".txt";
        if (name.equalsIgnoreCase("toggles.txt") || name.startsWith(".")) name = "imported.txt";
        try (OutputStream o = new FileOutputStream(new File(cheatsDir(a), name))) { o.write(bo.toByteArray()); }
        reloadCheats(); int n = 0; for (Cheat c : cheatList()) if (c.file.equals(name) && !c.master) n++;
        if (n == 0) return t(a, "%s holds no cheats for this game version (it is named after another build).", name);
        return t(a, "Imported %d cheat(s) from %s. Tap one to switch it on.", n, name);
    }
    // the load order: higher wins; each mod's notes, the files it shares, moving it, deleting it
    private static void order(Activity a) {
        List<File> ms = modList(a); Map<File, Map<File, Integer>> cf = conflicts(ms);
        heading(a, t(a, "Load order: higher wins"));
        for (int i = 0; i < ms.size(); i++) {
            File m = ms.get(i); final int k = i; LinearLayout c = card(a);
            titleRow(a, c, (i + 1) + ". " + plain(m) + (m.getName().startsWith("-") ? " (" + t(a, "off") + ")" : ""), null);
            String n = ""; try { n = new String(java.nio.file.Files.readAllBytes(new File(m, "notes.txt").toPath()), java.nio.charset.StandardCharsets.UTF_8).trim(); } catch (IOException e) { }
            TextView nt = text(a, n.isEmpty() ? t(a, "No notes.") : n, 13, SUB, false); nt.setMaxLines(6); nt.setPadding(0, dp(a, 4), 0, 0); c.addView(nt);
            Map<File, Integer> sh = cf.get(m);
            if (sh != null) for (Map.Entry<File, Integer> e : sh.entrySet()) {
                boolean wins = ms.indexOf(m) < ms.indexOf(e.getKey());
                TextView w = text(a, "⚠ " + t(a, wins ? "Replaces %d of the same files as %s: this mod's are used (it is higher)." : "Replaces %d of the same files as %s: that mod's are used (it is higher).", e.getValue(), plain(e.getKey())), 13, WARN, false);
                w.setPadding(0, dp(a, 4), 0, 0); c.addView(w);
            }
            LinearLayout r = new LinearLayout(a); c.addView(r);
            if (i > 0) button(a, r, "↑ " + t(a, "Move up"), false, () -> { java.util.Collections.swap(ms, k, k - 1); saveOrder(a, ms); RESTART.add("mods"); redraw(); });
            if (i < ms.size() - 1) button(a, r, "↓ " + t(a, "Move down"), false, () -> { java.util.Collections.swap(ms, k, k + 1); saveOrder(a, ms); RESTART.add("mods"); redraw(); });
            button(a, r, t(a, "Edit notes"), false, () -> notes(a, m));
            button(a, r, t(a, "Delete"), false, () -> confirm(a, t(a, "Delete this mod from the phone?"), () -> { deleteTree(m); ms.remove(m); saveOrder(a, ms); RESTART.add("mods"); go("order"); }));
        }
        LinearLayout r = new LinearLayout(a); flow(r); button(a, r, t(a, "Done"), true, () -> go("mods"));
    }
    private static void notes(Activity a, File m) {
        still(); fresh(a); heading(a, plain(m) + " · " + t(a, "Notes"));
        LinearLayout c = card(a); EditText e = field(a, c, ""); e.setSingleLine(false); e.setMinLines(5); e.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        try { e.setText(new String(java.nio.file.Files.readAllBytes(new File(m, "notes.txt").toPath()), java.nio.charset.StandardCharsets.UTF_8)); } catch (IOException x) { }
        LinearLayout r = new LinearLayout(a); flow(r);
        button(a, r, t(a, "Save"), true, () -> { try (FileWriter fw = new FileWriter(new File(m, "notes.txt"))) { fw.write(e.getText().toString()); } catch (IOException x) { } go("order"); });
        button(a, r, t(a, "Cancel"), false, () -> go("order"));
        measure(false); put(); scroll.scrollTo(0, 0); if (moves()) { scroll.setAlpha(0); scroll.animate().alpha(1).setDuration(PAGE_IN_MS).setInterpolator(EASE).withLayer().start(); }
    }
    private static void confirm(Activity a, String q, Runnable yes) { confirm(a, q, t(a, "Delete"), yes); }
    private static void confirm(Activity a, String q, String yesLabel, Runnable yes) {   // asked over the panel; B, Back or a tap beside it: no
        if (dlg == null || dlg.panel == null || ask != null) return; LinearLayout under = (LinearLayout) dlg.panel;
        FrameLayout f = new FrameLayout(a); GradientDrawable bg = new GradientDrawable(); bg.setColor(0xB3000000); float k = dp(a, 22); bg.setCornerRadii(new float[] { k, k, 0, 0, 0, 0, k, k }); f.setBackground(bg); f.setOnClickListener(v -> answered());
        LinearLayout c = new LinearLayout(a); c.setOrientation(LinearLayout.VERTICAL); c.setClickable(true); c.setBackground(round(CARD, dp(a, 20), 1, CARD_LINE)); c.setPadding(dp(a, 22), dp(a, 18), dp(a, 14), dp(a, 14));
        c.addView(text(a, q, 16, TEXT, true)); LinearLayout r = new LinearLayout(a); r.setGravity(Gravity.END); r.setPadding(0, dp(a, 8), 0, 0); c.addView(r, new LinearLayout.LayoutParams(-1, -2));
        View no = button(a, r, t(a, "Cancel"), false, () -> answered()); button(a, r, yesLabel, true, () -> { answered(); yes.run(); });
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(Math.min(dp(a, 440), panelWidth - dp(a, 48)), -2, Gravity.CENTER); f.addView(c, lp);
        dlg.all.addView(f, new FrameLayout.LayoutParams(under.getWidth(), -1, Gravity.RIGHT)); ask = f; tapped = null;
        under.setDescendantFocusability(ViewGroup.FOCUS_BLOCK_DESCENDANTS); no.requestFocus();
        if (moves()) { f.setAlpha(0); c.setScaleX(0.94f); c.setScaleY(0.94f); f.animate().alpha(1).setDuration(PAGE_IN_MS).setInterpolator(EASE).start(); c.animate().scaleX(1).scaleY(1).setDuration(PAGE_IN_MS).setInterpolator(EASE).start(); }
    }
    private static void answered() {
        final View f = ask; if (f == null) return; ask = null; if (dlg == null) return; final FrameLayout all = dlg.all;
        ((ViewGroup) dlg.panel).setDescendantFocusability(ViewGroup.FOCUS_AFTER_DESCENDANTS);
        if (moves()) f.animate().alpha(0).setDuration(120).setInterpolator(LEAVE).withEndAction(() -> all.removeView(f)).start(); else all.removeView(f);
        focusPage();
    }

    // ---------- saves, online, system ----------
    // (the save's folder: the chosen player's, in the app's folder or Documents: GameSettings.activeSave. The player cannot change while the game runs)
    private static void saves(Activity a) {
        heading(a, t(a, "Saves"));
        note(a, t(a, "Player: %s. Players are changed on the setup screen, with the game closed.", Profiles.currentName(GameSettings.root(a))));
        action(a, t(a, "Export save data"), t(a, "Save in the game first: the export is the last save the game wrote."),
               () -> pick(a, Intent.ACTION_CREATE_DOCUMENT, GameSettings.saveZipName(a), REQ_EXPORT));
        action(a, t(a, "Import save data"), t(a, "Your current save is kept as a backup."), () -> pick(a, Intent.ACTION_OPEN_DOCUMENT, null, REQ_IMPORT));
        action(a, t(a, "Save backups"), t(a, "A copy of your save from each of the last 8 starts that played"), () -> go("backups"));
        action(a, t(a, "Where are my files"), t(a, "The folders of your save, backups, mods, cheats, logs and screenshots"), () -> go("files"));
        // where the save lives (android_main.c save_place, Arceus-Native-Android#8): Documents for a sync tool; copied over at the next start, the earlier save there kept as a backup
        choice(a, "DM_SAVE_SHARED", t(a, "Save folder"), new String[][] { { "", t(a, "App folder"), t(a, "App folder: Android/data, as before") },
            { "1", t(a, "Documents"), t(a, "Documents/%s/%s/save, for sync tools such as Syncthing. Your save is copied there at the next start; anything already there is kept as a backup. Needs All files access", GameSettings.docsDir(a), GameSettings.game(a)[0].toUpperCase(java.util.Locale.ROOT)) } });
    }
    // Save backups (android_main.c save_auto_backup): <player>/save.auto-<date>, newest first. Putting one back copies it to save_import, which the next start installs
    //   with the current save kept as save.before-import-* (as an import); then Restart
    private static void backups(Activity a) {
        heading(a, t(a, "Save backups"));
        note(a, t(a, "A copy of your save is made each time the game starts after you played, and every 20 minutes while you play once the game has saved. Put one back and the game uses it from the next start; your current save is kept as a backup too."));
        File root = GameSettings.saveRoot(a); File[] k = root.listFiles((d, n) -> n.startsWith("save.auto-"));
        if (k == null || k.length == 0) { note(a, t(a, "No backups yet: the first is made at the next start.")); return; }
        java.util.Arrays.sort(k, (x, y) -> y.getName().compareTo(x.getName()));
        for (File b : k) {
            String n = b.getName().substring(10), when = n.length() >= 15 ? n.substring(0, 4) + "-" + n.substring(4, 6) + "-" + n.substring(6, 8) + " " + n.substring(9, 11) + ":" + n.substring(11, 13) : n;
            action(a, when, t(a, "Put this save back"), () -> confirm(a, t(a, "Use the save from %s? It replaces your current save from the next start (the current one is kept as a backup).", when), t(a, "Use it"), () -> {
                File imp = new File(root, "save_import"); Profiles.deleteTree(imp);
                try { copyTree(b, imp); } catch (java.io.IOException e) { Profiles.deleteTree(imp); say(t(a, "Could not copy the backup: %s", e.getMessage())); return; }
                say(t(a, "The save from %s is used from the next start. Restart the game (System) to load it now.", when)); }));
        }
    }
    private static void copyTree(File from, File to) throws java.io.IOException {
        if (from.isDirectory()) { if (!to.mkdirs() && !to.isDirectory()) throw new java.io.IOException("could not make " + to.getName());
            File[] k = from.listFiles(); if (k != null) for (File f : k) copyTree(f, new File(to, f.getName())); return; }
        try (java.io.InputStream i = new java.io.FileInputStream(from); java.io.OutputStream o = new java.io.FileOutputStream(to)) { byte[] b = new byte[65536]; int n; while ((n = i.read(b)) > 0) o.write(b, 0, n); }
    }
    // Where are my files (Galar #412: saves, logs and game files seemed scattered): each folder the app uses, as a file manager or a PC shows it, with Copy
    private static String shown(Activity a, File f) {
        String p = f.getAbsolutePath(), ext = android.os.Environment.getExternalStorageDirectory().getAbsolutePath();
        return p.startsWith(ext + "/") ? p.substring(ext.length() + 1) : p;
    }
    private static void fileRow(Activity a, String title, String path, String sub) {
        LinearLayout c = card(a); titleRow(a, c, title, null);
        TextView pv = text(a, path, 13, TEXT, false); pv.setTypeface(Typeface.MONOSPACE); pv.setTextIsSelectable(true); pv.setPadding(0, dp(a, 4), 0, 0); c.addView(pv);
        if (sub != null) { TextView sv = text(a, sub, 13, SUB, false); sv.setPadding(0, dp(a, 4), 0, 0); c.addView(sv); }
        LinearLayout r = new LinearLayout(a); c.addView(r);
        button(a, r, t(a, "Copy"), false, () -> { android.content.ClipboardManager cm = (android.content.ClipboardManager) a.getSystemService(android.content.Context.CLIPBOARD_SERVICE);
            if (cm != null) cm.setPrimaryClip(android.content.ClipData.newPlainText("path", path)); say(t(a, "Copied: %s", path)); });
    }
    private static void files(Activity a) {
        heading(a, t(a, "Where are my files"));
        note(a, t(a, "Android hides Android/data from most file managers on the phone; a PC over USB shows it. Saves in Documents (Saves → Save folder) are visible everywhere."));
        File d = GameSettings.dir(a); String app = String.valueOf(a.getApplicationInfo().loadLabel(a.getPackageManager()));
        fileRow(a, t(a, "Your save"), shown(a, GameSettings.activeSave(a)), t(a, "Player: %s", Profiles.currentName(GameSettings.root(a))));
        fileRow(a, t(a, "Save backups"), shown(a, GameSettings.saveRoot(a)), t(a, "The folders named save.auto-<date>"));
        fileRow(a, t(a, "Mods"), shown(a, modsDir(a)), null);
        fileRow(a, t(a, "Cheats"), shown(a, new File(d, "cheats")), null);
        fileRow(a, t(a, "Settings and logs"), shown(a, d), t(a, "env.txt holds the settings; log.txt is the last run's log"));
        fileRow(a, t(a, "Screenshots"), "Pictures/" + app, null);
        fileRow(a, t(a, "Debug reports and frame captures"), "Download", null);
        LinearLayout r = new LinearLayout(a); flow(r); button(a, r, t(a, "Done"), false, () -> go("saves"));
    }
    // Touch test (Arceus #7 #12 #23 #49 #50 #62 #74 #82 #132: ghost presses, touch that died): a full-screen page over the game that draws the touch controls where
    //   they are, every finger where Android reports it with the control it would press (touch_ui.c's own decision for a finger landing there), and a log of the
    //   fingers landing and lifting. Save writes the log to touch_test.txt, which the debug report carries. Nothing reaches the game while it is open
    private static void touchTest(Activity a) {
        if (dlg != null) dlg.dismiss();
        Dialog d = new Dialog(a, android.R.style.Theme_Black_NoTitleBar_Fullscreen);
        final List<String> log = new ArrayList<>(); final long t0 = android.os.SystemClock.uptimeMillis();
        final Map<Integer, String> held = new HashMap<>(); final Map<Integer, Long> down = new HashMap<>();
        final android.graphics.Paint ring = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG), fill = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG), txt = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG);
        ring.setStyle(android.graphics.Paint.Style.STROKE); ring.setStrokeWidth(dp(a, 2)); txt.setColor(Color.WHITE); txt.setTextSize(dp(a, 13)); txt.setShadowLayer(dp(a, 2), 0, 0, Color.BLACK);
        final String layout; String lay; try { lay = nativeTouchLayout(); } catch (UnsatisfiedLinkError e) { lay = ""; } layout = lay == null ? "" : lay;
        final int[] game = new int[2]; a.getWindow().getDecorView().getLocationOnScreen(game);
        View v = new View(a) {
            final int[] me = new int[2];
            @Override protected void onDraw(android.graphics.Canvas c) {
                c.drawColor(0xE0101216); getLocationOnScreen(me); float ox = game[0] - me[0], oy = game[1] - me[1];
                for (String l : layout.split("\n")) { String[] f = l.split(" "); if (f.length < 5) continue;
                    float x = Float.parseFloat(f[1]) + ox, y = Float.parseFloat(f[2]) + oy, r = Float.parseFloat(f[3]); boolean on = f[4].equals("1");
                    ring.setColor(on ? 0x99FFFFFF : 0x33FFFFFF); c.drawCircle(x, y, r, ring); txt.setAlpha(on ? 200 : 80); c.drawText(f[0], x - txt.measureText(f[0]) / 2, y + dp(a, 5), txt); }
                txt.setAlpha(255);
                c.drawText(t(a, "Touch anywhere. Each finger: where the phone reports it, and the control it presses. Back closes."), dp(a, 16), dp(a, 24), txt);
                int y = dp(a, 48); for (int i = Math.max(0, log.size() - 10); i < log.size(); i++) { c.drawText(log.get(i), dp(a, 16), y, txt); y += dp(a, 18); }
                for (int i = 0; i < pts.length; i++) if (pts[i] != null) { fill.setColor(0x8800C2FF); c.drawCircle(pts[i][0], pts[i][1], dp(a, 28), fill);
                    String n = "#" + i + " " + held.getOrDefault(i, ""); c.drawText(n, pts[i][0] + dp(a, 32), pts[i][1] - dp(a, 32), txt); }
                c.drawText(t(a, "Fingers down: %d", held.size()), dp(a, 16), getHeight() - dp(a, 16), txt);
            }
            final float[][] pts = new float[16][];
            @Override public boolean onTouchEvent(android.view.MotionEvent e) {
                getLocationOnScreen(me); float ox = me[0] - game[0], oy = me[1] - game[1];
                int act = e.getActionMasked(), idx = e.getActionIndex(); String ts = String.format(java.util.Locale.ROOT, "%7.2f s", (android.os.SystemClock.uptimeMillis() - t0) / 1000.0);
                if (act == android.view.MotionEvent.ACTION_DOWN || act == android.view.MotionEvent.ACTION_POINTER_DOWN) {
                    int id = e.getPointerId(idx); float x = e.getX(idx), y = e.getY(idx); String tg; try { tg = nativeTouchTarget(x + ox, y + oy); } catch (UnsatisfiedLinkError er) { tg = "?"; }
                    held.put(id, tg); down.put(id, android.os.SystemClock.uptimeMillis());
                    log.add(String.format(java.util.Locale.ROOT, "%s  down #%d at (%.0f, %.0f) → %s", ts, id, x + ox, y + oy, tg)); }
                else if (act == android.view.MotionEvent.ACTION_UP || act == android.view.MotionEvent.ACTION_POINTER_UP) {
                    int id = e.getPointerId(idx); Long w = down.remove(id); String tg = held.remove(id); if (id < pts.length) pts[id] = null;
                    log.add(String.format(java.util.Locale.ROOT, "%s  up   #%d (%s) after %.2f s", ts, id, tg, w == null ? 0 : (android.os.SystemClock.uptimeMillis() - w) / 1000.0)); }
                else if (act == android.view.MotionEvent.ACTION_CANCEL) { log.add(ts + "  cancel: the phone took every finger (" + held.size() + ")"); held.clear(); down.clear(); java.util.Arrays.fill(pts, null); }
                if (act != android.view.MotionEvent.ACTION_UP && act != android.view.MotionEvent.ACTION_CANCEL)
                    for (int k = 0; k < e.getPointerCount(); k++) { int id = e.getPointerId(k); if (id < pts.length && held.containsKey(id) && !(k == idx && act == android.view.MotionEvent.ACTION_POINTER_UP)) pts[id] = new float[] { e.getX(k), e.getY(k) }; }
                if (log.size() > 2000) log.subList(0, 1000).clear();
                invalidate(); return true;
            }
        };
        android.widget.FrameLayout root = new android.widget.FrameLayout(a); root.addView(v);
        LinearLayout bar = new LinearLayout(a); bar.setGravity(Gravity.END);
        android.widget.FrameLayout.LayoutParams bl = new android.widget.FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.END); bl.setMargins(0, 0, dp(a, 16), dp(a, 12)); root.addView(bar, bl);
        button(a, bar, t(a, "Save for a bug report"), true, () -> {
            try (java.io.FileWriter w = new java.io.FileWriter(new File(GameSettings.dir(a), "touch_test.txt"))) {
                w.write("Touch test, " + new java.util.Date() + "\nScreen layout (control x y radius shown):\n" + layout + "\n"); for (String l : log) w.write(l + "\n"); }
            catch (IOException e) { }
            android.widget.Toast.makeText(a, t(a, "Saved: it goes into the next debug report (System → Make a debug report)."), android.widget.Toast.LENGTH_LONG).show(); });
        button(a, bar, t(a, "Close"), false, d::dismiss);
        d.setContentView(root); hideBars(d.getWindow()); d.show(); hideBars(d.getWindow());
    }
    // The Online page: local play (Wi-Fi), friends over a VPN, and online play through a room server (OnlineBridge.java, dm/server). The older online room (hle_relay.c)
    //   keeps a card only while one is still set, to leave it: online play replaces it
    private static void online(Activity a) {
        together(a);
        heading(a, t(a, "Local play"));
        String[][] ldn = { { "", t(a, "Auto"), t(a, "Auto: starts when you press Y (the Y-Comm) and stops 10 minutes after you last used it. For a Max Raid's Invite Others, press Y once before, or choose On.") },
            { "off", t(a, "Off"), t(a, "Off: the game says local play is unavailable.") },
            { "solo", t(a, "Solo (den skip)"), t(a, "Solo (den skip): \"Invite Others\" at a Max Raid Den opens a lobby on this phone only, with no Wi-Fi, and mods may stay on. Use it with the clock's +1 day (System).") },
            { "1", t(a, "On"), GameSettings.galar(a) ? t(a, "On: link battles, trades and raids with phones on the same Wi-Fi.") : za(a) ? t(a, "On: trades and link battles with phones on the same Wi-Fi.") : t(a, "On: trades with phones on the same Wi-Fi.") } };
        if (za(a)) { if (GameSettings.get(a, "DM_LDN").equals("1")) GameSettings.set(a, "DM_LDN", "");   // (Z-A: on is the default now, hle_ldn.c is_za)
            ldn[0][2] = t(a, "Auto: on when you open Link Play. Trades and link battles with phones on the same Wi-Fi."); }
        choice(a, "DM_LDN", t(a, "Local play"), GameSettings.galar(a) ? ldn : za(a) ? new String[][] { ldn[0], ldn[1] } : new String[][] { { "", ldn[1][1], ldn[1][2] }, ldn[3] });   // (Solo: Sword / Shield's den lobby, hle_ldn.c)
        // Friends over a VPN (DM_LDN_PEERS, hle_ldn.c peers): Tailscale, ZeroTier and the like give each phone an address the other can reach from anywhere; with the
        //   friends' addresses here, local play runs over that network with them (announcements and broadcasts sent to them straight). Applies from the next start
        heading(a, t(a, "Play with friends over a VPN"));
        note(a, t(a, "Local play with friends anywhere, without a server: install a VPN app such as Tailscale on both phones, sign in to the same network, and enter your friend's address here (as the VPN app shows it, like 100.101.102.103). Local play must be on. Separate more than one address with commas."));
        { String pe = GameSettings.get(a, "DM_LDN_PEERS"); LinearLayout c2 = card(a);
          titleRow(a, c2, pe.isEmpty() ? t(a, "No friend's address (Wi-Fi only)") : t(a, "Friends: %s", pe), null);
          EditText ad = field(a, c2, t(a, "friend's address (100.x.y.z)")); ad.setText(pe);
          LinearLayout r2 = new LinearLayout(a); c2.addView(r2);
          button(a, r2, t(a, "Save"), true, () -> { String v = ad.getText().toString().trim().replaceAll("[\\s;]+", ",");
              if (!v.isEmpty() && !v.matches("[0-9.,:]+")) { say(t(a, "Enter the address as numbers, like 100.101.102.103.")); return; }
              GameSettings.set(a, "DM_LDN_PEERS", v); peersNow(a); go("online"); });
          if (!pe.isEmpty()) button(a, r2, t(a, "Clear"), false, () -> { GameSettings.set(a, "DM_LDN_PEERS", ""); peersNow(a); go("online"); }); }
        if (za(a)) note(a, t(a, "Plays with ZA Recomp on PC too (Pokémon Legends: Z-A 2.0.2): on the same Wi-Fi, Link Play > Nearby Players finds each other. Over a VPN, enter the PC's VPN address below; nothing needs setting on the PC.").replace("below", "above"));   // (hle_zald.c)
        onlinePlay(a);
        // the older online room (hle_relay.c), while one is still set: online play above replaces it (GameActivity turns it off while a room server is set)
        String room = GameSettings.get(a, "DM_RELAY_ROOM");
        if (!room.isEmpty()) {
            heading(a, t(a, "Online room"));
            LinearLayout c = card(a); titleRow(a, c, t(a, "Room: %s", room), RESTART.contains("DM_RELAY_ROOM") ? t(a, "Applies next start") : null);
            c.addView(text(a, t(a, "This is the older online room. Online play above replaces it: leave it, then use a room server."), 13, SUB, false));
            LinearLayout r = new LinearLayout(a); c.addView(r);
            button(a, r, t(a, "Leave room"), false, () -> { GameSettings.set(a, "DM_RELAY_ROOM", ""); RESTART.add("DM_RELAY_ROOM"); go("online"); });
        }
    }
    // Online play (OnlineBridge.java): a room server's rooms made into a local network for the game's own local play, so its link battles, trades and raids (Max Raids,
    //   Tera Raids, the Union Circle) run with players anywhere. The server: the player's own free Cloudflare Worker or a PC (dm/server). Setting one needs a restart
    //   once (the bridge's address goes to local play as the engine starts, GameActivity.online); rooms are joined and left at once after that. Texts typed into the
    //   page's fields are kept across its redraws (a player joining redraws it)
    private static final Map<String, String> draft = new HashMap<>();
    private static List<OnlineBridge.Room> browsed; private static String browseNote = ""; private static boolean createPublic = true;
    private static EditText draftField(Activity a, LinearLayout p, String hint, String key, String def) {
        EditText e = field(a, p, hint); e.setText(draft.containsKey(key) ? draft.get(key) : def);
        e.addTextChangedListener(new android.text.TextWatcher() {
            public void beforeTextChanged(CharSequence s, int x, int y, int z) { } public void onTextChanged(CharSequence s, int x, int y, int z) { }
            public void afterTextChanged(android.text.Editable s) { draft.put(key, s.toString()); } });
        return e;
    }
    // the name others see in the room: the player's, else one made up once
    static String onlineName(android.content.Context c) {
        String n = GameSettings.get(c, "DM_ONLINE_NAME");
        if (n.isEmpty()) { n = "Trainer " + (100 + new java.util.Random().nextInt(900)); GameSettings.set(c, "DM_ONLINE_NAME", n); }
        return n;
    }
    // a room's password stays out of env.txt (the debug report carries env.txt as settings.txt)
    static String onlinePass(android.content.Context c) { return c.getSharedPreferences("online", 0).getString("pass", ""); }
    static void onlineJoin(android.content.Context c, String code, String pass) {
        GameSettings.set(c, "DM_ONLINE_ROOM", code); c.getSharedPreferences("online", 0).edit().putString("pass", pass).apply();
        OnlineBridge.inRoom = in -> live("DM_LDN_ROOM", in ? "1" : "0");   // (local play's Auto: on while in a room)
        android.content.Context app = c.getApplicationContext(); OnlineBridge.onSaid = (n, x) -> new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> said(app, n, x));
        OnlineBridge.get().join(GameSettings.get(c, "DM_ONLINE_SERVER"), code, pass, onlineName(c), OnlineBridge.family(GameSettings.game(c)[0]), Together.withMods(GameSettings.version(c), modsNow(c)));
    }
    // the friends' addresses and the online bridge's to the running engine: at once
    private static boolean peersNow(Activity a) { String pe = GameActivity.onlinePeers(a); if (pe == null) return false; try { return nativeSetting("DM_LDN_PEERS", pe); } catch (UnsatisfiedLinkError e) { return false; } }
    private static boolean ldnOn(Activity a) { String m = GameSettings.get(a, "DM_LDN"); return m.equals("1") || m.isEmpty() && (GameSettings.galar(a) || za(a)); }   // (Auto: on while in a room; Z-A: always)
    private static void onlineLeave(Activity a) { OnlineBridge.get().leave(); GameSettings.set(a, "DM_ONLINE_ROOM", ""); a.getSharedPreferences("online", 0).edit().remove("pass").apply(); }
    // ---------- Play together: the Online page's first part (Together.java) ----------
    // One tap makes a room on the room server (the project's own while none is set) and joins it; a friend's code joins theirs. Then who is in the room, its messages, and
    //   the game's own session as the engine sees it (nativeRoom): who plays, who has other mods, Remove for the host, and the games around while in none. Looked at
    //   again once a second while the page is open, drawn again only when something changed and nobody types
    private static List<String> modLines; private static String drawnOnline = ""; private static TextView talkView; private static long toldAt; private static boolean making;
    static synchronized String modsNow(android.content.Context c) {   // the mods of this start (a mod switched on later applies from the next one) and the cheats as they are now
        File d = GameSettings.dir(c); if (modLines == null) modLines = Together.mods(new File(d, "mods"));
        return Together.value(modLines, new File(d, "cheats"));
    }
    static void tellMods(android.content.Context c) { android.content.Context app = c.getApplicationContext(); new Thread(() -> live("DM_LDN_MODS", modsNow(app)), "online-mods").start(); }
    private static String roomNow() { try { byte[] b = nativeRoom(); return b == null ? "" : new String(b, java.nio.charset.StandardCharsets.UTF_8); } catch (UnsatisfiedLinkError e) { return ""; } }
    static boolean inSession() { return roomNow().startsWith("role\t"); }   // (hosting or joined: hle_zald.c)
    private static String way(Activity a) { int r = OnlineBridge.get().rtt(); return r < 0 ? "" : r < 150 ? t(a, "good connection") : r < 350 ? t(a, "fair connection") : t(a, "slow connection"); }   // (to the room server and back)
    private static String onlineNow() { OnlineBridge b = OnlineBridge.get(); StringBuilder s = new StringBuilder(roomNow()).append(b.state()).append(b.error()).append(b.code()).append(making).append(b.rtt() < 0 ? 0 : b.rtt() < 150 ? 1 : b.rtt() < 350 ? 2 : 3);
        for (OnlineBridge.Member m : b.members()) s.append('\n').append(m.id).append(m.name).append(m.version).append(m.away); return s.toString(); }
    private static boolean typing() {   // a text field with the keyboard open: a redraw would close it
        View f = dlg == null ? null : dlg.getCurrentFocus(); if (!(f instanceof EditText)) return false; if (android.os.Build.VERSION.SDK_INT < 30) return true;
        android.view.WindowInsets w = f.getRootWindowInsets(); return w != null && w.isVisible(android.view.WindowInsets.Type.ime()); }
    private static void freshOnline() { if (dlg == null || !dlg.isShowing() || !page.equals("online")) return; showTalk(); if (ask == null && !typing() && !onlineNow().equals(drawnOnline)) redraw(); }
    private static void showTalk() {   // the room's last messages, in place: also while the player types one
        TextView v = talkView; if (v == null) return; List<OnlineBridge.Said> l = OnlineBridge.get().said(); StringBuilder s = new StringBuilder();
        for (OnlineBridge.Said m : l.subList(Math.max(0, l.size() - 6), l.size())) s.append(s.length() == 0 ? "" : "\n").append(short_(m.name, 24)).append(": ").append(short_(m.text, 200));
        if (!s.toString().contentEquals(v.getText())) v.setText(s); v.setVisibility(s.length() == 0 ? View.GONE : View.VISIBLE); }
    private static String short_(String s, int n) { s = s.replaceAll("\\p{Cntrl}+", " ").trim(); return s.length() > n ? s.substring(0, n) + "…" : s; }
    // a message from the room (text null: that player joined): over the game a short notice, one in 3 s at most, unless switched off; in the menu its status line
    private static void said(android.content.Context c, String name, String text) {
        String l = text == null ? T.t(c, "%s joined the room", short_(name, 24)) : short_(name, 24) + ": " + short_(text, 100);
        if (dlg != null && dlg.isShowing()) { if (!page.equals("online")) say(l); return; }
        long t = android.os.SystemClock.uptimeMillis(); if (GameSettings.get(c, "DM_ONLINE_TALK").equals("off") || toldAt != 0 && t - toldAt < 3000) return; toldAt = t;
        android.widget.Toast.makeText(c, l, android.widget.Toast.LENGTH_LONG).show();
    }
    private static void useServer(Activity a, String v) {   // a room server set (or another one), to the running engine at once
        if (!GameSettings.get(a, "DM_ONLINE_SERVER").isEmpty()) onlineLeave(a);
        GameSettings.set(a, "DM_ONLINE_SERVER", v); String old = GameSettings.get(a, "DM_RELAY_ROOM"); GameSettings.set(a, "DM_RELAY_ROOM", "");   // (the older online room would take local play over: set at this start, gone from the next)
        if (!peersNow(a) || !old.isEmpty()) RESTART.add("DM_ONLINE_SERVER"); browsed = null; browseNote = ""; needLdn(a);
    }
    private static void needLdn(Activity a) { if (!ldnOn(a)) { set(a, "DM_LDN", GameSettings.galar(a) || za(a) ? "" : "1"); say(t(a, "Local play is on now: online play runs through it.")); } }
    private static void ready(Activity a) { if (GameSettings.get(a, "DM_ONLINE_SERVER").isEmpty()) useServer(a, OnlineBridge.OFFICIAL); else needLdn(a); }
    private static void makeRoom(Activity a, String name, String pass, boolean pub) {
        if (making) return; making = true; say(t(a, "Making the room…"));
        String srv = GameSettings.get(a, "DM_ONLINE_SERVER"), fam = OnlineBridge.family(GameSettings.game(a)[0]), ver = GameSettings.version(a), n = name.isEmpty() ? t(a, "%s's room", onlineName(a)) : name;
        new Thread(() -> { String code = null, why = null;
            try { code = OnlineBridge.create(srv, n, fam, ver, pass, pub); } catch (Exception e) { why = String.valueOf(e.getMessage()); }
            final String cd = code, w = why;
            a.runOnUiThread(() -> { making = false; if (cd == null) { say(t(a, "Can't reach the server (%s).", w)); freshOnline(); return; }
                draft.remove("rname"); draft.remove("rpass"); onlineJoin(a, cd, pass); say(t(a, "Room made. Its code is %s: give it to your friends.", cd)); if (page.equals("online")) go("online"); }); }, "online-make").start();
    }
    private static void flat(View b) { ((LinearLayout.LayoutParams) b.getLayoutParams()).topMargin = 0; }   // a button beside text, centred: its margin above would push it out of the row
    private static void line(Activity a, LinearLayout c, String s, int color) { TextView v = text(a, s, 14, color, false); v.setPadding(0, dp(a, 4), 0, 0); c.addView(v); }
    private static void together(Activity a) {
        OnlineBridge b = OnlineBridge.get(); OnlineBridge.State st = b.state(); OnlineBridge.Room rm = b.room(); String err = b.error(); Together g = Together.parse(roomNow()); drawnOnline = onlineNow(); talkView = null;
        OnlineBridge.listener = () -> a.runOnUiThread(GameMenu::freshOnline); tellMods(a);
        heading(a, t(a, "Play together"));
        LinearLayout c = card(a); c.postDelayed(new Runnable() { public void run() { if (c.isAttachedToWindow()) { freshOnline(); c.postDelayed(this, 1000); } } }, 1000);
        if (st == OnlineBridge.State.OFF) {
            titleRow(a, c, t(a, "Play online with friends"), null);
            under(a, c, GameSettings.galar(a) ? t(a, "Trades, battles and Max Raids with friends anywhere. Make a room and send its code, or enter a friend's.") : za(a) ? t(a, "Trades and link battles with friends anywhere. Make a room and send its code, or enter a friend's.") : t(a, "Trade Pokémon with friends anywhere. Make a room and send its code, or enter a friend's."));
            if (GameSettings.get(a, "DM_ONLINE_SERVER").isEmpty()) under(a, c, t(a, "Uses the project's free room server (%s). Your room name, messages and the game's link traffic pass through it.", OnlineBridge.OFFICIAL));
            LinearLayout r = new LinearLayout(a); c.addView(r);
            button(a, r, making ? t(a, "Making the room…") : t(a, "Make a room"), true, () -> { ready(a); makeRoom(a, "", "", false); redraw(); });
            LinearLayout jc = card(a); titleRow(a, jc, t(a, "Join with a code"), null);
            EditText cd = draftField(a, jc, t(a, "room code, or the whole invitation"), "jcode", ""), pw = draftField(a, jc, t(a, "password (if it has one)"), "jpass", "");
            LinearLayout jr = new LinearLayout(a); jc.addView(jr);
            button(a, jr, t(a, "Join"), true, () -> { String v = Together.code(cd.getText().toString()); if (v.isEmpty()) { say(t(a, "Enter the room's code, like K7QX2M.")); return; }
                String p = pw.getText().toString(); draft.remove("jcode"); draft.remove("jpass"); ready(a); onlineJoin(a, v, p); go("online"); });
        } else {
            boolean in = st == OnlineBridge.State.IN_ROOM; String code = b.code().isEmpty() ? GameSettings.get(a, "DM_ONLINE_ROOM") : b.code(), title;
            if (in && rm != null) title = t(a, "Room \"%s\" · code %s", rm.name, rm.code);
            else if (st == OnlineBridge.State.RETRYING) title = err.equals("lost") ? t(a, "Connection lost: connecting again…") : t(a, "Can't reach the server: trying again…");
            else if (st == OnlineBridge.State.REFUSED) title = err.equals("password") ? t(a, "Wrong password.") : err.equals("full") ? t(a, "The room is full.")
                : err.equals("game") ? t(a, "That room is for another game.") : err.equals("gone") ? t(a, "That room doesn't exist any more.") : t(a, "The server turned the room down.");
            else title = t(a, "Connecting to the server…");
            List<OnlineBridge.Member> ms = b.members(); titleRow(a, c, title, in ? t(a, "%d of %d players", ms.size(), rm == null ? 8 : rm.max) + (way(a).isEmpty() ? "" : " · " + way(a)) : null);
            if (in) { String mine = GameSettings.version(a); for (OnlineBridge.Member m : ms) if (m.id == b.myId()) mine = m.version;
                for (OnlineBridge.Member m : ms) { boolean us = m.id == b.myId(), ver = !m.version.isEmpty() && !Together.version(m.version).equals(Together.version(mine)), mod = !ver && !m.version.isEmpty() && !Together.sameMods(m.version, mine);
                    line(a, c, "• " + (us ? t(a, "%s (you)", m.name) : m.away ? t(a, "%s: connection lost, waiting for them", m.name) : ver ? t(a, "%s: another game version (%s)", m.name, Together.version(m.version))
                        : mod ? t(a, "%s: other mods or cheats than yours", m.name) : m.name), !us && (ver || mod || m.away) ? WARN : TEXT); }
                if (ms.size() < 2) under(a, c, t(a, "Nobody else is here yet: send the invitation to your friends.")); }
            LinearLayout r = new LinearLayout(a); c.addView(r);
            if (in) { button(a, r, t(a, "Invite"), true, () -> { String inv = t(a, "Play %s with me! In the app: menu, Online, Join with a code: %s", GameSettings.game(a)[1], code);
                    try { a.startActivity(Intent.createChooser(new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, inv), null)); } catch (Exception e) { say(t(a, "Room code %s copied.", code)); } });
                button(a, r, t(a, "Copy code"), false, () -> { android.content.ClipboardManager cm = (android.content.ClipboardManager) a.getSystemService(android.content.Context.CLIPBOARD_SERVICE);
                    if (cm != null) cm.setPrimaryClip(android.content.ClipData.newPlainText("room", code)); say(t(a, "Room code %s copied.", code)); }); }
            if (st == OnlineBridge.State.REFUSED && !code.isEmpty() && !err.equals("gone")) {
                EditText pw = err.equals("password") ? draftField(a, c, t(a, "password"), "jpass", "") : null;
                button(a, r, t(a, "Try again"), true, () -> { String p = pw == null ? onlinePass(a) : pw.getText().toString(); draft.remove("jpass"); onlineJoin(a, code, p); go("online"); }); }
            button(a, r, t(a, "Leave room"), false, () -> { onlineLeave(a); go("online"); });
            if (in) {
                LinearLayout tc = card(a); titleRow(a, tc, t(a, "Messages"), null); talkView = text(a, "", 14, TEXT, false); talkView.setPadding(0, dp(a, 4), 0, 0); tc.addView(talkView); showTalk();
                LinearLayout q = null; int qn = 0;   // (two on a line: they fit in every language)
                for (String s : new String[] { GameSettings.galar(a) ? t(a, "Raid open!") : t(a, "Trade?"), t(a, "Ready"), t(a, "One moment"), t(a, "Thanks!") }) { if (qn++ % 2 == 0) { q = new LinearLayout(a); tc.addView(q); } button(a, q, s, false, () -> { if (!b.say(s)) say(t(a, "Not sent: no connection to the room.")); }); }
                EditText m = draftField(a, tc, t(a, "message to the room"), "talk", ""); m.setFilters(new android.text.InputFilter[] { new android.text.InputFilter.LengthFilter(200) });
                LinearLayout s = new LinearLayout(a); tc.addView(s);
                Runnable send = () -> { if (m.getText().toString().trim().isEmpty()) return; if (b.say(m.getText().toString())) m.setText(""); else say(t(a, "Not sent: no connection to the room.")); };
                m.setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_SEND); m.setOnEditorActionListener((v, id, e) -> { if (id != android.view.inputmethod.EditorInfo.IME_ACTION_SEND) return false; send.run(); return true; });
                button(a, s, t(a, "Send"), true, send);
                boolean tell = !GameSettings.get(a, "DM_ONLINE_TALK").equals("off");
                toggle(a, t(a, "Show messages over the game"), t(a, "A short notice when someone in the room writes or joins."), tell, () -> { GameSettings.set(a, "DM_ONLINE_TALK", tell ? "off" : ""); redraw(); });
            }
        }
        // the game's own session, by Wi-Fi or room alike
        if (g.in) { LinearLayout sc = card(a); titleRow(a, sc, g.host ? t(a, "Your link session") : t(a, "Link session"), t(a, "%d of %d players", g.players, g.max));
            for (Together.Player p : g.list) { LinearLayout row = new LinearLayout(a); row.setGravity(Gravity.CENTER_VERTICAL); boolean o = g.otherMods(p); String n = p.name.isEmpty() ? t(a, "Player %d", p.node + 1) : p.name;
                row.addView(text(a, "• " + (p.us ? t(a, "%s (you)", n) : o ? t(a, "%s: other mods or cheats than yours", n) : n), 14, o ? WARN : TEXT, false), new LinearLayout.LayoutParams(0, -2, 1));
                if (g.host && !p.us) flat(button(a, row, t(a, "Remove"), false, () -> confirm(a, t(a, "Remove %s from your session? They can't come back for a minute.", n), t(a, "Remove"), () -> { boolean ok = false; try { ok = nativeKick(p.node); } catch (UnsatisfiedLinkError e) { }
                    say(ok ? t(a, "%s was removed.", n) : t(a, "%s is not in the session any more.", n)); redraw(); })));
                sc.addView(row); }
            for (Together.Player p : g.list) if (g.otherMods(p)) { under(a, sc, GameSettings.galar(a) ? t(a, "Other mods can make a battle or raid drift apart or stop. If that happens, use the same mods on every phone.") : t(a, "Other mods can make a trade fail. If that happens, use the same mods on both phones.")); break; }
        } else if (!g.near.isEmpty()) { LinearLayout nc = card(a); titleRow(a, nc, t(a, "Games open now"), null);
            for (Together.Near n : g.near) line(a, nc, "• " + (n.name.isEmpty() ? "?" : n.name) + " · " + t(a, "%d of %d players", n.players, n.max) + " · " + (n.online ? t(a, "online room") : t(a, "Wi-Fi")), TEXT);
            under(a, nc, GameSettings.galar(a) ? t(a, "Join from inside the game: open the Y-Comm (Y).") : za(a) ? t(a, "Join from inside the game: Link Play, then Nearby Players.") : t(a, "Join from inside the game: talk to Simona at the Trading Post.")); }
        if (GameSettings.galar(a)) { LinearLayout h = card(a); titleRow(a, h, t(a, "In the game"), null);
            under(a, h, t(a, "Trade or battle: everyone presses Y and picks Link Trade or Link Battle, with the same Link Code."));
            under(a, h, t(a, "Max Raid: one player picks Invite Others at the den; the others press Y and pick the raid from the list.")); }
        else if (za(a)) { LinearLayout h = card(a); titleRow(a, h, t(a, "In the game"), null);
            under(a, h, t(a, "Trade or battle: both players open Link Play in the game's menu, pick Nearby Players (also when your friend is far away: the room makes you neighbours), and enter the same Link Code.")); }
        else if (GameSettings.arceus(a)) { LinearLayout h = card(a); titleRow(a, h, t(a, "In the game"), null);
            under(a, h, t(a, "Trade: both players talk to Simona at the Trading Post in Jubilife Village, choose to trade with someone nearby (also when your friend is far away: the room makes you neighbours), and enter the same Link Code.")); }
    }
    private static void onlinePlay(Activity a) {
        heading(a, t(a, "Room server and open rooms"));
        note(a, GameSettings.galar(a) ? t(a, "Link battles, trades and raids with players anywhere, through a room server. It's free: host your own on Cloudflare in a few minutes (the project's dm/server folder explains how), or use a friend's. Works on mobile data too.") : za(a) ? t(a, "Link battles and trades with players anywhere, through a room server. It's free: host your own on Cloudflare in a few minutes (the project's dm/server folder explains how), or use a friend's. Works on mobile data too.") : t(a, "Trades with players anywhere, through a room server. It's free: host your own on Cloudflare in a few minutes (the project's dm/server folder explains how), or use a friend's. Works on mobile data too."));
        OnlineBridge b = OnlineBridge.get(); String srv = GameSettings.get(a, "DM_ONLINE_SERVER"); boolean up = b.port() > 0;
        { LinearLayout c = card(a);
          titleRow(a, c, srv.isEmpty() ? t(a, "No room server") : t(a, "Server: %s", srv), RESTART.contains("DM_ONLINE_SERVER") ? t(a, "Applies next start") : null);
          EditText sv = draftField(a, c, t(a, "server address (like name.workers.dev)"), "server", srv.isEmpty() ? OnlineBridge.OFFICIAL : srv);   // (the project's own server offered; nothing connects until Save)
          LinearLayout r = new LinearLayout(a); c.addView(r);
          button(a, r, t(a, "Save"), true, () -> { String v = sv.getText().toString().trim().replaceAll("/+$", ""); draft.remove("server");
              if (v.isEmpty() || v.equals(srv)) { go("online"); return; }
              useServer(a, v); go("online"); });
          if (!srv.isEmpty()) button(a, r, t(a, "Clear"), false, () -> { onlineLeave(a); GameSettings.set(a, "DM_ONLINE_SERVER", ""); draft.remove("server"); browsed = null; peersNow(a); go("online"); }); }
        if (srv.isEmpty()) return;
        { LinearLayout c = card(a); titleRow(a, c, t(a, "Your name in rooms"), null);
          EditText nm = draftField(a, c, t(a, "your name"), "name", onlineName(a));
          LinearLayout r = new LinearLayout(a); c.addView(r);
          button(a, r, t(a, "Save"), false, () -> { String v = nm.getText().toString().trim(); if (!v.isEmpty()) GameSettings.set(a, "DM_ONLINE_NAME", v.length() > 32 ? v.substring(0, 32) : v); draft.remove("name"); go("online"); }); }
        if (!up) { note(a, t(a, "Online play starts with the next start of the game: restart it, then come back here to find or make a room.")); return; }
        if (!ldnOn(a)) note(a, t(a, "Local play is off (above): turn it on, or the game won't see the room."));
        // the open rooms of this game (Sword and Shield together, Scarlet and Violet together: OnlineBridge.family)
        { LinearLayout c = card(a); titleRow(a, c, t(a, "Open rooms"), null);
          if (!browseNote.isEmpty()) { TextView n = text(a, browseNote, 13, SUB, false); n.setPadding(0, dp(a, 4), 0, 0); c.addView(n); }
          EditText pw = browsed != null && !browsed.isEmpty() ? draftField(a, c, t(a, "password (for rooms with 🔒)"), "bpass", "") : null;
          if (browsed != null) for (OnlineBridge.Room rm : browsed) {
              LinearLayout row = new LinearLayout(a); row.setGravity(Gravity.CENTER_VERTICAL); row.setPadding(0, dp(a, 6), 0, 0);
              TextView rt = text(a, (rm.password ? "🔒 " : "") + rm.name + "\n" + t(a, "%d of %d players · version %s", rm.players, rm.max, rm.version.isEmpty() ? "?" : rm.version), 14, TEXT, false);
              row.addView(rt, new LinearLayout.LayoutParams(0, -2, 1));
              flat(button(a, row, t(a, "Join"), true, () -> { String p = pw == null ? "" : pw.getText().toString();
                  if (rm.password && p.isEmpty()) { say(t(a, "This room has a password: enter it above Join.")); return; }
                  onlineJoin(a, rm.code, rm.password ? p : ""); go("online"); }));
              c.addView(row);
          }
          LinearLayout r = new LinearLayout(a); c.addView(r);
          button(a, r, browsed == null ? t(a, "Find rooms") : t(a, "Refresh"), browsed == null, () -> { browseNote = t(a, "Looking for rooms…"); go("online");
              String fam = OnlineBridge.family(GameSettings.game(a)[0]);
              new Thread(() -> { List<OnlineBridge.Room> l = null; String note;
                  try { l = OnlineBridge.rooms(srv, fam); note = l.isEmpty() ? t(a, "No open rooms for this game right now. Make one below, or join a friend's with its code.") : ""; }
                  catch (Exception e) { note = t(a, "Can't reach the server (%s).", String.valueOf(e.getMessage())); }
                  final List<OnlineBridge.Room> got = l; final String n = note;
                  a.runOnUiThread(() -> { browsed = got; browseNote = n; if (dlg != null && dlg.isShowing() && page.equals("online")) redraw(); }); }, "online-rooms").start(); }); }
        // a new room: its name, a password if wanted, listed or not
        { LinearLayout c = card(a); titleRow(a, c, t(a, "Make a room with a name or password"), null);
          EditText nm = draftField(a, c, t(a, "room name"), "rname", t(a, "%s's room", onlineName(a)));
          EditText pw = draftField(a, c, t(a, "password (optional)"), "rpass", "");
          LinearLayout chips = new LinearLayout(a); chips.setPadding(0, dp(a, 10), 0, 0); c.addView(chips);
          for (int k = 0; k < 2; k++) { boolean pub = k == 0; TextView p = pill(a, pub ? t(a, "Listed") : t(a, "Code only"), createPublic == pub);
              p.setOnClickListener(v -> { createPublic = pub; redraw(); }); LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2); lp.rightMargin = dp(a, 8); chips.addView(p, lp); }
          TextView d = text(a, createPublic ? t(a, "Listed: everyone playing this game sees it under Open rooms.") : t(a, "Code only: only players you give the code to can join."), 13, SUB, false);
          d.setPadding(0, dp(a, 6), 0, 0); c.addView(d);
          LinearLayout r = new LinearLayout(a); c.addView(r);
          button(a, r, t(a, "Make the room"), true, () -> { needLdn(a); makeRoom(a, nm.getText().toString().trim(), pw.getText().toString(), createPublic); }); }
    }
    // About: whether this copy is an official build (BuildSigner: signed with the release key), the credits, and the licences the APK carries (assets/licenses,
    //   build_apk.py). The app is GPL-3.0-or-later (its older code also MIT): its copyright and licence notice must stay with every copy, so a repack that strips this page breaks the licence
    private static String asset(Activity a, String name) {
        try (java.io.InputStream in = a.getAssets().open(name)) {
            java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream(); byte[] b = new byte[8192]; for (int n; (n = in.read(b)) > 0; ) o.write(b, 0, n); return o.toString("UTF-8");
        } catch (Exception e) { return ""; }
    }
    private static void reveal(Activity a, LinearLayout c, String label, String full) {   // a licence's text, folded until tapped
        TextView txt = text(a, full, 11, SUB, false); txt.setTypeface(Typeface.MONOSPACE); txt.setTextIsSelectable(true); txt.setVisibility(View.GONE);
        TextView b = text(a, label, 13, accent(a), true); b.setPadding(0, dp(a, 8), 0, dp(a, 2));
        b.setOnClickListener(v -> txt.setVisibility(txt.getVisibility() == View.GONE ? View.VISIBLE : View.GONE));
        c.addView(b); c.addView(txt);
    }
    private static void about(Activity a) {
        String[] app = GameSettings.app(a), sg = BuildSigner.digests(a); boolean official = BuildSigner.official(sg);
        String ver = ""; try { ver = a.getPackageManager().getPackageInfo(a.getPackageName(), 0).versionName; } catch (Exception e) { }
        String dl = "https://" + app[1] + "/releases";
        heading(a, app[0] + (ver == null || ver.isEmpty() ? "" : " v" + ver));
        LinearLayout c = card(a); titleRow(a, c, official ? t(a, "Official build") : t(a, "Unofficial build"), null);
        c.addView(text(a, official ? t(a, "Signed with the %s release key.", app[0])
                                   : t(a, "This copy was not signed by the %s project (signer %s). It may have been changed.", app[0], sg.length > 0 && sg[0].length() >= 16 ? sg[0].substring(0, 16) : "?"),
                       13, SUB, false));
        TextView link = text(a, t(a, "Official downloads: %s", dl), 13, accent(a), false); link.setPadding(0, dp(a, 6), 0, 0);
        link.setOnClickListener(v -> { try { a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(dl))); } catch (Exception e) { } });
        c.addView(link);
        updates(a, official);
        // Support: the project's Buy Me a Coffee page, opened in the browser (never required; nothing in the app depends on it)
        heading(a, t(a, "Support the project"));
        LinearLayout sp = card(a);
        sp.addView(text(a, t(a, "%s is free and will stay free. If you enjoy it and want to say thanks, you can buy the developer a coffee. It's never required.", app[0]), 13, SUB, false));
        LinearLayout sr = new LinearLayout(a); sp.addView(sr);
        button(a, sr, t(a, "Buy me a coffee"), true, () -> { try { a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://buymeacoffee.com/simipob"))); } catch (Exception e) { } });
        // the credits: the copyright lines of the app's licence, then the licence itself
        String own = asset(a, "licenses/LICENSE.txt"); StringBuilder who = new StringBuilder();
        for (String l : own.split("\n")) { String s_ = l.trim();   // (not the GPL text's own copyright line, and each holder once: NOTICE and LICENSE-MIT both name them)
            if (s_.startsWith("Copyright") && !s_.contains("Free Software Foundation") && who.indexOf(s_) < 0) who.append(s_).append('\n'); }
        if (who.length() == 0) who.append("Copyright (c) 2026 jhaizhou (d2r-mobile, nxnative)\nCopyright (c) 2026 the Galar Native (formerly PKShield Android) contributors\n");
        heading(a, t(a, "Credits"));
        LinearLayout cc = card(a); cc.addView(text(a, who.toString().trim(), 14, TEXT, false));
        TextView mit = text(a, t(a, "Free software under the GNU GPL, version 3 or later (older parts also MIT). This notice must stay with every copy, and the source of every release is public."), 13, SUB, false); mit.setPadding(0, dp(a, 6), 0, 0); cc.addView(mit);
        if (!own.isEmpty()) reveal(a, cc, t(a, "Show the license"), own);
        // the third-party code and fonts (licenses/index.tsv: file, name, what it is)
        heading(a, t(a, "Third-party code"));
        for (String row : asset(a, "licenses/index.tsv").split("\n")) {
            String[] f = row.split("\t"); if (f.length < 3 || f[0].equals("LICENSE.txt")) continue;
            LinearLayout tc = card(a); titleRow(a, tc, f[1], null); tc.addView(text(a, f[2], 13, SUB, false)); reveal(a, tc, t(a, "Show the license"), asset(a, "licenses/" + f[0]));
        }
    }
    // Updates (AppUpdater.java): what the last check found, the release's own notes, and the buttons. An unofficial build is told why it gets none
    private static void updates(Activity a, boolean official) {
        heading(a, t(a, "Updates"));
        LinearLayout c = card(a);
        if (!official) { c.addView(text(a, t(a, "An unofficial build cannot update itself to an official release. Uninstall it and install the official app to get updates."), 13, SUB, false)); return; }
        AppUpdater.listener = () -> { if (dlg != null && dlg.isShowing() && page.equals("about")) redraw(); };
        String st = AppUpdater.status(a), notes = AppUpdater.notes(a);
        if (!st.isEmpty()) c.addView(text(a, st, 14, TEXT, false));
        if (!notes.isEmpty()) { TextView n = text(a, notes, 13, SUB, false); n.setPadding(0, dp(a, 6), 0, 0); c.addView(n); }
        LinearLayout row = new LinearLayout(a); c.addView(row);
        if (AppUpdater.canInstall(a)) button(a, row, t(a, "Update now"), true, () -> AppUpdater.install(a));
        // what an update keeps (a player afraid of setting up again holds off updating): the save, the settings, the setup; shaders a new version translates
        //   differently are made again at its first start from the files the setup kept (SetupActivity.shadersOnly), nothing to choose
        if (AppUpdater.canInstall(a)) { TextView k = text(a, t(a, "Your save, settings and setup are kept. If this version translates the game's shaders differently, it updates them by itself at the first start, without your game files. A release that needs a new setup says so in its notes."), 13, SUB, false); k.setPadding(0, dp(a, 6), 0, 0); c.addView(k); }
        if (!AppUpdater.busy()) button(a, row, t(a, "Check for updates"), false, () -> AppUpdater.check(a, true));
        boolean auto = AppUpdater.auto(a);
        button(a, c, auto ? t(a, "Look for updates when the app starts: on") : t(a, "Look for updates when the app starts: off"), false, () -> { AppUpdater.setAuto(a, !auto); redraw(); });
    }
    private static int quickState(int what, int set) { try { return nativeQuick(what, set); } catch (UnsatisfiedLinkError e) { return -1; } }
    // Game: what a player reaches for while playing, first in the menu: back to the game, pictures, the helpers, the clock, restart and quit. Turbo and the egg-walk
    //   are off at every start; the helpers show only where the engine has them
    private static void game(Activity a) {
        boolean live = a instanceof GameActivity; LinearLayout tl = tiles(a);
        if (live) tile(a, tl, "game", t(a, "Back to the game"), () -> { if (dlg != null) dlg.dismiss(); });
        if (live) tile(a, tl, "shot", t(a, "Screenshot"), () -> { if (dlg != null) dlg.dismiss(); ((GameActivity) a).shot(); });
        if (live && GameActivity.lastShot != null) tile(a, tl, "share", t(a, "Share it"), () -> ((GameActivity) a).shareShot());
        tile(a, tl, "backups", t(a, "Save backups"), () -> go("backups"));
        tile(a, tl, "controls", t(a, "Remap buttons"), () -> go("remap"));
        if (Preset.offered(a)) { LinearLayout c = card(a), r = titleRow(a, c, t(a, "How the game runs"), null); TextView v = text(a, Preset.name(a, Preset.current(a)), 14, VALUE, true); v.setPadding(dp(a, 12), 0, dp(a, 8), 0); r.addView(v); go(a, r);
            c.setOnClickListener(v2 -> toTab("perf")); }
        choice(a, "DM_PERF_OVERLAY", t(a, "Performance overlay"), new String[][] { { "", t(a, "Off"), "" }, { "on", t(a, "On"), t(a, "On: fps, temperature, GPU, memory, battery") } });
        int turbo = quickState(0, -1), egg = quickState(1, -1), hud = quickState(2, -1), photo = quickState(3, -1);
        if (turbo >= 0 || egg >= 0 || hud >= 0 || photo >= 0) heading(a, t(a, "While you play"));
        if (turbo >= 0) toggle(a, t(a, "Turbo"), t(a, "Up to 60 fps at the game's normal speed, where the phone holds it. − and ZR on a controller."), turbo == 1, () -> { quickState(0, turbo == 1 ? 0 : 1); redraw(); });
        // photo mode (dm/host/photo.c): a free camera, the world paused; shown only where the engine has it for this game
        if (photo >= 0) fold(a, t(a, "Photo mode"), photo == 1 ? t(a, "On") : "", t(a, "A free camera: the world pauses and the HUD goes. Left stick: fly. Right stick: look. ZR / ZL: up / down. R / L: tilt. D-pad up / down: zoom; left / right: speed. A: pause or play the world. X: HUD. Y: screenshot. Stick click: back to the game's view. B: leave. − and B on a controller; touch: the on-screen controls do the same."),
            photo == 1 ? t(a, "Leave") : t(a, "Start"), () -> { quickState(3, photo == 1 ? 0 : 1); if (photo != 1 && dlg != null) dlg.dismiss(); else redraw(); });
        if (hud >= 0) toggle(a, t(a, "Hide the HUD"), t(a, "For screenshots: the HUD, prompts and menus are not drawn until you turn this off. − and L on a controller."), hud == 1,
            () -> { quickState(2, hud == 1 ? 0 : 1); if (hud != 1 && dlg != null) dlg.dismiss(); else redraw(); });
        if (egg >= 0) fold(a, t(a, "Auto egg-walk"), egg == 1 ? t(a, "On") : "", t(a, "Get on the bike in an open spot, then turn it on: the player rides in circles and every egg in the party hatches (nicknames skipped). Any button stops it. − and ZL on a controller."),
            egg == 1 ? t(a, "Stop") : t(a, "Start"), () -> { quickState(1, egg == 1 ? 0 : 1); if (egg != 1 && dlg != null) dlg.dismiss(); else redraw(); });
        if (!GameSettings.galar(a)) clock(a); else {
        heading(a, t(a, "Clock (den skip)"));
        long off = rtcOffset(a), days = off / 86400;
        String when = new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm", java.util.Locale.getDefault()).format(new java.util.Date(System.currentTimeMillis() + off * 1000));
        LinearLayout tc = card(a); titleRow(a, tc, t(a, "Game clock"), off == 0 ? t(a, "Phone time") : (days >= 0 ? "+" : "") + days + " d");
        boolean lobby = false; try { lobby = nativeDenLobby(); } catch (UnsatisfiedLinkError e) { }
        tc.addView(text(a, t(a, "The game's date: %s. At a Max Raid Den: Invite Others, then Reroll den here (or − and R on a controller): a day on, out of the lobby and back to the den with a new Pokémon.", when), 13, SUB, false));
        if (lobby) { LinearLayout rr = new LinearLayout(a); tc.addView(rr);
            button(a, rr, t(a, "Reroll den"), true, () -> { boolean ok = false; try { ok = nativeDenReroll(); } catch (UnsatisfiedLinkError e) { }
                if (ok) { if (dlg != null) dlg.dismiss(); } else say(t(a, "Not in a den lobby: Invite Others at a Max Raid Den first")); }); }
        if (GameSettings.get(a, "DM_LDN").equals("off")) { TextView w = text(a, t(a, "Local play (Online) must be on Solo or On for Invite Others to open."), 13, WARN, false); w.setPadding(0, dp(a, 6), 0, 0); tc.addView(w); }
        LinearLayout tr = new LinearLayout(a); tc.addView(tr);
        button(a, tr, t(a, "+1 day"), !lobby, () -> { long n = rtcOffset(a) + 86400; set(a, "DM_RTC_OFFSET", String.valueOf(n)); say(t(a, "Game clock: +%d d", n / 86400)); redraw(); });
        if (off != 0) button(a, tr, t(a, "Back to phone time"), false, () -> { set(a, "DM_RTC_OFFSET", ""); say(t(a, "Game clock: phone time")); redraw(); });
        if (GameSettings.get(a, "DM_LDN").equals("off")) button(a, tr, t(a, "Local play: Solo"), false, () -> { set(a, "DM_LDN", "solo"); redraw(); }); }
        section(a);
        if (live) action(a, t(a, "Restart the game"), t(a, "Closes the game and opens it again: for settings that apply from the next start"), () -> confirm(a, t(a, "Restart the game? Progress you have not saved in the game is lost, as on the console."),
            t(a, "Restart"), () -> restartNow(a)));
        // Quit (#317): the app otherwise stays in memory. Saves are committed atomically (hle_fs.c), so stopping at any moment keeps the last save the game made,
        //   as turning the console off does; what was not saved in the game is lost, which the card says
        action(a, t(a, "Quit the game"), t(a, "Closes the game completely"), () -> confirm(a, t(a, "Quit the game? Progress you have not saved in the game is lost, as on the console."),
            t(a, "Quit"), () -> { OnlineBridge.quit(); a.finishAndRemoveTask(); android.os.Process.killProcess(android.os.Process.myPid()); }));
    }
    // The game's clock in the games without the den skip (hle_time.c DM_RTC_OFFSET, live): an hour or a day on, for day and night, the daily events and anything
    //   that waits for a day to pass; the steady clock is untouched. Back to phone time undoes it
    private static void clock(Activity a) {
        heading(a, t(a, "Clock"));
        long off = rtcOffset(a);
        String when = new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm", java.util.Locale.getDefault()).format(new java.util.Date(System.currentTimeMillis() + off * 1000));
        String tag = off == 0 ? t(a, "Phone time") : (off > 0 ? "+" : "−") + (Math.abs(off) / 86400 > 0 ? Math.abs(off) / 86400 + " d " : "") + (Math.abs(off) % 86400) / 3600 + " h";
        LinearLayout tc = card(a); titleRow(a, tc, t(a, "Game clock"), tag);
        tc.addView(text(a, t(a, "The game's date and time: %s. Move it on for day and night or the daily events; it stays until you set it back.", when), 13, SUB, false));
        LinearLayout tr = new LinearLayout(a); tc.addView(tr);
        button(a, tr, t(a, "+1 hour"), false, () -> { set(a, "DM_RTC_OFFSET", String.valueOf(rtcOffset(a) + 3600)); redraw(); });
        button(a, tr, t(a, "+1 day"), false, () -> { set(a, "DM_RTC_OFFSET", String.valueOf(rtcOffset(a) + 86400)); redraw(); });
        if (off != 0) button(a, tr, t(a, "Back to phone time"), false, () -> { set(a, "DM_RTC_OFFSET", ""); say(t(a, "Game clock: phone time")); redraw(); });
    }
    // Den skip (hle_time.c, hle_ldn.c): the game's clock moved on a day at a time, steady clock untouched (the idea: DaKaufeeBoii's fork, GPL-3.0). Live
    private static long rtcOffset(Activity a) { try { String v = GameSettings.get(a, "DM_RTC_OFFSET"); return v.isEmpty() ? 0 : Long.parseLong(v); } catch (NumberFormatException e) { return 0; } }
    private static void system(Activity a) {
        heading(a, t(a, "App"));
        String[][] l = new String[T.LANGS.length][]; for (int i = 0; i < l.length; i++) l[i] = new String[] { T.LANGS[i][0], i == 0 ? t(a, "Auto") : T.LANGS[i][1], i == 0 ? t(a, "Auto (the phone's language)") : "" };
        choice(a, "DM_LANG", t(a, "Language"), l);
        choice(a, "DM_BACKGROUND", t(a, "Leaving the game"), new String[][] { { "", t(a, "Keep playing"), t(a, "Keep playing: the game and its sound go on in the background") },
            { "off", t(a, "Pause"), t(a, "Pause: the game stops while it is not on screen") } });
        if (GameSettings.galar(a)) {   // (loader.c galar_intro_skip: the opening movie and its logos end at once)
            choice(a, "DM_INTRO_SKIP", t(a, "Opening"), new String[][] { { "", t(a, "Play it"), t(a, "Play it: the opening with the logos, as on the console") },
                { "1", t(a, "Skip it"), t(a, "Skip it: straight to the title screen. From the next start") } });
            choice(a, "DM_AUTO_CONTINUE", t(a, "Title screen"), new String[][] { { "", t(a, "Wait for A"), t(a, "Wait for A: as on the console") },
                { "1", t(a, "Continue at once"), t(a, "Continue at once: your save loads by itself, unless you press a button first. From the next start") } });
        }
        action(a, t(a, "Graphics driver"), DriverPackages.current(a).isEmpty() ? t(a, "The phone's own driver") : DriverPackages.label(DriverPackages.current(a)), () -> go("driver"));
        heading(a, t(a, "Help"));
        // ten seconds of play written down while the problem shows, then the debug report with them (BugRecorder)
        if (a instanceof GameActivity) action(a, t(a, "Record a bug"), t(a, "For anything that looks, runs or sounds wrong: go to where it shows, tap here and keep playing. Ten seconds are written down (frame times, the engine's log, three pictures and one whole frame), then a debug report is made with them. No game files or saves."),
               () -> { if (dlg != null) dlg.dismiss(); BugRecorder.start((GameActivity) a); });
        choice(a, "DM_BUG_BUTTON", t(a, "BUG CAPTURE button"), new String[][] { { "", t(a, "On"), t(a, "On: at the top right of the game, one tap records a bug") }, { "off", t(a, "Off"), "" } });
        // the debug report (DebugBundle): logs, Android's crash records, phone / GPU / driver details in one ZIP in Download, and a pre-filled GitHub issue
        action(a, t(a, "Make a debug report"), DebugBundle.ISSUES_OPEN ? t(a, "Logs, Android's crash records and this phone's GPU and driver details in one file in Download (a ZIP ending in debug-report.zip), and a GitHub issue with them filled in. No game files or saves.")
                                         : t(a, "Logs, Android's crash records and this phone's GPU and driver details in one file in Download (a ZIP ending in debug-report.zip). No game files or saves."),
               () -> DebugBundle.run(a));
        // the driver check (DriverCheck.java) again at the next start: its results dropped
        action(a, t(a, "Check the graphics driver again"), t(a, "The few-second graphics driver check runs again the next time the game starts (it runs by itself after a system update or a driver change)."),
               () -> { DriverCheck.forget(GameSettings.dir(a)); android.widget.Toast.makeText(a, t(a, "The driver is checked again at the next start."), android.widget.Toast.LENGTH_LONG).show(); });
        action(a, t(a, "Advanced"), t(a, "Engine, memory, calibration and tools for bug reports. Nothing here needs changing on most phones"), () -> go("advanced"));
        action(a, t(a, "About"), t(a, "Version, credits and licences"), () -> go("about"));
    }
    // the graphics driver: the phone's own (the default, recommended), an installed package (Turnip, PanVK, RADV, a vendor's newer build: optional, for speed or a
    //   drawing problem), a new package from the file picker, or the releases page for this GPU; from the next start. A package the app switched off (it failed:
    //   drv_fallback.h, DriverCheck; DriverPackages.reconcile) is said first, with why; one built for another GPU family is marked, and refused when chosen
    private static void driver(Activity a) {
        DriverPackages.reconcile(a);
        List<String[]> pk = DriverPackages.installed(a); String cur = DriverPackages.current(a); String[] src = DriverPackages.source(a); String fail = DriverPackages.failed(a);
        heading(a, t(a, "Graphics driver"));
        if (RESTART.contains("driver")) note(a, t(a, "The new driver is used from the next start."));
        if (!fail.isEmpty()) note(a, t(a, "A driver package did not work on this phone and was switched off, so the phone's own driver is used:") + " " + fail);
        note(a, t(a, "The phone's own driver is the default and the safest choice. A driver package is optional: some make the game faster or fix drawing problems on some phones. If one fails, the game goes back to the phone's own driver by itself."));
        driverRow(a, t(a, "The phone's own driver"), t(a, "Recommended"), cur.isEmpty(), () -> DriverPackages.useSystem(a));
        for (String[] p : pk) { boolean other = DriverPackages.mismatch(a, new File(p[1])) != null;
            driverRow(a, p[0], other ? t(a, "Not for this GPU") : t(a, "Optional"), p[1].equals(cur), () -> { File f = new File(p[1]); String why = DriverPackages.mismatch(a, f); if (why == null) why = DriverPackages.problem(a, f);
                if (why != null) android.widget.Toast.makeText(a, t(a, "Not used:") + " " + why, android.widget.Toast.LENGTH_LONG).show(); else DriverPackages.use(a, f); }); }
        LinearLayout r = new LinearLayout(a); flow(r);
        button(a, r, t(a, "Install a driver package (.zip)"), true, () -> pick(a, Intent.ACTION_OPEN_DOCUMENT, null, REQ_DRIVER));
        if (src != null) button(a, r, src[0], false, () -> a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(src[1]))));
        note(a, DriverPackages.about(a));
        if (DriverPackages.isTurnip(cur)) {
            heading(a, t(a, "Turnip options (from the next start)"));
            Set<String> on = DriverPackages.turnipOptions(a);
            for (String[] o : DriverPackages.TURNIP_OPTIONS) {
                boolean v = on.contains(o[0]); LinearLayout c = card(a); LinearLayout row = titleRow(a, c, o[1], null); sw(a, row, v); c.setContentDescription(o[1] + ", " + (v ? t(a, "On") : t(a, "Off")));
                c.setOnClickListener(x -> { if (v) on.remove(o[0]); else on.add(o[0]); DriverPackages.setTurnipOptions(a, on); RESTART.add("driver"); redraw(); });
            }
        }
        LinearLayout d = new LinearLayout(a); flow(d); button(a, d, t(a, "Done"), false, () -> go("system"));
    }
    private static void driverRow(Activity a, String name, String tag, boolean on, Runnable use) {
        LinearLayout c = card(a); LinearLayout row = titleRow(a, c, name, tag);
        if (on) { row.addView(text(a, "✓", 18, accent(a), true)); c.setBackgroundColor((accent(a) & 0x00FFFFFF) | 0x24000000); }
        c.setOnClickListener(v -> { use.run(); RESTART.add("driver"); redraw(); });
    }

    // ---------- files: save data out and in, mods and drivers in (the system file picker; GameActivity.onActivityResult hands the answer here) ----------
    static final int REQ_EXPORT = 101, REQ_IMPORT = 102, REQ_MOD = 103, REQ_DRIVER = 104, REQ_LSFG = 105, REQ_CHEAT = 106;
    private static void pick(Activity a, String action, String name, int req) {
        // (to open, any file: ZIPs saved by browsers and chat apps are often typed otherwise, and the picker greyed them out; a save ZIP is checked when read)
        Intent i = new Intent(action); i.addCategory(Intent.CATEGORY_OPENABLE); i.setType(Intent.ACTION_OPEN_DOCUMENT.equals(action) ? "*/*" : "application/zip");
        if (name != null) i.putExtra(Intent.EXTRA_TITLE, name);
        a.startActivityForResult(i, req);
    }
    static boolean onResult(Activity a, int req, int res, Intent data) {
        if (req != REQ_EXPORT && req != REQ_IMPORT && req != REQ_MOD && req != REQ_DRIVER && req != REQ_LSFG && req != REQ_CHEAT) return false;
        Uri u = res == Activity.RESULT_OK && data != null ? data.getData() : null; if (u == null) return true;
        File files = GameSettings.dir(a);
        new Thread(() -> {
            String msg;
            try {
                if (req == REQ_DRIVER) msg = DriverPackages.install(a, u, displayName(a, u));
                else if (req == REQ_CHEAT) msg = importCheats(a, u);
                else if (req == REQ_LSFG) {   // the DLL read whole (about 3 MB), its shaders converted into files/lsfg (android_main.c DM_LSFG_DIR)
                    java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                    try (InputStream in = a.getContentResolver().openInputStream(u)) { byte[] b = new byte[1 << 16]; int k; long tot = 0;
                        while ((k = in.read(b)) > 0) { bo.write(b, 0, k); if ((tot += k) > (64L << 20)) throw new IOException("the file is too large for Lossless.dll"); } }
                    String why = nativeLsfgImport(bo.toByteArray(), new File(GameSettings.root(a), "lsfg").getPath());
                    msg = why == null ? t(a, "Lossless Scaling imported. Choose it under Frame generation.") : t(a, "Could not import Lossless Scaling: %s", why); }
                else if (req == REQ_EXPORT) {
                    try (OutputStream o = a.getContentResolver().openOutputStream(u, "wt"); ZipOutputStream z = new ZipOutputStream(o)) {
                        File save = GameSettings.activeSave(a).getCanonicalFile(); int n = zipTree(save, save, z); msg = t(a, "Exported %d save file(s).", n); }
                } else if (req == REQ_IMPORT) {
                    try (InputStream in = a.getContentResolver().openInputStream(u)) {
                        int n = SaveImport.install(in, new File(GameSettings.saveRoot(a), "save_import"), displayName(a, u));
                        msg = t(a, "Imported %d save file(s). Close the game and start it again to load it (your current save is kept as a backup).", n) + " (" + SaveImport.lastFiles + ")"; }
                } else {
                    String name = displayName(a, u).replaceAll("(?i)\\.zip$", "").replaceAll("[^A-Za-z0-9 ._()\\[\\]-]", "_").trim();
                    if (name.isEmpty() || name.startsWith(".") || name.startsWith("-")) name = "mod";
                    File dest = new File(new File(files, "mods"), name);
                    try (InputStream in = a.getContentResolver().openInputStream(u)) { int n = installMod(in, dest);
                        msg = t(a, "Mod \"%s\" installed (%d files). It is used from the next start.", name, n); }
                }
            } catch (IOException | SecurityException e) {
                msg = t(a, req == REQ_EXPORT ? "Could not export the save: %s" : req == REQ_IMPORT ? "Could not import the save: %s" : "Could not install the mod: %s", e.getMessage()); if (req == REQ_CHEAT) msg = t(a, "Could not import the cheats: %s", e.getMessage()); }
            final String m = msg;
            a.runOnUiThread(() -> {   // (the answer in the panel's status line, on the page it belongs to)
                if (dlg == null) open(a, null);
                if (req == REQ_MOD) { MODFILES.clear(); RESTART.add("mods"); go("mods"); } else if (req == REQ_CHEAT) go("cheats"); else if (req == REQ_DRIVER) go("driver"); else if (req == REQ_LSFG) redraw(); else go("saves");
                say(m);
            });
        }).start();
        return true;
    }
    private static String displayName(Activity a, Uri u) {
        try (android.database.Cursor c = a.getContentResolver().query(u, new String[] { android.provider.OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0); } catch (Exception e) { }
        return "mod";
    }
    private static int zipTree(File root, File dir, ZipOutputStream z) throws IOException {
        File[] cs = dir.listFiles(); if (cs == null) throw new IOException("could not read " + dir); int n = 0;
        for (File f : cs) { File cf = f.getCanonicalFile(); if (!f.getAbsolutePath().equals(cf.getPath())) continue;   // (links stay out)
            if (f.isDirectory()) { n += zipTree(root, f, z); continue; }
            z.putNextEntry(new ZipEntry(root.toURI().relativize(f.toURI()).getPath()));
            try (InputStream in = new java.io.FileInputStream(f)) { byte[] b = new byte[1 << 16]; int k; while ((k = in.read(b)) > 0) z.write(b, 0, k); }
            z.closeEntry(); n++; }
        return n;
    }
    // A mod zip into mods/<name>/ with romfs/ and exefs/ at its top, whichever way the zip holds them: at its root, inside one folder (the mod's name), or the Atmosphere
    // layout (atmosphere/contents/<title ID>/romfs); loose .pchtxt files go to exefs/. The mod's own readme (readme*, info*, notes*: .txt / .md) becomes its notes.txt.
    // Entries are checked to stay inside the folder; at most 8 GB
    static int installMod(InputStream source, File dest) throws IOException {
        File tmp = new File(dest.getParentFile(), "." + dest.getName() + ".part"); deleteTree(tmp); tmp.mkdirs();
        int n = 0; long total = 0; String root = tmp.getCanonicalPath() + File.separator; boolean noted = false;
        try (ZipInputStream z = new ZipInputStream(source)) { ZipEntry e; byte[] b = new byte[1 << 16];
            while ((e = z.getNextEntry()) != null) {
                String p = e.getName().replace('\\', '/'); String rel = modPath(p);
                if (rel == null && !e.isDirectory() && !noted && isReadme(p)) {   // (the first readme, up to 64 KB)
                    java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream(); int k; while ((k = z.read(b)) > 0 && bo.size() < (64 << 10)) bo.write(b, 0, k);
                    try (OutputStream o = new FileOutputStream(new File(tmp, "notes.txt"))) { o.write(bo.toByteArray()); } noted = true; continue;
                }
                if (rel == null || e.isDirectory()) continue;
                File out = new File(tmp, rel); if (!out.getCanonicalPath().startsWith(root)) throw new IOException("the zip has a path outside its folder: " + p);
                out.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(out)) { int k; while ((k = z.read(b)) > 0) { total += k; if (total > (8L << 30)) throw new IOException("the mod is larger than 8 GB"); o.write(b, 0, k); } }
                n++;
            } }
        if (n == 0) { deleteTree(tmp); throw new IOException("no romfs, exefs or .pchtxt files in it"); }
        deleteTree(dest); if (!tmp.renameTo(dest)) throw new IOException("could not move it into place");
        return n;
    }
    static boolean isReadme(String p) {
        String last = p.substring(p.lastIndexOf('/') + 1).toLowerCase(java.util.Locale.ROOT);
        return (last.startsWith("readme") || last.startsWith("info") || last.startsWith("notes")) && (last.endsWith(".txt") || last.endsWith(".md")) && !p.contains("..");
    }
    // the path inside the mod folder for a zip entry: from its romfs/ or exefs/ part on; a .pchtxt elsewhere goes to exefs/; anything else is left out
    static String modPath(String p) {
        String[] parts = p.split("/");
        // macOS's resource-fork copies (__MACOSX/..., ._name) are not the mod's files: several Z-A mods on GameBanana carry __MACOSX/romfs/._* beside their romfs/
        for (String q : parts) if (q.equals("__MACOSX") || q.startsWith("._")) return null;
        for (int i = 0; i < parts.length - 1; i++) { String q = parts[i].toLowerCase(java.util.Locale.ROOT);
            if (q.equals("romfs") || q.equals("exefs")) { StringBuilder sb = new StringBuilder(q);
                for (int j = i + 1; j < parts.length; j++) { if (parts[j].equals("..")) return null; sb.append('/').append(parts[j]); } return sb.toString(); } }
        // a mod packed from the game's own top folders, without a romfs/ above them (Team Seri's Scarlet / Violet mods: world/scene/...; Z-A's ik_chara/, ik_pokemon/,
        //   ik_effect/...: every ik_ folder is one of the game's): those go under romfs/
        for (int i = 0; i < parts.length - 1; i++) { String q = parts[i].toLowerCase(java.util.Locale.ROOT);
            if (ROMFS_TOPS.contains(q) || q.startsWith("ik_")) { StringBuilder sb = new StringBuilder("romfs");
                for (int j = i; j < parts.length; j++) { if (parts[j].equals("..")) return null; sb.append('/').append(parts[j]); } return sb.toString(); } }
        // loose code patches: .pchtxt (IPSwitch) and .ips / IPS32 named by the build ID (Atmosphère's atmosphere/exefs_patches/<mod>/<build id>.ips) go to exefs/
        String last = parts[parts.length - 1], ll = last.toLowerCase(java.util.Locale.ROOT);
        return (ll.endsWith(".pchtxt") || ll.endsWith(".ips")) && !last.contains("..") ? "exefs/" + last : null;
    }
    private static final Set<String> ROMFS_TOPS = new HashSet<>(Arrays.asList("world", "chara", "pokemon", "field", "field_graphic", "ui", "message", "script", "effect",
        "avalon", "ai", "gfx", "obj", "system_resource", "demo", "sound", "shader", "arc", "bin"));
    private static void deleteTree(File f) { File[] cs = f.listFiles(); if (cs != null) for (File c : cs) deleteTree(c); f.delete(); }
}
