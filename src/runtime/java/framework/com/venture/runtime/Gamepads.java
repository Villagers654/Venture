package com.venture.runtime;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;

/**
 * The PC's gamepads, as the Android input devices a Quest app finds when a
 * Bluetooth gamepad is paired (xr/gamepads.h): Xbox-style devices with keyboard,
 * gamepad and joystick sources, BUTTON_* keys, and stick, trigger and hat axes.
 * Each framework (the classic one, a 2D process's AOSP one) lists them as its
 * InputDevices and delivers their events to its focused window through a
 * {@link Sink}, as Android's input dispatcher does; nothing here is per app.
 *
 * A daemon thread waits for the host's records and posts each batch to the main
 * Looper, where devices change and events are delivered.
 */
public final class Gamepads {
  /** Where a framework delivers the events, on the main thread. */
  public interface Sink {
    void deliver(InputEvent event);
  }
  /** Device additions and removals, on the main thread. */
  public interface Listener {
    void changed(int deviceId, boolean added);
  }
  /** One gamepad, as InputDevice describes it. */
  public static final class Device {
    public final int id, vendor, product, controllerNumber;
    public final String name, descriptor;
    Device(int id, int vendor, int product, int controllerNumber, String name, String descriptor) {
      this.id = id;
      this.vendor = vendor;
      this.product = product;
      this.controllerNumber = controllerNumber;
      this.name = name;
      this.descriptor = descriptor;
    }
  }

  /** InputDevice sources: KEYBOARD | GAMEPAD | JOYSTICK, as an Xbox pad's. */
  public static final int SOURCES = 0x101 | 0x401 | 0x1000010;
  public static final int KEY_SOURCE = 0x101 | 0x401, MOTION_SOURCE = 0x1000010;
  /** The key codes a pad has (InputDevice.hasKeys): BUTTON_A..BUTTON_MODE. */
  public static final int[] KEYS = {96, 97, 99, 100, 102, 103, 104, 105, 106, 107, 108, 109, 110};
  /** Axes, in the host's record order: X, Y, Z, RZ, LTRIGGER, RTRIGGER, BRAKE, GAS, HAT_X, HAT_Y. */
  public static final int[] AXES = {0, 1, 11, 14, 17, 18, 23, 22, 15, 16};
  /** Each axis's range: min, max, flat, fuzz (Linux xpad's, normalized as Android's InputReader does). */
  public static float[] range(int axis) {
    return switch (axis) {
      case 0, 1, 11, 14 -> new float[] {-1f, 1f, 128f / 32767f, 16f / 32767f};
      case 15, 16 -> new float[] {-1f, 1f, 0f, 0f};
      default -> new float[] {0f, 1f, 0f, 0f};
    };
  }

  private static final int KEY = 1, MOTION = 2, DEVICE = 3, TOUCH = 4;
  private static long touchDown;
  private static final java.util.Map<Integer, Device> devices = new java.util.LinkedHashMap<>();
  private static final java.util.List<Listener> listeners = new java.util.concurrent.CopyOnWriteArrayList<>();
  private static final java.util.Map<Long, Long> keyDown = new java.util.HashMap<>();
  private static volatile Sink sink;
  private static boolean started;
  private static int generation;

  private Gamepads() {}

  private static native int[] nativeWait();
  private static native void nativeVirtualPad(int op, int index, int value);

  /**
   * A virtual pad on the host, which the host reads as it reads a real one (development
   * scripts): op 0 connects it, 1 sets button index (xr/gamepads.h Button order) to value, 2 sets
   * axis index (left x, left y, right x, right y, left trigger, right trigger) to value, 3
   * disconnects it.
   */
  public static void virtualPad(int op, int index, int value) {
    nativeVirtualPad(op, index, value);
  }

  /** Starts reading the host's pads (once per process) and sends their events to the sink. */
  public static synchronized void start(Sink target) {
    sink = target;
    Looper looper = Looper.getMainLooper();
    if (started || looper == null) return;  // no app main thread yet: a later start runs it
    started = true;
    Handler main = new Handler(looper);
    Thread thread = new Thread(() -> {
      while (true) {
        int[] records;
        try {
          records = nativeWait();
        } catch (UnsatisfiedLinkError noHost) {
          return;  // a JVM without Venture's natives (unit tests)
        }
        if (records != null) main.post(() -> dispatch(records));
      }
    }, "Venture gamepads");
    thread.setDaemon(true);
    thread.start();
  }

  public static synchronized Device[] devices() { return devices.values().toArray(new Device[0]); }
  public static synchronized Device device(int id) { return devices.get(id); }
  /** Bumped by every addition and removal (InputManager's device generation). */
  public static synchronized int generation() { return generation; }
  public static void addListener(Listener listener) { listeners.add(listener); }
  public static void removeListener(Listener listener) { listeners.remove(listener); }

  public static boolean hasKey(int code) {
    for (int key : KEYS) if (key == code) return true;
    return false;
  }

