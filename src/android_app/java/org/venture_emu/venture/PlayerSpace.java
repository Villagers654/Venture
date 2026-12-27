// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

/** Space for a new player. An existing player can reuse its private APK and
 * expansions, so its staging service and ExpansionCopy measure replacements. */
final class PlayerSpace {
    final long additional;
    private final long internal, expansions, combined;

    PlayerSpace(long original, long expansions, long installed, long temporary) {
        this.expansions = expansions;
        // Android installs the generated package and extracts its native
        // libraries while the work files still exist. Venture removes those
        // files before staging the private original APK and expansions.
        additional = installed + original + expansions;
        internal = installed + Math.max(0, original - temporary);
        combined = Math.max(installed, additional - temporary);
    }

    // A negative reading means StatFs was unavailable. Keep the checks at
    // the point of use even when this estimate says the game fits.
    String check(long appFree, long obbFree, boolean shared) {
        if (shared) {
            long free = appFree < 0 ? obbFree : obbFree < 0 ? appFree : Math.min(appFree, obbFree);
            if (free >= 0 && combined > free) return shortage(combined - free, "on the headset");
        } else {
            if (appFree >= 0 && internal > appFree) return shortage(internal - appFree, "in internal storage");
            if (obbFree >= 0 && expansions > obbFree) return shortage(expansions - obbFree, "on the expansion volume");
        }
        return null;
    }

    private static String shortage(long missing, String where) {
        long mib = 1 + (missing - 1) / (1L << 20);
        return "Free at least " + mib + " MiB " + where + " before setting up the separate Venture player. "
                + "It needs its own local copy of the game. Your existing files are unchanged.";
    }
}
