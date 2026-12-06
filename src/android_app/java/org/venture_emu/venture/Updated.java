// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;

// Venture's own Update installs the new APK over this one, and Android stops the
// running launcher to do it. Once the new version is in place, it opens again, as
// the PC updaters restart Venture. Only after an update the launcher started.
public final class Updated extends BroadcastReceiver {
    static final String PREFS = "update";
    static final String RESTART = "restart";

    static void restartAfterInstall(Context context) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean(RESTART, true).commit();
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (!Intent.ACTION_MY_PACKAGE_REPLACED.equals(intent.getAction())) return;
        SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        if (!prefs.getBoolean(RESTART, false)) return;
        prefs.edit().remove(RESTART).commit();
        Intent open = new Intent(context, VentureActivity.class);
        open.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            context.startActivity(open);
        } catch (Exception ignored) {
            // Android may refuse an activity start from the background; Venture stays closed.
        }
    }
}
