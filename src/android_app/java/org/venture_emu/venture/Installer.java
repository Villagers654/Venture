// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.app.ActivityOptions;
import android.app.AlertDialog;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.StatFs;
import android.provider.Settings;
import android.text.format.Formatter;

import com.android.apksig.ApkSigner;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.KeyStore;
import java.security.PrivateKey;
import java.security.cert.X509Certificate;
import java.util.Collections;
import java.util.HashSet;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Installs the games Venture adapts for this headset (docs/design/native-headsets.md,
 * 5.2), and Venture's own updates: signing with the user's game key (apksig), a
 * PackageInstaller session the user confirms, the expansion files under
 * Android/obb, and starting an installed game. Called by the C++ core on its
 * worker threads (common/platform/android/installer.cpp); every call blocks
 * until it is done and returns null on success or a sentence for the user.
 */
final class Installer {
    private Installer() {}

    private static final AtomicInteger sessions = new AtomicInteger();
    // How long an install waits for the user to confirm it.
    private static final long CONFIRM_MINUTES = 30;

    static String verifyOriginal(String source, String packageName, long version) {
        return Player.verify(source, packageName, version);
    }

    static String playerExit(String player, boolean selected) {
        return Player.exits.reason(player, selected ? Player.exitCheck(player) : null);
    }

    static String preparePlayer(String player, String source) {
        return Player.prepare(player, source);
    }

    private static long available(File folder) {
        try {
            if (folder != null) return new StatFs(folder.getAbsolutePath()).getAvailableBytes();
        } catch (IllegalArgumentException | SecurityException ignored) {
        }
        return -1;
    }

