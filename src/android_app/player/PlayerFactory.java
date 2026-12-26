// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import android.app.AppComponentFactory;
import android.app.Application;
import android.content.pm.ApplicationInfo;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.File;

/**
 * Loaded by Android in a per-title Venture Play package, never in the
 * launcher. The staging process has no game code. In the game process ART
 * loads the original APK beside the host's SDK libraries and support dex.
 * Android creates the actual Application and Activity and owns their lifecycle.
 */
public final class PlayerFactory extends AppComponentFactory {
    static final String TAG = "VenturePlay";
    static File source(ApplicationInfo info) {
        return new File(info.dataDir, "no_backup/venture-play/base.apk");
    }

    private static boolean playing() {
        String process = Application.getProcessName();
        return process != null && process.endsWith(":game");
    }

    @Override public ClassLoader instantiateClassLoader(ClassLoader base, ApplicationInfo info) {
        if (!playing()) return base;
        File source = source(info);
        if (!source.isFile() || source.canWrite())
            throw new SecurityException("Open this game from Venture to prepare its signed APK.");
        // The host owns the entry provider and SDK classes. The game owns its
        // own code and resources. Both use one linker namespace per title.
        Log.i(TAG, "Opening the read-only game APK in the player process");
        return new PathClassLoader(info.sourceDir + File.pathSeparator + source.getPath(),
                info.nativeLibraryDir, base.getParent());
    }

    @Override public Application instantiateApplication(ClassLoader loader, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        return playing() ? super.instantiateApplication(loader, name) : new Application();
    }
}
