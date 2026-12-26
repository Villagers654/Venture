// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.orbit;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.util.AtomicFile;
import android.util.Log;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** A single private record shared by the launcher and :game. The last step
 * survives a crash, a killed task, or a result the launcher never receives. */
public final class RunReport {
    private RunReport() {}

    private static AtomicFile file(Context context) {
        return new AtomicFile(new File(context.getFilesDir(), "orbit-result.txt"));
    }

    public static void step(Context context, String step) {
        save(context, "No final result yet.\n\nLast startup step\n" + step);
    }

    public static void save(Context context, String text) {
        AtomicFile file = file(context);
        FileOutputStream out = null;
        try {
            out = file.startWrite();
            out.write(text.getBytes(StandardCharsets.UTF_8));
            file.finishWrite(out);
        } catch (IOException e) {
            if (out != null) file.failWrite(out);
            Log.w("VentureHostCheck", "Could not save the test result", e);
        }
    }

    public static String read(Context context) {
        try {
            return new String(file(context).readFully(), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "Press Play to run Orbit Check.";
        }
    }

    public static void copy(Context context, String result) {
        try {
            ClipboardManager clipboard = context.getSystemService(ClipboardManager.class);
            if (clipboard != null) {
                clipboard.setPrimaryClip(ClipData.newPlainText("Orbit Check", result));
                return;
            }
        } catch (RuntimeException e) {
            Log.w("VentureHostCheck", "Clipboard unavailable", e);
        }
        Toast.makeText(context, "Could not copy. Take a screenshot of the result.", Toast.LENGTH_LONG).show();
    }
}
