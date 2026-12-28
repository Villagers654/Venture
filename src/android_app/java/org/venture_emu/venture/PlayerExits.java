// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.util.HashMap;
import java.util.concurrent.CancellationException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/** Keep an exit label for each title played during this launcher session. */
final class PlayerExits {
    private final HashMap<String, FutureTask<String>> exits = new HashMap<>();
    private FutureTask<String> pending;

    // Replacing the task keeps a late answer from describing a later launch.
    synchronized void launched(String player, FutureTask<String> read) {
        if (pending != null) pending.cancel(false);  // superseded before onResume
        pending = read;
        exits.put(player, read);
    }

    synchronized void onVisible() {
        if (pending == null) return;
        new Thread(pending, "VentureGameExit").start();
        pending = null;
    }

    // Only the selected title may start a worker or wait. Reuse an in-flight
    // lookup: the player serializes calls, and Android can take several
    // seconds to finish processing a native crash.
    String reason(String player, FutureTask<String> fallback) {
        try {
            FutureTask<String> read;
            synchronized (this) {
                read = exits.get(player);
                if (read != null && read.isDone()) {
                    try {
                        String label = read.get();
                        if (label != null) return label;
                    } catch (CancellationException | ExecutionException ignored) {
                        // A fresh check can still succeed.
                    }
                    read = null;
                }
                if (fallback == null) return null;
                if (read == null) {
                    read = fallback;
                    exits.put(player, read);
                    new Thread(read, "VentureGameExit").start();
                } else if (read == pending) {
                    onVisible();
                }
            }
            String label;
            try {
                label = read.get(2, TimeUnit.SECONDS);
            } catch (TimeoutException delayed) {
                // Keep the task for the next report, even after a cold start.
                label = "Android history still pending";
            }
            synchronized (this) {
                return read == exits.get(player) ? label : null;
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        } catch (CancellationException | ExecutionException ignored) {
            // Process history is optional on some headsets.
        }
        return null;
    }
}
