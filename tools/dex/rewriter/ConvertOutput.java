package com.venture.dex;

import java.io.BufferedOutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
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
        void write(Input input, ZipOutputStream out) throws Exception;
    }

    void write(Emit emit) throws Exception {
        // An error in any input, including at close, must leave a previous output intact.
        Path pending = Files.createTempFile(path.toAbsolutePath().getParent(), "convert-", ".part");
        try {
            // A single JAR has a first-entry marker. The old multidex merge wrote a plain ZIP.
            try (var bytes = new BufferedOutputStream(Files.newOutputStream(pending));
                 ZipOutputStream out = inputs.size() == 1 ? new JarOutputStream(bytes) : new ZipOutputStream(bytes)) {
                for (Input input : inputs) emit.write(input, out);
            }
            ApkCache.move(pending, path, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(pending);
        }
    }
}
