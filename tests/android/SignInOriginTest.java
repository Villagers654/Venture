// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

public final class SignInOriginTest {
    public static void main(String[] args) {
        if (!SignInOrigin.isPico("PICO Interactive", "", "") || !SignInOrigin.isPico("", "Pico", "A92U0")
                || SignInOrigin.isPico("Meta", "Oculus", "Quest")) throw new AssertionError("device");
        for (String url : new String[]{"https://auth.meta.com/native_sso/confirm", "https://www.facebook.com/",
                "https://instagram.com:443", "https://accountscenter.meta.com/"})
            if (!SignInOrigin.allowed(url)) throw new AssertionError(url);
        for (String url : new String[]{"http://auth.meta.com", "https://notmeta.com", "https://meta.com.invalid",
                "https://meta.com@other.example", "https://meta.com:8443", "file:///example", "javascript:void(0)"})
            if (SignInOrigin.allowed(url)) throw new AssertionError(url);
    }
}
