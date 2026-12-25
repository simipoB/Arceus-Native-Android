package com.nxnative;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.view.View;

// The in-game settings' own drawings (GameMenu.java): the tabs' line icons on a 24-unit grid, the on / off switch and the choice dots. Drawn in code, so they
// take the game's colour and stay sharp at every size
final class MenuArt extends View {
    static final String SWITCH = "switch", RADIO = "radio";
    private final String what; private boolean on; private int color; private float at; private ValueAnimator go; private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG); private final RectF r = new RectF();

    MenuArt(Context c, String what, int color, boolean on) {
        super(c); this.what = what; this.color = color; this.on = on; at = on ? 1 : 0;
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);   // (the row says its state itself)
    }
    boolean isSwitch() { return what.equals(SWITCH); }
    float at() { return at; }
    void to(boolean o, int c, boolean slide) { color = c; float was = at; on = o; at = o ? 1 : 0; if (slide) from(was); else invalidate(); }
    // a switch glides to its place from where the one before it was
    void from(float was) {
        float end = on ? 1 : 0; if (go != null) go.cancel(); if (was == end || !ValueAnimator.areAnimatorsEnabled()) { at = end; invalidate(); return; }
        at = was; go = ValueAnimator.ofFloat(was, end).setDuration(200); go.setInterpolator(new android.view.animation.PathInterpolator(0.2f, 0f, 0f, 1f));
        go.addUpdateListener(v -> { at = (float) v.getAnimatedValue(); invalidate(); }); go.start();
    }
    private static int mix(int a, int b, float f) { int o = 0; for (int s = 0; s < 32; s += 8) { int x = a >>> s & 255, y = b >>> s & 255; o |= Math.round(x + (y - x) * f) << s; } return o; }
    private void line(Canvas c, float... v) { for (int i = 0; i + 3 < v.length; i += 2) c.drawLine(v[i], v[i + 1], v[i + 2], v[i + 3], p); }
    private void box(Canvas c, float l, float t, float rt, float b, float rad) { r.set(l, t, rt, b); c.drawRoundRect(r, rad, rad, p); }
    private void arc(Canvas c, float x, float y, float rad, float from, float sweep) { r.set(x - rad, y - rad, x + rad, y + rad); c.drawArc(r, from, sweep, false, p); }
    private void dot(Canvas c, float x, float y, float rad) { p.setStyle(Paint.Style.FILL); c.drawCircle(x, y, rad, p); p.setStyle(Paint.Style.STROKE); }

    @Override protected void onDraw(Canvas c) {
        float w = getWidth(), h = getHeight(); if (w <= 0 || h <= 0) return;
        if (what.equals(SWITCH)) {
            p.setStyle(Paint.Style.FILL); p.setColor(mix(0xFF3A3F4A, color, at)); r.set(0, 0, w, h); c.drawRoundRect(r, h / 2, h / 2, p);
            p.setColor(mix(0xFFB4B9C3, 0xFFFFFFFF, at)); c.drawCircle(h / 2 + (w - h) * at, h / 2, h / 2 - h * 0.13f, p); return;
        }
        float k = Math.min(w, h) / 24f; c.save(); c.translate((w - 24 * k) / 2, (h - 24 * k) / 2); c.scale(k, k);
        p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(1.8f); p.setStrokeCap(Paint.Cap.ROUND); p.setStrokeJoin(Paint.Join.ROUND); p.setColor(color);
        switch (what) {
            case RADIO: c.drawCircle(12, 12, 8, p); if (on) dot(c, 12, 12, 4.4f); break;
            case "game": { Path q = new Path(); q.moveTo(8, 5); q.lineTo(19, 12); q.lineTo(8, 19); q.close(); c.drawPath(q, p); break; }
            case "perf": arc(c, 12, 14, 8.5f, 180, 180); line(c, 12, 14, 16, 9); dot(c, 12, 14, 1.4f); line(c, 3.5f, 14, 3.5f, 17); line(c, 20.5f, 14, 20.5f, 17); break;
            case "display": box(c, 3, 5, 21, 16.5f, 2.2f); line(c, 8.5f, 20, 15.5f, 20); break;
            case "controls": box(c, 2.5f, 7, 21.5f, 17.5f, 5); line(c, 8, 10, 8, 14.5f); line(c, 5.75f, 12.25f, 10.25f, 12.25f); dot(c, 15, 13.6f, 1.3f); dot(c, 17.8f, 10.9f, 1.3f); break;
            case "mods": box(c, 4, 4, 10.5f, 10.5f, 1.6f); box(c, 4, 13.5f, 10.5f, 20, 1.6f); box(c, 13.5f, 13.5f, 20, 20, 1.6f); line(c, 16.75f, 4, 16.75f, 10.5f); line(c, 13.5f, 7.25f, 20, 7.25f); break;
            case "cheats": { Path q = new Path(); for (int i = 0; i < 10; i++) { double a = -Math.PI / 2 + i * Math.PI / 5; float d = i % 2 == 0 ? 9 : 4; float x = 12 + (float) Math.cos(a) * d, y = 12.8f + (float) Math.sin(a) * d;
                if (i == 0) q.moveTo(x, y); else q.lineTo(x, y); } q.close(); c.drawPath(q, p); break; }
            case "saves": box(c, 4, 4, 20, 20, 2.4f); line(c, 8, 4, 8, 9, 15.5f, 9, 15.5f, 4); box(c, 7.5f, 13, 16.5f, 20, 0.6f); break;
            case "online": c.drawCircle(12, 12, 8.5f, p); line(c, 3.5f, 12, 20.5f, 12); r.set(8, 3.5f, 16, 20.5f); c.drawOval(r, p); break;
            case "system": line(c, 4, 7, 20, 7); line(c, 4, 17, 20, 17); p.setStyle(Paint.Style.FILL); p.setColor(color); c.drawCircle(15.5f, 7, 2.8f, p); c.drawCircle(8.5f, 17, 2.8f, p); break;
            case "shot": box(c, 3, 7, 21, 19, 2.4f); c.drawCircle(12, 13, 3.4f, p); line(c, 8.5f, 7, 10, 4.5f, 14, 4.5f, 15.5f, 7); break;
            case "share": line(c, 12, 15, 12, 4); line(c, 8, 8, 12, 4, 16, 8); line(c, 5, 12, 5, 20, 19, 20, 19, 12); break;
            case "backups": arc(c, 12, 12, 8, -60, 300); line(c, 12, 7.5f, 12, 12, 15, 14); line(c, 5.2f, 3.8f, 5.4f, 7.8f, 9.2f, 7.4f); break;
            case "restart": arc(c, 12, 12, 8, -40, 310); line(c, 18.6f, 3.4f, 18.3f, 7, 14.6f, 6.8f); break;
            case "quit": arc(c, 12, 12.5f, 8, -55, 290); line(c, 12, 3.5f, 12, 11.5f); break;
            default: break;
        }
        c.restore();
    }
}
