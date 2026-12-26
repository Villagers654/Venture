// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import com.android.apksig.ApkVerifier;
import java.io.File;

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

    static String prepare(String player, String source) {
        Context context = Native.appContext;
        PackageManager pm = context.getPackageManager();
        String authority = player + ".stage";
        try {
            ProviderInfo target = pm.resolveContentProvider(authority, 0);
            if (target == null || !player.equals(target.packageName) ||
                    !"org.venture_emu.play.Stage".equals(target.name) || !GameKey.signs(pm, player))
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
