// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.hostcheck;

import android.app.AlertDialog;
import android.app.PendingIntent;
import android.content.DialogInterface;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;
import org.venture_emu.orbit.RunReport;
import org.venture_emu.venture.VentureActivity;

import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Random;

/** Offline launcher for a single built-in control. No account, document picker or installer. */
public final class HostCheckActivity extends VentureActivity {
    private static final int PLAY = 10435;
    private boolean launching;

    @Override
    protected String[] getArguments() {
        return new String[] {"--offline"};
    }

    @Override
    protected void onCreate(Bundle state) {
        setIntent(new Intent(Intent.ACTION_MAIN));
        super.onCreate(state);
    }

    @Override
    protected void onNewIntent(Intent ignored) {
        super.onNewIntent(new Intent(Intent.ACTION_MAIN));
    }

    @Override
    public void onResume() {
        super.onResume();
        // Android can tear down the VR task before it delivers a result.
        // Let a user launch the sample again in that case.
        launching = false;
    }

    @Override
    public void loadLibraries() {
        // SDL calls this before the launcher's first library scan. Rebuild from
        // the app on every cold start so an update cannot leave a stale copy.
        try {
            File control = OrbitFactory.control(this);
            File dir = control.getParentFile();
            Files.createDirectories(dir.toPath());
            File tmp = new File(dir, "orbit.part");
            try (InputStream input = getAssets().open("orbit.apk")) {
                Files.copy(input, tmp.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
            if (!tmp.setReadOnly()) throw new IllegalStateException("Cannot protect the library copy");
            Files.move(tmp.toPath(), control.toPath(), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
            JSONObject apk = new JSONObject().put("kind", "apk").put("name", control.getName())
                    .put("size", control.length());
            JSONObject plan = new JSONObject().put("source", "import").put("package", OrbitFactory.PACKAGE)
                    .put("versionCode", 1000000).put("version", "1.0")
                    .put("installedAddons", new JSONArray()).put("files", new JSONArray().put(apk));
            Files.write(new File(dir, "plan.json").toPath(), plan.toString().getBytes("UTF-8"));
            drawCover(new File(getFilesDir(), "venture/cache/art/" + OrbitFactory.PACKAGE + ".image"));
        } catch (Exception e) {
            throw new IllegalStateException("Could not prepare the built-in Orbit Check", e);
        }
        super.loadLibraries();
    }

    private static void drawCover(File cover) throws Exception {
        if (cover.isFile()) return;
        Files.createDirectories(cover.getParentFile().toPath());
        Bitmap bitmap = Bitmap.createBitmap(800, 450, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(bitmap);
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setShader(new LinearGradient(80, 0, 740, 440, 0xff111a36, 0xff255a76, Shader.TileMode.CLAMP));
        canvas.drawPaint(p);
        p.setShader(null);
        Random r = new Random(73);
        for (int i = 0; i < 165; ++i) {
            p.setColor(i % 4 == 0 ? 0xbce5fffa : 0x4893ced7);
            canvas.drawCircle(r.nextInt(800), r.nextInt(450), r.nextFloat() * 1.8f + .4f, p);
        }
        canvas.save();
        canvas.rotate(-24, 567, 230);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(12);
        p.setColor(0xff9abec8);
        canvas.drawOval(358, 176, 776, 284, p);
        p.setStyle(Paint.Style.FILL);
        p.setShader(new LinearGradient(525, 99, 596, 354, 0xff93ffee, 0xff15647b, Shader.TileMode.CLAMP));
        canvas.drawCircle(567, 230, 134, p);
        p.setShader(null);
        p.setStyle(Paint.Style.STROKE);
        p.setColor(0xffedf8e6);
        canvas.drawArc(358, 176, 776, 284, 0, 180, false, p);
        canvas.restore();
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xffffb66a);
        canvas.drawCircle(437, 89, 24, p);
        p.setColor(0xfff0f8ff);
        p.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
        p.setTextSize(92);
        canvas.drawText("ORBIT", 52, 234, p);
        p.setColor(0xff96ecdb);
        p.setLetterSpacing(.34f);
        p.setTextSize(36);
        canvas.drawText("CHECK", 59, 291, p);
        try (OutputStream stream = Files.newOutputStream(cover.toPath())) {
            bitmap.compress(Bitmap.CompressFormat.PNG, 100, stream);
        }
    }

    // Called by both the game's Play button and the library shortcut.
    public void playOrbit() {
        runOnUiThread(new Runnable() {
            @Override public void run() {
                if (launching || isFinishing() || isDestroyed()) return;
                launching = true;
                RunReport.step(HostCheckActivity.this, "Venture asked Android to open the private VR activity.");
                try {
                    // A separate VR task cancels startActivityForResult immediately.
                    // Only this private activity receives the one-shot result channel.
                    PendingIntent reply = createPendingResult(PLAY, new Intent(HostCheckActivity.this,
                            HostCheckActivity.class), PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_CANCEL_CURRENT
                            | PendingIntent.FLAG_MUTABLE);
                    Intent intent = new Intent(Intent.ACTION_MAIN)
                            .setClassName(HostCheckActivity.this, OrbitFactory.ACTIVITY)
                            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("reply", reply);
                    intent.addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD");
                    intent.addCategory("com.picovr.intent.category.VR");
                    startActivity(intent);
                } catch (RuntimeException error) {
                    Log.e(OrbitFactory.TAG, "Could not start the private activity", error);
                    complete("Android could not start Orbit Check (" + error.getClass().getSimpleName() + ").");
                }
            }
        });
    }

    @Override
    protected void onActivityResult(int request, int code, Intent data) {
        if (request != PLAY) {
            super.onActivityResult(request, code, data);
            return;
        }
        if (code == RESULT_FIRST_USER) {
            complete("The included APK, signer or activity loader could not be verified.");
        } else if (code != RESULT_OK || data == null) {
            complete("Orbit Check closed without reporting a result.");
        } else if (!getPackageName().equals(data.getStringExtra("package")) ||
                !(getPackageName() + ":game").equals(data.getStringExtra("process")) ||
                data.getIntExtra("uid", -1) != Process.myUid() || data.getIntExtra("pid", -1) <= 0 ||
                data.getIntExtra("pid", -1) == Process.myPid() || data.getIntExtra("task", -1) < 0 ||
                data.getIntExtra("task", -1) == getTaskId()) {
            complete("Orbit Check returned with an unexpected process, task or app identity.");
        } else {
            complete("Hosted launch confirmed\nThe APK and signer matched. Orbit Check ran in a separate "
                    + "task and :game process with the same app UID as Venture Host Check.\n\n"
                    + data.getStringExtra("outcome"));
        }
    }

    private void complete(String text) {
        launching = false;
        Log.i(OrbitFactory.TAG, text);
        RunReport.save(this, text);
        showResults();
    }

    public void showResults() {
        runOnUiThread(new Runnable() {
            @Override public void run() {
                if (isFinishing() || isDestroyed()) return;
                String result = RunReport.read(HostCheckActivity.this);
                new AlertDialog.Builder(HostCheckActivity.this).setTitle("Venture Host Check").setMessage(result)
                        .setPositiveButton("Done", null)
                        .setNeutralButton("Copy result", new DialogInterface.OnClickListener() {
                            @Override public void onClick(DialogInterface dialog, int which) {
                                RunReport.copy(HostCheckActivity.this, "Venture Host Check\n" + result);
                            }
                        }).show();
            }
        });
    }
}
