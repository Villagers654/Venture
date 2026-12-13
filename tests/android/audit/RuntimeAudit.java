// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.test;

import android.app.Activity;
import android.app.Application;
import android.content.ContentProvider;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Bitmap;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import java.io.FileOutputStream;
import java.io.IOException;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.database.Cursor;
import android.net.Uri;
import android.util.Log;
import java.io.File;

/** Observes this test process only. Never included in shipping APKs. */
public final class RuntimeAudit extends ContentProvider {
    private static native void pluginState();
    private static native void sample(String libDir, String apk, int sample);

    @Override public boolean onCreate() {
        Context ctx = getContext();
        if (ctx == null) return false;
        File obb = ctx.getObbDir();
        if (obb == null || !new File(obb, "venture-test/record").isFile()) return false;
        // Some engines change the process name during bootstrap. Use
        // Android's own package name for the test recording directory.
        try {
            android.system.Os.setenv("VENTURE_MOCK_TEST_PACKAGE", ctx.getPackageName(), true);
            if (new File(obb, "venture-test/tracked-hands").isFile())
                android.system.Os.setenv("VENTURE_MOCK_TRACKED_HANDS", "1", true);
            if (new File(obb, "venture-test/pico").isFile())
                android.system.Os.setenv("VENTURE_MOCK_HEADSET", "pico", true);
            for (String pixels : new String[]{"1024", "1280", "1440", "1536", "1680", "1792", "1920", "2048"}) {
                if (new File(obb, "venture-test/size-" + pixels).isFile())
                    android.system.Os.setenv("VENTURE_MOCK_VIEW_SIZE", pixels, true);
            }
            for (String hz : new String[]{"60", "72", "80", "90", "120"}) {
                if (new File(obb, "venture-test/refresh-" + hz).isFile())
                    android.system.Os.setenv("VENTURE_MOCK_REFRESH_HZ", hz, true);
            }
            if (new File(obb, "venture-test/plugin-state").isFile())
                android.system.Os.setenv("VENTURE_MOCK_LOG_ACTIONS", "0:300", true);
            String[] markers = new File(obb, "venture-test").list();
            if (markers != null) for (String marker : markers) {
                if (!marker.matches("unpaced-[1-9][0-9]{0,3}-[1-9][0-9]{0,3}")) continue;
                String[] parts = marker.split("-");
                int length = Integer.parseInt(parts[2]) - Integer.parseInt(parts[1]);
                if (length >= 2 && length <= 30)
                    android.system.Os.setenv("VENTURE_MOCK_UNPACED", parts[1] + ":" + parts[2], true);
            }
            if (new File(obb, "venture-test/immediate-focus").isFile())
                android.system.Os.setenv("VENTURE_MOCK_SESSION_EVENT_STEP_MS", "0", true);
        } catch (android.system.ErrnoException ignored) {
            Log.w("VentureAudit", "test package name unavailable");
        }
        ApplicationInfo info = ctx.getApplicationInfo();
        Application application = (Application) ctx.getApplicationContext();
        if (application != null)
            application.registerActivityLifecycleCallbacks(new ActivityAudit(new File(obb, "venture-test")));
        System.loadLibrary("venture_xr_audit");
        sample(info.nativeLibraryDir, info.sourceDir, 0);
        // Diagnostic launch only. A failed load reports the exact missing ABI
        // dependency instead of Unity's generic "Unable to find" message.
        for (String lib : new String[]{"OVRPlugin", "OculusXRPlugin"}) {
            if (!new File(obb, "venture-test/probe-" + lib).isFile()) continue;
            try {
                System.loadLibrary(lib);
                Log.i("VentureAudit", lib + " loaded");
            } catch (UnsatisfiedLinkError e) {
                String message = String.valueOf(e.getMessage());
                java.util.regex.Matcher m = java.util.regex.Pattern.compile(
                     "(?:cannot locate symbol |library )\"([A-Za-z0-9_.]+)\"").matcher(message);
                Log.e("VentureAudit", lib + " load error " + (m.find() ? m.group(1) : "unknown"));
            }
        }
        boolean plugin = new File(obb, "venture-test/plugin-state").isFile();
        boolean opening = plugin && new File(obb, "venture-test/startup-frames").isFile();
        Thread sampler = new Thread(new Runnable() {
            @Override public void run() {
                for (int i = 1; i <= 120; i++) {
                    // Apps that quit during the first few submissions can
                    // start and stop between normal one-second samples.
                    boolean early = opening && i >= 5 && i <= 12;
                    try {
                        if (early) {
                            for (int j = 0; j < 10; ++j) {
                                Thread.sleep(100);
                                pluginState();
                            }
                        } else Thread.sleep(i < 5 ? 250 : i < 20 ? 1000 : 3000);
                    } catch (InterruptedException e) { return; }
                    sample(info.nativeLibraryDir, info.sourceDir, i);
                    if (plugin && !early && (i == 7 || i == 8 || i == 10 || i == 16 || i == 23 || i == 27)) pluginState();
                }
            }
        }, "VentureAudit");
        sampler.setDaemon(true);
        sampler.start();
        return true;
    }
    private static final class ActivityAudit implements Application.ActivityLifecycleCallbacks {
        final File output;
        final boolean surface;
        private Activity foreground;
        ActivityAudit(File output) {
            this.output = output;
            surface = new File(output, "surface-diagnostic").isFile();
        }

