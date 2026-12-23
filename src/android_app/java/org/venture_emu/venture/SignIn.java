// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;

/**
 * Meta sign-in happens in the device's browser; Venture receives the oculus://
 * address Meta's Continue button opens through its intent filter and hands it
 * to the waiting sign-in (launcher/platform/android/sign_in.cpp).
 */
final class SignIn {
    private SignIn() {}
    private static final int AUTH = 0x5642;

    static boolean open(Activity activity, Intent view) {
        // PICO Browser can consume the Continue navigation without sending
        // either an Auth Tab result or a VIEW intent back to Venture.
        if (SignInOrigin.isPico(Build.MANUFACTURER, Build.BRAND, Build.MODEL)) {
            activity.startActivity(new Intent(activity, PicoSignInActivity.class).setData(view.getData()));
            return true;
        }
        // AndroidX AuthTabIntent's wire contract. Older browsers fall back
        // to a Custom Tab or ordinary VIEW and the manifest's callback.
        Bundle options = new Bundle();
        options.putBinder("android.support.customtabs.extra.SESSION", null);
        view.putExtras(options);
        view.putExtra("androidx.browser.auth.extra.LAUNCH_AUTH_TAB", true);
        view.putExtra("androidx.browser.auth.extra.REDIRECT_SCHEME", "oculus");
        view.addCategory(Intent.CATEGORY_BROWSABLE);
        activity.startActivityForResult(view, AUTH);
        return true;
    }

    static boolean onResult(int request, int result, Intent data) {
        if (request != AUTH) return false;
        // Auth Tabs return the URI as result data, without ACTION_VIEW.
        if (result == Activity.RESULT_OK && data != null && data.getData() != null) {
            String url = data.getDataString();
            if (url != null && Native.isCallback(url)) {
                Native.signInLink(url);
                Log.i("Venture", "Browser returned a sign-in result to Venture");
                return true;
            }
        }
        Log.i("Venture", "Browser closed without an Auth Tab result");
        return true;
    }

    /** An oculus:// address the browser handed to Venture. */
    static void deliverIntent(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction()) || intent.getData() == null) return;
        String url = intent.getDataString();
        if (url != null && Native.isCallback(url)) Native.signInLink(url);
    }
}
