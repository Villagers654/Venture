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
        assert copy.pending.get(0).getName().equals("dlc.bundle");
        assert copy.pending.get(2).getName().equals("venture-settings.json");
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
    }
}
