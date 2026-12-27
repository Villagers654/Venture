// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.play;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public final class NativeExitTest {
    private static byte[] join(byte[]... parts) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (byte[] part : parts) out.write(part, 0, part.length);
        return out.toByteArray();
    }
    private static byte[] number(int value) {
        if (value < 128) return new byte[]{(byte)value};
        return join(new byte[]{(byte)(value | 128)}, number(value >>> 7));
    }
    private static byte[] message(int field, byte[]... data) {
        byte[] payload = join(data);
        return join(number((field << 3) | 2), number(payload.length), payload);
    }
    private static byte[] text(int field, String value) {
        return message(field, value.getBytes(StandardCharsets.UTF_8));
    }
    private static byte[] frame(String path) {
        return message(4, new byte[]{8, 42}, text(4, "private symbol"), text(6, path));
    }
    private static String description(byte[] raw, int pid) throws Exception {
        return NativeExit.describe(NativeExit.read(new ByteArrayInputStream(raw), pid));
    }
    public static void main(String[] args) throws Exception {
        byte[] pid = join(number(5 << 3), number(511));
        byte[] tid = join(number(6 << 3), number(512));
        byte[] signal = message(10, new byte[]{8, 11}, text(2, "not the actual signal"));
        byte[] decoy = message(16, new byte[]{8, 9}, message(2, new byte[]{8, 9}, frame("libunity.so")));
        byte[] id = join(number(8), number(512));
        byte[] thread = message(16, message(2, id, text(2, "private name"),
                frame("/apex/com.android.runtime/lib64/bionic/libc.so"),
                frame("libc.so"), frame("my.private.app/libusername.so"), frame("/product/priv-app/XRRuntime/XRRuntime.apk"),
                frame("/data/app/private/base.apk!/lib/arm64-v8a/libventure_quest_layer.so")), id);
        byte[] trace = join(text(2, "device"), pid, tid, text(14, "private message"), decoy, thread, signal);
        assert description(trace, 511).equals(" (SIGSEGV, libc.so ← other ← XRRuntime.apk ← libventure_quest_layer.so)");
        assert description(trace, 512).isEmpty();
        assert description(join(pid, tid, signal, decoy), 511).equals(" (SIGSEGV)");
        assert NativeExit.read(null, 511) == null;
        assert NativeExit.describe(new int[] {11, 5}).isEmpty();
        assert NativeExit.describe(new int[] {11, 999, 5, 5, 5, 5, 5, 5, 5}).equals(" (SIGSEGV)");
        assert NativeExit.describe(new int[] {77, 1, 1, 1, 1, 1, 1, 1, 1}).isEmpty();
        assert description(Arrays.copyOf(trace, trace.length - 1), 511).isEmpty();
        assert description(join(pid, tid, signal, number(130), number(Integer.MAX_VALUE)), 511).isEmpty();
        assert description(join(pid, tid, signal, number(130), new byte[]{-1,-1,-1,-1,-1}), 511).isEmpty();
    }
}
