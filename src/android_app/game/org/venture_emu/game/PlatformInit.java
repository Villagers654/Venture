// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.game;

import android.app.Activity;
import android.app.Application;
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
import android.os.Bundle;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.nio.charset.StandardCharsets;
import java.util.Iterator;
import java.util.Locale;
import android.content.res.Configuration;
import android.content.res.Resources;
import org.json.JSONArray;
import org.json.JSONObject;

/**
 * Part of every game Venture installs (merged into the game's dex; the
 * adapted manifest declares it, not exported, initialized before any of the
 * game's own code). Loads Venture's libovrplatformloader.so at application
 * start, hands it the context and starts binding the Venture app's Platform
 * broker, so the game's own load of the library finds it ready.
 */
public class PlatformInit extends ContentProvider {
    // The manifest selects what Venture actually put in this ABI. VrApi
    // initializes its private loader itself. Never load a headset's or
    // game's own OpenXR loader here.
    private enum Xr { NONE, VRAPI, OPENXR }
    private final Xr xr;
    private final boolean platform;

    private PlatformInit(Xr xr, boolean platform) {
        this.xr = xr;
        this.platform = platform;
    }

    public PlatformInit() { this(Xr.NONE, true); }
    public static final class SettingsOnly extends PlatformInit {
        public SettingsOnly() { super(Xr.VRAPI, false); }
    }
    public static final class WithXr extends PlatformInit {
        public WithXr() { super(Xr.VRAPI, true); }
    }
    public static final class OpenXrOnly extends PlatformInit {
        public OpenXrOnly() { super(Xr.OPENXR, false); }
    }
    public static final class WithOpenXr extends PlatformInit {
        public WithOpenXr() { super(Xr.OPENXR, true); }
    }

