// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.game;

import android.app.Activity;
import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import java.lang.ref.WeakReference;

/** In-app delivery of the Gear VR touchpad and Back events from VrApi. */
public final class LegacyInput {
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    // See xr/gamepads.h. All gesture state belongs to the UI thread.
    private static final int KEY = 1, TOUCH = 4;
    private static WeakReference<Activity> target = new WeakReference<>(null);
    private static long touchDown, keyDown;

    private LegacyInput() {}

    public static void post(Context owner, final int[] records) {
        if (!(owner instanceof Activity)) return;
        final Activity activity = (Activity) owner;
        final long time = SystemClock.uptimeMillis();
        // Never call the game synchronously while VrApi holds an input lock.
        MAIN.post(new Runnable() {
            @Override public void run() { dispatch(activity, records, time); }
        });
    }

    private static void dispatch(Activity activity, int[] records, long time) {
        if (target.get() != activity) {
            touchDown = keyDown = 0;
            target = new WeakReference<>(activity);
        }
        if (activity.isFinishing() || activity.isDestroyed() || !activity.hasWindowFocus()) {
            touchDown = keyDown = 0;
            return;
        }
        View view = activity.getWindow().getDecorView();
        for (int i = 0; i + 3 < records.length;) {
            int kind = records[i++];
            int device = records[i++];
            int action = records[i++];
            int value = records[i++];
            if (kind == KEY && value == KeyEvent.KEYCODE_BACK) {
                if (action == KeyEvent.ACTION_DOWN) keyDown = time;
                if (keyDown == 0) continue;
                activity.dispatchKeyEvent(new KeyEvent(keyDown, time, action, value, 0, 0,
                        device, 0, 0, InputDevice.SOURCE_KEYBOARD));
                if (action == KeyEvent.ACTION_UP) keyDown = 0;
            } else if (kind == TOUCH && i < records.length) {
                int y = records[i++];
                if (action == MotionEvent.ACTION_DOWN) touchDown = time;
                if (touchDown == 0) continue;
                MotionEvent event = MotionEvent.obtain(touchDown, time, action,
                        value * view.getWidth() / 1000f, y * view.getHeight() / 1000f, 0);
                try {
                    event.setSource(InputDevice.SOURCE_TOUCHSCREEN);
                    activity.dispatchTouchEvent(event);
                } finally {
                    event.recycle();
                }
                if (action == MotionEvent.ACTION_UP) touchDown = 0;
            } else {
                return;
            }
        }
    }
}
