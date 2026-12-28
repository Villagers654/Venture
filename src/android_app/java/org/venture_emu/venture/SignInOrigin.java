// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.net.URI;
import java.util.Locale;

final class SignInOrigin {
    private SignInOrigin() {}

    enum Navigation { LOAD, CHECK_RETURN, BLOCK }

    static boolean isPico(String manufacturer, String brand, String model) {
        for (String value : new String[] {manufacturer, brand, model})
            if (value != null && value.toLowerCase(Locale.ROOT).startsWith("pico")) return true;
        return false;
    }

    static Navigation navigation(String address, boolean mainFrame, boolean newPopup) {
        // The return can come from an iframe or a new window. Check it
        // before applying the rules for documents WebView may display.
        if (callback(address) || (address != null && address.startsWith("intent://")))
            return Navigation.CHECK_RETURN;
        if (newPopup && "about:blank".equals(address)) return Navigation.LOAD;
        return allowed(address, mainFrame) ? Navigation.LOAD : Navigation.BLOCK;
    }

    static boolean allowed(String address, boolean mainFrame) {
        if (address == null) return false;
        // Embedded login checks start with an empty frame before HTTPS navigation.
        if (!mainFrame && ("about:blank".equals(address) || "about:srcdoc".equals(address))) return true;
        try {
            URI uri = URI.create(address);
            if (!"https".equalsIgnoreCase(uri.getScheme()) || uri.getHost() == null || uri.getUserInfo() != null
                    || (uri.getPort() != -1 && uri.getPort() != 443)) return false;
            if (!mainFrame) return true;
            String host = uri.getHost().toLowerCase(Locale.ROOT);
            // Match meta::auth_navigation_allowed in common/meta/auth.cpp.
            for (String site : new String[] {"meta.com", "facebook.com", "fbsbx.com", "instagram.com", "oculus.com"})
                if (host.equals(site) || host.endsWith("." + site)) return true;
        } catch (IllegalArgumentException invalid) {
            return false;
        }
        return false;
    }

    static boolean callback(String address) {
        return address != null && (startsWithScheme(address, "oculus://") ||
                startsWithScheme(address, "oculus-client://"));
    }

    private static boolean startsWithScheme(String address, String prefix) {
        return address.regionMatches(true, 0, prefix, 0, prefix.length());
    }
}
