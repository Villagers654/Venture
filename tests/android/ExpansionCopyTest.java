// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;

public final class ExpansionCopyTest {
    private static String make(File folder, String name, long bytes) throws IOException {
        File file = new File(folder, name);
        try (RandomAccessFile out = new RandomAccessFile(file, "rw")) {
            out.setLength(bytes);
        }
        return file.getPath();
    }

    public static void main(String[] args) throws Exception {
        // A first Play alongside an old install. All files are already
        // downloaded but a new player cannot share the old app's OBB folder.
        long gib = 1L << 30;
        PlayerSpace early = new PlayerSpace(gib, 35 * gib, 0, 0);
        assert early.check(6 * gib, 6 * gib, true).contains("30720 MiB");
        assert early.check(-1, 36 * gib, true) == null;
        assert early.check(36 * gib, -1, true) == null;
        assert early.check(-1, -1, true) == null;
        PlayerSpace signed = new PlayerSpace(gib, 35 * gib, 2 * gib, 3 * gib);
        assert signed.additional == 38 * gib;
        // The generated files are already on disk. They are released
        // after installation and before copying the 36 GiB of game data.
        assert signed.check(35 * gib, 35 * gib, true) == null;
        assert signed.check(35 * gib - 1, 35 * gib, true).contains("1 MiB");
        assert signed.check(2 * gib, 35 * gib, false) == null;
        assert signed.check(2 * gib - 1, 35 * gib, false).contains("internal");
        assert signed.check(2 * gib, 35 * gib - 1, false).contains("expansion");
        assert new PlayerSpace(gib, 0, 2 * gib, 3 * gib).check(gib, gib, true).contains("1024 MiB");

        File source = new File(args[0], "library"), target = new File(args[0], "obb");
        if (!source.mkdir() || !target.mkdir()) throw new IOException("test folders");
        String existing = make(source, "main.obb", 1024);
        String changed = make(source, "dlc.bundle", 40);
        String added = make(source, "extra.bundle", 65);
        String settings = make(source, "venture-settings.json", 12);
        make(target, "main.obb", 1024);
        make(target, "dlc.bundle", 100);
        make(target, "venture-settings.json", 12);

        ExpansionCopy copy = new ExpansionCopy(target, new String[]{existing, changed, added, settings}, 0);
        assert copy.pending.size() == 3;
        assert copy.pending.get(0).target.getName().equals("dlc.bundle");
        assert copy.pending.get(2).target.getName().equals("venture-settings.json");
        // The old 100 bytes are available only after the first 40 have been written.
        assert copy.required == 40 && copy.growth == 5;
        assert copy.checkSpace(40) == null;
        assert copy.checkSpace(39).contains("1 MiB");
        assert new File(target, "dlc.bundle").length() == 100;
        assert !new File(target, "extra.bundle").exists();

        // Another batch follows the first in the storage worker. Include
        // the full temporary replacement even if it will later free space.
        String last = make(source, "last.bundle", 65);
        ExpansionCopy next = new ExpansionCopy(target, new String[]{last}, copy.growth);
        assert next.required == 70 && next.growth == 70;
        assert next.checkSpace(69) != null;
        ExpansionCopy large = new ExpansionCopy(target, new String[]{added}, 4L << 30);
        assert large.checkSpace(0).contains("4097 MiB");
        assert new ExpansionCopy(target, new String[]{existing}, 0).checkSpace(0) == null;
        assert new File(existing).setLastModified(new File(target, "main.obb").lastModified() + 5000);
        assert new ExpansionCopy(target, new String[]{existing}, 0).required == 1024;
        make(target, "main.obb.part", 900);
        assert new ExpansionCopy(target, new String[]{existing}, 0).required == 124;

        // A player has a different package from the store game. Its earlier
        // build already copied the original OBB, and the headset is full.
        String name = "main.42.com.example.vr.obb";
        String mapped = "main.42.org.venture_emu.play.g0123456789abcdef0123456789abcdef.obb";
        String libraryFile = make(source, name, 4096);
        String[] inputs = {libraryFile}, targets = {mapped};
        File old = new File(make(target, name, 4096));
        ExpansionCopy migration = new ExpansionCopy(target, inputs, targets, 0);
        assert migration.required == 0 && migration.growth == 0;
        assert migration.pending.size() == 1;
        ExpansionCopy.Entry file = migration.pending.get(0);
        assert file.previous.equals(old) && file.source.equals(new File(libraryFile));
        assert old.isFile() && !file.target.exists(); // Measuring must not change files.
        assert file.target.equals(new File(target, mapped));
        assert file.previous.renameTo(file.target);
        assert new File(libraryFile).length() == 4096;
        assert new ExpansionCopy(target, inputs, targets, 0).pending.isEmpty();

        // Same-size changes and partial files must use the destination name
        // in both the preflight and the actual copy.
        assert new File(libraryFile).setLastModified(file.target.lastModified() + 5000);
        make(target, mapped + ".part", 1024);
        make(target, name + ".part", 64);
        ExpansionCopy replacement = new ExpansionCopy(target, new String[]{libraryFile, added},
                                                       new String[]{mapped, null}, 32);
        assert replacement.pending.size() == 2 && replacement.required == 3104;
        assert replacement.pending.get(0).previous == null;
        assert replacement.pending.get(0).partial.equals(new File(target, mapped + ".part"));
        assert replacement.pending.get(1).target.getName().equals("extra.bundle");
        assert new ExpansionCopy(target, inputs, 0).pending.get(0).target.getName().equals(name);

        try {
            new ExpansionCopy(target, inputs, new String[]{"../outside"}, 0);
            throw new AssertionError("Unexpected path outside the game folder");
        } catch (IllegalArgumentException expected) {}
        try {
            new ExpansionCopy(target, inputs, new String[0], 0);
            throw new AssertionError("Mismatched destination list");
        } catch (IllegalArgumentException expected) {}
    }
}
