package com.nxnative;

import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;

// The battery's power, measured, and the menu's "Play for" goal (DM_PLAY_FOR = minutes, "" off), after Peanuts Native's battery target (ingame/Power.java,
//   PowerPlan.java). Every second: the phone's power from the battery's current and voltage (BatteryManager CURRENT_NOW, EXTRA_VOLTAGE); the energy left from its
//   charge counter. Every 30 s with a goal, off the charger: the last 20 s's power against what the energy left can give until the goal's end. More than 5 % over:
//   one step lighter (Battery saver, then the 3D render scale at 75 %, then 60 %); a step back only when that step's own measured power fits under 95 % of the
//   budget (or, never measured, when now is under 70 % of it). Each step waits 40 s for a new average. The steps are for this session only (GameMenu.live): the
//   player's own Power and 3D render scale come back at step 0, on the charger and when the goal's time is over.
final class Power {
    private final GameActivity a;
    private final Handler h = new Handler(Looper.getMainLooper());
    private boolean running;
    private final float[] ring = new float[20]; private int nring, iring;   // the last 20 s's watts
    private float watts = -1, wattsAvg = -1, energyWh = -1; private boolean plugged;
    private float temp = -1, percent = -1; private int heat = -1;   // the battery's temperature (°C) and charge (%), Android's heat status (0 none ... 6 shutdown)
    private long goalEnd, lastStep, lastDecide; private int goalMin, level;
    private final float[] est = { -1, -1, -1, -1 };   // the measured power at each step (moving average)
    private long lastToast;

    Power(GameActivity a) { this.a = a; }
    private static native void nativePower(float watts, boolean plugged, float temp, float percent, int heat);   // android_main.c: the log's [power] line

    float measuredWatts() { return plugged ? -1 : watts; }   // (now; -1 on the charger or not reported)
    float temperature() { return temp; }
    void start() { if (running) return; running = true; goal(false); h.post(tick); }
    // after "Test this phone" (DeviceCheck.own): the goal's step again over the player's settings, its average from new measurements
    void again() { nring = 0; lastStep = SystemClock.elapsedRealtime(); if (level > 0) apply(level); }
    void stop() { running = false; h.removeCallbacks(tick); }

    // the menu changed the goal (or a session starts): its end from now
    void goal() { goal(true); }
    private void goal(boolean changed) {
        int m = 0; try { m = Integer.parseInt(GameSettings.get(a, "DM_PLAY_FOR")); } catch (RuntimeException e) { m = 0; }
        if (m != goalMin || changed || (m > 0 && goalEnd == 0)) {
            goalMin = m; goalEnd = m > 0 ? SystemClock.elapsedRealtime() + m * 60000L : 0; lastStep = SystemClock.elapsedRealtime(); nring = 0;
            if (m <= 0 && level != 0) apply(0);
        }
    }

    private final Runnable tick = new Runnable() { public void run() {
        if (!running) return;
        sample();
        try { nativePower(watts, plugged, temp, percent, heat); } catch (UnsatisfiedLinkError e) { }
        long now = SystemClock.elapsedRealtime();
        if (now - lastDecide >= 30000) { lastDecide = now; decide(now); }
        h.postDelayed(this, 1000);
    } };

