// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.Context;
import android.os.Build;
import android.os.LocaleList;

import java.io.File;

/**
 * The calls between the app's Java side and the shared C++ core. The core
 * keeps global references to the helper classes it calls (Http, Keys, SignIn,
 * Device), resolved here on a thread that has the app's class loader.
 */
public final class Native {
    private Native() {}

    // A game's first Binder call can initialize the core before the activity.
    static volatile Context appContext;
    private static boolean loaded;

    /**
     * Loads the core and initializes it when the process did not start with
     * the launcher activity (a game binding PlatformService).
     */
    static synchronized void ensure(Context context) {
        if (appContext != null) return;
        if (!loaded) {
            System.loadLibrary("venture");
            loaded = true;
        }
        init(context);
    }

    static synchronized void init(Context context) {
        if (appContext != null) return;
        Context app = context.getApplicationContext();
        File data = new File(app.getFilesDir(), "venture");
        data.mkdirs();
        // The interface languages in the user's order ("fr-FR,en-US"), for "auto".
        String locales = LocaleList.getDefault().toLanguageTags();
        nativeInit(app, data.getAbsolutePath(), app.getCacheDir().getAbsolutePath(),
                app.getApplicationInfo().sourceDir, Build.VERSION.SDK_INT, locales);
        appContext = app;
    }

    /** Sets the data folder and caches the helper classes; once per process. */
    private static native void nativeInit(Context context, String dataDir, String cacheDir, String apk, int sdk,
                                          String locales);

    // Meta sign-in: the oculus:// address from the device's browser.
    static native boolean isCallback(String url);
    /** An oculus:// address from the device's browser, for a waiting manual sign-in. */
    static native void signInLink(String url);

    /** The documents the user picked (Documents.pick); empty when cancelled. */
    static native void documentsPicked(String[] uris);

    /**
     * One Platform broker request from a game Venture installed (PlatformService):
     * the JSON reply, or null when Venture did not install that package.
     */
    static native String platformRequest(String packageName, String request);
}
