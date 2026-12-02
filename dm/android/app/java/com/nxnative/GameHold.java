package com.nxnative;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.IBinder;
import java.util.HashSet;
import java.util.Set;

// A foreground service held while the game is on screen ("game") or a setup runs ("setup"), after peanuts-native's dev.peanuts.GameHold
// (github.com/igawa6/peanuts-native, MIT: Copyright (c) 2026 seedds, Copyright (c) 2026 Swap2-Native contributors, Copyright (c) 2026 EddizEge).
// Without one, Android puts the app's process in the background CPU group as soon as another app is in front, and Samsung's freezer stops it outright: a
// Scarlet setup on the S25+ (12-02) stopped at step 2 the moment another app came up, and resumed only when the setup screen was in front again. With it,
// a setup keeps running in the background, and the game keeps the fast cores while it is on screen. One silent notification ("running"); mediaPlayback type.
public final class GameHold extends Service {
    private static final Set<String> held = new HashSet<>();
    private static boolean up;   // (onStartCommand ran: startForeground was called, so a stop is safe; a stop before that waits for it, see onStartCommand)
    static synchronized void hold(Context c, String why, boolean on) {
        boolean was = !held.isEmpty();
        if (on) held.add(why); else held.remove(why);
        boolean now = !held.isEmpty();
        try {
            if (now && !was) {
                Intent i = new Intent(c, GameHold.class);
                if (android.os.Build.VERSION.SDK_INT >= 26) c.startForegroundService(i); else c.startService(i);
            } else if (!now && was && up) c.stopService(new Intent(c, GameHold.class));
        } catch (RuntimeException e) { }   // (a start the system refuses only costs the background CPU group, as before)
    }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            Notification.Builder b;
            if (android.os.Build.VERSION.SDK_INT >= 26) {
                nm.createNotificationChannel(new NotificationChannel("nxnative_running", T.t(this, "Game running"), NotificationManager.IMPORTANCE_MIN));
                b = new Notification.Builder(this, "nxnative_running");
            } else b = new Notification.Builder(this);
            Notification n = b.setSmallIcon(getApplicationInfo().icon).setContentTitle(getApplicationInfo().loadLabel(getPackageManager())).setContentText(T.t(this, "Running")).setOngoing(true).build();
            if (android.os.Build.VERSION.SDK_INT >= 29) startForeground(7101, n, android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
            else startForeground(7101, n);
        } catch (RuntimeException e) { stopSelf(); return START_NOT_STICKY; }
        synchronized (GameHold.class) { up = true; if (held.isEmpty()) stopSelf(); }   // (released before it came up: it stops now, after startForeground)
        return START_NOT_STICKY;
    }
    @Override public void onDestroy() {
        synchronized (GameHold.class) { up = false; }
        if (android.os.Build.VERSION.SDK_INT >= 24) stopForeground(Service.STOP_FOREGROUND_REMOVE); else stopForeground(true);
        super.onDestroy();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
}
