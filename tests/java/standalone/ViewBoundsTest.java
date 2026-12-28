import android.app.ActivityOptions;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.graphics.Matrix;
import android.graphics.Point;
import android.graphics.Rect;
import android.transition.ChangeBounds;
import android.transition.Fade;
import android.transition.TransitionValues;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;

/** Coordinate conversions for Venture's translated in-process view hierarchy. */
public final class ViewBoundsTest {
  private static int checks;
  private static final Context context = new ContextWrapper(null) {
    @Override public String getPackageName() { return "test.coordinates"; }
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("view coordinates " + checks);
    ++checks;
  }
  private static void at(Matrix m, float x, float y, float u, float v) {
    float[] point = {x, y};
    m.mapPoints(point);
    check(Math.abs(point[0] - u) < .001f && Math.abs(point[1] - v) < .001f);
  }
  private static class Group extends ViewGroup {
    int visits;
    Group() { super(context, null, 0, 0); }
    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {}
    @Override public boolean getChildVisibleRect(View child, Rect r, Point offset) {
      ++visits;
      return super.getChildVisibleRect(child, r, offset);
    }
  }

  private static void edges() {
    class Badge extends View {
      int sizes, oldWidth, oldHeight;
      Badge() { super(context); }
      @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        check(w == getWidth() && h == getHeight());
        ++sizes;
        oldWidth = oldW;
        oldHeight = oldH;
      }
    }
    Badge v = new Badge();
    v.layout(3, 4, 15, 12);
    v.sizes = 0;
    int[] events = {0};
    v.addOnLayoutChangeListener((view, l, t, r, b, ol, ot, or, ob) -> ++events[0]);
    v.setLeft(2);
    check(v.getWidth() == 13 && v.getRight() == 15 && v.oldWidth == 12);
    v.setRight(16);
    v.setTop(1);
    v.setBottom(13);
    check(v.sizes == 4 && v.oldWidth == 14 && v.oldHeight == 11 && v.getHeight() == 12);
    v.setLeftTopRightBottom(14, 2, 28, 14);
    v.setLeftTopRightBottom(14, 2, 28, 14);
    check(v.sizes == 4 && events[0] == 0);
    v.offsetLeftAndRight(1);
    v.offsetTopAndBottom(-1);
    v.setTranslationX(-1.5f);
    v.setTranslationY(2.25f);
    Rect hit = new Rect();
    v.getHitRect(hit);
    check(hit.equals(new Rect(15, 1, 29, 13)));
    at(v.getMatrix(), 2, 4, .5f, 6.25f);
    v.getMatrix().reset();
    at(v.getMatrix(), 2, 4, .5f, 6.25f);
    v.setX(15);
    v.setY(1);
    check(v.getMatrix().isIdentity());
    v.getMatrix().setTranslate(1, 2);
    check(v.getMatrix().isIdentity());
  }

  private static void coordinates() {
    Group root = new Group(), row = new Group();
    View leaf = new View(context);
    root.addView(row);
    row.addView(leaf);
    root.layout(9, 20, 209, 120);
    row.layout(12, 7, 112, 87);
    leaf.layout(3, 11, 33, 31);
    root.scrollTo(4, -2);
    row.scrollTo(1, 3);
    leaf.scrollTo(-2, 6);
    root.setTranslationX(.25f);
    root.setTranslationY(-.5f);
    row.setTranslationX(.5f);
    row.setTranslationY(1);
    leaf.setTranslationX(-.25f);
    leaf.setTranslationY(.75f);

    Matrix m = new Matrix();
    leaf.transformMatrixToGlobal(m);
    at(m, 0, 0, 19.5f, 38.25f);
    leaf.transformMatrixToLocal(m);
    at(m, 1, -5, 1, -5);
    m.setScale(2, 3);
    leaf.transformMatrixToGlobal(m);
    at(m, 0, 0, 39, 114.75f);
    m.setScale(2, 3);
    leaf.transformMatrixToLocal(m);
    at(m, 1, 2, -17.5f, -32.25f);
    // With no ancestor scroll the matrix and window origins agree.
    root.scrollTo(0, 0);
    row.scrollTo(0, 0);
    int[] location = new int[2];
    leaf.getLocationInWindow(location);
    check(location[0] == 25 && location[1] == 39);
    root.offsetLeftAndRight(2);
    root.offsetTopAndBottom(-1);
    leaf.getLocationOnScreen(location);
    check(location[0] == 27 && location[1] == 38);
    m.reset();
    leaf.transformMatrixToGlobal(m);
    at(m, 0, 0, 26.5f, 38.25f);
    root.offsetLeftAndRight(-2);
    root.offsetTopAndBottom(1);
    root.scrollTo(2, -1);
    row.scrollTo(1, 3);

    Rect r = new Rect(-4, 8, 9, 16);
    // Descendant offsets use drawing origins, excluding property translations.
    root.offsetDescendantRectToMyCoords(leaf, r);
    check(r.equals(new Rect(12, 17, 25, 25)));
    root.offsetRectIntoDescendantCoords(leaf, r);
    check(r.equals(new Rect(-4, 8, 9, 16)));
    root.offsetDescendantRectToMyCoords(root, r);
    check(r.equals(new Rect(-4, 8, 9, 16)));
    row.removeView(leaf);
    try {
      root.offsetRectIntoDescendantCoords(leaf, r);
      throw new AssertionError("accepted detached child");
    } catch (IllegalArgumentException expected) {}
    root.addView(leaf);
    m.reset();
    leaf.transformMatrixToGlobal(m);
    at(m, 0, 0, 10, 32.25f);
  }

  private static void clips() {
    Group root = new Group(), row = new Group();
    View child = new View(context);
    root.addView(row);
    row.addView(child);
    root.layout(0, 0, 80, 64);
    row.layout(10, 12, 50, 44);
    child.layout(32, -6, 48, 10);
    Rect r = new Rect(0, 0, 16, 16);
    Point origin = new Point();
    ViewParent parent = child.getParent();
    check(parent.getChildVisibleRect(child, r, origin));
    check(r.equals(new Rect(42, 12, 50, 22)) && origin.equals(42, 6));
    check(root.visits == 1 && row.visits == 1);
    child.scrollTo(-3, 4);
    check(child.getLocalVisibleRect(r) && r.equals(new Rect(-3, 10, 5, 20)));
    child.scrollTo(0, 0);

    root.setClipChildren(false);
    child.setTranslationX(-1.5f);
    child.setTranslationY(.25f);
    r.set(0, 0, 16, 16);
    origin.set(-2, 4);
    check(row.getChildVisibleRect(child, r, origin));
    check(r.equals(new Rect(40, 6, 57, 23)) && origin.equals(39, 10));
    row.setPadding(1, 2, 4, 3);
    r.set(0, 0, 16, 16);
    check(row.getChildVisibleRect(child, r, null) && r.equals(new Rect(40, 14, 46, 23)));
    row.setClipToPadding(false);
    row.setClipBounds(new Rect(35, 0, 37, 10));
    r.set(0, 0, 16, 16);
    check(row.getChildVisibleRect(child, r, null) && r.equals(new Rect(45, 12, 47, 22)));
    row.scrollTo(20, 0);
    r.set(0, 0, 16, 16);
    int before = root.visits;
    check(!row.getChildVisibleRect(child, r, null) && root.visits == before);
    check(!child.getLocalVisibleRect(r));
    row.setClipBounds(null);
    r.set(0, 0, 16, 16);
    check(row.getChildVisibleRect(child, r, null) && r.equals(new Rect(20, 6, 37, 23)));
    check(child.getLocalVisibleRect(r) && r.equals(new Rect(-1, 0, 16, 17)));
    row.removeView(child);
    child.scrollTo(3, -5);
    check(child.getLocalVisibleRect(r) && r.equals(new Rect(3, -5, 19, 11)));
    child.setRight(child.getLeft());
    check(!child.getLocalVisibleRect(r));
  }

  @SuppressWarnings("deprecation")
  private static void transitions() {
    Group root = new Group() {
      @Override public float getX() { return super.getX() + 3.25f; }
      @Override public float getY() { return super.getY() - 1.25f; }
    };
    View icon = new View(context);
    root.addView(icon);
    root.layout(-11, 2, 158, 141);
    icon.layout(4, -3, 24, 17);
    icon.scrollTo(-30, 28);
    icon.setTranslationX(.25f);
    icon.setTranslationY(.75f);
    Matrix m = new Matrix();
    icon.transformMatrixToGlobal(m);
    at(m, 0, 0, -3.5f, -1.5f);
    int[] at = new int[2];
    icon.getLocationOnScreen(at);
    check(at[0] == -3 && at[1] == -1);
    var options = ActivityOptions.makeScaleUpAnimation(icon, 9, -6, 20, 20).toBundle();
    check(options.getInt("android:activity.animStartX") == 6);
    check(options.getInt("android:activity.animStartY") == -7);

    ChangeBounds change = new ChangeBounds();
    change.setReparent(true);
    var start = new TransitionValues(icon);
    change.captureStartValues(start);
    Group target = new Group();
    target.layout(9, -2, 59, 48);
    root.removeView(icon);
    target.addView(icon);
    var end = new TransitionValues(icon);
    change.captureEndValues(end);
    check(start.values.get("android:changeBounds:windowX").equals(-3));
    check(start.values.get("android:changeBounds:windowY").equals(-1));
    check(end.values.get("android:changeBounds:windowX").equals(13));
    check(end.values.get("android:changeBounds:windowY").equals(-4));
    new Fade().captureEndValues(end);
    int[] screen = (int[]) end.values.get("android:visibility:screenLocation");
    check(screen[0] == 13 && screen[1] == -4);
  }

  private static void rounding() {
    View v = new View(context);
    v.layout(0, 0, 1, 1);
    int[] at = new int[2];
    for (float x : new float[] {
        0, Float.MIN_VALUE, Math.nextDown(.5f), .5f, Math.nextUp(.5f), 1.5f,
        Math.nextDown(20.5f), 20.5f, Math.nextUp(20.5f), 8388609, Float.MAX_VALUE,
        Float.POSITIVE_INFINITY, Float.NaN}) {
      v.setTranslationX(x);
      v.setTranslationY(-x);
      v.getLocationInWindow(at);
      check(at[0] == Math.round(x) && at[1] == Math.round(-x));
    }
  }

  private static void fractions() {
    Group root = new Group();
    View icon = new View(context);
    root.addView(icon);
    root.layout(3, 7, 67, 55);
    root.setPadding(1, 2, 3, 4);
    Rect r = new Rect();
    Point offset = new Point();
    Matrix world = new Matrix();
    // Model coordinates in quarter pixels. Visibility rounds edges outward,
    // offsets round to the nearest pixel and matrices retain the fraction.
    for (int i = 0; i < 4096; i++) {
      int l = (i * 17 % 83) - 14, t = (i * 23 % 61) - 9;
      int sx = i % 9 - 4, sy = i % 11 - 5;
      int tx = i % 17 - 8, ty = i % 13 - 6;
      icon.setLeftTopRightBottom(l, t, l + 16, t + 12);
      icon.setTranslationX(tx * .25f);
      icon.setTranslationY(ty * .25f);
      root.scrollTo(sx, sy);
      int x = 4 * (l - sx) + tx, y = 4 * (t - sy) + ty;
      int left = Math.max(1, Math.floorDiv(x, 4)), top = Math.max(2, Math.floorDiv(y, 4));
      int right = Math.min(61, 16 - Math.floorDiv(-x, 4));
      int bottom = Math.min(44, 12 - Math.floorDiv(-y, 4));
      int dx = Math.floorDiv(x + 2, 4), dy = Math.floorDiv(y + 2, 4);
      r.set(0, 0, 16, 12);
      offset.set(-1, 1);
      boolean visible = root.getChildVisibleRect(icon, r, offset);
      check(visible == (left < right && top < bottom));
      if (visible) check(r.left == left && r.top == top && r.right == right && r.bottom == bottom);
      check(offset.equals(dx - 1, dy + 1));
      world.reset();
      icon.transformMatrixToGlobal(world);
      at(world, 0, 0, 3 + x * .25f, 7 + y * .25f);
    }
  }

  public static void main(String[] args) {
    edges();
    coordinates();
    clips();
    transitions();
    rounding();
    fractions();
    System.out.println("CASES view coordinates " + checks);
  }
}
