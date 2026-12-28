// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/** Android 12+ native ApplicationExitInfo traces use debuggerd/proto/tombstone.proto.
 * Classify the signal, crashing thread and its first frames in the player.
 * The launcher receives numeric indices, never trace bytes, addresses or strings. */
public final class NativeExit {
    private NativeExit() {}
    private static final String[] LIBRARIES = {
        "other", "libc.so", "libart.so", "libandroid_runtime.so", "libc++_shared.so",
        "libunity.so", "libil2cpp.so", "libUE4.so", "libUnreal.so", "libmain.so",
        "libOVRPlugin.so", "libvrapi.so", "libovrplatformloader.so", "libopenxr_loader.so",
        "libventure_quest_layer.so", "libventure_gles.so", "libvulkan.so",
        "vulkan.adreno.so", "libEGL.so", "libGLESv2_adreno.so", "libOpenXR.so",
        "libopenxr_forwardloader.so", "XRRuntime.apk", "libGLESv2.so", "libGLESv3.so",
        "libgsl.so", "libadreno_utils.so", "libllvm-glnext.so", "libEGL_adreno.so",
        "libandroid.so", "libOpenSLES.so", "libaaudio.so", "libaudioclient.so", "libEOSSDK.so"
    };
    private static final String[] CODES = {"", "SEGV_MAPERR", "SEGV_ACCERR", "SI_TKILL"};
    private static final String[] FAULTS = {"", "null", "near-null"};
    private static final String[] THREADS = {
        "", "main", "GameThread", "RenderThread", "RHIThread", "AsyncLoading",
        "AudioThread", "TaskGraphThread", "UnityMain", "UnityGfxDeviceW", "Venture XR"
    };
    private static final int FRAMES = 8;
    // Append categories after the old payload. Keep existing library indices stable.
    private static final int CODE = FRAMES + 1, FAULT = CODE + 1, THREAD = FAULT + 1;

    private static void append(StringBuilder text, String[] labels, int index) {
        if (index > 0 && index < labels.length) text.append(", ").append(labels[index]);
    }

    public static String describe(int[] trace) {
        if (trace == null || (trace.length != FRAMES + 1 && trace.length != THREAD + 1)) return "";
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
        if (trace.length == THREAD + 1) {
            if (trace[0] == 11) {
                append(text, CODES, trace[CODE]);
                append(text, FAULTS, trace[FAULT]);
            }
            append(text, THREADS, trace[THREAD]);
        }
        for (int i = 1; i <= FRAMES; ++i) {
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
            int[] trace = new int[THREAD + 1];
            java.util.Arrays.fill(trace, -1);
            trace[0] = number(signal, 1);
            if (trace[0] == 11) {
                ByteBuffer code = signal.duplicate();
                if (seek(code, 3 << 3)) {
                    long value = varint64(code);
                    if (value == 1 || value == 2) trace[CODE] = (int)value;
                    else if (value == -6) trace[CODE] = 3;
                }
                if (number(signal, 8) == 1) {
                    // Proto3 omits the address field at zero. Do not retain the address.
                    long address = seek(signal, 9 << 3) ? varint64(signal) : 0;
                    if (address == 0) trace[FAULT] = 1;
                    else if (address > 0 && address < 4096) trace[FAULT] = 2;
                }
            }
            // Field 16 is a map from thread ID to Thread. Its order can vary.
            for (ByteBuffer entry; (entry = child(root, 16)) != null; ) {
                if (number(entry, 1) != tid) continue;
                ByteBuffer thread = child(entry, 2);
                if (thread == null || number(thread, 1) != tid) return null;
                trace[THREAD] = tid == pid ? 1 : threadRole(child(thread.duplicate(), 2));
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

    private static int threadRole(ByteBuffer bytes) {
        if (bytes == null || bytes.remaining() > 64) return 0;
        String name = StandardCharsets.UTF_8.decode(bytes).toString();
        // Unreal numbers render threads. Do not forward the number or any game text.
        if (name.matches("RenderThread ?[0-9]+")) name = "RenderThread";
        for (int i = 2; i < THREADS.length; ++i)
            if (name.equals(THREADS[i])) return i;
        return 0;
    }

    private static int library(ByteBuffer file) {
        if (file == null || file.remaining() > 4096) return 0;
        String path = StandardCharsets.UTF_8.decode(file).toString();
        String base = path.substring(path.lastIndexOf('/') + 1);
        if (base.endsWith(" (deleted)")) base = base.substring(0, base.length() - " (deleted)".length());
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
                    varint64(cursor);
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
        long value = varint64(cursor);
        if (value < 0 || value > Integer.MAX_VALUE) throw new IllegalArgumentException();
        return (int)value;
    }

    private static long varint64(ByteBuffer cursor) {
        long value = 0;
        for (int shift = 0; shift <= 63; shift += 7) {
            int b = cursor.get() & 255;
            if (shift == 63 && b > 1) break;
            value |= (long)(b & 127) << shift;
            if (b < 128) return value;
        }
        throw new IllegalArgumentException();
    }
}
