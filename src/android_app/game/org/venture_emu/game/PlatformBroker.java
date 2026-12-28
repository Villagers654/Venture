// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.game;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import android.os.SystemClock;
import android.util.Log;
import java.io.File;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import org.json.JSONObject;

/**
 * The game's side of the Venture app's Platform broker (PlatformService):
 * one Binder call per request from the Platform loader, including synchronous
 * calls during activity startup. The binding starts at application start and comes
 * back by itself if the Venture app's process restarts.
 */
final class PlatformBroker {
    private PlatformBroker() {}

    private static final String VENTURE = "org.venture_emu.venture";
    private static final String SERVICE = "org.venture_emu.venture.PlatformService";
    private static final String DESCRIPTOR = "org.venture_emu.platform.Broker";
    private static final int CALL = IBinder.FIRST_CALL_TRANSACTION;
    private static final long WAIT_MS = 10000;
    // ErrorCode::unavailable (hle/ovrplatform/provider.h).
    private static final String UNAVAILABLE = "{\"error\":-20003}";

    private static final Object lock = new Object();
    // The engine can ask for its identity on the main thread in onCreate,
    // or block that thread waiting for a worker's first SDK call. Deliver
    // connection events in order without needing the main looper to run.
    private static final Executor callbacks = Executors.newSingleThreadExecutor();
    private static Context context;
    private static IBinder binder;
    private static boolean binding;

    private static final ServiceConnection connection = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder service) {
            synchronized (lock) {
                binder = service;
                lock.notifyAll();
            }
            // An offline test may omit all expansion files, so the engine may
            // never reach SDK initialization. Exercise the real Binder caller
            // and signer checks independently, without requesting credentials.
            File obb = context.getObbDir();
            if (obb != null && new File(obb, "venture-test/identity").isFile())
                new Thread(new Runnable() {
                    @Override public void run() { checkIdentity(); }
                }, "VentureIdentity").start();
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            synchronized (lock) {
                binder = null;
            }
        }

        @Override
        public void onBindingDied(ComponentName name) {
            synchronized (lock) {
                binder = null;
                binding = false;
                try {
                    context.unbindService(this);
                } catch (IllegalArgumentException ignored) {
                }
                lock.notifyAll();
            }
        }

        @Override
        public void onNullBinding(ComponentName name) {
            // Both outcomes end this binding and require an explicit unbind.
            onBindingDied(name);
        }
    };

    private static void checkIdentity() {
        try {
            JSONObject result = new JSONObject(call("{\"op\":\"identity\"}"));
            int error = result.getInt("error");
            if (error != 0) {
                Log.w("Venture", "Identity probe error=" + error);
                return;
            }
            String pkg = context.getPackageName();
            long version = context.getPackageManager().getPackageInfo(pkg, 0).getLongVersionCode();
            String source = result.getString("package");
            String installed = result.optString("installedPackage", source);
            boolean hosted = false;
            if (pkg.startsWith("org.venture_emu.play.")) {
                File original = new File(context.getNoBackupFilesDir(), "venture-play/base.apk");
                android.content.pm.PackageInfo archive = context.getPackageManager().getPackageArchiveInfo(
                        original.getPath(), android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES);
                hosted = archive != null && archive.signingInfo != null && source.equals(archive.packageName)
                        && archive.getLongVersionCode() == version;
            }
            if (!pkg.equals(installed) || (!installed.equals(source) && !installed.equals(source + ".venturetest") && !hosted)
                    || version != result.getLong("versionCode")) {
                Log.w("Venture", "Identity probe package or version mismatch");
                return;
            }
            String account = result.getString("account");
            Log.i("Venture", "Identity probe verified " + pkg + (account.isEmpty() || account.equals("local")
                    ? " signed out" : " account selected"));
        } catch (Exception ignored) {
            Log.w("Venture", "Identity probe invalid reply");
        }
    }

    static void start(Context c) {
        synchronized (lock) {
            context = c.getApplicationContext();
            bind();
        }
    }

    // Requires lock.
    private static void bind() {
        if (binding || context == null) return;
        Intent intent = new Intent();
        intent.setClassName(VENTURE, SERVICE);
        try {
            binding = context.bindService(intent, Context.BIND_AUTO_CREATE, callbacks, connection);
        } catch (SecurityException e) {
            binding = false;
        }
    }

    /** Called by the Platform loader: a request's JSON, the broker's JSON reply. */
    static String call(String request) {
        IBinder service;
        synchronized (lock) {
            if (binder == null) bind();
            long deadline = SystemClock.uptimeMillis() + WAIT_MS;
            while (binder == null && binding) {
                long left = deadline - SystemClock.uptimeMillis();
                if (left <= 0) break;
                try {
                    lock.wait(left);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
            service = binder;
        }
        if (service == null) return UNAVAILABLE;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(DESCRIPTOR);
            data.writeString(request);
            if (!service.transact(CALL, data, reply, 0)) return UNAVAILABLE;
            reply.readException();
            String answer = reply.readString();
            return answer == null ? UNAVAILABLE : answer;
        } catch (RemoteException | RuntimeException e) {
            return UNAVAILABLE;
        } finally {
            data.recycle();
            reply.recycle();
        }
    }
}