    static String checkPlayerSpace(long apk, long expansions, long installed, long temporary, boolean secondCopy) {
        Context context = Native.appContext;
        PlayerSpace space = new PlayerSpace(apk, expansions, installed, temporary);
        String error = space.check(available(context.getFilesDir()), available(context.getObbDir()),
                Environment.isExternalStorageEmulated());
        if (error != null || !secondCopy) return error;
        // Only ask when the original Venture install exists and the new
        // player would create a second app. Updates never need this prompt.
        Context current = Device.context();
        if (!(current instanceof Activity)) return "Return to Venture and press Play again.";
        final Activity activity = (Activity) current;
        final CountDownLatch done = new CountDownLatch(1);
        final boolean[] accepted = {false};
        final String size = Formatter.formatFileSize(context, space.additional);
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (activity.isFinishing() || activity.isDestroyed()) {
                    done.countDown();
                    return;
                }
                new AlertDialog.Builder(activity)
                        .setTitle(R.string.player_copy_title)
                        .setMessage(activity.getString(R.string.player_copy_detail, size))
                        .setPositiveButton(R.string.player_copy_install, new DialogInterface.OnClickListener() {
                            @Override public void onClick(DialogInterface dialog, int which) {
                                accepted[0] = true;
                            }
                        })
                        .setNegativeButton(android.R.string.cancel, null)
                        .setOnDismissListener(new DialogInterface.OnDismissListener() {
                            @Override public void onDismiss(DialogInterface dialog) { done.countDown(); }
                        }).show();
            }
        });
        try {
            if (done.await(CONFIRM_MINUTES, TimeUnit.MINUTES) && accepted[0]) return null;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return "Cancelled.";
    }

    /** Signs `unsigned` into `signed` with the game key, keeping its alignment. */
    static String sign(String unsigned, String signed, int minSdk) {
        try {
            KeyStore.PrivateKeyEntry key = GameKey.ensure();
            PrivateKey privateKey = key.getPrivateKey();
            List<X509Certificate> certificates =
                    Collections.singletonList((X509Certificate) key.getCertificate());
            ApkSigner.SignerConfig signer =
                    new ApkSigner.SignerConfig.Builder("venture", privateKey, certificates).build();
            new ApkSigner.Builder(Collections.singletonList(signer))
                    .setInputApk(new File(unsigned))
                    .setOutputApk(new File(signed))
                    // Keep the APK verifiable over its declared SDK range.
                    // API 23 and earlier need a JAR signature as well as
                    // the modern signing block. The game key uses SHA-256
                    // or better, supported for JAR signatures from API 18.
                    .setMinSdkVersion(Math.max(minSdk, 18))
                    .setV1SigningEnabled(minSdk < 24)
                    .setV2SigningEnabled(true)
                    .setV3SigningEnabled(true)
                    .setAlignmentPreserved(true)
                    .setCreatedBy("Venture")
                    .build()
                    .sign();
            return null;
        } catch (Exception e) {
            return "Could not sign the game: " + e;
        }
    }

    /** The installed version code and signer from one PackageManager lookup, or null if absent. */
    static String installedGame(String packageName) throws org.json.JSONException {
        try {
            PackageInfo info = Native.appContext.getPackageManager()
                    .getPackageInfo(packageName, PackageManager.GET_SIGNING_CERTIFICATES);
            return new JSONObject().put("version", info.getLongVersionCode())
                    .put("signedByVenture", GameKey.signs(info)).toString();
        } catch (PackageManager.NameNotFoundException e) {
            return null;
        }
    }

    private static final String UNVERIFIED_GAME =
            "Venture could not verify the installed game's signing key. Press Play again to recheck it.";

    /**
     * Installs (or updates over, keeping its data) `apk` for `packageName`. The
     * system asks the user to confirm; this waits for the answer.
     */
    static String install(String apk, String packageName) {
        Context context = Native.appContext;
        PackageManager packages = context.getPackageManager();
        if (!packages.canRequestPackageInstalls()) return askInstallPermission(context);
        PackageInstaller installer = packages.getPackageInstaller();
        PackageInstaller.SessionParams params =
                new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(packageName);
        params.setInstallReason(PackageManager.INSTALL_REASON_USER);
        if (Build.VERSION.SDK_INT >= 31)
            params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
        File file = new File(apk);
        int id;
        try {
            id = installer.createSession(params);
        } catch (IOException e) {
            return "Could not start the install: " + e.getMessage();
        }
        final String action = context.getPackageName() + ".INSTALL_RESULT." + sessions.incrementAndGet();
        final CountDownLatch done = new CountDownLatch(1);
        final int[] status = {PackageInstaller.STATUS_FAILURE};
        final String[] message = {null};
        BroadcastReceiver receiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context c, Intent intent) {
                int code = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
                if (code == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                    Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                    if (confirm != null) {
                        try {
                            Device.start(confirm);
                            return;
                        } catch (Exception ignored) {
                        }
                    }
                }
                status[0] = code;
                message[0] = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                done.countDown();
            }
        };
        IntentFilter filter = new IntentFilter(action);
        if (Build.VERSION.SDK_INT >= 33)
            context.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
        else
            context.registerReceiver(receiver, filter);
        try (PackageInstaller.Session session = installer.openSession(id)) {
            try (InputStream in = new FileInputStream(file);
                 OutputStream out = session.openWrite("base.apk", 0, file.length())) {
                copy(in, out);
                session.fsync(out);
            }
            Intent intent = new Intent(action).setPackage(context.getPackageName());
            int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            PendingIntent pending = PendingIntent.getBroadcast(context, id, intent, flags);
            // Updating Venture itself: it opens again once the new version is in place (Updated).
            if (packageName.equals(context.getPackageName())) Updated.restartAfterInstall(context);
            session.commit(pending.getIntentSender());
            if (!done.await(CONFIRM_MINUTES, TimeUnit.MINUTES)) return "The install was not confirmed.";
        } catch (Exception e) {
            try {
                installer.abandonSession(id);
            } catch (Exception ignored) {
            }
            return "The install failed: " + e.getMessage();
        } finally {
            context.unregisterReceiver(receiver);
            if (status[0] != PackageInstaller.STATUS_SUCCESS)
                context.getSharedPreferences(Updated.PREFS, Context.MODE_PRIVATE).edit().remove(Updated.RESTART).commit();
        }
        switch (status[0]) {
            case PackageInstaller.STATUS_SUCCESS:
                // Verify the same identity the Platform broker will require
                // before recording an install, copying OBBs or starting it.
                // A launcher update uses the release key, not the game key.
                if (!packageName.equals(context.getPackageName()) && !GameKey.signs(packages, packageName))
                    return "Android installed the game, but Venture could not verify this headset's game signing key. "
                            + "The game was not started.";
                return null;
            case PackageInstaller.STATUS_FAILURE_ABORTED:
                return "The install was cancelled.";
            case PackageInstaller.STATUS_FAILURE_CONFLICT:
                // Android also reports conflicts for shared permissions or providers.
                // Removing the game can destroy saves without resolving the conflict.
                return "Android reported a conflict with an installed app. The update was not applied. "
                        + "Keep your installed copy and its saves.";
            case PackageInstaller.STATUS_FAILURE_STORAGE:
                return "There is not enough space on the headset to install this game.";
            case PackageInstaller.STATUS_FAILURE_INCOMPATIBLE:
                return "This headset cannot install this game" + (message[0] != null ? ": " + message[0] : ".");
            default:
                return "The install failed" + (message[0] != null ? ": " + message[0] : ".");
        }
    }

    // Opens Android's "Install unknown apps" page for Venture.
    private static String askInstallPermission(Context context) {
        Intent settings = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:" + context.getPackageName()));
        try {
            Device.start(settings);
        } catch (Exception ignored) {
        }
        return "Allow Venture to install apps in the settings that just opened, then press Play again.";
    }

    /**
     * Whether Venture may write other apps' Android/obb folders, which is
     * where a game reads its expansion files. Android 11 and later give that
     * to an app the user allows to install apps (the storage rules for app
     * installers); Android 10 gives it with the storage permission (the
     * manifest keeps legacy storage there).
     */
    static boolean hasObbAccess() {
        if (Build.VERSION.SDK_INT >= 30) return Native.appContext.getPackageManager().canRequestPackageInstalls();
        return Permissions.granted(android.Manifest.permission.WRITE_EXTERNAL_STORAGE);
    }

    /**
     * Gets Venture the access hasObbAccess describes, asking the user where
     * Android needs it: null when Venture has it, else a sentence for the user.
     */
    static String obbAccess() {
        if (hasObbAccess()) return null;
        if (Build.VERSION.SDK_INT >= 30) return askInstallPermission(Native.appContext);
        if (Permissions.request(android.Manifest.permission.WRITE_EXTERNAL_STORAGE, R.string.storage_reason))
            return null;
        return "Venture needs storage access to place the game's expansion files in Android/obb. Allow it when "
                + "Android asks (or in Venture's app settings), then press Play again.";
    }

    /**
     * Android/obb/<package>: the system's expansion file root (the parent of
     * Venture's own getObbDir(), so the device's real path, whatever volume it
     * is on), then the package as one path component.
     */
    static File obbFolder(Context context, String packageName) {
        File own = context.getObbDir();
        File root = own != null && own.getParentFile() != null
                ? own.getParentFile()
                : new File(new File(Environment.getExternalStorageDirectory(), "Android"), "obb");
        return new File(root, packageName);
    }

    static File obbFolder(String packageName) {
        return obbFolder(Native.appContext, packageName);
    }

    /** Android/obb/<package>, where the Venture libraries in the game leave their logs. */
    static String obbPath(String packageName) {
        return obbFolder(packageName).getAbsolutePath();
    }

    /**
     * Copies the game's expansion and asset files (and their catalog, plan.json)
     * into Android/obb/<package>, where the game reads them, replacing older copies.
     */
    static String copyObbs(String packageName, String[] files, String subdir, String[] targets) {
        if (!GameKey.signs(Native.appContext.getPackageManager(), packageName)) return UNVERIFIED_GAME;
        String access = obbAccess();
        if (access != null) return access;
        File root = obbFolder(packageName);
        if (!subdir.isEmpty() && !subdir.matches("[A-Za-z0-9_-]+")) return "Invalid expansion directory.";
        File folder = subdir.isEmpty() ? root : new File(root, subdir);
        // Some Android builds grant install access without updating the
        // storage groups of an already running process. Only in that case
        // use Venture's private worker, started after the user's grant.
        if (Build.VERSION.SDK_INT >= 30 && ((!folder.isDirectory() && !folder.mkdirs()) || !folder.canWrite()))
            return ExpansionFiles.copy(Native.appContext, packageName, files, subdir, targets);
        return copyFiles(folder, files, targets);
    }

    static String prepareFolder(File folder) {
        if (!folder.isDirectory() && !folder.mkdirs())
            return "Venture cannot write the game's expansion files to " + folder + " although Android gave it "
                    + "access. Restart Venture and press Play again; if this stays, send a debug report.";
        return null;
    }

    static String checkSpace(File folder, ExpansionCopy plan) {
        // Query this game's directory. A scoped storage grant need not cover
        // its parent, and File.getUsableSpace also returns zero on errors.
        long free = available(folder);
        return free < 0 ? null : plan.checkSpace(free);
    }

    static String copyFiles(File folder, String[] files, String[] targets) {
        String error = prepareFolder(folder);
        if (error != null) return error;
        ExpansionCopy plan = new ExpansionCopy(folder, files, targets, 0);
        if (plan.pending.isEmpty()) return null;
        String shortage = checkSpace(folder, plan);
        if (shortage != null) return shortage;
        byte[] buffer = new byte[1 << 20];
        for (ExpansionCopy.Entry file : plan.pending) {
            File source = file.source, target = file.target, partial = file.partial;
            if (file.previous != null) {
                if (!file.previous.renameTo(target)) return "Could not place " + target + ".";
                continue;
            }
            try (InputStream in = new FileInputStream(source); OutputStream out = new FileOutputStream(partial)) {
                for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
            } catch (IOException e) {
                partial.delete();
                // Another download can consume space after the initial check.
                if (e.getCause() instanceof android.system.ErrnoException
                        && ((android.system.ErrnoException) e.getCause()).errno == android.system.OsConstants.ENOSPC) {
                    shortage = checkSpace(folder, new ExpansionCopy(folder, files, targets, 0));
                    return shortage != null ? shortage : "The headset ran out of space while copying expansion files. "
                            + "Free space and press Play again.";
                }
                return "Could not copy " + source.getName() + " to " + folder + ": " + e.getMessage();
            }
            // Files directly under Android/obb/<package> acquire the game
            // UID. Nested files can retain the installer's UID. Only the
            // synthetic timeline and marker flags are shared on this path.
            if ("venture-test".equals(folder.getName()) && !partial.setReadable(true, false)) {
                partial.delete();
                return "Could not share the test markers with the game.";
            }
            if (!partial.renameTo(target)) {
                // On Android rename replaces the old file atomically. Do
                // not delete the only good copy on a failed replacement.
                partial.delete();
                return "Could not place " + target + ".";
            }
        }
        return null;
    }

    /** Removes a file Venture put in Android/obb/<package> (a deleted asset file). */
    static String removeObb(String packageName, String name) {
        if (!GameKey.signs(Native.appContext.getPackageManager(), packageName)) return UNVERIFIED_GAME;
        File target = new File(obbFolder(packageName), name);
        if (!target.getParentFile().equals(obbFolder(packageName))) return "Not a file of this game.";
        return !target.exists() || target.delete() ? null : "Could not remove " + target + ".";
    }

    /** Starts an installed game's launch activity. */
    static String launch(String packageName, boolean onTestDisplay) {
        PackageManager packages = Native.appContext.getPackageManager();
        try {
            // A large expansion copy can take minutes. Recheck the installed
            // package before handing it the launch intent.
            if (!GameKey.signs(packages, packageName)) return UNVERIFIED_GAME;
            // A single APK may also have a 2D launcher. Prefer an explicit
            // immersive activity and keep every lookup scoped to the game.
            Intent intent = null;
            for (String category : new String[]{"com.picovr.intent.category.VR",
                    "org.khronos.openxr.intent.category.IMMERSIVE_HMD", "com.oculus.intent.category.VR"}) {
                Intent vr = new Intent(Intent.ACTION_MAIN).setPackage(packageName).addCategory(category);
                for (ResolveInfo candidate : packages.queryIntentActivities(vr, 0)) {
                    ActivityInfo info = candidate.activityInfo;
                    if (info != null && info.enabled && info.exported && packageName.equals(info.packageName)) {
                        intent = vr.setClassName(packageName, info.name);
                        break;
                    }
                }
                if (intent != null) break;
            }
            if (intent == null) intent = packages.getLaunchIntentForPackage(packageName);
            if (intent == null) return "The game is installed but has nothing to start.";
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            if (onTestDisplay) {
                // A desk test needs the same secondary surface that owns this
                // Activity. Never force a display on a real immersive launch.
                Context context = Device.context();
                if (Build.VERSION.SDK_INT < 30 || context.getDisplay() == null || context.getDisplay().getDisplayId() <= 0)
                    return "Could not start the game without the test display.";
                ActivityOptions options = ActivityOptions.makeBasic().setLaunchDisplayId(context.getDisplay().getDisplayId());
                context.startActivity(intent, options.toBundle());
            } else {
                Device.start(intent);
            }
            if (packageName.startsWith("org.venture_emu.play."))
                Player.exits.launched(packageName, Player.exitCheck(packageName));
            return null;
        } catch (Exception e) {
            return "Could not start the game: " + e.getMessage();
        }
    }

    /**
     * What this headset reports about itself for the plan (native_host::HostProfile),
     * as JSON: ABIs (all, and the 32-bit ones), SDK level, page size is read natively, whether the Oculus
     * Platform service exists, and the launch markers that the device's own VR
     * apps share (docs/design/native-headsets.md, section 6).
     */
    static String probe() {
        Context context = Native.appContext;
        PackageManager packages = context.getPackageManager();
        try {
            JSONObject out = new JSONObject();
            JSONArray abis = new JSONArray();
            for (String abi : Build.SUPPORTED_ABIS) abis.put(abi);
            out.put("abis", abis);
            // The 32-bit ABIs on their own: an ARM32 game runs natively only
            // where the CPU still executes AArch32 at EL0.
            JSONArray abis32 = new JSONArray();
            for (String abi : Build.SUPPORTED_32_BIT_ABIS) abis32.put(abi);
            out.put("abis32", abis32);
            out.put("sdk", Build.VERSION.SDK_INT);
            out.put("device", Build.MANUFACTURER + " " + Build.MODEL);
            out.put("manufacturer", Build.MANUFACTURER);
            out.put("brand", Build.BRAND);
            out.put("model", Build.MODEL);
            out.put("platformService", hasService(packages, "com.oculus.horizon"));
            out.put("installPermission", packages.canRequestPackageInstalls());
            out.put("obbAccess", hasObbAccess());
            markers(packages, out);
            return out.toString();
        } catch (Exception e) {
            return "{}";
        }
    }

    /**
     * Whether this device defines a permission: the XR ones a game Venture adapts
     * may be given (native_host::xr_permission_names).
     */
    static boolean permissionDefined(String name) {
        try {
            Native.appContext.getPackageManager().getPermissionInfo(name, 0);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    static boolean permissionGranted(String packageName, String name) {
        return Native.appContext.getPackageManager().checkPermission(name, packageName) == PackageManager.PERMISSION_GRANTED;
    }

    /**
     * Of `names` (one per line), the permissions the installed `packageName`
     * declares and has not been granted, one per line: what the game asks when it
     * starts (game/PlatformInit.java).
     */
    static String permissionsToAsk(String packageName, String names) {
        PackageManager packages = Native.appContext.getPackageManager();
        StringBuilder out = new StringBuilder();
        try {
            PackageInfo info = packages.getPackageInfo(packageName, PackageManager.GET_PERMISSIONS);
            java.util.Set<String> declared = new java.util.HashSet<>();
            if (info.requestedPermissions != null) java.util.Collections.addAll(declared, info.requestedPermissions);
            for (String name : names.split("\n")) {
                if (name.isEmpty() || !declared.contains(name)) continue;
                if (!permissionGranted(packageName, name))
                    out.append(name).append('\n');
            }
        } catch (PackageManager.NameNotFoundException ignored) {
            // Not installed: nothing to ask.
        }
        return out.toString();
    }

    /**
     * The installed apps that offer OpenXR API layers to the games Venture adapts
     * (native_host::LayerProvider), as a JSON array: each package with a service
     * for the action Khronos reserves for API layers and their components, its
     * version, when it was last installed or updated, and its APK. Asked each
     * time a game is adapted: a provider updated while Venture runs has moved to
     * another APK path.
     */
    static String layerProviders() {
        PackageManager packages = Native.appContext.getPackageManager();
        JSONArray providers = new JSONArray();
        java.util.Set<String> seen = new java.util.HashSet<>();
        Intent offer = new Intent("org.khronos.openxr.OpenXRApiLayerService");
        for (ResolveInfo service : packages.queryIntentServices(offer, 0)) {
            if (service.serviceInfo == null || !seen.add(service.serviceInfo.packageName)) continue;
            try {
                PackageInfo info = packages.getPackageInfo(service.serviceInfo.packageName, 0);
                JSONObject provider = new JSONObject();
                provider.put("package", info.packageName);
                provider.put("version", info.versionName == null ? "" : info.versionName);
                provider.put("updated", info.lastUpdateTime);
                provider.put("apk", info.applicationInfo.sourceDir);
                providers.put(provider);
            } catch (PackageManager.NameNotFoundException | org.json.JSONException ignored) {
                // Uninstalled while it was asked.
            }
        }
        return providers.toString();
    }

    /**
     * The OpenXR runtime each runtime broker names for each of this device's
     * ABIs (the Khronos Android loader's broker contract:
     * content://AUTHORITY/openxr/1/abi/ABI/runtimes/active), as a JSON array of
     * {broker, abi, package, library, present}. A 32-bit game finds a runtime only
     * where a broker names one for its 32-bit ABI. For the headset check.
     */
    static String runtimes() {
        Context context = Native.appContext;
        JSONArray out = new JSONArray();
        String[][] brokers = {{"system", "org.khronos.openxr.system_runtime_broker"},
                              {"installable", "org.khronos.openxr.runtime_broker"}};
        for (String abi : Build.SUPPORTED_ABIS) {
            for (String[] broker : brokers) {
                Uri uri = new Uri.Builder().scheme("content").authority(broker[1]).appendPath("openxr")
                        .appendPath("1").appendPath("abi").appendPath(abi).appendPath("runtimes")
                        .appendPath("active").build();
                try (Cursor cursor = context.getContentResolver().query(uri, null, null, null, null)) {
                    if (cursor == null || !cursor.moveToFirst()) continue;
                    String pkg = column(cursor, "package_name");
                    String dir = column(cursor, "native_lib_dir");
                    String so = column(cursor, "so_filename");
                    JSONObject row = new JSONObject();
                    row.put("broker", broker[0]);
                    row.put("abi", abi);
                    row.put("package", pkg);
                    row.put("library", dir + "/" + so);
                    row.put("present", dir != null && so != null && new File(dir, so).exists());
                    out.put(row);
                } catch (Exception e) {
                    // No such broker, or it refused this app: nothing to report.
                }
            }
        }
        return out.toString();
    }

    private static String column(Cursor cursor, String name) {
        int index = cursor.getColumnIndex(name);
        return index < 0 ? null : cursor.getString(index);
    }

    private static boolean hasService(PackageManager packages, String packageName) {
        try {
            packages.getPackageInfo(packageName, 0);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    // Standard categories every Android launcher filter may carry.
    private static boolean standard(String category) {
        return category.equals(Intent.CATEGORY_LAUNCHER) || category.equals(Intent.CATEGORY_DEFAULT)
                || category.equals(Intent.CATEGORY_INFO) || category.equals(Intent.CATEGORY_LEANBACK_LAUNCHER)
                || category.equals(Intent.CATEGORY_HOME) || category.equals(Intent.CATEGORY_BROWSABLE)
                || category.startsWith("com.android.settings.");
    }

    /**
     * The device's own (system) apps whose MAIN filter carries a category beyond
     * the standard ones are its VR apps. A category at least two of them share is
     * a launch category; an <application> meta-data entry most of them share (same
     * key and value) is launch meta-data. No vendor names: whatever this shell uses.
     */
    private static void markers(PackageManager packages, JSONObject out) throws Exception {
        Intent main = new Intent(Intent.ACTION_MAIN);
        List<ResolveInfo> found = packages.queryIntentActivities(main,
                PackageManager.GET_RESOLVED_FILTER | PackageManager.MATCH_ALL);
        Map<String, Integer> categories = new TreeMap<>();
        Set<String> seen = new HashSet<>();  // package + "\n" + category, each counted once
        Set<String> vrApps = new TreeSet<>();
        for (ResolveInfo info : found) {
            ActivityInfo activity = info.activityInfo;
            if (activity == null || info.filter == null) continue;
            ApplicationInfo app = activity.applicationInfo;
            if ((app.flags & ApplicationInfo.FLAG_SYSTEM) == 0) continue;
            for (Iterator<String> it = info.filter.categoriesIterator(); it != null && it.hasNext(); ) {
                String category = it.next();
                if (standard(category)) continue;
                vrApps.add(app.packageName);
                if (seen.add(app.packageName + "\n" + category)) {
                    Integer n = categories.get(category);
                    categories.put(category, n == null ? 1 : n + 1);
                }
            }
        }
        JSONArray launch = new JSONArray();
        for (Map.Entry<String, Integer> e : categories.entrySet())
            if (e.getValue() >= 2) launch.put(e.getKey());
        out.put("launchCategories", launch);
        // Meta-data shared by most VR apps.
        Map<String, Integer> metadata = new TreeMap<>();
        int apps = vrApps.size();
        for (String packageName : vrApps) {
            ApplicationInfo app;
            try {
                app = packages.getApplicationInfo(packageName, PackageManager.GET_META_DATA);
            } catch (PackageManager.NameNotFoundException missing) {
                continue;
            }
            Bundle data = app.metaData;
            if (data == null) continue;
            for (String key : data.keySet()) {
                Object value = data.get(key);
                if (!(value instanceof String) && !(value instanceof Boolean)) continue;
                String entry = key + "\n" + value;
                Integer n = metadata.get(entry);
                metadata.put(entry, n == null ? 1 : n + 1);
            }
        }
        JSONArray launchMetadata = new JSONArray();
        for (Map.Entry<String, Integer> e : metadata.entrySet()) {
            if (e.getValue() < 2 || e.getValue() * 2 < apps) continue;
            String[] pair = e.getKey().split("\n", 2);
            launchMetadata.put(new JSONArray().put(pair[0]).put(pair[1]));
        }
        out.put("launchMetadata", launchMetadata);
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[1 << 20];
        for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
    }
}
