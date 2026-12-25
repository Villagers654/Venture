// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** Estimate peak bytes during the sequence of replacements in Installer.copyFiles. */
final class ExpansionCopy {
    final List<File> pending = new ArrayList<>();
    final long growth;
    final long required;

    ExpansionCopy(File folder, String[] paths, long previousGrowth) {
        long used = previousGrowth, peak = 0;
        for (String path : paths) {
            File source = new File(path);
            File target = new File(folder, source.getName());
            long size = source.length();
            boolean exists = target.isFile();
            long oldSize = exists ? target.length() : 0;
            if (exists && size == oldSize && !source.getName().equals("venture-settings.json")
                    && target.lastModified() >= source.lastModified()) continue;
            pending.add(source);
            // FileOutputStream truncates an interrupted copy before writing.
            File partial = new File(folder, source.getName() + ".part");
            if (partial.isFile()) used -= partial.length();
            // The previous copy stays intact until the replacement is fully
            // written. Only then does its space become available again.
            peak = Math.max(peak, used + size);
            used += size - oldSize;
        }
        growth = used;
        required = peak;
    }

    String checkSpace(long available) {
        if (required <= available) return null;
        long missingMiB = 1 + (required - available - 1) / (1L << 20);
        return "Free at least " + missingMiB + " MiB on the headset for the game's expansion files, "
                + "then press Play again. Venture will reuse the downloaded files.";
    }
}