    private void sample() {
        Intent bat = a.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        BatteryManager bm = a.getSystemService(BatteryManager.class);
        if (bat == null || bm == null) return;
        plugged = bat.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
        temp = bat.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, -10) / 10f; int scale = bat.getIntExtra(BatteryManager.EXTRA_SCALE, 0); percent = scale > 0 ? bat.getIntExtra(BatteryManager.EXTRA_LEVEL, 0) * 100f / scale : -1;
        if (android.os.Build.VERSION.SDK_INT >= 29) { android.os.PowerManager pm = a.getSystemService(android.os.PowerManager.class); heat = pm != null ? pm.getCurrentThermalStatus() : -1; }
        float volts = bat.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0) / 1000f;
        if (volts < 2 || volts > 6) volts = 3.85f;   // (a phone that reports no voltage: a lithium cell's nominal)
        long cur = bm.getLongProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW);
        if (cur == Long.MIN_VALUE || cur == 0) { watts = -1; }
        else {
            double amps = Math.abs((double) cur);
            amps = amps < 20000 ? amps / 1000.0 : amps / 1e6;   // (most phones report µA; some mA)
            watts = (float) (amps * volts);
            if (!plugged && watts > 0.05f && watts < 40) { ring[iring] = watts; iring = (iring + 1) % ring.length; if (nring < ring.length) nring++; }
        }
        float s = 0; for (int i = 0; i < nring; i++) s += ring[i]; wattsAvg = nring > 0 ? s / nring : -1;
        long uah = bm.getLongProperty(BatteryManager.BATTERY_PROPERTY_CHARGE_COUNTER);
        energyWh = uah > 0 && uah != Long.MIN_VALUE ? (float) (uah / 1e6 * volts) : -1;
    }

    private void decide(long now) {
        if (goalMin <= 0 || DeviceCheck.running()) return;   // (the test sets the modes itself: again() after it)
        if (plugged) { if (level != 0) apply(0); return; }
        if (goalEnd > 0 && now >= goalEnd) { if (level != 0) apply(0); goalEnd = -1; toast(T.t(a, "Play for: the time is up, your own settings are back")); return; }
        if (goalEnd < 0 || energyWh <= 0 || wattsAvg <= 0 || nring < ring.length || now - lastStep < 40000) return;
        float hours = (goalEnd - now) / 3600000f; if (hours <= 0.01f) return;
        float budget = energyWh / hours;
        est[level] = est[level] < 0 ? wattsAvg : est[level] * 0.6f + wattsAvg * 0.4f;
        if (wattsAvg > budget * 1.05f && level < 3) { apply(level + 1); toast(T.t(a, "Play for %s: %s to last", hm(goalEnd - now), stepName(level))); }
        else if (level > 0 && (est[level - 1] > 0 ? est[level - 1] < budget * 0.95f : wattsAvg < budget * 0.7f)) { apply(level - 1); toast(T.t(a, "Play for %s: room to spare, %s", hm(goalEnd - now), stepName(level))); }
    }

    // step n: 0 the player's own, 1 Battery saver, 2 and 3 Battery saver with the 3D render scale at most 75 % / 60 %
    private void apply(int n) {
        level = n; lastStep = SystemClock.elapsedRealtime(); nring = 0; if (DeviceCheck.running()) return;   // (again() after the test)
        String pw = a.powerNow(), cap = GameSettings.get(a, "DM_RES_CAP");
        GameMenu.live("DM_POWER", n >= 1 ? "saver" : pw);
        double own = 1; try { if (!cap.isEmpty()) own = Double.parseDouble(cap); } catch (RuntimeException e) { own = 1; }
        double want = n == 2 ? 0.75 : n == 3 ? 0.60 : own;
        GameMenu.live("DM_RES_CAP", n >= 2 && want < own ? String.format(java.util.Locale.ROOT, "%.2f", want) : cap);
    }
    private String stepName(int n) {
        return n == 0 ? T.t(a, "your own settings") : n == 1 ? T.t(a, "Battery saver on") : T.t(a, "Battery saver and a %d %% 3D scale", n == 2 ? 75 : 60);
    }
    private void toast(String s) {
        long now = SystemClock.elapsedRealtime(); if (now - lastToast < 60000) return; lastToast = now;
        android.widget.Toast.makeText(a, s, android.widget.Toast.LENGTH_SHORT).show();
    }
    private static String hm(long ms) { long m = Math.max(0, ms / 60000); return m >= 60 ? (m / 60) + " h " + String.format(java.util.Locale.ROOT, "%02d", m % 60) : m + " min"; }

    // " · 4.2 W · 2 h 10 left" for the performance line ("" when the phone reports no current); on the charger " · charging"
    String line() {
        if (plugged) return " · " + T.t(a, "charging");
        float w = wattsAvg > 0 ? wattsAvg : watts; if (w <= 0) return "";
        String s = String.format(java.util.Locale.ROOT, " · %.1f W", w);
        if (energyWh > 0 && wattsAvg > 0) s += " · " + T.t(a, "%s left", hm((long) (energyWh / wattsAvg * 3600000f)));
        if (level > 0) s += " · " + (level == 1 ? "30 fps" : (level == 2 ? "75 %" : "60 %"));
        return s;
    }
    // the menu's line under "Play for"
    String summary() {
        if (plugged) return T.t(a, "On the charger: the goal waits, nothing is held back.");
        if (wattsAvg <= 0) return energyWh > 0 ? T.t(a, "Measuring the phone's power…") : T.t(a, "This phone does not report its battery's current: no measurement.");
        String s = T.t(a, "Now %.1f W", wattsAvg);
        if (energyWh > 0) s += ", " + T.t(a, "about %s left", hm((long) (energyWh / wattsAvg * 3600000f)));
        if (goalMin > 0 && goalEnd > 0) s += ". " + T.t(a, "Goal: %s more; %s.", hm(goalEnd - SystemClock.elapsedRealtime()), stepName(level));
        else if (energyWh <= 0) s += ". " + T.t(a, "This phone does not report its battery's charge: no goal.");
        return s;
    }
}
