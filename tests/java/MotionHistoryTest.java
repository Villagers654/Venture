import android.graphics.Matrix;
import android.os.Looper;
import android.os.Parcel;
import android.view.GestureDetector;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ScaleGestureDetector;
import android.view.VelocityTracker;

import static android.view.MotionEvent.*;

/** Synthetic movement only. This test can also be compiled against android.jar. */
public final class MotionHistoryTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }

  private static void close(float actual, float expected) {
    if (!(Math.abs(actual - expected) < 0.001f))
      throw new AssertionError("Expected " + expected + ", got " + actual);
  }

  private static void invalid(Runnable test) {
    try {
      test.run();
      throw new AssertionError("Invalid argument accepted");
    } catch (IllegalArgumentException expected) {}
  }

  private static PointerProperties prop(int id) {
    PointerProperties p = new PointerProperties();
    p.id = id;
    p.toolType = TOOL_TYPE_STYLUS;
    return p;
  }

  private static PointerCoords point(float x, float y) {
    PointerCoords p = new PointerCoords();
    p.x = x;
    p.y = y;
    return p;
  }

  private static MotionEvent single(long time, int action, float x) {
    return MotionEvent.obtain(0, time, action, 1, new PointerProperties[]{prop(31)},
        new PointerCoords[]{point(x, -x)}, 0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
  }

  private static MotionEvent pair(long time, int action, float first, float second, int flags) {
    return MotionEvent.obtain(0, time, action, 2, new PointerProperties[]{prop(31), prop(7)},
        new PointerCoords[]{point(first, -first), point(second, -second)}, 0, 0,
        1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, flags);
  }

  private static void coordinates() {
    PointerCoords a = new PointerCoords();
    for (int i = 63; i >= 0; --i) a.setAxisValue(i, i + .25f);
    PointerCoords b = new PointerCoords(a);
    b.copyFrom(b);
    a.clear();
    for (int i = 0; i < 64; ++i) {
      close(b.getAxisValue(i), i + .25f);
      close(a.getAxisValue(i), 0);
      a.setAxisValue(i, -i);
    }
    a.copyFrom(b);
    b.setAxisValue(63, -5);
    close(a.getAxisValue(63), 63.25f);
    check(!a.isResampled(), "ordinary coordinates");
    invalid(() -> a.getAxisValue(64));
    invalid(() -> a.setAxisValue(-1, 3));

    PointerProperties p = prop(5), q = new PointerProperties(p);
    check(p.equals(q) && p.hashCode() == q.hashCode(), "properties copy");
    p.clear();
    check(p.id == INVALID_POINTER_ID && q.id == 5 && !p.equals(q), "property defaults");
    check(axisFromString(axisToString(AXIS_GESTURE_PINCH_SCALE_FACTOR)) == AXIS_GESTURE_PINCH_SCALE_FACTOR,
        "axis names");
    check(actionToString(ACTION_POINTER_UP | (1 << ACTION_POINTER_INDEX_SHIFT)).equals("ACTION_POINTER_UP(1)"),
        "action name");
  }

  private static void batches() {
    PointerCoords a = point(2, 3), b = point(6, 8);
    a.pressure = .25f;
    a.size = .4f;
    a.touchMajor = 5;
    a.touchMinor = 2;
    a.orientation = .125f;
    b.toolMajor = 7;
    b.toolMinor = 4;
    b.setAxisValue(AXIS_RELATIVE_X, 2);
    b.setAxisValue(AXIS_RELATIVE_Y, -3);
    b.setAxisValue(63, 65);
    PointerProperties p = prop(15);
    MotionEvent e = MotionEvent.obtain(5, 10, ACTION_MOVE, 2, new PointerProperties[]{p, prop(3)},
        new PointerCoords[]{a, b}, 1, 3, .5f, .25f, 33, EDGE_TOP, InputDevice.SOURCE_STYLUS,
        5, FLAG_WINDOW_IS_OBSCURED, CLASSIFICATION_DEEP_PRESS);
    p.clear();
    b.clear();
    a.clear();
    a.x = 4;
    a.y = 5;
    e.addBatch(20, new PointerCoords[]{a, b}, 2);
    a.clear();
    check(e.findPointerIndex(15) == 0 && e.findPointerIndex(3) == 1 && e.findPointerIndex(55) == -1,
        "pointer identity");
    e.getPointerProperties(0, p);
    check(p.equals(prop(15)) && e.getToolType(0) == TOOL_TYPE_STYLUS, "pointer ownership");
    check(e.getHistorySize() == 1 && e.getEventTimeNanos() == 20_000_000
        && e.getHistoricalEventTimeNanos(0) == 10_000_000 && e.getHistoricalEventTime(0) == 10,
        "timestamps");
    check(e.getMetaState() == 3 && e.isButtonPressed(3) && !e.isButtonPressed(0) && !e.isButtonPressed(7)
        && e.getClassification() == CLASSIFICATION_DEEP_PRESS && e.getEdgeFlags() == EDGE_TOP
        && e.isFromSource(InputDevice.SOURCE_CLASS_POINTER), "metadata");
    close(e.getHistoricalPressure(0), .25f);
    close(e.getHistoricalSize(0), .4f);
    close(e.getHistoricalTouchMajor(0), 5);
    close(e.getHistoricalTouchMinor(0), 2);
    close(e.getHistoricalToolMajor(1, 0), 7);
    close(e.getHistoricalToolMinor(1, 0), 4);
    close(e.getHistoricalOrientation(0), .125f);
    close(e.getHistoricalAxisValue(63, 1, 0), 65);
    close(e.getHistoricalAxisValue(AXIS_X, 0), 2);
    e.offsetLocation(10, -5);
    close(e.getRawX(), 4);
    close(e.getRawY(), 5);
    close(e.getX(), 14);
    close(e.getY(), 0);
    close(e.getHistoricalX(0), 12);
    close(e.getHistoricalY(1, 0), 3);
    e.setLocation(20, 30);
    close(e.getHistoricalX(0), 18);
    close(e.getHistoricalY(0), 28);
    Matrix r = new Matrix();
    r.setRotate(90);
    e.transform(r);
    r.reset();
    close(e.getX(), -30);
    close(e.getY(), 20);
    close(e.getRawY(), 5);
    close(e.getHistoricalX(0), -28);
    close(e.getHistoricalOrientation(0), (float) Math.PI / 2 + .125f);
    e.getHistoricalPointerCoords(1, 0, a);
    close(a.x, -33);
    close(a.y, 22);
    close(a.getAxisValue(AXIS_RELATIVE_X), 3);
    close(a.getAxisValue(AXIS_RELATIVE_Y), 2);
    a.clear();
    close(e.getHistoricalAxisValue(AXIS_RELATIVE_X, 1, 0), 3);
    e.addBatch(30, new PointerCoords[]{point(-40, 21), point(-5, -10)}, 4);
    close(e.getRawX(), 5);
    close(e.getRawY(), 15);
    close(e.getX(), -40);
    close(e.getY(), 21);
    MotionEvent all = MotionEvent.obtain(e), last = MotionEvent.obtainNoHistory(e);
    check(all.getHistorySize() == 2 && last.getHistorySize() == 0, "copy variants");
    e.offsetLocation(5, 6);
    e.setAction(ACTION_UP);
    e.recycle();
    close(all.getHistoricalY(0), 18);
    close(last.getX(), -40);
    check(last.getAction() == ACTION_MOVE && all.getMetaState() == 7, "copy metadata");
    invalid(() -> last.getHistoricalEventTime(0));
    invalid(() -> all.getHistoricalX(-1));
    invalid(() -> all.getRawX(2));
    invalid(() -> all.getHistoricalPointerCoords(3, 0, a));
    invalid(() -> all.addBatch(42, new PointerCoords[]{a}, 0));
    parcel(all);
  }

  private static void parcel(MotionEvent all) {
    Parcel out = Parcel.obtain();
    all.writeToParcel(out, 0);
    new KeyEvent(1, 2, 0, 29, 3, 4, 5, 6, 7, InputDevice.SOURCE_KEYBOARD).writeToParcel(out, 0);
    all.recycle();
    out.setDataPosition(0);
    MotionEvent copy = (MotionEvent) InputEvent.CREATOR.createFromParcel(out);
    check(copy.getHistorySize() == 2 && copy.getDeviceId() == 33 && copy.getPointerId(1) == 3,
        "parcel properties");
    close(copy.getHistoricalAxisValue(63, 1, 0), 65);
    close(copy.getHistoricalY(0), 18);
    close(copy.getRawX(), 5);
    close(copy.getY(), 21);
    KeyEvent key = KeyEvent.CREATOR.createFromParcel(out);
    check(key.getEventTime() == 2 && key.getScanCode() == 6 && key.getRepeatCount() == 3
        && key.isFromSource(InputDevice.SOURCE_KEYBOARD) && out.dataAvail() == 0, "key event parcel");
    out.setDataPosition(0);
    close(MotionEvent.CREATOR.createFromParcel(out).getX(), -40);
    out.recycle();
  }

  private static void velocity() {
    VelocityTracker t = VelocityTracker.obtain();
    check(t.isAxisSupported(AXIS_SCROLL) && t.isAxisSupported(AXIS_X) && t.isAxisSupported(AXIS_Y)
        && !t.isAxisSupported(AXIS_VSCROLL), "supported axes");
    MotionEvent e = MotionEvent.obtain(0, 0, ACTION_MOVE, 0, 50, 0);
    check(e.getToolType(0) == TOOL_TYPE_UNKNOWN && e.getSource() == InputDevice.SOURCE_CLASS_POINTER,
        "synthetic pointer defaults");
    e.addBatch(10, 10, 40, .3f, .8f, 0);
    e.addBatch(20, 40, 30, .4f, .6f, 0);
    t.addMovement(e);
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(), 4000);
    close(t.getYVelocity(), -1000);
    close(t.getAxisVelocity(AXIS_Z), 0);
    close(t.getYVelocity(1), 0);
    close(t.getXVelocity(-1), 4000);
    t.computeCurrentVelocity(1000, 900);
    close(t.getXVelocity(), 900);
    close(t.getYVelocity(), -900);
    t.addMovement(MotionEvent.obtain(0, 60, ACTION_UP, 40, 30, 0));
    t.computeCurrentVelocity(1);
    close(t.getXVelocity(), 4);
    t.addMovement(MotionEvent.obtain(0, 61, ACTION_UP, 40, 30, 0));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(), 0);

    t.clear();
    t.addMovement(pair(0, ACTION_MOVE, 10, 0, 0));
    t.addMovement(pair(10, ACTION_MOVE, 0, 20, 0));
    t.addMovement(pair(10, ACTION_MOVE, 0, 25, 0));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(), -1000);
    close(t.getXVelocity(31), -1000);
    close(t.getAxisVelocity(AXIS_X, 7), 2500);
    t.addMovement(pair(20, ACTION_POINTER_UP, 0, 25, FLAG_CANCELED));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(31), 0);
    close(t.getXVelocity(), 2500);
    t.addMovement(pair(30, ACTION_POINTER_DOWN, 40, 75, 0));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(31), 0);
    close(t.getXVelocity(7), 2500);
    t.addMovement(pair(31, ACTION_CANCEL, 0, 0, 0));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(7), 0);

    for (int i = 0; i < 6; ++i) {
      PointerCoords p = point(0, 0);
      p.setAxisValue(AXIS_SCROLL, i == 0 ? 5 : 10);
      t.addMovement(MotionEvent.obtain(0, i, ACTION_SCROLL, 1, new PointerProperties[]{prop(5)},
          new PointerCoords[]{p}, 0, 0, 1, 1, 0, 0, InputDevice.SOURCE_ROTARY_ENCODER, 0));
    }
    t.computeCurrentVelocity(1000);
    close(t.getAxisVelocity(AXIS_SCROLL), 10000);
    t.recycle();
  }

  private static void longHistory() {
    MotionEvent e = MotionEvent.obtain(0, 0, ACTION_HOVER_MOVE, -800, -500, 0);
    for (int i = 1; i <= 1000; ++i) e.addBatch(i, i * 2, -i, 1, 1, 0);
    Matrix scale = new Matrix();
    scale.setScale(2, 3);
    e.transform(scale);
    e.offsetLocation(-10, 4);
    close(e.getHistoricalX(0), -1610);
    close(e.getHistoricalY(999), -2993);
    VelocityTracker t = VelocityTracker.obtain();
    t.addMovement(e);
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(), 4000);
    close(t.getYVelocity(), -3000);
    e.setSource(InputDevice.SOURCE_JOYSTICK);
    close(e.getX(), 2000);
    close(e.getHistoricalY(999), -999);
    e.setSource(InputDevice.SOURCE_MOUSE_RELATIVE);
    close(e.getY(), -1000);
    t.clear();
    t.addMovement(MotionEvent.obtain(0, 0, ACTION_DOWN, 0, 0, 0));
    t.addMovement(MotionEvent.obtain(0, 41, ACTION_MOVE, 30, 50, 0));
    t.computeCurrentVelocity(1000);
    close(t.getXVelocity(), 0);
    t.recycle();
  }

  private static void gestures() {
    Looper.prepare();
    class Listener extends GestureDetector.SimpleOnGestureListener {
      int flings, taps;
      @Override public boolean onFling(MotionEvent down, MotionEvent up, float vx, float vy) {
        ++flings;
        close(vx, 4000);
        close(vy, -1000);
        return true;
      }
      @Override public boolean onSingleTapUp(MotionEvent up) {
        ++taps;
        return true;
      }
    }
    Listener listener = new Listener();
    GestureDetector detector = new GestureDetector(null, listener);
    detector.onTouchEvent(MotionEvent.obtain(0, 0, ACTION_DOWN, 0, 100, 0));
    MotionEvent move = MotionEvent.obtain(0, 10, ACTION_MOVE, 10, 90, 0);
    move.addBatch(20, 40, 80, 1, 1, 0);
    detector.onTouchEvent(move);
    detector.onTouchEvent(MotionEvent.obtain(0, 30, ACTION_UP, 40, 80, 0));
    check(listener.flings == 1, "accelerating fling");

    detector.onTouchEvent(MotionEvent.obtain(100, 100, ACTION_DOWN, 0, 100, 0));
    detector.onTouchEvent(MotionEvent.obtain(100, 110, ACTION_MOVE, 40, 100, 0));
    detector.onTouchEvent(MotionEvent.obtain(100, 151, ACTION_UP, 40, 100, 0));
    check(listener.flings == 1, "paused movement");

    detector.onTouchEvent(single(200, ACTION_DOWN, 0));
    detector.onTouchEvent(pair(201, ACTION_POINTER_DOWN | (1 << ACTION_POINTER_INDEX_SHIFT), 0, 0, 0));
    detector.onTouchEvent(pair(211, ACTION_MOVE, 20, -20, 0));
    detector.onTouchEvent(pair(212, ACTION_POINTER_UP | (1 << ACTION_POINTER_INDEX_SHIFT), 20, -20, 0));
    detector.onTouchEvent(single(213, ACTION_UP, 20));
    check(listener.flings == 1 && listener.taps == 0, "pinch does not fling or tap");
    detector.onTouchEvent(MotionEvent.obtain(500, 500, ACTION_DOWN, 20, 20, 0));
    detector.onTouchEvent(MotionEvent.obtain(500, 520, ACTION_UP, 20, 20, 0));
    check(listener.taps == 1, "tap after pinch");
    Looper.myLooper().quit();
  }

  private static void pinch() {
    class Listener extends ScaleGestureDetector.SimpleOnScaleGestureListener {
      int begins, scales, ends;
      float factor;
      @Override public boolean onScaleBegin(ScaleGestureDetector detector) {
        ++begins;
        return true;
      }
      @Override public boolean onScale(ScaleGestureDetector detector) {
        ++scales;
        factor = detector.getScaleFactor();
        return true;
      }
      @Override public void onScaleEnd(ScaleGestureDetector detector) { ++ends; }
    }
    final int down = ACTION_POINTER_DOWN | (1 << ACTION_POINTER_INDEX_SHIFT);
    final int up = ACTION_POINTER_UP | (1 << ACTION_POINTER_INDEX_SHIFT);
    Listener listener = new Listener();
    ScaleGestureDetector detector = new ScaleGestureDetector(null, listener);
    detector.onTouchEvent(single(0, ACTION_DOWN, 0));
    detector.onTouchEvent(single(5, ACTION_MOVE, 900));
    check(listener.begins == 0, "one finger does not scale");
    detector.onTouchEvent(pair(10, down, 0, 1000, 0));
    detector.onTouchEvent(pair(20, ACTION_MOVE, 0, 1001, 0));
    check(!detector.isInProgress(), "a small movement does not scale");
    detector.onTouchEvent(pair(30, ACTION_MOVE, 0, 2000, 0));
    check(detector.isInProgress() && listener.begins == 1, "scale starts");
    detector.onTouchEvent(pair(40, ACTION_MOVE, 0, 3000, 0));
    close(listener.factor, 1.5f);
    close(detector.getFocusX(), 1500);
    close(detector.getCurrentSpanX(), 3000);
    detector.onTouchEvent(pair(50, up, 0, 3000, 0));
    check(!detector.isInProgress() && listener.ends == 1, "lifting a finger ends the scale");
    detector.onTouchEvent(single(60, ACTION_UP, 0));
    check(listener.begins == 1 && listener.ends == 1, "the last finger changes nothing");
  }

  public static void main(String[] args) {
    coordinates();
    batches();
    velocity();
    longHistory();
    gestures();
    pinch();
  }
}