    @Override
    public boolean onCreate() {
        if (xr != Xr.NONE) loadGles();
        Context context = getContext();
        if (context == null) return false;
        File obb = context.getObbDir();
        applyGameSettings(context, obb);
        if (xr == Xr.OPENXR) recordLoader(obb, loadOpenXr(context.getApplicationContext()));
        if (!platform) return true;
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

    // Older engines can enumerate layers before calling xrInitializeLoaderKHR.
    // Give the Khronos loader the app's AssetManager in time to discover
    // them. Engines may still initialize it with their own Android activity.
    private static String loadOpenXr(Context application) {
        if (application == null) return "no application";
        try {
            System.loadLibrary("openxr_loader");
            int result = nativeInitLoader(application);
            if (result >= 0) return "initialized";
            android.util.Log.w("Venture", "[xr] Loader initialization returned " + result);
            return "initialization failed";
        } catch (UnsatisfiedLinkError e) {
            android.util.Log.w("Venture", "[xr] Could not initialize the OpenXR loader at startup", e);
            return "link failed";
        }
    }

    // The engine may exit before it tries xrCreateInstance, when there is
    // no layer log. Save only this process's fixed startup result.
    private static void recordLoader(File obb, String result) {
        if (obb == null) return;
        try {
            File folder = new File(obb, "venture");
            if (!folder.isDirectory() && !folder.mkdirs()) return;
            try (FileOutputStream out = new FileOutputStream(new File(folder, "openxr-loader.log"))) {
                out.write(result.getBytes(StandardCharsets.US_ASCII));
            }
        } catch (IOException | RuntimeException ignored) {
            // Optional diagnostics cannot prevent launch.
        }
    }

    private static native int nativeInitLoader(Context application);

    /**
     * Venture's libventure_gles.so, before any of the game's own libraries:
     * the game's GLES contexts are then made without KHR_no_error, which the
     * headset's OpenXR runtime cannot share (android_game/gles/context.cpp).
     */
    static void loadGles() {
        try {
            System.loadLibrary("venture_gles");
        } catch (UnsatisfiedLinkError e) {
            android.util.Log.w("Venture", "[gles] Could not load the EGL context workaround", e);
        }
    }

    // The manifest remains the source of truth for hand-only input, just
    // as on the PC runtime. No access to a vendor service is needed.
    @SuppressWarnings("deprecation")
    private static void applyGameSettings(Context context, File obb) {
        JSONObject settings = readGameSettings(obb);
        if (settings != null) {
            applyGameLanguage(context, settings);
            applyGameBuild(settings);
            askXrPermissions(context, settings);
        }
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

    /**
     * The headset's own XR permissions the game was given in place of Meta's
     * (native_host::xr_permissions), not granted yet: asked with Android's prompt
     * once its first activity shows, since the game asks only Meta's.
     */
    private static void askXrPermissions(Context context, JSONObject settings) {
        JSONArray names = settings.optJSONArray("xrPermissions");
        if (names == null || names.length() == 0 || Build.VERSION.SDK_INT < 23) return;
        if (!(context.getApplicationContext() instanceof Application)) return;
        final String[] asked = new String[names.length()];
        for (int i = 0; i < asked.length; i++) asked[i] = names.optString(i);
        final Application application = (Application) context.getApplicationContext();
        application.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityResumed(Activity activity) {
                application.unregisterActivityLifecycleCallbacks(this);
                activity.requestPermissions(asked, XR_PERMISSIONS_REQUEST);
            }

            @Override public void onActivityCreated(Activity activity, Bundle state) {}
            @Override public void onActivityStarted(Activity activity) {}
            @Override public void onActivityPaused(Activity activity) {}
            @Override public void onActivityStopped(Activity activity) {}
            @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) {}
            @Override public void onActivityDestroyed(Activity activity) {}
        });
    }

    // The request's code: the game's own onRequestPermissionsResult sees one it never asked and leaves it.
    private static final int XR_PERMISSIONS_REQUEST = 0x5658;

    // The settings Venture placed with the expansion files; null for a missing
    // or incomplete file, which leaves the system defaults.
    private static JSONObject readGameSettings(File obb) {
        if (obb == null) return null;
        File settings = new File(obb, "venture-settings.json");
        long length = settings.length();
        if (length <= 0 || length > 512 * 1024) return null;
        try (java.io.DataInputStream input = new java.io.DataInputStream(new FileInputStream(settings))) {
            byte[] bytes = new byte[(int) length];
            input.readFully(bytes);
            return new JSONObject(new String(bytes, "UTF-8"));
        } catch (java.io.IOException | org.json.JSONException ignored) {
            return null;
        }
    }

    // This provider runs in the game process before Application.onCreate.
    // Keep the OS and Venture's own UI locale unchanged.
    @SuppressWarnings("deprecation")
    private static void applyGameLanguage(Context context, JSONObject settings) {
        String tag = settings.optString("language", "");
        if (tag.isEmpty()) return;
        Locale locale = Locale.forLanguageTag(tag);
        if (locale.getLanguage().isEmpty()) return;
        Resources resources = context.getResources();
        Configuration config = new Configuration(resources.getConfiguration());
        config.setLocale(locale);
        Locale.setDefault(locale);
        resources.updateConfiguration(config, resources.getDisplayMetrics());
    }

    // The headset the game runs as, in this process only, before any of the
    // game's code reads it (androidBuild: android.os.Build field to value, set
    // by Venture on a headset that is not Meta's). The fields are static final
    // but read at run time; ART lets an accessible Field set them.
    private static void applyGameBuild(JSONObject settings) {
        JSONObject fields = settings.optJSONObject("androidBuild");
        if (fields == null) return;
        for (Iterator<String> names = fields.keys(); names.hasNext(); ) {
            String name = names.next();
            try {
                Field field = Build.class.getField(name);
                if (field.getType() != String.class || !Modifier.isStatic(field.getModifiers())) continue;
                field.setAccessible(true);
                field.set(null, fields.getString(name));
            } catch (ReflectiveOperationException | org.json.JSONException ignored) {
                // The field keeps the device's value.
            }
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
