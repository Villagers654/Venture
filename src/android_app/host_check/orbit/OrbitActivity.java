// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.orbit;

import android.app.Activity;
import android.app.Application;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** The same activity is used in the standalone control and the hosted run. */
public final class OrbitActivity extends Activity {
    private static final String TAG = "VentureOrbit";
    private final Handler main = new Handler(Looper.getMainLooper());
    private volatile boolean stopped;
    private boolean started;
    private boolean done;
    private boolean hosted;
    private TextView status;
    private LinearLayout panel;

    private native String runStereo(Context application);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        hosted = getPackageName().equals("org.venture_emu.hostcheck");
        Log.i(TAG, (hosted ? "Hosted" : "Standalone") + " process " + Application.getProcessName());
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        panel = new LinearLayout(this);
        panel.setBackgroundColor(Color.rgb(17, 26, 54));
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER);
        int pad = (int) (getResources().getDisplayMetrics().density * 24);
        panel.setPadding(pad, pad, pad, pad);
        TextView title = label("ORBIT CHECK", 26, 0xff94f0dc);
        title.setLetterSpacing(.17f);
        label(hosted ? "Hosted in Venture" : "Standalone control", 18, 0xffefefef);
        status = label("Starting OpenXR…", 16, 0xffbbcee0);
        setContentView(panel);
    }

    private TextView label(String text, int size, int color) {
        TextView view = new TextView(this);
        view.setGravity(Gravity.CENTER);
        view.setTextColor(color);
        view.setTextSize(size);
        view.setText(text);
        view.setPadding(0, 8, 0, 8);
        panel.addView(view);
        return view;
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (started) return;
        started = true;
        main.postDelayed(new Runnable() {
            @Override public void run() { complete("OpenXR did not return within 30 seconds."); }
        }, 30000);
        new Thread("Orbit stereo") {
            @Override public void run() {
                try {
                    System.loadLibrary("venture_orbit");
                    if (hosted) RunReport.step(OrbitActivity.this, "Orbit Check loaded native code and started OpenXR.");
                    report(runStereo(getApplicationContext()));
                } catch (RuntimeException | LinkageError error) {
                    Log.e(TAG, "Native test failed", error);
                    report("Native startup failed (" + error.getClass().getSimpleName() + ").");
                }
            }
        }.start();
    }

    // Called once from the render thread after the two swapchains exist.
    private void rendererReady() {
        if (hosted && !stopped) RunReport.step(this, "OpenXR created the session and both eye swapchains.");
    }

    private void report(String result) {
        main.post(new Runnable() {
            @Override public void run() { complete(result); }
        });
    }

    private void complete(String result) {
        if (done || isDestroyed() || isFinishing()) return;
        done = true;
        stopped = true;
        main.removeCallbacksAndMessages(null);
        status.setText(result);
        Log.i(TAG, result);
        if (hosted) {
            PendingIntent reply = getIntent().getParcelableExtra("reply");
            Intent report = new Intent().putExtra("outcome", result)
                    .putExtra("package", getPackageName()).putExtra("process", Application.getProcessName())
                    .putExtra("pid", Process.myPid()).putExtra("uid", Process.myUid()).putExtra("task", getTaskId());
            try {
                if (reply != null && getPackageName().equals(reply.getCreatorPackage()))
                    reply.send(this, RESULT_OK, report);
            } catch (PendingIntent.CanceledException e) {
                Log.w(TAG, "Launcher closed", e);
            }
            finishAndRemoveTask();
        } else {
            Button copy = new Button(this);
            copy.setText("Copy result");
            copy.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View view) {
                    RunReport.copy(OrbitActivity.this, "Standalone control\n" + result);
                }
            });
            panel.addView(copy);
            Button doneButton = new Button(this);
            doneButton.setText("Done");
            doneButton.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View view) { finish(); }
            });
            panel.addView(doneButton);
        }
    }

    @Override
    protected void onPause() {
        stopped = true;
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        main.removeCallbacksAndMessages(null);
        super.onDestroy();
    }
}
