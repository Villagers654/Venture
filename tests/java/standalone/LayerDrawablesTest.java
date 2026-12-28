import android.content.res.ColorStateList;
import android.graphics.*;
import android.graphics.drawable.*;
import android.graphics.drawable.shapes.RectShape;
import android.view.Gravity;

public class LayerDrawablesTest {
  private static final int RED = 0xffee2211, BLUE = 0xff023399, GREEN = 0xff88dd44, WHITE = 0xffffffff;
  private static final int LTR = 0, RTL = 1;
  private static int checks;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("drawable check " + checks);
    ++checks;
  }
  private static void pixel(Bitmap image, int x, int y, int expected) {
    if (image.getPixel(x, y) != expected)
      throw new AssertionError("at " + x + "," + y + " got " + Integer.toHexString(image.getPixel(x, y))
          + " expected " + Integer.toHexString(expected));
    ++checks;
  }
  private static Bitmap image(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }
  private static void bounds(Drawable child, int l, int t, int r, int b) {
    Rect actual = child.getBounds();
    if (!actual.equals(new Rect(l, t, r, b)))
      throw new AssertionError("bounds " + actual.left + " " + actual.top + " " + actual.right + " " + actual.bottom);
    ++checks;
  }

  private static void levels() {
    int w = 81, h = 27;
    Bitmap image = image(w, h);
    Canvas c = new Canvas(image);
    for (int direction : new int[]{LTR, RTL}) {
      for (int axes : new int[]{ClipDrawable.HORIZONTAL, ClipDrawable.VERTICAL, 3}) {
        Drawable background = new ColorDrawable(BLUE);
        ClipDrawable track = new ClipDrawable(new ColorDrawable(RED), Gravity.START | Gravity.BOTTOM, axes);
        LayerDrawable stack = new LayerDrawable(new Drawable[]{background, track});
        stack.setId(0, android.R.id.background);
        stack.setId(1, android.R.id.progress);
        stack.setLayoutDirection(direction);
        stack.setLayerInsetRelative(1, 3, 2, 8, 4);
        stack.setBounds(2, 1, w - 3, h - 2);
        boolean rtl = direction == RTL;
        int left = 2 + (rtl ? 8 : 3), right = w - 3 - (rtl ? 3 : 8);
        int top = 3, bottom = h - 6;
        bounds(track, left, top, right, bottom);
        bounds(track.getDrawable(), left, top, right, bottom);
        check(stack.findDrawableByLayerId(android.R.id.progress) == track);
        for (int level : new int[]{0, 1, 20, 333, 500, 1666, 2500, 2501, 3333, 4999, 5000, 5001, 7000, 9999, 10000}) {
          track.setLevel(level);
          check(track.getDrawable().getLevel() == level && background.getLevel() == 0);
          image.eraseColor(0);
          stack.draw(c);
          check(c.getSaveCount() == 1);
          int width = right - left, height = bottom - top;
          if ((axes & ClipDrawable.HORIZONTAL) != 0) width = (width * level + 9999) / 10000;
          if ((axes & ClipDrawable.VERTICAL) != 0) height = (height * level + 9999) / 10000;
          int x0 = rtl ? right - width : left;
          for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            boolean red = x >= x0 && x < x0 + width && y >= bottom - height && y < bottom;
            pixel(image, x, y, red ? RED : stack.getBounds().contains(x, y) ? BLUE : 0);
          }
        }
        stack.setLevel(7200);
        check(track.getLevel() == 7200 && background.getLevel() == 7200);
        check(track.getOpacity() == PixelFormat.TRANSLUCENT);
        track.setLevel(0);
        check(track.getOpacity() == PixelFormat.TRANSPARENT);
      }
    }
  }

  private static void transforms() {
    // Compare the fast color case against a custom drawable that must
    // receive draw() and therefore goes through the actual canvas clip.
    Bitmap first = image(48, 43), second = image(48, 43);
    Canvas direct = new Canvas(first), ordinary = new Canvas(second);
    int[] draws = {0};
    var one = new ClipDrawable(new ColorDrawable(RED), Gravity.RIGHT, ClipDrawable.HORIZONTAL);
    var other = new ClipDrawable(new ColorDrawable(RED) {
      @Override public void draw(Canvas c) {
        ++draws[0];
        super.draw(c);
      }
    }, Gravity.RIGHT, ClipDrawable.HORIZONTAL);
    one.setBounds(4, 7, 36, 32);
    other.setBounds(one.getBounds());
    for (int k = 0; k < 64; ++k) {
      int level = k * 139 + 300;
      one.setLevel(level);
      other.setLevel(level);
      first.eraseColor(0);
      second.eraseColor(0);
      for (Canvas c : new Canvas[]{direct, ordinary}) {
        int save = c.save();
        c.clipRect(5, 3, 43, 41);
        switch (k % 8) {
          case 1 -> c.translate(-2, 5);
          case 2 -> c.translate(2.5f, .5f);
          case 3 -> c.translate(1.75f, 3.25f);
          case 4 -> c.rotate(10, 22, 17);
          case 5 -> c.scale(.8f, 1.25f);
          case 6 -> c.scale(-1, 1, 24, 20);
          case 7 -> c.skew(.2f, .03f);
        }
        (c == direct ? one : other).draw(c);
        c.restoreToCount(save);
      }
      check(first.sameAs(second));
    }
    check(draws[0] == 64);
  }

  private static void layout() {
    ShapeDrawable base = new ShapeDrawable();
    base.setPadding(4, 3, 5, 7);
    ShapeDrawable child = new ShapeDrawable();
    child.setIntrinsicWidth(20);
    child.setIntrinsicHeight(8);
    child.setPadding(2, 1, 7, 3);
    LayerDrawable stack = new LayerDrawable(new Drawable[]{base, child});
    stack.setLayerInset(1, 2, 3, 4, 8);
    stack.setBounds(5, 3, 85, 43);
    bounds(base, 5, 3, 85, 43);
    bounds(child, 11, 9, 76, 28);
    check(stack.getIntrinsicWidth() == 35 && stack.getIntrinsicHeight() == 29);
    Rect padding = new Rect();
    check(stack.getPadding(padding) && padding.equals(new Rect(6, 4, 12, 10)));
    stack.setPaddingMode(LayerDrawable.PADDING_MODE_STACK);
    check(stack.getPadding(padding) && padding.equals(new Rect(4, 3, 7, 7)));
    bounds(child, 7, 6, 81, 35);
    stack.setLayerGravity(1, Gravity.END | Gravity.BOTTOM);
    bounds(child, 61, 27, 81, 35);
    stack.setLayerSize(1, 17, 9);
    stack.setLayerInsetStart(1, 10);
    bounds(child, 64, 26, 81, 35);
    stack.setLayoutDirection(RTL);
    bounds(child, 7, 26, 24, 35);
    stack.setPaddingRelative(3, 5, 8, 7);
    check(stack.getPadding(padding) && padding.equals(new Rect(8, 5, 3, 7)));
    stack.setLayerGravity(1, Gravity.START | Gravity.TOP);
    bounds(child, 58, 6, 75, 15);
    check(stack.getIntrinsicWidth() == 29 && stack.getIntrinsicHeight() == 20);
    stack.setId(0, 29);
    stack.setId(1, 29);
    check(stack.findIndexByLayerId(29) == 0 && stack.findDrawableByLayerId(29) == child);
    check(!stack.setDrawableByLayerId(42, child));
    ColorDrawable later = new ColorDrawable(GREEN);
    check(stack.setDrawableByLayerId(29, later));
    check(base.getCallback() == null && stack.getDrawable(0) == later && later.getCallback() == stack);
    check(stack.addLayer(null) == 2 && stack.getNumberOfLayers() == 3);
    check(stack.getDrawable(2) == null);
    LayerDrawable copy = (LayerDrawable) stack.getConstantState().newDrawable();
    check(copy.getId(1) == 29 && copy.getLayerGravity(1) == stack.getLayerGravity(1));
    check(copy.getDrawable(0) != later && copy.getDrawable(0).getCallback() == copy);
    check(copy.getDrawable(1) != child && copy.getLayerInsetStart(1) == 10);
    copy.setLayerWidth(1, 44);
    check(stack.getLayerWidth(1) == 17);
  }

  private static void wrappers() {
    ShapeDrawable base = new ShapeDrawable();
    base.setIntrinsicWidth(14);
    base.setIntrinsicHeight(20);
    base.setPadding(2, 1, 4, 1);
    InsetDrawable inset = new InsetDrawable(base, .25f, 0f, .25f, .5f);
    check(inset.getIntrinsicWidth() == 28 && inset.getIntrinsicHeight() == 40);
    inset.setBounds(2, 3, 42, 33);
    bounds(base, 12, 3, 32, 18);
    Rect padding = new Rect();
    check(inset.getPadding(padding) && padding.equals(new Rect(12, 1, 14, 16)));
    check(inset.getOpticalInsets().equals(Insets.of(10, 0, 10, 15)));
    ScaleDrawable scaled = new ScaleDrawable(inset, Gravity.END | Gravity.TOP, 1, .5f);
    scaled.setBounds(2, 3, 82, 43);
    scaled.setLevel(5000);
    bounds(inset, 42, 3, 82, 33);
    bounds(base, 52, 3, 72, 18);
    scaled.setLayoutDirection(RTL);
    bounds(inset, 2, 3, 42, 33);
    scaled.setDrawable(new ColorDrawable(RED));
    check(inset.getCallback() == null);
    bounds(scaled.getDrawable(), 2, 3, 42, 33);

    RotateDrawable rotate = new RotateDrawable();
    rotate.setDrawable(new ColorDrawable(RED));
    rotate.setBounds(4, 3, 12, 7);
    rotate.setLevel(2500);
    Bitmap target = image(16, 10);
    Canvas c = new Canvas(target);
    rotate.draw(c);
    for (int y = 0; y < 10; ++y) for (int x = 0; x < 16; ++x)
      pixel(target, x, y, x >= 6 && x < 10 && y >= 1 && y < 9 ? RED : 0);
    check(c.getSaveCount() == 1 && rotate.getDrawable().getLevel() == 2500);
    rotate.setFromDegrees(-180);
    rotate.setToDegrees(180);
    rotate.setPivotXRelative(false);
    rotate.setPivotX(4);
    RotateDrawable copy = (RotateDrawable) rotate.getConstantState().newDrawable();
    check(copy.getFromDegrees() == -180 && !copy.isPivotXRelative() && copy.getPivotX() == 4);
    check(copy.getDrawable() != rotate.getDrawable());
  }

  private static final class Events implements Drawable.Callback {
    Drawable last;
    Runnable pending;
    int invalidations;
    long time;
    public void invalidateDrawable(Drawable d) { last = d; ++invalidations; }
    public void scheduleDrawable(Drawable d, Runnable task, long when) {
      last = d;
      pending = task;
      time = when;
    }
    public void unscheduleDrawable(Drawable d, Runnable task) {
      last = d;
      if (pending == task) pending = null;
    }
  }

  private static void tints() {
    Bitmap image = image(20, 10);
    Canvas c = new Canvas(image);
    int pressed = android.R.attr.state_pressed;
    var tint = new ColorStateList(new int[][]{{pressed}, {}}, new int[]{RED, BLUE});
    var filter = new BlendModeColorFilter(GREEN, BlendMode.SRC_IN);
    ColorDrawable solid = new ColorDrawable(WHITE);
    ClipDrawable clip = new ClipDrawable(solid, Gravity.LEFT, ClipDrawable.HORIZONTAL);
    LayerDrawable layers = new LayerDrawable(new Drawable[]{clip});
    layers.setBounds(0, 0, 20, 10);
    layers.setLevel(10000);
    Events tracker = new Events();
    layers.setCallback(tracker);
    layers.setTintList(tint);
    check(layers.isStateful() && tracker.last == layers);
    layers.draw(c);
    pixel(image, 5, 5, BLUE);
    check(layers.setState(new int[]{pressed}));
    layers.draw(c);
    pixel(image, 5, 5, RED);
    check(solid.getColorFilter() == null);
    layers.setColorFilter(filter);
    layers.draw(c);
    pixel(image, 5, 5, GREEN);
    layers.clearColorFilter();
    layers.setTintBlendMode(BlendMode.DST);
    layers.draw(c);
    pixel(image, 5, 5, WHITE);
    layers.setTintMode(PorterDuff.Mode.SRC_IN);
    layers.draw(c);
    pixel(image, 5, 5, RED);
    check(layers.setVisible(false, false) && !solid.isVisible());
    check(layers.setVisible(true, false) && solid.isVisible());
    Runnable frame = () -> {};
    solid.scheduleSelf(frame, 154);
    check(tracker.last == layers && tracker.pending == frame && tracker.time == 154);
    solid.unscheduleSelf(frame);
    check(tracker.last == layers && tracker.pending == null);
    layers.setDrawable(0, null);
    int before = tracker.invalidations;
    solid.invalidateSelf();
    check(tracker.invalidations == before && clip.getCallback() == null);

    Bitmap icon = image(2, 1);
    icon.setPixel(0, 0, BLUE);
    icon.setPixel(1, 0, RED);
    BitmapDrawable d = new BitmapDrawable(null, icon);
    d.setBounds(0, 0, 12, 9);
    d.setGravity(Gravity.END | Gravity.TOP);
    d.setAutoMirrored(true);
    image.eraseColor(0);
    d.draw(c);
    pixel(image, 10, 0, BLUE);
    pixel(image, 11, 0, RED);
    d.setLayoutDirection(RTL);
    d.draw(c);
    pixel(image, 0, 0, RED);
    pixel(image, 1, 0, BLUE);
    d.setTint(GREEN);
    d.draw(c);
    pixel(image, 0, 0, GREEN);
    check(d.getPaint().getColorFilter() == null && c.getSaveCount() == 1);
    BitmapDrawable copy = (BitmapDrawable) d.getConstantState().newDrawable();
    check(copy.getBitmap() == icon && copy.getPaint() != d.getPaint() && copy.isAutoMirrored());

    ShapeDrawable shape = new ShapeDrawable(new RectShape()) {
      @Override protected void onDraw(android.graphics.drawable.shapes.Shape s, Canvas canvas, Paint p) {
        throw new IllegalArgumentException("custom draw");
      }
    };
    shape.setBounds(2, 3, 5, 9);
    shape.setAlpha(99);
    shape.setTint(RED);
    try {
      shape.draw(c);
      throw new AssertionError("draw did not throw");
    } catch (IllegalArgumentException expected) {
      check(c.getSaveCount() == 1 && shape.getPaint().getAlpha() == 255 && shape.getColorFilter() == null);
    }
  }

  public static void main(String[] args) {
    levels();
    transforms();
    layout();
    wrappers();
    tints();
    System.out.println("CASES drawable checks " + checks);
  }
}
