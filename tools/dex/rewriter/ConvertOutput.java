package com.venture.dex;

import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.function.LongSupplier;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import java.util.zip.ZipOutputStream;

/** The cache writes one archive. Standalone DEX/JAR/errors triples still write separate JARs. */
record ConvertOutput(Path path, List<Input> inputs) {
    record Input(Path dex, String errors) {}

    static List<ConvertOutput> plan(String[] args) {
        if (args.length > 0 && args[0].equals("--output")) {
            if (args.length < 4 || args.length % 2 != 0)
                throw new IllegalArgumentException("expected --output JAR and DEX/errors pairs");
            List<Input> inputs = new ArrayList<>();
            for (int i = 2; i < args.length; i += 2)
                inputs.add(new Input(Path.of(args[i]), args[i + 1]));
            return List.of(new ConvertOutput(Path.of(args[1]), inputs));
        }
        if (args.length == 0 || args.length % 3 != 0)
            throw new IllegalArgumentException("expected DEX/JAR/errors triples");
        List<ConvertOutput> outputs = new ArrayList<>();
        for (int i = 0; i < args.length; i += 3)
            outputs.add(new ConvertOutput(Path.of(args[i + 1]), List.of(new Input(Path.of(args[i]), args[i + 2]))));
        return outputs;
    }

    @FunctionalInterface
    interface Emit {
        void write(Input input, Entries out) throws Exception;
    }

    /** Only finished byte arrays cross threads. A single writer preserves ZIP order and duplicate checks. */
    static final class Entries implements AutoCloseable {
        private record Entry(String name, byte[] bytes) {}
        private static final int BATCH = 32;
        private static final int BYTE_LIMIT = 1 << 20;
        private final ZipOutputStream out;
        private final LongSupplier clock;
        private boolean serial;
        private ExecutorService worker;
        private Future<Void> writing;
        private List<Entry> batch;
        private int bytes;
        private int count;
        private long started, compressing;

        Entries(ZipOutputStream out, LongSupplier clock) {
            this.out = out;
            this.clock = clock;
        }

        // The producer gives up ownership of the array at this call.
        void write(String name, byte[] data) throws IOException {
            if (serial) {
                writeNow(name, data);
                return;
            }
            if (count < BATCH) {
                // Sample the first batch inline. If producing entries takes
                // less than a fifth of the write time, stay on this thread.
                long start = clock.getAsLong();
                if (count == 0) started = start;
                writeNow(name, data);
                long end = clock.getAsLong();
                compressing += end - start;
                if (++count == BATCH) {
                    long producing = end - started - compressing;
                    serial = producing < compressing / 5 || Runtime.getRuntime().availableProcessors() < 2;
                }
                return;
            }
            if (batch == null) batch = new ArrayList<>(BATCH);
            if (data.length > BYTE_LIMIT) {
                finish();
                writeNow(name, data);
                return;
            }
            // At most one batch in the worker and one in the producer. Small
            // archives finish inline, without starting a thread.
            if (batch.size() == BATCH || bytes + data.length > BYTE_LIMIT) {
                await();
                if (worker == null) worker = Executors.newSingleThreadExecutor();
                var ready = batch;
                writing = worker.submit(() -> {
                    for (Entry entry : ready) writeNow(entry.name, entry.bytes);
                    return null;
                });
                batch = new ArrayList<>(BATCH);
                bytes = 0;
            }
            batch.add(new Entry(name, data));
            bytes += data.length;
        }

        private void writeNow(String name, byte[] data) throws IOException {
            var entry = new JarEntry(name);
            entry.setTime(0);
            out.putNextEntry(entry);
            out.write(data);
            out.closeEntry();
        }

        private void await() throws IOException {
            if (writing == null) return;
            try {
                writing.get();
                writing = null;
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                var failure = new InterruptedIOException("Interrupted while writing archive");
                failure.initCause(e);
                throw failure;
            } catch (ExecutionException e) {
                if (e.getCause() instanceof IOException io) throw io;
                if (e.getCause() instanceof RuntimeException runtime) throw runtime;
                if (e.getCause() instanceof Error error) throw error;
                throw new IOException(e.getCause());
            }
        }

        private void finish() throws IOException {
            if (batch == null) return;
            await();
            for (Entry entry : batch) writeNow(entry.name, entry.bytes);
            batch.clear();
            bytes = 0;
        }

        @Override public void close() {
            // Also wait on producer failure, before the stream is closed and
            // the staging file is discarded.
            if (worker != null) worker.close();
        }
    }

    void write(Emit emit) throws Exception {
        write(emit, System::nanoTime);
    }

    void write(Emit emit, LongSupplier clock) throws Exception {
        // An error in any input, including at close, must leave a previous output intact.
        Path pending = Files.createTempFile(path.toAbsolutePath().getParent(), "convert-", ".part");
        try {
            // A single JAR has a first-entry marker. The old multidex merge wrote a plain ZIP.
            try (var bytes = new BufferedOutputStream(Files.newOutputStream(pending));
                 ZipOutputStream out = inputs.size() == 1 ? new JarOutputStream(bytes) : new ZipOutputStream(bytes);
                 var entries = new Entries(out, clock)) {
                for (Input input : inputs) emit.write(input, entries);
                entries.finish();
            }
            ApkCache.move(pending, path, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(pending);
        }
    }
}
