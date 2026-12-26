// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.util.HashMap;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

/** Keep an exit label for each title played during this launcher session. */
final class PlayerExits {
    private final HashMap<String, FutureTask<String>> exits = new HashMap<>();
    private FutureTask<String> pending;

    // Replacing the task keeps a late answer from describing a later launch.
    synchronized void launched(String player, FutureTask<String> read) {
        pending = read;
        exits.put(player, read);
    }

    synchronized void onVisible() {
        if (pending == null) return;
        new Thread(pending, "VentureGameExit").start();
        pending = null;
    }

    // A report may start only the selected game's worker. Check it afresh
    // after a launcher restart or if the OS had no result yet on resume.
    String reason(String player, FutureTask<String> fallback) {
        FutureTask<String> cached;
        synchronized (this) { cached = exits.get(player); }
        try {
            if (cached != null && cached.isDone()) {
                String label = cached.get();
                if (label != null) return label;
            }
            if (fallback == null) return null;
            new Thread(fallback, "VentureGameExit").start();
            return fallback.get(2, TimeUnit.SECONDS);
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        } catch (Exception ignored) {
            // Process history is optional on some headsets.
        } finally {
            if (fallback != null) fallback.cancel(true);
        }
        return null;
    }
}
