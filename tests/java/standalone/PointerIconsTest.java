import android.content.ContextWrapper;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.os.Parcel;
import android.view.*;
import android.widget.FrameLayout;
import java.util.HashSet;

/** SDK tests for XML cursors, typed parcels and pointer resolution through a view tree. */
public final class PointerIconsTest {
  private static final Resources resources = Resources.getSystem();
  private static final ContextWrapper context = new ContextWrapper(null) {
    @Override public Resources getResources() { return resources; }
  };
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("pointer icon " + checks);
    ++checks;
  }
  private static int id(String name) {
    int result = resources.getIdentifier(name, "drawable", "android");
    check(result != 0);
    return result;
  }
  private static PointerIcon system(int type) {
    return PointerIcon.getSystemIcon(context, type);
  }
  private static PointerIcon parcel(PointerIcon original) {
    Parcel p = Parcel.obtain();
    try {
      p.writeTypedObject(original, 0);
      p.writeInt(67);
      p.setDataPosition(0);
      PointerIcon icon = p.readTypedObject(PointerIcon.CREATOR);
      check(icon != null && p.readInt() == 67 && p.dataAvail() == 0);
      return icon;
    } finally {
      p.recycle();
    }
  }
  private static void invalid(Runnable call) {
    try {
      call.run();
      throw new AssertionError("invalid cursor accepted");
    } catch (IllegalArgumentException expected) {
      ++checks;
    }
  }
  private static void icons() {
    var found = new HashSet<PointerIcon>();
    for (int type = PointerIcon.TYPE_ARROW; type <= PointerIcon.TYPE_GRABBING; ++type) {
      if (type == 1005) continue;
      PointerIcon icon = system(type);
      check(icon.describeContents() == 0 && found.add(icon));
      check(icon == system(type));
      PointerIcon copy = parcel(icon);
      check(copy.equals(icon) && copy.hashCode() == icon.hashCode());
    }
    check(found.size() == 21);
    check(system(PointerIcon.TYPE_DEFAULT) == system(PointerIcon.TYPE_ARROW));
    check(parcel(system(PointerIcon.TYPE_NULL)).equals(system(PointerIcon.TYPE_NULL)));
    check(system(Integer.MAX_VALUE) == system(PointerIcon.TYPE_DEFAULT));
    check(system(PointerIcon.TYPE_HANDWRITING) != null);
    var pixels = Bitmap.createBitmap(16, 12, Bitmap.Config.ARGB_8888);
    var first = PointerIcon.create(pixels, 15.75f, 11.25f);
    var second = PointerIcon.create(pixels, 15.75f, 11.25f);
    check(first.equals(second) && first.hashCode() == second.hashCode());
    check(!first.equals(PointerIcon.create(pixels, 15.75f, 11.5f)));
    check(!first.equals(parcel(first)));
    check(!first.equals(null));
    check(PointerIcon.create(pixels, -0f, 0).equals(PointerIcon.create(pixels, 0, -0f)));
    for (float x : new float[]{Float.NaN, Float.NEGATIVE_INFINITY, Float.POSITIVE_INFINITY, -0.01f, 16}) {
      invalid(() -> PointerIcon.create(pixels, x, 1));
      invalid(() -> PointerIcon.create(pixels, 1, x));
    }
    invalid(() -> PointerIcon.create(null, 0, 0));
    invalid(() -> PointerIcon.getSystemIcon(null, PointerIcon.TYPE_DEFAULT));
    invalid(() -> PointerIcon.load(null, 42));
    invalid(() -> PointerIcon.load(resources, id("btn_default")));
    for (String name : new String[]{"pointer_arrow_icon", "pointer_hand_large_icon", "pointer_wait_icon",
        "pointer_zoom_out_icon", "pointer_spot_hover_icon", "pointer_nodrop_icon"}) {
      PointerIcon loaded = PointerIcon.load(resources, id(name));
      check(!loaded.equals(system(PointerIcon.TYPE_NULL)));
      check(parcel(loaded).describeContents() == 0);
    }
  }

  private static MotionEvent motion(float x, float y) {
    var pp = new MotionEvent.PointerProperties[2];
    var coords = new MotionEvent.PointerCoords[2];
    for (int i = 0; i < 2; ++i) {
      pp[i] = new MotionEvent.PointerProperties();
      pp[i].id = 3 + i;
      pp[i].toolType = MotionEvent.TOOL_TYPE_MOUSE;
      coords[i] = new MotionEvent.PointerCoords();
      coords[i].x = i == 0 ? 2 : x - 1;
      coords[i].y = i == 0 ? 2 : y + 1;
    }
    var e = MotionEvent.obtain(1, 9, MotionEvent.ACTION_HOVER_MOVE, 2, pp, coords, 0, 0, 1, 1, 0, 0,
        InputDevice.SOURCE_MOUSE, 0);
    coords[1].x = x;
    coords[1].y = y;
    e.addBatch(12, coords, 0);
    return e;
  }
  private static void hierarchy() {
    var root = new FrameLayout(context);
    root.layout(0, 0, 98, 90);
    root.scrollTo(5, 7);
    var backdrop = new View(context);
    root.addView(backdrop);
    backdrop.layout(0, 0, 103, 97);
    var panel = new FrameLayout(context);
    root.addView(panel);
    panel.layout(15, 17, 65, 57);
    panel.setTranslationX(.5f);
    panel.setTranslationY(.25f);
    panel.scrollTo(3, 4);
    PointerIcon arrow = system(PointerIcon.TYPE_ARROW), hand = system(PointerIcon.TYPE_HAND);
    PointerIcon copy = system(PointerIcon.TYPE_COPY), text = system(PointerIcon.TYPE_TEXT);
    backdrop.setPointerIcon(copy);
    root.setPointerIcon(arrow);
    panel.setPointerIcon(hand);
    class Target extends View {
      boolean remove, fail;
      Target() { super(context); }
      @Override public PointerIcon onResolvePointerIcon(MotionEvent e, int index) {
        check(index == 1 && e.getPointerId(index) == 4);
        check(e.getX(1) == e.getRawX(1) - 15 && e.getY(1) == e.getRawY(1) - 15);
        check(e.getHistorySize() == 1 && e.getHistoricalX(1, 0) == e.getX(1) - 1);
        check(e.getHistoricalY(1, 0) == e.getY(1) + 1);
        e.offsetLocation(60, 70);
        if (fail) throw new IllegalStateException("expected");
        if (remove) panel.removeView(this);
        return super.onResolvePointerIcon(e, index);
      }
    }
    var target = new Target();
    panel.addView(target);
    target.layout(6, 9, 24, 22);
    target.setTranslationX(1.5f);
    target.setTranslationY(-.25f);
    target.setPointerIcon(text);
    for (int x = 12; x < 42; ++x) {
      for (int y = 12; y < 34; ++y) {
        var e = motion(x, y);
        boolean over = x >= 15 && x < 33 && y >= 15 && y < 28;
        check(root.onResolvePointerIcon(e, 1) == (over ? text : hand));
        check(root.onResolvePointerIcon(e, 0) == copy);
        check(e.getX(1) == x && e.getY(1) == y && e.getHistoricalX(1, 0) == x - 1);
        e.recycle();
      }
    }
    MotionEvent e = motion(17, 19);
    target.setPointerIcon(null);
    check(root.onResolvePointerIcon(e, 1) == hand);
    panel.setPointerIcon(null);
    check(root.onResolvePointerIcon(e, 1) == arrow);
    panel.setVisibility(View.INVISIBLE);
    check(root.onResolvePointerIcon(e, 1) == copy);
    panel.setVisibility(View.VISIBLE);
    target.setPointerIcon(system(PointerIcon.TYPE_NULL));
    check(root.onResolvePointerIcon(e, 1) == system(PointerIcon.TYPE_NULL));
    target.fail = true;
    try {
      root.onResolvePointerIcon(e, 1);
      throw new AssertionError();
    } catch (IllegalStateException expected) {
      check(e.getX(1) == 17 && e.getY(1) == 19);
    }
    target.fail = false;
    target.remove = true;
    check(root.onResolvePointerIcon(e, 1) == target.getPointerIcon());
    check(root.onResolvePointerIcon(e, 1) == arrow);
    e.recycle();
  }
  public static void main(String[] args) {
    icons();
    hierarchy();
    System.out.println("CASES pointer icons " + checks);
  }
}