        @Override public void onActivityResumed(Activity activity) {
            if (!surface) return;
            foreground = activity;
            final Handler main = new Handler(Looper.getMainLooper());
            for (final int seconds : new int[]{5, 15, 26, 40, 65}) {
                main.postDelayed(new Runnable() {
                    @Override public void run() {
                        if (foreground == activity && !activity.isFinishing() && !activity.isDestroyed())
                            sampleSurface(activity, main, seconds);
                    }
                }, seconds * 1000L);
            }
        }

        private static SurfaceView playerView(View view) {
            if (view instanceof SurfaceView) return (SurfaceView) view;
            if (view instanceof ViewGroup) {
                ViewGroup group = (ViewGroup) view;
                for (int i = 0; i < group.getChildCount(); i++) {
                    SurfaceView found = playerView(group.getChildAt(i));
                    if (found != null) return found;
                }
            }
            return null;
        }
        private void sampleSurface(Activity activity, Handler main, int seconds) {
            if ((activity.getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_SECURE) != 0) return;
            SurfaceView player = playerView(activity.getWindow().getDecorView());
            if (player == null || !player.getHolder().getSurface().isValid()) return;
            final Bitmap image = Bitmap.createBitmap(640, 360, Bitmap.Config.ARGB_8888);
            try {
                PixelCopy.request(player, image, new PixelCopy.OnPixelCopyFinishedListener() {
                    @Override public void onPixelCopyFinished(int status) {
                        Log.i("VentureAudit", "panel result " + status);
                        if (status != PixelCopy.SUCCESS) return;
                        try (FileOutputStream out = new FileOutputStream(new File(output, "panel-" + seconds + ".png"))) {
                            image.compress(Bitmap.CompressFormat.PNG, 100, out);
                        } catch (IOException e) {
                            Log.w("VentureAudit", "panel unavailable");
                        } finally {
                            image.recycle();
                        }
                    }
                }, main);
            } catch (IllegalArgumentException ignored) {
                image.recycle();
            }
        }
        @Override public void onActivityPaused(Activity a) { if (foreground == a) foreground = null; }
        @Override public void onActivityCreated(Activity a, Bundle b) {}
        @Override public void onActivityStarted(Activity a) {}
        @Override public void onActivityStopped(Activity a) {}
        @Override public void onActivitySaveInstanceState(Activity a, Bundle b) {}
        @Override public void onActivityDestroyed(Activity a) {}
    }

    @Override public String getType(Uri uri) { return null; }
    @Override public Cursor query(Uri uri, String[] columns, String selection, String[] args, String order) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { return null; }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { return 0; }
    @Override public int delete(Uri uri, String selection, String[] args) { return 0; }
}
