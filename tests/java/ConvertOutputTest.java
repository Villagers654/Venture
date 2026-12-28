package com.venture.dex;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicLong;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipOutputStream;

/** Archive routing and publication only. The entries contain ordinary sample data. */
public final class ConvertOutputTest {
    private static void write(ZipOutputStream out, ZipEntry entry, int value) throws IOException {
        entry.setTime(0);
        out.putNextEntry(entry);
        out.write(value);
        out.closeEntry();
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    public static void main(String[] args) throws Exception {
        Path root = Files.createDirectories(Path.of(args[0]));
        Path app = root.resolve("app.jar"), other = root.resolve("other.jar");
        var legacy = ConvertOutput.plan(new String[]{"first.dex", app.toString(), "first.tsv",
                                                     "second.dex", other.toString(), "second.tsv"});
        check(legacy.size() == 2, "standalone outputs");
        var single = ConvertOutput.plan(new String[]{"--output", app.toString(), "first.dex", "first.tsv"}).getFirst();
        check(legacy.getFirst().equals(single), "single-file plan");
        var multi = ConvertOutput.plan(new String[]{"--output", app.toString(), "first.dex", "first.tsv",
                                                   "second.dex", "second.tsv"}).getFirst();
        check(multi.inputs().equals(List.of(legacy.getFirst().inputs().getFirst(), legacy.getLast().inputs().getFirst())),
              "input order or diagnostic paths changed");

        ConvertOutput.Emit emit = (input, out) -> {
            boolean first = input.dex().equals(Path.of("first.dex"));
            out.write(first ? "z/first.class" : "a/second.class", new byte[]{(byte) (first ? 1 : 2)});
        };
        single.write(emit);
        var expected = new ByteArrayOutputStream();
        try (var out = new JarOutputStream(expected)) {
            write(out, new JarEntry("z/first.class"), 1);
        }
        check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "single JAR format");

        multi.write(emit);
        expected.reset();
        try (var out = new ZipOutputStream(expected)) {
            write(out, new ZipEntry("z/first.class"), 1);
            write(out, new ZipEntry("a/second.class"), 2);
        }
        check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "merged ZIP format");
        try {
            multi.write((input, out) -> out.write("same.class", new byte[]{3}));
            throw new AssertionError("duplicate accepted");
        } catch (ZipException duplicate) {
            check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "duplicate replaced archive");
        }
        var interrupted = new IOException("second input interrupted");
        try {
            multi.write((input, out) -> {
                if (input.errors().equals("second.tsv")) throw interrupted;
                emit.write(input, out);
            });
            throw new AssertionError("interruption ignored");
        } catch (IOException failure) {
            check(failure == interrupted, "wrong failure");
        }
        check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "partial archive published");

        // Cross the count and byte limits, including one entry larger than
        // a whole batch. The ZIP stream still has exactly one writer.
        byte[][] records = new byte[193][];
        for (int i = 0; i < records.length; ++i) {
            int length = switch (i) {
                case 87, 88 -> 600_000;
                case 142 -> 1_048_577;
                default -> i;
            };
            records[i] = new byte[length];
            Arrays.fill(records[i], (byte) i);
        }
        // Equal simulated time for production and compression reliably
        // exercises the worker on multicore hosts, regardless of CPU load.
        var clock = new AtomicLong();
        for (var plan : List.of(single, multi)) {
            boolean jar = plan == single;
            plan.write((input, out) -> {
                boolean first = input.equals(plan.inputs().getFirst());
                int end = jar || !first ? records.length : 107;
                for (int i = first ? 0 : 107; i < end; ++i)
                    out.write("sample/" + i, records[i]);
            }, () -> clock.addAndGet(1000));
            expected.reset();
            try (var out = jar ? new JarOutputStream(expected) : new ZipOutputStream(expected)) {
                for (int i = 0; i < records.length; ++i) {
                    JarEntry entry = new JarEntry("sample/" + i);
                    entry.setTime(0);
                    out.putNextEntry(entry);
                    out.write(records[i]);
                    out.closeEntry();
                }
            }
            check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "archive bytes or order changed");
        }
        // Surface the same failure both while draining the final queue and
        // while making room for the next batch.
        for (int count : new int[]{70, 130}) {
            try {
                single.write((input, out) -> {
                    for (int i = 0; i < count; ++i) out.write("sample/" + (i == 40 ? 0 : i), records[i]);
                }, () -> clock.addAndGet(1000));
                throw new AssertionError("duplicate in background batch accepted");
            } catch (ZipException duplicate) {
                check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "worker failure published output");
            }
        }
        try {
            single.write((input, out) -> {
                for (int i = 0; i < 70; ++i) out.write("sample/" + i, records[i]);
                throw interrupted;
            }, () -> clock.addAndGet(1000));
            throw new AssertionError("producer failure ignored");
        } catch (IOException failure) {
            check(failure == interrupted, "writer masked producer failure");
        }
        check(Arrays.equals(Files.readAllBytes(app), expected.toByteArray()), "producer failure published output");
        try (var files = Files.list(root)) {
            check(files.noneMatch(p -> p.toString().endsWith(".part")), "leftover staging file");
        }
    }
}
