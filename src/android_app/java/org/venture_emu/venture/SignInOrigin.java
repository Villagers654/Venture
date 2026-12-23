// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.net.URI;
import java.util.Locale;

final class SignInOrigin {
    private SignInOrigin() {}

    static boolean isPico(String manufacturer, String brand, String model) {
        for (String value : new String[] {manufacturer, brand, model})
            if (value != null && value.toLowerCase(Locale.ROOT).startsWith("pico")) return true;
        return false;
    }

    static boolean allowed(String address) {
        try {
            URI uri = URI.create(address);
            if (!"https".equalsIgnoreCase(uri.getScheme()) || uri.getHost() == null || uri.getUserInfo() != null
                    || (uri.getPort() != -1 && uri.getPort() != 443)) return false;
            String host = uri.getHost().toLowerCase(Locale.ROOT);
            for (String site : new String[] {"meta.com", "facebook.com", "instagram.com", "oculus.com"})
                if (host.equals(site) || host.endsWith("." + site)) return true;
        } catch (IllegalArgumentException invalid) {
            return false;
        }
        return false;
    }
}
