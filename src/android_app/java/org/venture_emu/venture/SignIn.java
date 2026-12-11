// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.Intent;

/**
 * Meta sign-in happens in the device's browser; Venture receives the oculus://
 * address Meta's Continue button opens through its intent filter and hands it
 * to the waiting sign-in (launcher/platform/android/sign_in.cpp).
 */
final class SignIn {
    private SignIn() {}

    /** An oculus:// address the browser handed to Venture. */
    static void deliverIntent(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction()) || intent.getData() == null) return;
        String url = intent.getDataString();
        if (url != null && Native.isCallback(url)) Native.signInLink(url);
    }
}
