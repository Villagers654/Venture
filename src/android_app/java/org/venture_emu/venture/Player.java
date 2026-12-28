// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import com.android.apksig.ApkVerifier;
import org.venture_emu.play.NativeExit;
import java.io.File;
import java.util.concurrent.Callable;
import java.util.concurrent.FutureTask;

/** Launcher side of a Play install. No game classes are ever loaded here. */
final class Player {
    private Player() {}

    static String verify(String source, String packageName, long version) {
        try {
            int sdk = Build.VERSION.SDK_INT;
            ApkVerifier.Result result = new ApkVerifier.Builder(new File(source))
                    .setMinCheckedPlatformVersion(sdk).setMaxCheckedPlatformVersion(sdk)
                    .build().verify();
            if (!result.isVerified() || result.getSignerCertificates().isEmpty())
                return "Venture could not verify the original game APK. Verify the download and try again.";
            PackageInfo original = Native.appContext.getPackageManager()
                    .getPackageArchiveInfo(source, PackageManager.GET_SIGNING_CERTIFICATES);
            if (original == null || !packageName.equals(original.packageName) ||
                    original.getLongVersionCode() != version || original.signingInfo == null ||
                    original.applicationInfo == null || original.applicationInfo.minSdkVersion > sdk)
                return "The signed game APK does not match this library entry or Android version.";
            return null;
        } catch (Exception e) {
            return "Could not verify the original game APK: " + e.getMessage();
        }
    }

    private static String stage(Context context, String player) {
        PackageManager pm = context.getPackageManager();
        String authority = player + ".stage";
        ProviderInfo target = pm.resolveContentProvider(authority, 0);
        return target != null && player.equals(target.packageName)
                && "org.venture_emu.play.Stage".equals(target.name) && GameKey.signs(pm, player)
                ? authority : null;
    }

    // The description of an exit can contain arbitrary app data. Report
    // only known reason labels and Android's exit code or signal number.
    static String describeExit(int reason, int status) {
        switch (reason) {
            case ApplicationExitInfo.REASON_EXIT_SELF: return "game exited with code " + status;
            case ApplicationExitInfo.REASON_SIGNALED: return "terminated by signal " + status;
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "low memory";
            case ApplicationExitInfo.REASON_CRASH: return "Java crash";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "native crash";
            case ApplicationExitInfo.REASON_ANR: return "application not responding";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "initialization failed";
            case ApplicationExitInfo.REASON_PERMISSION_CHANGE: return "permission changed";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "excessive resource usage";
            case ApplicationExitInfo.REASON_USER_REQUESTED: return "user requested stop";
            case ApplicationExitInfo.REASON_USER_STOPPED: return "Android user stopped";
            case ApplicationExitInfo.REASON_DEPENDENCY_DIED: return "dependency exited";
            case ApplicationExitInfo.REASON_FREEZER: return "Android process freezer";
            case ApplicationExitInfo.REASON_PACKAGE_STATE_CHANGE: return "package state changed";
            case ApplicationExitInfo.REASON_PACKAGE_UPDATED: return "package updated";
            case ApplicationExitInfo.REASON_OTHER: return "other system reason";
            case ApplicationExitInfo.REASON_UNKNOWN: return "unknown reason";
            default: return null;
        }
    }

    static final PlayerExits exits = new PlayerExits();

    static FutureTask<String> exitCheck(final String player) {
        return new FutureTask<>(new Callable<String>() {
            @Override public String call() {
                try {
                    Context context = Native.appContext;
                    String authority = stage(context, player);
                    if (authority == null) return null;
                    Bundle exit = context.getContentResolver().call(authority, "lastExit", null, null);
                    if (exit == null) return null;
                    int reason = exit.getInt("reason", -1);
                    String label = describeExit(reason, exit.getInt("status"));
                    if (reason == ApplicationExitInfo.REASON_CRASH_NATIVE)
                        label += NativeExit.describe(exit.getIntArray("native"));
                    return label;
                } catch (RuntimeException unavailable) {
                    return null;
                }
            }
        });
    }

    static String prepare(String player, String source) {
        Context context = Native.appContext;
        try {
            String authority = stage(context, player);
            if (authority == null)
                return "Venture could not verify the game installation. Press Play to try again.";
            try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(new File(source),
                    ParcelFileDescriptor.MODE_READ_ONLY)) {
                Bundle args = new Bundle();
                args.putParcelable("apk", fd);
                Bundle result = context.getContentResolver().call(authority, "prepare", null, args);
                if (result != null && result.getBoolean("ready")) return null;
                if (result != null && result.getString("error") != null)
                    return "Could not prepare the game. " + result.getString("error");
            }
            return "Venture did not finish preparing the game.";
        } catch (Exception e) {
            return "Could not prepare the game: " + e.getMessage();
        }
    }
}
