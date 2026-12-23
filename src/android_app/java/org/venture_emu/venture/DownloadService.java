// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;

/** Keeps the existing native workers running with the display off. No second queue. */
public final class DownloadService extends Service {
    private static final String CHANNEL = "downloads";
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static int workers;
    private static boolean requested;
    private PowerManager.WakeLock cpu;

    // Serialize transitions on the main thread. Keep one service across adjacent
    // jobs even if SDL is suspended and the launcher cannot poll the queue.
    static void active(boolean entering) {
        main.post(new Runnable() {
            @Override public void run() {
                if (entering) {
                    ++workers;
                    main.removeCallbacks(stopIdle);
                    if (!requested) start();
                } else if (--workers == 0) {
                    main.postDelayed(stopIdle, 1500);
                }
            }
        });
    }

    static void onVisible() {
        if (workers > 0 && !requested) start();
    }

    private static void start() {
        Context app = Native.appContext;
        try {
            requested = app.startForegroundService(new Intent(app, DownloadService.class)) != null;
        } catch (RuntimeException e) {
            Log.w("Venture", "Background downloads unavailable: " + e.getClass().getSimpleName());
        }
    }

    private static final Runnable stopIdle = new Runnable() {
        @Override public void run() {
            if (workers == 0 && requested) {
                Context app = Native.appContext;
                app.stopService(new Intent(app, DownloadService.class));
                requested = false;
            }
        }
    };

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        String title = getString(R.string.download_active);
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, title, NotificationManager.IMPORTANCE_LOW));
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, VentureActivity.class),
                PendingIntent.FLAG_IMMUTABLE);
        Notification notification = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle(title).setContentIntent(open).setOngoing(true).build();
        try {
            startForeground(1, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
            if (cpu == null) {
                cpu = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK,
                        "Venture:Downloads");
                // A stalled worker must not hold the CPU indefinitely.
                cpu.acquire(6L * 60 * 60 * 1000);
            }
        } catch (RuntimeException e) {
            Log.w("Venture", "Could not keep downloads active: " + e.getClass().getSimpleName());
            stopSelf(id);
        }
        return START_NOT_STICKY;
    }

    @Override public void onTimeout(int startId, int type) {
        stopSelf();
    }

    @Override public void onDestroy() {
        if (cpu != null && cpu.isHeld()) cpu.release();
        requested = false;
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
