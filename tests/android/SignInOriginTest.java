// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import org.venture_emu.venture.SignInOrigin.Navigation;

public final class SignInOriginTest {
    public static void main(String[] args) {
        if (!SignInOrigin.isPico("PICO Interactive", "", "") || !SignInOrigin.isPico("", "Pico", "A92U0")
                || SignInOrigin.isPico("Meta", "Oculus", "Quest")) throw new AssertionError("device");
        for (String url : new String[]{"https://auth.meta.com/native_sso/confirm", "https://www.facebook.com/",
                "https://instagram.com:443", "https://accountscenter.meta.com/", "https://www.fbsbx.com/",
                "https://auth.oculus.com/", "HTTPS://META.COM:443/"})
            if (!SignInOrigin.allowed(url, true)) throw new AssertionError(url);
        for (String url : new String[]{"http://auth.meta.com", "https://notmeta.com", "https://meta.com.invalid",
                "https://meta.com@other.example", "https://user@meta.com", "https://meta.com:8443",
                "https://notfbsbx.com", "https://fbsbx.com.example", "file:///example", "javascript:void(0)",
                "about:blank", "about:srcdoc", "https://example.com", null})
            if (SignInOrigin.allowed(url, true)) throw new AssertionError(url);
        if (!SignInOrigin.allowed("about:blank", false) || !SignInOrigin.allowed("about:srcdoc", false)
                || !SignInOrigin.allowed("https://example.com/frame", false))
            throw new AssertionError("login frames");
        for (String url : new String[]{"about:blank.other", "about:config", "file:///example", "content://example",
                "http://meta.com", "https://a@b.com", "https://example.com:8080", "javascript:void(0)",
                "intent://example", "oculus://login", "oculus-client://x", null})
            if (SignInOrigin.allowed(url, false)) throw new AssertionError(url);
        for (String url : new String[]{"oculus://login", "OCULUS://login", "oculus-client://login", "Oculus-Client://x"})
            if (!SignInOrigin.callback(url)) throw new AssertionError(url);
        for (String url : new String[]{"oculus:login", "oculus-client:/x", "other://oculus://login",
                "https://auth.meta.com/?next=oculus://login", "intent://login", "file:///x", null})
            if (SignInOrigin.callback(url)) throw new AssertionError(url);
        for (String url : new String[]{"oculus://login", "oculus-client://login",
                "intent://login#Intent;scheme=oculus;end"}) {
            for (boolean main : new boolean[]{true, false})
                for (boolean popup : new boolean[]{true, false})
                    if (SignInOrigin.navigation(url, main, popup) != Navigation.CHECK_RETURN)
                        throw new AssertionError("lost return " + url);
        }
        if (SignInOrigin.navigation("about:blank", true, true) != Navigation.LOAD ||
                SignInOrigin.navigation("about:blank", true, false) != Navigation.BLOCK ||
                SignInOrigin.navigation("https://example.com", true, true) != Navigation.BLOCK ||
                SignInOrigin.navigation("https://facebook.com/", true, true) != Navigation.LOAD ||
                SignInOrigin.navigation("file:///example", false, true) != Navigation.BLOCK)
            throw new AssertionError("popup policy");
    }
}
