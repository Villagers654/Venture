// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.view.ViewConfiguration;

import org.libsdl.app.SDLActivity;

/** The device's own facilities the C++ core uses (common/platform/android/device.cpp). */
final class Device {
    private Device() {}

    static void downloadActive(boolean entering) {
        DownloadService.active(entering);
    }

    static Context context() {
        Context activity = SDLActivity.getContext();
        return activity != null ? activity : Native.appContext;
    }

    static void start(Intent intent) {
        Context context = context();
        if (!(context instanceof Activity)) intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        context.startActivity(intent);
    }

    /**
     * The numbers Android gives every list for a finger (ViewConfiguration), for
     * Venture's own: how far it moves before it drags (px), the slowest and fastest
     * fling (px/s), the scroll friction and the display density.
     */
    static float[] touchConfig() {
        Context context = context();
        ViewConfiguration view = ViewConfiguration.get(context);
        return new float[] {view.getScaledTouchSlop(), view.getScaledMinimumFlingVelocity(),
                            view.getScaledMaximumFlingVelocity(), ViewConfiguration.getScrollFriction(),
                            context.getResources().getDisplayMetrics().density};
    }

    /** Opens a link in the device's browser; false when nothing can show it. */
    static boolean openUrl(String url) {
        try {
            Intent view = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            if (url.startsWith("https://auth.meta.com/native_sso/confirm?") && context() instanceof VentureActivity)
                return SignIn.open((VentureActivity) context(), view);
            start(view);
            return true;
        } catch (Exception e) {
            return false;
        }
    }
}
