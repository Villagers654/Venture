// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.content.ClipboardManager;
import android.content.Intent;
import android.os.Bundle;
import android.view.Choreographer;
import android.view.InputDevice;
import android.view.MotionEvent;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

import org.libsdl.app.SDLActivity;

/**
 * Venture on an Android headset: the launcher's ImGui interface on SDL3's
 * Android backend, shown by the headset as a 2D panel. Everything above the
 * window is the shared C++ launcher in libventure.so.
 */
public class VentureActivity extends SDLActivity {
    // Headset shells can deliver either raw sticks or pointer scroll events
    // with a non-mouse tool type. Route both through the launcher's SDL wheel.
    private float scrollRate;
    private long lastScrollFrame;
    private final Choreographer.FrameCallback scrollFrame = new Choreographer.FrameCallback() {
        @Override public void doFrame(long now) {
            if (scrollRate == 0) return;
            float seconds = lastScrollFrame == 0 ? 1f / 90 : Math.min(.05f, (now - lastScrollFrame) * 1e-9f);
            lastScrollFrame = now;
            onNativeMouse(0, MotionEvent.ACTION_SCROLL, 0, seconds * scrollRate, false);
            Choreographer.getInstance().postFrameCallback(this);
        }
    };

    private void setScrollRate(float rate) {
        if (rate == 0) {
            Choreographer.getInstance().removeFrameCallback(scrollFrame);
            lastScrollFrame = 0;
        } else if (scrollRate == 0) {
            Choreographer.getInstance().postFrameCallback(scrollFrame);
        }
        scrollRate = rate;
    }

    // SDL 3.2.28 registers this listener at creation. A clipboard callback
    // after video shutdown can reach SDL_SendClipboardUpdate without a
    // driver. Suspend the listener for the same interval as the launcher.
    private ClipboardManager.OnPrimaryClipChangedListener pausedClipboard;

    @Override public void onResume() {
        super.onResume();
        if (pausedClipboard != null) {
            ClipboardManager manager = getSystemService(ClipboardManager.class);
            if (manager != null && pausedClipboard == (Object) mClipboardHandler)
                manager.addPrimaryClipChangedListener(pausedClipboard);
            pausedClipboard = null;
        }
        DownloadService.onVisible();
        Player.exits.onVisible();
    }

    @Override public void onPause() {
        setScrollRate(0);
        Object handler = mClipboardHandler;
        if (handler instanceof ClipboardManager.OnPrimaryClipChangedListener) {
            ClipboardManager manager = getSystemService(ClipboardManager.class);
            if (manager != null) {
                pausedClipboard = (ClipboardManager.OnPrimaryClipChangedListener) handler;
                manager.removePrimaryClipChangedListener(pausedClipboard);
            }
        }
        super.onPause();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        if (!focused) setScrollRate(0);
        super.onWindowFocusChanged(focused);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        int action = event.getActionMasked();
        // A controller ray can hover with tool type FINGER or UNKNOWN.
        // SDL's generic-motion listener only emits mouse moves for a mouse.
        if ((action == MotionEvent.ACTION_HOVER_ENTER || action == MotionEvent.ACTION_HOVER_MOVE)
                && event.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) {
            onNativeMouse(0, MotionEvent.ACTION_HOVER_MOVE, event.getX(), event.getY(), false);
            return true;
        }
        if (action == MotionEvent.ACTION_SCROLL) {
            float y = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
            if (y == 0) y = event.getAxisValue(MotionEvent.AXIS_SCROLL);
            if (y != 0) {
                if (event.isFromSource(InputDevice.SOURCE_CLASS_POINTER))
                    onNativeMouse(0, MotionEvent.ACTION_HOVER_MOVE, event.getX(), event.getY(), false);
                onNativeMouse(0, action, event.getAxisValue(MotionEvent.AXIS_HSCROLL), y, false);
                return true;
            }
        }
        if (event.isFromSource(InputDevice.SOURCE_CLASS_JOYSTICK)) {
            if (action == MotionEvent.ACTION_CANCEL) setScrollRate(0);
            if (action == MotionEvent.ACTION_MOVE) {
                float axis = event.getAxisValue(MotionEvent.AXIS_Y);
                float right = event.getAxisValue(MotionEvent.AXIS_RZ);
                float ry = event.getAxisValue(MotionEvent.AXIS_RY);
                if (Math.abs(right) > Math.abs(axis)) axis = right;
                if (Math.abs(ry) > Math.abs(axis)) axis = ry;
                float amount = Math.max(0, (Math.min(1, Math.abs(axis)) - .18f) / .82f);
                setScrollRate(-Math.copySign(12f * amount, axis));
                return true;
            }
        }
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    protected String[] getLibraries() {
        // SDL3 is linked into libventure.so.
        return new String[] {"venture"};
    }

    @Override
    protected String getMainSharedObject() {
        // Native libraries stay in the APK (extractNativeLibs="false"): the
        // already-loaded library is found by its name.
        return "libventure.so";
    }

    /** adb's shell user (AID_SHELL). */
    private static final int SHELL_UID = 2000;

    /**
     * The launcher's command line (its smoke options, as on the desktop) comes
     * from /data/local/tmp/venture-args, one argument per line, when adb's
     * shell user owns it. Only that user (and root) can write there, so
     * development tools (tools/android/headset_play_test.py) can drive the
     * launcher this way. Without the file, the launcher has no arguments.
     */
    @Override
    protected String[] getArguments() {
        File file = new File("/data/local/tmp/venture-args");
        try {
            if (!file.isFile() || android.system.Os.stat(file.getPath()).st_uid != SHELL_UID) return new String[0];
            List<String> out = new ArrayList<>();
            for (String line : Files.readAllLines(file.toPath(), StandardCharsets.UTF_8))
                if (!line.isEmpty()) out.add(line);
            return out.toArray(new String[0]);
        } catch (Exception e) {
            return new String[0];
        }
    }

    @Override
    public void loadLibraries() {
        super.loadLibraries();
        Native.init(this);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        SignIn.deliverIntent(getIntent());
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        SignIn.deliverIntent(intent);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (!SignIn.onResult(requestCode, resultCode, data) && !Documents.onResult(requestCode, resultCode, data))
            super.onActivityResult(requestCode, resultCode, data);
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        // Venture's own requests (Permissions); everything else is SDL's.
        if (!Permissions.onResult(requestCode, grantResults))
            super.onRequestPermissionsResult(requestCode, permissions, grantResults);
    }
}
