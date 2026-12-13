// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.game;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.system.ErrnoException;
import android.system.Os;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;

import java.io.File;
import java.io.FileInputStream;
import java.util.Locale;
import android.content.res.Configuration;
import android.content.res.Resources;
import org.json.JSONObject;

/**
 * Part of every game Venture installs (merged into the game's dex; the
 * adapted manifest declares it, not exported, initialized before any of the
 * game's own code). Loads Venture's libovrplatformloader.so at application
 * start, hands it the context and starts binding the Venture app's Platform
 * broker, so the game's own load of the library finds it ready.
 */
public class PlatformInit extends ContentProvider {
    // Games that only need XR get the same language override without loading
    // a Platform SDK, binding to the broker or adding network permissions.
    public static final class SettingsOnly extends PlatformInit {
        @Override
        public boolean onCreate() {
            Context context = getContext();
            if (context == null) return false;
            applyGameSettings(context, context.getObbDir());
            return true;
        }
    }

    @Override
    public boolean onCreate() {
        Context context = getContext();
        if (context == null) return false;
        File obb = context.getObbDir();
        applyGameSettings(context, obb);
        try {
            System.loadLibrary("ovrplatformloader");
        } catch (UnsatisfiedLinkError e) {
            return false;  // a game without the Platform SDK keeps running
        }
        File external = context.getExternalFilesDir(null);
        nativeAttach(context.getApplicationContext(), context.getFilesDir().getAbsolutePath(),
                context.getCacheDir().getAbsolutePath(), external == null ? null : external.getAbsolutePath(),
                obb == null ? null : obb.getAbsolutePath(), Build.VERSION.SDK_INT, PlatformBroker.class);
        PlatformBroker.start(context);
        return true;
    }

    // The manifest remains the source of truth for hand-only input, just
    // as on the PC runtime. No access to a vendor service is needed.
    @SuppressWarnings("deprecation")
    private static void applyGameSettings(Context context, File obb) {
        applyGameLanguage(context, obb);
        // Some engines initialize the OpenXR loader with an Android
        // context, then omit the Activity from xrCreateInstance. Give the
        // layer the same app-owned directory in either case.
        if (obb != null) {
            try {
                Os.setenv("VENTURE_GAME_OBB_DIR", obb.getAbsolutePath(), true);
            } catch (ErrnoException ignored) {
                // The layer can still use the instance's Activity.
            }
        }
        try {
            FeatureInfo[] features = context.getPackageManager().getPackageInfo(
                    context.getPackageName(), PackageManager.GET_CONFIGURATIONS).reqFeatures;
            if (features == null) return;
            for (FeatureInfo f : features) {
                if (f != null && "oculus.software.handtracking".equals(f.name)
                        && (f.flags & FeatureInfo.FLAG_REQUIRED) != 0) {
                    Os.setenv("VENTURE_HANDS_REQUIRED", "1", true);
                    break;
                }
            }
        } catch (PackageManager.NameNotFoundException | ErrnoException ignored) {
            // The app keeps the runtime's default inputs.
        }
    }

    // This provider runs in the game process before Application.onCreate.
    // Keep the OS and Venture's own UI locale unchanged.
    @SuppressWarnings("deprecation")
    private static void applyGameLanguage(Context context, File obb) {
        if (obb == null) return;
        File settings = new File(obb, "venture-settings.json");
        long length = settings.length();
        if (length <= 0 || length > 512 * 1024) return;
        try (java.io.DataInputStream input = new java.io.DataInputStream(new FileInputStream(settings))) {
            byte[] bytes = new byte[(int) length];
            input.readFully(bytes);
            String tag = new JSONObject(new String(bytes, "UTF-8")).optString("language", "");
            if (tag.isEmpty()) return;
            Locale locale = Locale.forLanguageTag(tag);
            if (locale.getLanguage().isEmpty()) return;
            Resources resources = context.getResources();
            Configuration config = new Configuration(resources.getConfiguration());
            config.setLocale(locale);
            Locale.setDefault(locale);
            resources.updateConfiguration(config, resources.getDisplayMetrics());
        } catch (java.io.IOException | org.json.JSONException ignored) {
            // A missing or incomplete settings file leaves the system default.
        }
    }

    private static native void nativeAttach(Context context, String filesDir, String cacheDir, String externalFilesDir,
                                            String obbDir, int sdk, Class<?> broker);

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        return null;
    }

    @Override
    public String getType(Uri uri) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        return 0;
    }
}
