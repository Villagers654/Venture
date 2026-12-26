// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.hostcheck;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.os.Bundle;
import android.util.Log;

import dalvik.system.InMemoryDexClassLoader;
import org.venture_emu.orbit.RunReport;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Only the first-party activity in the signed, built-in test APK runs in :game. */
public final class OrbitFactory extends AppComponentFactory {
    static final String PACKAGE = "org.venture_emu.orbit";
    static final String ACTIVITY = PACKAGE + ".OrbitActivity";
    static final String TAG = "VentureHostCheck";
    private Application app;
    private ClassLoader orbit;

    static File control(Context context) {
        return new File(context.getFilesDir(), "venture/games/" + PACKAGE + "/1000000/" + PACKAGE + ".apk");
    }

    @Override
    public Application instantiateApplication(ClassLoader loader, String name)
            throws ClassNotFoundException, IllegalAccessException, InstantiationException {
        app = super.instantiateApplication(loader, name);
        return app;
    }

    private static Signature signer(PackageInfo info) {
        if (info == null || info.signingInfo == null)
            throw new SecurityException("Missing package signature");
        Signature[] signatures = info.signingInfo.getApkContentsSigners();
        if (signatures == null || signatures.length != 1)
            throw new SecurityException("Expected one signer");
        return signatures[0];
    }

    private static byte[] read(InputStream input, int limit) throws IOException {
        byte[] block = new byte[16384];
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (int n; (n = input.read(block)) != -1;) {
            if (n > limit - out.size()) throw new IOException("Unexpected sample size");
            out.write(block, 0, n);
        }
        return out.toByteArray();
    }

    // The library copy is only checked, never used as a source of executable code.
    // The class loader only sees the control shipped inside this installed package.
    private ClassLoader orbitLoader(ClassLoader parent) throws Exception {
        if (!Application.getProcessName().equals(app.getPackageName() + ":game"))
            throw new SecurityException("Unexpected process");
        File file = control(app);
        byte[] packaged;
        try (InputStream in = app.getAssets().open("orbit.apk")) {
            packaged = read(in, 8 * 1024 * 1024);
        }
        if (file.canWrite() || file.length() != packaged.length ||
                !Arrays.equals(packaged, Files.readAllBytes(file.toPath())))
            throw new SecurityException("Library copy does not match the included sample");

        PackageManager pm = app.getPackageManager();
        PackageInfo sample = pm.getPackageArchiveInfo(file.getPath(), PackageManager.GET_SIGNING_CERTIFICATES);
        PackageInfo host = pm.getPackageInfo(app.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
        if (!signer(host).equals(signer(sample)) || !PACKAGE.equals(sample.packageName) ||
                sample.getLongVersionCode() != 1000000L)
            throw new SecurityException("Wrong Orbit Check build or signer");

        if (orbit != null) return orbit; // Reuse the native library's owning loader on warm launches.
        try (ZipInputStream apk = new ZipInputStream(new ByteArrayInputStream(packaged))) {
            for (ZipEntry entry; (entry = apk.getNextEntry()) != null;) {
                if (!entry.getName().equals("classes.dex")) continue;
                byte[] dex = read(apk, 1024 * 1024);
                ByteBuffer code = ByteBuffer.allocateDirect(dex.length);
                code.put(dex);
                code.flip();
                orbit = new InMemoryDexClassLoader(new ByteBuffer[] {code.asReadOnlyBuffer()},
                        app.getApplicationInfo().nativeLibraryDir, parent);
                return orbit;
            }
        }
        throw new IOException("Missing Orbit Check code");
    }

    @Override
    public Activity instantiateActivity(ClassLoader loader, String name, Intent intent)
            throws ClassNotFoundException, IllegalAccessException, InstantiationException {
        if (!ACTIVITY.equals(name)) return super.instantiateActivity(loader, name, intent);
        try {
            RunReport.step(app, "Android entered the game process. Checking the included APK and signer.");
            ClassLoader checked = orbitLoader(loader);
            Activity activity = super.instantiateActivity(checked, ACTIVITY, intent);
            if (activity.getClass().getClassLoader() != checked)
                throw new SecurityException("Expected Orbit Check in its own class loader");
            RunReport.step(app, "The APK, signer and private activity loader passed verification.");
            Log.i(TAG, "Verified the bundled APK, its signer and the private activity loader");
            return activity;
        } catch (Exception | LinkageError e) {
            Log.e(TAG, "Orbit Check could not start", e);
            return new Failure();
        }
    }

    private static final class Failure extends Activity {
        @Override
        protected void onCreate(Bundle state) {
            super.onCreate(state);
            PendingIntent reply = getIntent().getParcelableExtra("reply");
            try {
                if (reply != null) reply.send(RESULT_FIRST_USER);
            } catch (PendingIntent.CanceledException e) {
                Log.w(TAG, "Launcher closed", e);
            }
            finishAndRemoveTask();
        }
    }
}
