// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/** Android 12+ native ApplicationExitInfo traces use debuggerd/proto/tombstone.proto.
 * Parse only the signal and the crashing thread's first frames in the player.
 * The launcher receives numeric indices, never trace bytes, addresses or strings. */
public final class NativeExit {
    private NativeExit() {}
    private static final String[] LIBRARIES = {
        "other", "libc.so", "libart.so", "libandroid_runtime.so", "libc++_shared.so",
        "libunity.so", "libil2cpp.so", "libUE4.so", "libUnreal.so", "libmain.so",
        "libOVRPlugin.so", "libvrapi.so", "libovrplatformloader.so", "libopenxr_loader.so",
        "libventure_quest_layer.so", "libventure_gles.so", "libvulkan.so",
        "vulkan.adreno.so", "libEGL.so", "libGLESv2_adreno.so", "libOpenXR.so",
        "libopenxr_forwardloader.so", "XRRuntime.apk", "libGLESv2.so", "libGLESv3.so"
    };
    private static final int FRAMES = 8;

    public static String describe(int[] trace) {
        if (trace == null || trace.length != FRAMES + 1) return "";
        String signal;
        switch (trace[0]) {
            case 4: signal = "SIGILL"; break;
            case 5: signal = "SIGTRAP"; break;
            case 6: signal = "SIGABRT"; break;
            case 7: signal = "SIGBUS"; break;
            case 8: signal = "SIGFPE"; break;
            case 11: signal = "SIGSEGV"; break;
            case 31: signal = "SIGSYS"; break;
            default: return "";
        }
        StringBuilder text = new StringBuilder(" (").append(signal);
        for (int i = 1; i < trace.length; ++i) {
            if (trace[i] < 0 || trace[i] >= LIBRARIES.length) break;
            if (i > 1 && trace[i] == trace[i - 1]) continue;
            text.append(i == 1 ? ", " : " ← ").append(LIBRARIES[trace[i]]);
        }
        return text.append(')').toString();
    }

    static int[] read(InputStream stream, int pid) throws IOException {
        if (stream == null || pid <= 0) return null;
        // Traces can include memory dumps and unrelated log buffers. Never
        // save them, or allocate based on sizes embedded in the trace.
        byte[] bytes = new byte[4 << 20];
        int used = 0;
        while (used < bytes.length) {
            int n = stream.read(bytes, used, bytes.length - used);
            if (n <= 0) break;
            used += n;
        }
        ByteBuffer root = ByteBuffer.wrap(bytes, 0, used);
        try {
            if (number(root, 5) != pid) return null;
            int tid = number(root, 6);
            ByteBuffer signal = child(root.duplicate(), 10);
            if (tid <= 0 || signal == null) return null;
            int[] trace = new int[FRAMES + 1];
            java.util.Arrays.fill(trace, -1);
            trace[0] = number(signal, 1);
            // Field 16 is a map from thread ID to Thread. Its order can vary.
            for (ByteBuffer entry; (entry = child(root, 16)) != null; ) {
                if (number(entry, 1) != tid) continue;
                ByteBuffer thread = child(entry, 2);
                if (thread == null || number(thread, 1) != tid) return null;
                for (int i = 1; i <= FRAMES; ++i) {
                    ByteBuffer frame = child(thread, 4);
                    if (frame == null) break;
                    trace[i] = library(child(frame, 6));
                }
                break;
            }
            return trace;
        } catch (IllegalArgumentException | java.nio.BufferUnderflowException ignored) {
            return null;
        }
    }

    private static int library(ByteBuffer file) {
        if (file == null || file.remaining() > 4096) return 0;
        String path = StandardCharsets.UTF_8.decode(file).toString();
        String base = path.substring(path.lastIndexOf('/') + 1);
        for (int i = 1; i < LIBRARIES.length; ++i)
            if (base.equals(LIBRARIES[i])) return i;
        return 0;
    }

    private static int number(ByteBuffer message, int field) {
        ByteBuffer cursor = message.duplicate();
        return seek(cursor, field << 3) ? varint(cursor) : -1;
    }

    private static ByteBuffer child(ByteBuffer cursor, int field) {
        if (!seek(cursor, (field << 3) | 2)) return null;
        int size = varint(cursor);
        ByteBuffer child = cursor.slice();
        child.limit(size);
        cursor.position(cursor.position() + size);
        return child;
    }

    private static boolean seek(ByteBuffer cursor, int wanted) {
        while (cursor.hasRemaining()) {
            int tag = varint(cursor);
            if (tag == wanted) return true;
            switch (tag & 7) {
                case 0:
                    for (int i = 0; cursor.get() < 0; ++i)
                        if (i == 9) throw new IllegalArgumentException();
                    break;
                case 1: cursor.position(cursor.position() + 8); break;
                case 2:
                    int size = varint(cursor);
                    cursor.position(cursor.position() + size);
                    break;
                case 5: cursor.position(cursor.position() + 4); break;
                default: throw new IllegalArgumentException();
            }
        }
        return false;
    }

    private static int varint(ByteBuffer cursor) {
        int value = 0;
        for (int shift = 0; shift <= 28; shift += 7) {
            int b = cursor.get() & 255;
            if (shift == 28 && b > 7) break;
            value |= (b & 127) << shift;
            if (b < 128) return value;
        }
        throw new IllegalArgumentException();
    }
}
