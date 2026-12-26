// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** Estimate peak bytes during the sequence of replacements in Installer.copyFiles. */
final class ExpansionCopy {
    static final class Entry {
        final File source, target, partial;
        final File previous;

        Entry(File source, File folder, String name) {
            this.source = source;
            target = new File(folder, name == null ? source.getName() : name);
            if (!folder.equals(target.getParentFile()) || target.getName().equals(".") || target.getName().equals(".."))
                throw new IllegalArgumentException("Invalid expansion filename");
            partial = new File(folder, target.getName() + ".part");
            // The first PICO build copied the right bytes into the player's
            // folder under the store name. Reuse that copy without asking for
            // another multi-gigabyte temporary file. Never move the library.
            File old = name == null ? null : new File(folder, source.getName());
            previous = old != null && !old.equals(source) && !target.exists() && current(old) ? old : null;
        }

        boolean current(File file) {
            return file.isFile() && source.length() == file.length()
                    && !source.getName().equals("venture-settings.json")
                    && file.lastModified() >= source.lastModified();
        }
    }

    final List<Entry> pending = new ArrayList<>();
    final long growth;
    final long required;

    ExpansionCopy(File folder, String[] paths, long previousGrowth) {
        this(folder, paths, null, previousGrowth);
    }

    ExpansionCopy(File folder, String[] paths, String[] targets, long previousGrowth) {
        if (targets != null && targets.length != paths.length)
            throw new IllegalArgumentException("Invalid expansion file list");
        long used = previousGrowth, peak = 0;
        for (int i = 0; i < paths.length; i++) {
            Entry file = new Entry(new File(paths[i]), folder, targets == null ? null : targets[i]);
            if (file.current(file.target)) continue;
            pending.add(file);
            if (file.previous != null) continue;
            long size = file.source.length();
            long oldSize = file.target.isFile() ? file.target.length() : 0;
            // FileOutputStream truncates an interrupted copy before writing.
            if (file.partial.isFile()) used -= file.partial.length();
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