  // MotionEvent's scalar factory has no tool type. The emulated headset
  // touchpad, unlike a generic synthetic pointer, reports a finger.
  static MotionEvent touchEvent(long down, long now, int action, float x, float y) {
    MotionEvent.PointerProperties finger = new MotionEvent.PointerProperties();
    finger.id = 0;
    finger.toolType = MotionEvent.TOOL_TYPE_FINGER;
    MotionEvent.PointerCoords point = new MotionEvent.PointerCoords();
    point.x = x;
    point.y = y;
    point.pressure = point.size = 1;
    return MotionEvent.obtain(down, now, action, 1, new MotionEvent.PointerProperties[]{finger},
        new MotionEvent.PointerCoords[]{point}, 0, 0, 1, 1, 0, 0, android.view.InputDevice.SOURCE_TOUCHSCREEN, 0);
  }

  /** Applies a batch of host records: device changes, then events to the sink. Main thread. */
  public static void dispatch(int[] r) {
    long now = SystemClock.uptimeMillis();
    for (int i = 0; i + 1 < r.length;) {
      int kind = r[i], id = r[i + 1];
      switch (kind) {
        case KEY -> {
          if (i + 3 >= r.length) return;
          int action = r[i + 2], code = r[i + 3];
          i += 4;
          long slot = ((long) id << 32) | code;
          Long down;
          synchronized (Gamepads.class) {
            if (action == KeyEvent.ACTION_DOWN) keyDown.put(slot, now);
            down = action == KeyEvent.ACTION_DOWN ? Long.valueOf(now) : keyDown.remove(slot);
          }
          send(new KeyEvent(down != null ? down : now, now, action, code, 0, 0, id, 0, 0, KEY_SOURCE));
        }
        case MOTION -> {
          if (i + 1 + AXES.length >= r.length) return;
          MotionEvent.PointerProperties properties = new MotionEvent.PointerProperties();
          properties.id = 0;
          properties.toolType = MotionEvent.TOOL_TYPE_UNKNOWN;
          MotionEvent.PointerCoords coords = new MotionEvent.PointerCoords();
          for (int a = 0; a < AXES.length; ++a) coords.setAxisValue(AXES[a], Float.intBitsToFloat(r[i + 2 + a]));
          i += 2 + AXES.length;
          send(MotionEvent.obtain(now, now, MotionEvent.ACTION_MOVE, 1,
              new MotionEvent.PointerProperties[] {properties}, new MotionEvent.PointerCoords[] {coords}, 0, 0,
              1f, 1f, id, 0, MOTION_SOURCE, 0));
        }
        case TOUCH -> {
          // A Gear VR headset's touchpad (VrApi remote emulation): a touchscreen
          // pointer at thousandths of the screen, as the headset reported it.
          if (i + 4 >= r.length) return;
          int action = r[i + 2];
          android.util.DisplayMetrics metrics = android.content.res.Resources.getSystem().getDisplayMetrics();
          float x = r[i + 3] / 1000f * metrics.widthPixels, y = r[i + 4] / 1000f * metrics.heightPixels;
          i += 5;
          if (action == MotionEvent.ACTION_DOWN) touchDown = now;
          send(touchEvent(touchDown, now, action, x, y));
        }
        case DEVICE -> {
          if (i + 6 >= r.length) return;
          boolean added = r[i + 2] != 0;
          int vendor = r[i + 3], product = r[i + 4], number = r[i + 5];
          int at = i + 6;
          String[] text = new String[2];
          for (int s = 0; s < 2; ++s) {
            int length = at < r.length ? r[at] : 0;
            if (length < 0 || at + 1 + length > r.length) return;
            char[] chars = new char[length];
            for (int c = 0; c < length; ++c) chars[c] = (char) r[at + 1 + c];
            text[s] = new String(chars);
            at += 1 + length;
          }
          i = at;
          synchronized (Gamepads.class) {
            if (added) devices.put(id, new Device(id, vendor, product, number, text[0], text[1]));
            else {
              devices.remove(id);
              synchronized (plays) {
                Play play = plays.remove(id);
                if (play != null) play.stopped = true;
              }
            }
            ++generation;
          }
          for (Listener listener : listeners) listener.changed(id, added);
        }
        default -> { return; }
      }
    }
  }

  // ---- Rumble -------------------------------------------------------------------------
  // A pad has two motors, as an Xbox pad's on Android: vibrator 0 the strong low-frequency one
  // (left), 1 the weak high-frequency one (right). Effects play as timed host rumble commands,
  // each lasting until the next step of either motor (a little longer, so steps join), so a
  // rumble stops by itself if nothing follows it.
  public static final int LOW_MOTOR = 0, HIGH_MOTOR = 1;
  private static native void nativeRumble(int deviceId, int low, int high, int milliseconds);
  private static final java.util.concurrent.ScheduledThreadPoolExecutor rumbler =
      new java.util.concurrent.ScheduledThreadPoolExecutor(1, task -> {
        Thread thread = new Thread(task, "Venture rumble");
        thread.setDaemon(true);
        return thread;
      });
  private static final java.util.Map<Integer, Play> plays = new java.util.HashMap<>();

