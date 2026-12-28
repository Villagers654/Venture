import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.BitmapDrawable;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;

/** SDK checks for density metadata, sized resources, scaled copies, tiles and gravity. */
public final class BitmapDensityTest {
  private static int checks;
  private static final int[] DPIS = {0, 120, 160, 213, 240, 320, 420, 480, 640};
  private static void check(boolean value) {
    if (!value) throw new AssertionError("bitmap density " + checks);
    ++checks;
  }
  private static int size(int n, int source, int target) {
    if (source == 0 || target == 0) return n;
    return (int) Math.round(n * (double) target / source);
  }
  private static Resources at(int dpi) {
    Resources system = Resources.getSystem();
    var metrics = new DisplayMetrics();
    metrics.setTo(system.getDisplayMetrics());
    var config = new Configuration(system.getConfiguration());
    metrics.densityDpi = config.densityDpi = dpi;
    metrics.density = dpi / 160f;
    return new Resources(system.getAssets(), metrics, config);
  }
  private static void helpers() {
    Bitmap b = Bitmap.createBitmap(25, 31, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(Bitmap.createBitmap(2, 2, Bitmap.Config.ARGB_8888));
    var display = new DisplayMetrics();
    check(b.getDensity() == DisplayMetrics.DENSITY_DEVICE_STABLE);
    check(canvas.getDensity() == b.getDensity() && display.densityDpi == b.getDensity());
    check(new BitmapDrawable(Resources.getSystem(), b).getIntrinsicWidth() == b.getWidth());
    check(new BitmapDrawable(b).getIntrinsicHeight() == b.getHeight());
    var drawable = new BitmapDrawable(null, b);
    for (int source : DPIS) {
      b.setDensity(source);
      for (int dest : DPIS) {
        display.densityDpi = dest;
        canvas.setDensity(dest);
        int w = size(25, source, dest), h = size(31, source, dest);
        check(b.getScaledWidth(dest) == w && b.getScaledHeight(dest) == h);
        check(b.getScaledWidth(display) == w && b.getScaledHeight(display) == h);
        check(b.getScaledWidth(canvas) == w && b.getScaledHeight(canvas) == h);
        int target = dest == 0 ? 160 : dest;
        drawable.setTargetDensity(display);
        check(drawable.getIntrinsicWidth() == size(25, source, target));
        drawable.setTargetDensity(canvas);
        check(drawable.getIntrinsicHeight() == size(31, source, target));
        check(b.getDensity() == source);
      }
    }
    b.setDensity(320);
    drawable.setTargetDensity(160);
    var state = drawable.getConstantState();
    var ordinary = (BitmapDrawable) state.newDrawable();
    var large = (BitmapDrawable) state.newDrawable(at(480));
    check(ordinary.getIntrinsicWidth() == 13 && large.getIntrinsicWidth() == 38);
    check(ordinary.getBitmap() == b && large.getBitmap() == b);
    large.setTargetDensity(240);
    check(drawable.getIntrinsicHeight() == 16 && ordinary.getIntrinsicHeight() == 16);
    check(large.getIntrinsicHeight() == 23);
    b.recycle();
    check(b.getScaledWidth(160) == 13);
  }

  private static void tiles() {
    int red = 0xffff0000, blue = 0xff0000ff;
    Bitmap b = Bitmap.createBitmap(new int[]{red, blue}, 2, 1, Bitmap.Config.ARGB_8888);
    b.setDensity(160);
    var d = new BitmapDrawable(at(320), b);
    d.setFilterBitmap(false);
    d.setGravity(Gravity.RIGHT | Gravity.BOTTOM);
    d.setBounds(1, 2, 12, 7);
    Bitmap target = Bitmap.createBitmap(13, 9, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(target);
    d.draw(canvas);
    check(target.getPixel(7, 6) == 0 && target.getPixel(8, 5) == red && target.getPixel(11, 6) == blue);
    check(target.getPixel(8, 4) == 0);
    d.setBounds(0, 0, 12, 7);
    d.setTileModeXY(Shader.TileMode.REPEAT, Shader.TileMode.CLAMP);
    for (int factor : new int[]{2, 1, 3, 1, 2}) {
      d.setTargetDensity(160 * factor);
      d.draw(canvas);
      for (int i = 0; i < 12; ++i) check(target.getPixel(i, 1) == (i / factor % 2 == 0 ? red : blue));
    }
  }

  private static void scaling() {
    Bitmap b = Bitmap.createBitmap(13, 17, Bitmap.Config.ARGB_8888);
    for (int y = 0; y < 17; ++y)
      for (int x = 0; x < 13; ++x) b.setPixel(x, y, 0xff000000 | (y * 16359 + x * 221418));
    var buffer = new ByteArrayOutputStream();
    check(b.compress(Bitmap.CompressFormat.PNG, 100, buffer));
    byte[] png = buffer.toByteArray();
    for (int source : DPIS) for (int dest : DPIS) {
      for (int k = 0; k < 4; ++k) {
        var o = new BitmapFactory.Options();
        o.inDensity = source;
        o.inTargetDensity = dest;
        o.inScaled = k != 1;
        o.inScreenDensity = k == 2 ? source : 0;
        o.inSampleSize = k == 3 ? 2 : 1;
        boolean changed = source != 0 && dest != 0 && source != dest && k != 1 && k != 2;
        Bitmap loaded = BitmapFactory.decodeByteArray(png, 0, png.length, o);
        int dpi = changed ? dest : source;
        int w = 13 / o.inSampleSize, h = 17 / o.inSampleSize;
        check(loaded.getWidth() == Math.max(1, size(w, source, dpi)));
        check(loaded.getHeight() == Math.max(1, size(h, source, dpi)));
        if (dpi != 0) check(loaded.getDensity() == dpi);
        if (changed) check(o.outWidth == loaded.getWidth() && o.outHeight == loaded.getHeight());
      }
    }
    var noDensity = new TypedValue();
    noDensity.density = TypedValue.DENSITY_NONE;
    var raw = BitmapFactory.decodeResourceStream(at(640), noDensity, new ByteArrayInputStream(png), null, null);
    check(raw.getWidth() == 13 && raw.getDensity() == Bitmap.DENSITY_NONE);
  }

  private static void placement() {
    var paint = new Paint();
    paint.setFilterBitmap(false);
    var filter = new Paint(Paint.FILTER_BITMAP_FLAG);
    int[] colors = {0xff123456, 0xfe112233, 0xffabcdef, 0xff145ad9};
    Bitmap expected = Bitmap.createBitmap(24, 24, Bitmap.Config.ARGB_8888);
    Canvas reference = new Canvas(expected);
    Bitmap actual = Bitmap.createBitmap(24, 24, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(actual);
    var metrics = new DisplayMetrics();
    for (int src : DPIS) {
      metrics.densityDpi = src;
      var mask = Bitmap.createBitmap(metrics, 2, 3, Bitmap.Config.ARGB_8888, false);
      check(mask.getDensity() == src && !mask.hasAlpha() && mask.getPixel(1, 2) == 0xff000000);
      var clear = Bitmap.createBitmap(metrics, 2, 3, Bitmap.Config.ARGB_8888);
      check(clear.getDensity() == src && clear.hasAlpha() && clear.getPixel(1, 2) == 0);
      check(Bitmap.createBitmap(2, 1, Bitmap.Config.ARGB_8888, false).getPixel(1, 0) == 0xff000000);
      var b = Bitmap.createBitmap(metrics, colors, 2, 2, Bitmap.Config.ARGB_8888);
      var flipped = Bitmap.createBitmap(metrics, colors, 2, -2, 2, 2, Bitmap.Config.ARGB_8888);
      check(!b.isMutable() && b.getDensity() == src && b.getPixel(0, 0) == colors[0]);
      check(!flipped.isMutable() && flipped.getDensity() == src && flipped.getPixel(0, 0) == colors[2]);
      for (int dest : DPIS) {
        canvas.setDensity(dest);
        boolean scale = src > 0 && dest > 0 && src != dest;
        float edge = 2 * (scale ? (float) dest / src : 1);
        for (int variant = 0; variant < 3; ++variant) {
          actual.eraseColor(0);
          expected.eraseColor(0);
          if (variant == 0) {
            canvas.drawBitmap(b, 3, 2, paint);
            reference.drawBitmap(b, null, new RectF(3, 2, 3 + edge, 2 + edge), scale ? filter : paint);
          } else if (variant == 1) {
            canvas.drawBitmap(b, null, new Rect(2, 1, 6, 5), paint);
            reference.drawBitmap(b, null, new Rect(2, 1, 6, 5), paint);
          } else {
            Matrix m = new Matrix();
            m.setTranslate(2, 1);
            canvas.drawBitmap(b, m, paint);
            reference.drawBitmap(b, m, paint);
          }
          check(actual.sameAs(expected) && !paint.isFilterBitmap());
        }
      }
    }
  }

  private static void variants() {
    for (int dpi : new int[]{120, 160, 213, 320, 420, 640}) {
      var r = at(dpi);
      for (String name : new String[]{"pointer_all_scroll_large", "pointer_arrow", "pointer_wait_0"}) {
        int id = r.getIdentifier(name, "drawable", "android");
        check(id != 0);
        TypedValue value = new TypedValue();
        r.getValue(id, value, true);
        BitmapDrawable image = (BitmapDrawable) r.getDrawable(id, null);
        var originalResources = Resources.getSystem();
        int old = originalResources.getDisplayMetrics().densityDpi;
        var selected = new TypedValue();
        originalResources.getValueForDensity(id, dpi, selected, true);
        check(value.string.equals(selected.string) && value.density == selected.density);
        var fromParent = (BitmapDrawable) originalResources.getDrawableForDensity(id, dpi);
        check(image.getIntrinsicWidth() == fromParent.getIntrinsicWidth());
        check(image.getIntrinsicHeight() == originalResources.getDrawableForDensity(id, dpi, null).getIntrinsicHeight());
        check(old == originalResources.getDisplayMetrics().densityDpi);
        var raw = new BitmapFactory.Options();
        raw.inScaled = false;
        Bitmap original = BitmapFactory.decodeResource(r, id, raw);
        check(raw.inDensity == value.density && original.getDensity() == value.density);
        Bitmap first = BitmapFactory.decodeResource(r, id);
        Bitmap second = BitmapFactory.decodeResource(r, id);
        Bitmap reference = BitmapFactory.decodeResource(r, id, new BitmapFactory.Options());
        check(first != second && first.sameAs(reference) && second.sameAs(reference));
        check(first.getDensity() == dpi && second.getDensity() == dpi);
        check(first.getWidth() == size(original.getWidth(), value.density, dpi));
        check(first.getHeight() == size(original.getHeight(), value.density, dpi));
        check(first.getWidth() == image.getIntrinsicWidth() && first.getHeight() == image.getIntrinsicHeight());
        first.eraseColor(0xffff00ff);
        first.recycle();
        second.setDensity(17);
        check(reference.sameAs(BitmapFactory.decodeResource(r, id)));
        check(BitmapFactory.decodeResource(r, id).getDensity() == dpi);
      }
    }
  }
  // The vector's internal surface is already in destination pixels.
  // Reuse it on different displays, including the trimmed icon path.
  private static void vectorPixels() throws Exception {
    var xml = android.util.Xml.newPullParser();
    xml.setInput(new java.io.StringReader("""
        <vector xmlns:android="http://schemas.android.com/apk/res/android"
            android:height="32dp" android:width="32dp" android:viewportWidth="32" android:viewportHeight="32">
          <path android:pathData="M8,8h16v16h-16z" android:fillColor="#ffff0000"/>
        </vector>"""));
    var icon = android.graphics.drawable.Drawable.createFromXml(Resources.getSystem(), xml);
    icon.setBounds(3, 5, 35, 37);
    Bitmap screen = Bitmap.createBitmap(72, 72, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(screen);
    for (int run = 0; run < 3; ++run) for (int dpi : DPIS) {
      screen.eraseColor(0);
      canvas.setDensity(dpi);
      icon.draw(canvas);
      for (int y = 0; y < 72; ++y) for (int x = 0; x < 72; ++x) {
        boolean inside = x >= 11 && x < 27 && y >= 13 && y < 29;
        check(screen.getPixel(x, y) == (inside ? 0xffff0000 : 0));
      }
    }
  }
  private static void patchCopies() {
    Resources original = at(320);
    int id = original.getIdentifier("btn_switch_to_on_mtrl_00001", "drawable", "android");
    var patch = (android.graphics.drawable.NinePatchDrawable) original.getDrawable(id, null);
    var saved = patch.getConstantState();
    int width = patch.getIntrinsicWidth(), height = patch.getIntrinsicHeight();
    check(width > 0 && height > 0);
    for (int dpi : new int[]{160, 320, 480, 640}) {
      Resources r = at(dpi);
      var copy = saved.newDrawable(r, null);
      var expected = (android.graphics.drawable.NinePatchDrawable) saved.newDrawable();
      expected.setTargetDensity(dpi);
      check(copy.getIntrinsicWidth() == expected.getIntrinsicWidth());
      check(copy.getIntrinsicHeight() == expected.getIntrinsicHeight());
      Rect x = new Rect(), y = new Rect();
      check(copy.getPadding(x) == expected.getPadding(y) && x.equals(y));
      copy.setAlpha(50);
      check(patch.getAlpha() == 255 && expected.getAlpha() == 255 && copy.getAlpha() == 50);
      check(patch.getIntrinsicWidth() == width && patch.getIntrinsicHeight() == height);
    }
    check(saved.newDrawable(null).getIntrinsicWidth() == width);
  }
  public static void main(String[] args) throws Exception {
    helpers();
    tiles();
    placement();
    scaling();
    variants();
    vectorPixels();
    patchCopies();
    System.out.println("CASES bitmap densities " + checks);
  }
}
