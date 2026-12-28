import android.content.ContextWrapper;
import android.content.res.Resources;
import android.os.Parcel;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.View;
import android.widget.FrameLayout;

/** Clones can outlive the input callback, take more samples and be recycled in any order. */
public final class MotionCopiesTest {
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("motion copy " + checks);
    ++checks;
  }
  private static MotionEvent event(int n) {
    MotionEvent e = MotionEvent.obtain(5, 10, MotionEvent.ACTION_MOVE, 1, -2, 0);
    for (int i = 1; i <= n; i++) e.addBatch(10 + i, i + 1, -i - 2, .25f, .5f, 0);
    return e;
  }
  private static void original(MotionEvent e, int n, int dx, int dy) {
    check(e.getHistorySize() == n);
    check(e.getEventTime() == 10 + n);
    check(e.getX() == n + 1 + dx && e.getY() == -n - 2 + dy);
    check(e.getRawX() == n + 1 && e.getRawY() == -n - 2);
    for (int i = 0; i < n; ++i) {
      check(e.getHistoricalEventTime(i) == i + 10);
      check(e.getHistoricalX(i) == i + 1 + dx && e.getHistoricalY(i) == -i - 2 + dy);
    }
  }
  private static MotionEvent roundTrip(MotionEvent e) {
    Parcel p = Parcel.obtain();
    try {
      e.writeToParcel(p, 0);
      p.setDataPosition(0);
      var copy = MotionEvent.CREATOR.createFromParcel(p);
      check(p.dataAvail() == 0);
      return copy;
    } finally {
      p.recycle();
    }
  }
  private static void branches(int n) {
    MotionEvent input = event(n);
    MotionEvent a = MotionEvent.obtain(input);
    MotionEvent b = MotionEvent.obtain(input);
    MotionEvent bare = MotionEvent.obtainNoHistory(input);
    MotionEvent c = MotionEvent.obtain(b);
    b.offsetLocation(17, 4);
    original(input, n, 0, 0);
    original(b, n, 17, 4);
    original(c, n, 0, 0);
    check(bare.getHistorySize() == 0 && bare.getX() == input.getX());
    input.addBatch(10000, 9, 7, .8f, 1, 2);
    c.recycle();
    a.addBatch(10001, 19, 23, 1, 1, 4);
    b.addBatch(10002, 54, 38, 1, .9f, 8);
    bare.addBatch(10003, 24, 18, .9f, 1, 16);
    check(input.getHistorySize() == n + 1 && input.getX() == 9 && input.getMetaState() == 2);
    check(b.getHistoricalX(n) == n + 18 && b.getRawX() == 37 && b.getMetaState() == 8);
    check(a.getHistorySize() == n + 1 && a.getY() == 23 && a.getMetaState() == 4);
    check(bare.getHistorySize() == 1 && bare.getHistoricalX(0) == n + 1);
    var copy = MotionEvent.obtain(b);
    b.addBatch(10004, -7, 3, .5f, .6f, 32);
    copy.addBatch(10005, 44, -30, 1, .8f, 64);
    input.recycle();
    bare.recycle();
    b.recycle();
    a.recycle();
    check(copy.getHistorySize() == n + 2 && copy.getEventTime() == 10005);
    check(copy.getHistoricalEventTime(n + 1) == 10002 && copy.getHistoricalY(n + 1) == 38);
    check(copy.getHistoricalX(n) == n + 18 && copy.getMetaState() == 72);
    var fromParcel = roundTrip(copy);
    copy.recycle();
    MotionEvent last = MotionEvent.obtain(fromParcel);
    fromParcel.addBatch(10006, 77, -35, .5f, .7f, 128);
    last.addBatch(10007, 11, 21, .6f, .8f, 256);
    check(fromParcel.getHistoricalX(n + 2) == 44 && last.getHistoricalY(n + 2) == -30);
    check(last.getHistorySize() == n + 3 && last.getY() == 21);
    check(fromParcel.getHistorySize() == n + 3 && fromParcel.getY() == -35);
    fromParcel.recycle();
    last.recycle();
  }
  @SuppressWarnings("deprecation")
  private static void propertyOwnership() {
    var out = new MotionEvent.PointerProperties();
    var simple = event(1);
    for (int count : new int[] {1, 2, 8, 32}) {
      int[] ids = new int[count];
      var coords = new MotionEvent.PointerCoords[count];
      var props = new MotionEvent.PointerProperties[count];
      for (int i = 0; i < count; ++i) {
        ids[i] = count - i - 1;
        coords[i] = new MotionEvent.PointerCoords();
        coords[i].x = i + 3;
        props[i] = new MotionEvent.PointerProperties();
        props[i].id = ids[i];
        props[i].toolType = MotionEvent.TOOL_TYPE_STYLUS;
      }
      var older = MotionEvent.obtain(1, 5, MotionEvent.ACTION_MOVE, count, ids, coords, 0,
          1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
      var typed = MotionEvent.obtain(1, 5, MotionEvent.ACTION_MOVE, count, props, coords, 0, 0,
          1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
      for (int i = 0; i < count; ++i) {
        ids[i] = -1;
        coords[i].clear();
        props[i].clear();
      }
      var copy = MotionEvent.obtain(older);
      var parcel = roundTrip(older);
      for (var current : new MotionEvent[]{older, copy, parcel, typed}) {
        for (int i = 0; i < count; ++i) {
          int tool = current == typed ? MotionEvent.TOOL_TYPE_STYLUS : MotionEvent.TOOL_TYPE_UNKNOWN;
          current.getPointerProperties(i, out);
          check(out.id == count - i - 1 && out.toolType == tool);
          out.clear();
          check(current.getPointerId(i) == count - i - 1 && current.getToolType(i) == tool);
          check(current.getX(i) == i + 3);
        }
        current.recycle();
      }
    }
    int[] singleId = {4};
    var single = MotionEvent.obtain(1, 5, MotionEvent.ACTION_MOVE, 1, singleId,
        new MotionEvent.PointerCoords[]{new MotionEvent.PointerCoords()}, 0,
        1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
    singleId[0] = 0;
    check(single.getPointerId(0) == 4 && single.getToolType(0) == MotionEvent.TOOL_TYPE_UNKNOWN);
    single.recycle();
    simple.getPointerProperties(0, out);
    out.id = 4;
    out.toolType = MotionEvent.TOOL_TYPE_MOUSE;
    var second = event(0);
    for (var current : new MotionEvent[]{simple, second}) {
      check(current.getPointerId(0) == 0 && current.getToolType(0) == MotionEvent.TOOL_TYPE_UNKNOWN);
      current.recycle();
    }
  }

  private static void packedAxes(int count) {
    var props = new MotionEvent.PointerProperties[count];
    var coords = new MotionEvent.PointerCoords[props.length];
    for (int i = 0; i < props.length; ++i) {
      props[i] = new MotionEvent.PointerProperties();
      props[i].id = i;
      coords[i] = new MotionEvent.PointerCoords();
    }
    MotionEvent event = null;
    for (int sample = 0; sample <= 16; ++sample) {
      for (int i = 0; i < coords.length; ++i) {
        var p = coords[i];
        p.clear();
        int extra = (sample / 2 + (i == 2 ? sample % 2 : 0)) % 5;
        for (int axis = 0; axis < 9; ++axis) p.setAxisValue(axis, sample * 100 + 10 * i + axis + .25f);
        for (int j = 0; j < extra; ++j) p.setAxisValue(63 - j - i, -sample * 100 - i * 10 - j - .5f);
      }
      if (sample == 0)
        event = MotionEvent.obtain(1, 5, MotionEvent.ACTION_MOVE, props.length, props, coords, 0, 0,
            1, 1, 1, 0, android.view.InputDevice.SOURCE_TOUCHSCREEN, 0);
      else
        event.addBatch(5 + sample, coords, 0);
    }
    var a = new MotionEvent.PointerCoords();
    var b = new MotionEvent.PointerCoords();
    var copy = roundTrip(event);
    for (int sample = 0; sample <= 16; ++sample) {
      for (int i = 0; i < coords.length; ++i) {
        if (sample == 16) {
          event.getPointerCoords(i, a);
          copy.getPointerCoords(i, b);
        } else {
          event.getHistoricalPointerCoords(i, sample, a);
          copy.getHistoricalPointerCoords(i, sample, b);
        }
        int extra = (sample / 2 + (i == 2 ? sample % 2 : 0)) % 5;
        for (int axis = 0; axis < 64; ++axis) {
          int j = 63 - i - axis;
          float expected = axis < 9 ? sample * 100 + 10 * i + axis + .25f
              : j >= 0 && j < extra ? -sample * 100 - i * 10 - j - .5f : 0;
          check(a.getAxisValue(axis) == expected);
          check(b.getAxisValue(axis) == expected);
        }
      }
    }
    event.recycle();
    copy.recycle();
  }
  private static void retainedHover() {
    var context = new ContextWrapper(null) {
      @Override public Resources getResources() { return Resources.getSystem(); }
    };
    var root = new FrameLayout(context);
    root.layout(0, 0, 100, 100);
    root.scrollTo(5, 7);
    MotionEvent[] saved = new MotionEvent[2];
    View target = new View(context) {
      @Override public PointerIcon onResolvePointerIcon(MotionEvent local, int index) {
        saved[0] = MotionEvent.obtain(local);
        local.addBatch(88, 53, 56, 1, 1, 2);
        saved[1] = MotionEvent.obtain(local);
        return null;
      }
    };
    root.addView(target);
    target.layout(15, 17, 105, 107);
    MotionEvent input = event(8);
    input.setSource(InputDevice.SOURCE_MOUSE);
    input.setAction(MotionEvent.ACTION_HOVER_MOVE);
    input.offsetLocation(50, 80);
    root.onResolvePointerIcon(input, 0);
    // The framework has recycled the local event after returning from the child.
    original(input, 8, 50, 80);
    input.addBatch(93, 17, 19, 1, 1, 4);
    input.recycle();
    original(saved[0], 8, 40, 70);
    saved[0].addBatch(93, 27, 32, 1, 1, 8);
    saved[0].recycle();
    MotionEvent copy = roundTrip(saved[1]);
    saved[1].recycle();
    check(copy.getHistorySize() == 9 && copy.getHistoricalEventTime(8) == 18);
    check(copy.getHistoricalX(8) == 49 && copy.getHistoricalY(8) == 60);
    check(copy.getEventTime() == 88 && copy.getMetaState() == 2);
    check(copy.getX() == 53 && copy.getY() == 56);
    check(copy.getRawX() == 13 && copy.getRawY() == -14);
    copy.recycle();
  }
  public static void main(String[] args) {
    retainedHover();
    propertyOwnership();
    packedAxes(1);
    packedAxes(3);
    for (int n : new int[]{0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 14, 15, 16, 17, 21, 22, 23, 31,
        32, 33, 34, 48, 49, 50, 63, 64, 72, 73, 74, 108, 109, 110, 128, 162, 163, 164, 513, 2048}) {
      branches(n);
      MotionEvent input = event(n);
      MotionEvent copy = roundTrip(input);
      input.recycle();
      original(copy, n, 0, 0);
      copy.recycle();
    }
    var root = event(0);
    var chain = new MotionEvent[256];
    for (int i = 0; i < chain.length; ++i) {
      chain[i] = MotionEvent.obtain(root);
      root.addBatch(11 + i, i + 2, -i - 3, .25f, .5f, 0);
    }
    root.recycle();
    for (int i = chain.length; i-- > 0;) {
      original(chain[i], i, 0, 0);
      chain[i].recycle();
    }
    System.out.println("CASES motion copies " + checks);
  }
}
