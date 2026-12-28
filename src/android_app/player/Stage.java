// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Binder;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;

/**
 * Runs under the player's UID. A single read-only descriptor from the
 * launcher is the whole transfer. Its digest must match the one pinned
 * inside this signed player. Never load code from shared storage or an OBB.
 */
public final class Stage extends StartupProvider {
    private static final String LAUNCHER = "org.venture_emu.venture";
    @Override public boolean onCreate() { return true; }

    @SuppressWarnings("deprecation")
    @Override public synchronized Bundle call(String method, String arg, Bundle extras) {
        Context context = getContext();
        if (context == null || !LAUNCHER.equals(getCallingPackage()))
            throw new SecurityException("Only Venture can prepare a game");
        try {
            if (context.getPackageManager().getPackageUid(LAUNCHER, 0) != Binder.getCallingUid())
                throw new SecurityException("Only Venture can prepare a game");
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            throw new SecurityException("Venture is unavailable", e);
        }
        if ("lastExit".equals(method)) return lastExit(context);
        if (!"prepare".equals(method) || extras == null) throw new IllegalArgumentException("Invalid request");
        Bundle result = new Bundle();
        try (ParcelFileDescriptor source = extras.getParcelable("apk")) {
            if (source == null || source.getStatSize() <= 0) throw new IOException("Missing game file");
            prepare(context, source);
            result.putBoolean("ready", true);
        } catch (Exception e) {
            Log.e(PlayerFactory.TAG, "Game preparation failed", e);
            result.putString("error", e.getMessage());
        }
        return result;
    }

    // Only the player UID can read its own process history. Send back
    // integers, never the OS description, process trace or game-provided text.
    private static Bundle lastExit(Context context) {
        Bundle result = new Bundle();
        long caller = Binder.clearCallingIdentity();
        try {
            File obb = context.getObbDir();
            long start = obb == null ? 0 : new File(obb, "venture-settings.json").lastModified();
            ActivityManager manager = context.getSystemService(ActivityManager.class);
            if (start <= 0 || manager == null) return result;
            String game = context.getPackageName() + ":game";
            // Most recent first. Exclude the staging worker and any exit
            // that happened before Play refreshed the launch settings.
            for (ApplicationExitInfo exit : manager.getHistoricalProcessExitReasons(null, 0, 16)) {
                if (exit.getTimestamp() < start) break;
                if (!game.equals(exit.getProcessName())) continue;
                result.putInt("reason", exit.getReason());
                result.putInt("status", exit.getStatus());
                if (android.os.Build.VERSION.SDK_INT >= 31 &&
                        exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                    try (InputStream stream = exit.getTraceInputStream()) {
                        int[] trace = NativeExit.read(stream, exit.getPid());
                        if (trace != null) result.putIntArray("native", trace);
                    } catch (IOException | RuntimeException ignored) {
                        // Retain the exit reason if this optional trace expired.
                    }
                }
                break;
            }
        } catch (RuntimeException ignored) {
            // Some headset builds do not expose process history.
        } finally {
            Binder.restoreCallingIdentity(caller);
        }
        return result;
    }

    private static void prepare(Context context, ParcelFileDescriptor file) throws Exception {
        byte[] pinned = new byte[32];
        try (java.io.DataInputStream expected = new java.io.DataInputStream(
                context.getAssets().open("venture-play.sha256"))) {
            expected.readFully(pinned);
            if (expected.read() != -1) throw new IOException("Invalid game digest");
        }
        File target = PlayerFactory.source(context.getApplicationInfo());
        File folder = target.getParentFile();
        if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("Could not create game storage");
        byte[] buffer = new byte[1024 * 1024];
        if (target.isFile() && !target.canWrite() && target.length() == file.getStatSize()) {
            try (InputStream existing = new FileInputStream(target)) {
                if (MessageDigest.isEqual(pinned, transfer(existing, null, buffer))) {
                    Log.i(PlayerFactory.TAG, "Reused verified game APK");
                    return;
                }
            }
        }
        long space = folder.getUsableSpace();
        if (space > 0 && file.getStatSize() > space)
            throw new IOException("Free up space for the game APK and try again.");
        File pending = File.createTempFile("game-", ".part", folder);
        try {
            try (FileOutputStream out = new FileOutputStream(pending);
                 InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(file)) {
                // Android 14 requires the file to be read-only before writing
                // code through the already opened descriptor.
                if (!pending.setReadOnly()) throw new IOException("Could not protect the game APK");
                if (!MessageDigest.isEqual(pinned, transfer(in, out, buffer)))
                    throw new SecurityException("Game files changed. Reopen Venture and verify the download.");
            }
            Files.move(pending.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
            Log.i(PlayerFactory.TAG, "Saved verified game APK");
        } finally {
            pending.delete();
        }
    }

    private static byte[] transfer(InputStream in, FileOutputStream out, byte[] buffer) throws Exception {
        MessageDigest hash = MessageDigest.getInstance("SHA-256");
        for (int n; (n = in.read(buffer)) >= 0; ) {
            hash.update(buffer, 0, n);
            if (out != null) out.write(buffer, 0, n);
        }
        return hash.digest();
    }
}
