// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import android.app.Activity;
import android.app.Application;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;

/** Mount the game's own assets before PlatformInit, OpenXR and Application.onCreate. */
public final class GameResources extends StartupProvider implements Application.ActivityLifecycleCallbacks {
    private final ResourcesLoader loader = new ResourcesLoader();
    private ActivityInfo[] activities;

    @Override public boolean onCreate() {
        Application app = (Application) getContext().getApplicationContext();
        File source = PlayerFactory.source(app.getApplicationInfo());
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(source, ParcelFileDescriptor.MODE_READ_ONLY)) {
            loader.addProvider(ResourcesProvider.loadFromApk(fd));
        } catch (IOException e) {
            throw new IllegalStateException("Cannot open the game's resources", e);
        }
        mount(app.getResources());
        // Restore the actual game themes once the original APK is mounted,
        // including for games without a standard application resource table.
        PackageInfo game = app.getPackageManager().getPackageArchiveInfo(
                source.getPath(), PackageManager.GET_ACTIVITIES);
        if (game != null) {
            activities = game.activities;
            if (game.applicationInfo != null && game.applicationInfo.theme != 0)
                app.setTheme(game.applicationInfo.theme);
        }
        app.registerActivityLifecycleCallbacks(this);
        event("resources mounted", false);
        return true;
    }

    // The launcher collects only these fixed milestones in the headset report.
    private void event(String step, boolean append) {
        Log.i(PlayerFactory.TAG, step);
        try {
            File obb = getContext().getObbDir();
            if (obb == null) return;
            File folder = new File(obb, "venture");
            if (!folder.isDirectory() && !folder.mkdirs()) return;
            File log = new File(folder, "launch.log");
            File settings = new File(obb, "venture-settings.json");
            boolean sameLaunch = log.lastModified() >= settings.lastModified();
            try (FileOutputStream stream = new FileOutputStream(log, append && sameLaunch && log.length() < 4096)) {
                stream.write((step + "\n").getBytes(StandardCharsets.UTF_8));
            }
        } catch (IOException | RuntimeException ignored) {
            // Storage for optional diagnostics must never prevent startup.
        }
    }

    private void mount(Resources resources) {
        resources.addLoaders(loader);  // Already attached loaders are ignored.
    }

    @Override public void onActivityPreCreated(Activity a, Bundle state) {
        mount(a.getResources());
        if (activities == null) return;
        for (ActivityInfo info : activities) {
            if (!a.getClass().getName().equals(info.name)) continue;
            if (info.getThemeResource() != 0) a.setTheme(info.getThemeResource());
            break;
        }
    }
    @Override public void onActivityCreated(Activity a, Bundle state) { event("activity created", true); }
    @Override public void onActivityStarted(Activity a) {}
    @Override public void onActivityResumed(Activity a) { event("activity resumed", true); }
    @Override public void onActivityPaused(Activity a) {}
    @Override public void onActivityStopped(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle b) {}
    @Override public void onActivityDestroyed(Activity a) { event("activity destroyed", true); }
}
