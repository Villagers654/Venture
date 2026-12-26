// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Binder;
import android.os.Bundle;
import android.os.Process;

import java.io.File;
import java.util.Arrays;

/** Starts with the current storage groups when the launcher predates the
 * user's Android 11+ installer grant. No UI, native launcher or account state. */
public final class ExpansionFiles extends ContentProvider {
    private static final String RETRY = "Android did not apply the installation permission. "
            + "Restart Venture and press Play again.";

    static String copy(Context context, String pkg, String[] paths, String subdir, String[] targets) {
        Uri target = Uri.parse("content://" + context.getPackageName() + ".expansions");
        // A later batch can contain the largest file. Check the entire
        // catalog before the first batch replaces any files.
        if (paths.length > 64) {
            String error = batches(context, target, pkg, paths, subdir, targets, true);
            if (error != null) return error;
        }
        return batches(context, target, pkg, paths, subdir, targets, false);
    }

    private static String batches(Context context, Uri target, String pkg, String[] paths, String subdir,
                                  String[] targets, boolean measure) {
        long growth = 0;
        // Send filenames only, in small batches even for large catalogs.
        for (int first = 0; first < paths.length; first += 64) {
            Bundle args = new Bundle();
            args.putString("directory", subdir);
            if (measure) args.putLong("growth", growth);
            int last = Math.min(first + 64, paths.length);
            args.putStringArray("files", Arrays.copyOfRange(paths, first, last));
            if (targets != null) args.putStringArray("targets", Arrays.copyOfRange(targets, first, last));
            Bundle result = context.getContentResolver().call(target, "copy", pkg, args);
            if (result == null || !result.containsKey("error")) return RETRY;
            String error = result.getString("error");
            if (error != null) return error;
            if (measure) growth = result.getLong("growth");
        }
        return null;
    }

    @Override public boolean onCreate() { return true; }

    @Override public Bundle call(String method, String pkg, Bundle args) {
        Context context = getContext();
        if (Binder.getCallingUid() != Process.myUid() || context == null || !"copy".equals(method)
                || pkg == null || !pkg.matches("[a-zA-Z0-9_]+(?:\\.[a-zA-Z0-9_]+)+") || args == null
                || !context.getPackageManager().canRequestPackageInstalls()
                || !GameKey.signs(context.getPackageManager(), pkg))
            throw new SecurityException("Invalid Venture expansion request");
        String subdir = args.getString("directory", "");
        String[] files = args.getStringArray("files");
        String[] targets = args.getStringArray("targets");
        if (files == null || files.length > 64 || !subdir.matches("[A-Za-z0-9_-]*"))
            throw new IllegalArgumentException("Invalid expansion files");
        File root = Installer.obbFolder(context, pkg);
        File folder = subdir.isEmpty() ? root : new File(root, subdir);
        Bundle result = new Bundle();
        if (args.containsKey("growth")) {
            String error = Installer.prepareFolder(folder);
            if (error != null) {
                result.putString("error", error);
                return result;
            }
            ExpansionCopy plan = new ExpansionCopy(folder, files, targets, args.getLong("growth"));
            result.putLong("growth", plan.growth);
            result.putString("error", Installer.checkSpace(folder, plan));
        } else {
            result.putString("error", Installer.copyFiles(folder, files, targets));
        }
        return result;
    }

    @Override public Cursor query(Uri uri, String[] columns, String where, String[] args, String order) { return null; }
    @Override public String getType(Uri uri) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { return null; }
    @Override public int delete(Uri uri, String where, String[] args) { return 0; }
    @Override public int update(Uri uri, ContentValues values, String where, String[] args) { return 0; }
}