  private static final class Track {
    final long[] steps;  // (milliseconds, amplitude) pairs
    final int repeat;
    int next;
    int amplitude;
    long changeAt;  // uptime of this track's next step; 0 when it has ended
    Track(android.os.VibrationEffect effect) {
      steps = effect.ventureTimeline();
      repeat = effect.ventureRepeat();
    }
  }
  private static final class Play {
    final int id;
    final Track[] tracks;
    boolean stopped;
    Play(int id, Track low, Track high) {
      this.id = id;
      tracks = new Track[] {low, high};
    }
  }

  /** Plays an effect on each motor (null: that motor stays still), replacing what the pad was playing. */
  public static void rumble(int deviceId, android.os.VibrationEffect low, android.os.VibrationEffect high) {
    Play play = new Play(deviceId, low == null ? null : new Track(low), high == null ? null : new Track(high));
    synchronized (plays) {
      Play old = plays.put(deviceId, play);
      if (old != null) old.stopped = true;
    }
    rumbler.execute(() -> step(play));
  }
  public static void cancelRumble(int deviceId) {
    synchronized (plays) {
      Play old = plays.remove(deviceId);
      if (old == null) return;
      old.stopped = true;
    }
    rumbler.execute(() -> command(deviceId, 0, 0, 0));
  }
  public static boolean isRumbling(int deviceId) {
    synchronized (plays) {
      Play play = plays.get(deviceId);
      if (play == null) return false;
      for (Track t : play.tracks) if (t != null && t.changeAt != 0 && t.amplitude > 0) return true;
      return false;
    }
  }

  /** Advances each track whose step is due, then sends both motors' strengths. Rumble thread. */
  private static void step(Play play) {
    long now = SystemClock.uptimeMillis();
    long until = 0;
    int low, high;
    synchronized (plays) {
      if (play.stopped) return;
      for (Track t : play.tracks) {
        if (t == null) continue;
        if (t.changeAt != 0 && t.changeAt <= now || t.changeAt == 0 && t.next == 0) advance(t, now);
        if (t.changeAt != 0) until = until == 0 ? t.changeAt : Math.min(until, t.changeAt);
      }
      low = play.tracks[0] == null ? 0 : play.tracks[0].amplitude;
      high = play.tracks[1] == null ? 0 : play.tracks[1].amplitude;
      if (until == 0 && plays.get(play.id) == play) plays.remove(play.id);
    }
    if (until == 0) {
      command(play.id, 0, 0, 0);
      return;
    }
    command(play.id, low, high, (int) Math.min(65535, until - now + 100));
    rumbler.schedule(() -> step(play), Math.max(1, until - now), java.util.concurrent.TimeUnit.MILLISECONDS);
  }

  private static void advance(Track t, long now) {
    // Zero-length steps pass at once; a repeat whose steps are all zero long ends the track.
    for (int guard = 0; guard <= t.steps.length; ++guard) {
      int count = t.steps.length / 2;
      if (t.next >= count) {
        if (t.repeat < 0 || t.repeat >= count) {
          t.amplitude = 0;
          t.changeAt = 0;
          t.next = count;
          return;
        }
        t.next = t.repeat;
      }
      long duration = t.steps[2 * t.next];
      int amplitude = (int) t.steps[2 * t.next + 1];
      ++t.next;
      if (duration <= 0) continue;
      t.amplitude = amplitude;
      t.changeAt = now + duration;
      return;
    }
    t.amplitude = 0;
    t.changeAt = 0;
  }

  private static void command(int deviceId, int low, int high, int milliseconds) {
    try {
      nativeRumble(deviceId, low * 257, high * 257, milliseconds);
    } catch (UnsatisfiedLinkError noHost) {
      // a JVM without Venture's natives (unit tests)
    }
    RumbleTrace trace = rumbleTrace;
    if (trace != null) trace.command(deviceId, low, high, milliseconds);
  }
  /** Host rumble commands as they are sent (tests). */
  public interface RumbleTrace {
    void command(int deviceId, int low, int high, int milliseconds);
  }
  public static volatile RumbleTrace rumbleTrace;

  /** A pad's vibrator: both motors (motor -1), or one. */
  public static final class PadVibrator extends android.os.Vibrator {
    private final int id, motor;
    public PadVibrator(int id, int motor) {
      this.id = id;
      this.motor = motor;
    }
    @Override public boolean hasVibrator() { return true; }
    @Override public boolean hasAmplitudeControl() { return true; }
    @Override public void vibrate(int uid, String opPkg, android.os.VibrationEffect effect, String reason,
        android.os.VibrationAttributes attributes) {
      rumble(id, motor == HIGH_MOTOR ? null : effect, motor == LOW_MOTOR ? null : effect);
    }
    @Override public boolean isVibrating() { return isRumbling(id); }
    @Override public void cancel() { cancelRumble(id); }
  }

  private static void send(InputEvent event) {
    Sink target = sink;
    if (target != null) target.deliver(event);
  }
}
