import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.NinePatchDrawable;
import android.util.Xml;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.StringReader;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.zip.CRC32;

/** Compiled PNG grids, including bands which touch the edge of the bitmap. */
public final class NinePatchesTest {
  private static int checks;
  private static void check(boolean b) {
    if (!b) throw new AssertionError("nine-patch " + checks);
    ++checks;
  }
  private static Bitmap image(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }
  private static byte[] png(Bitmap bitmap) {
    var bytes = new ByteArrayOutputStream();
    check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, bytes));
    return bytes.toByteArray();
  }
  private static void chunk(DataOutputStream output, String name, byte[] data) throws Exception {
    var crc = new CRC32();
    crc.update(name.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
    crc.update(data);
    output.writeInt(data.length);
    output.writeBytes(name);
    output.write(data);
    output.writeInt((int) crc.getValue());
  }
  private static byte[] artwork(Bitmap bitmap, int[] x, int[] y, int[] colors) throws Exception {
    return artwork(png(bitmap), x, y, colors);
  }
  private static byte[] artwork(byte[] base, int[] x, int[] y, int[] colors) throws Exception {
    var bytes = new ByteArrayOutputStream();
    var output = new DataOutputStream(bytes);
    output.write(base, 0, 33);
    chunk(output, "npOl", ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN)
        .putInt(1).putInt(2).putInt(1).putInt(0).putFloat(1.25f).putInt(204).array());
    chunk(output, "npLb", ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN)
        .putInt(2).putInt(0).putInt(1).putInt(1).array());
    var grid = ByteBuffer.allocate(32 + 4 * (x.length + y.length + colors.length));
    grid.put((byte) 0).put((byte) x.length).put((byte) y.length).put((byte) colors.length);
    grid.position(12);
    grid.putInt(1).putInt(2).putInt(3).putInt(0);
    grid.position(32);
    for (int[] array : new int[][]{x, y, colors})
      for (int value : array) grid.putInt(value);
    chunk(output, "npTc", grid.array());
    output.write(base, 33, base.length - 33);
    return bytes.toByteArray();
  }
  private static final int[] COLORS = {0, 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00,
      0xff00ffff, 0xffff00ff, 0xff202020, 0xffffffff};
  private static int color(int x, int y, int width, int height) {
    int column = x < 1 ? 0 : x < width - 2 ? 1 : 2;
    int row = y < 2 ? 0 : y < height - 1 ? 1 : 2;
    return COLORS[row * 3 + column];
  }
  private static Bitmap sample() {
    Bitmap result = image(5, 5);
    for (int y = 0; y < 5; y++)
      for (int x = 0; x < 5; x++) result.setPixel(x, y, color(x, y, 5, 5));
    return result;
  }
  static byte[] picture() throws Exception {
    return artwork(sample(), new int[]{1, 3}, new int[]{2, 4}, COLORS);
  }

  private static void drawing() throws Exception {
    byte[] bytes = picture();
    Rect padding = new Rect();
    Bitmap source = BitmapFactory.decodeStream(new ByteArrayInputStream(bytes), padding, null);
    check(padding.equals(new Rect(1, 3, 2, 0)));
    byte[] data = source.getNinePatchChunk();
    check(NinePatch.isNinePatchChunk(data));
    check(!NinePatch.isNinePatchChunk(null) && !NinePatch.isNinePatchChunk(new byte[31]));
    NinePatch patch = new NinePatch(source, data, "test");
    check(patch.getBitmap() == source && patch.getName().equals("test"));
    check(patch.getWidth() == 5 && patch.getHeight() == 5);
    check(patch.getDensity() == source.getDensity() && patch.hasAlpha());
    Paint p = new Paint();
    patch.setPaint(p);
    check(patch.getPaint() == p);
    for (int height : new int[]{3, 4, 5, 9, 23}) {
      for (int width : new int[]{3, 4, 5, 6, 19, 40}) {
        Bitmap target = image(width + 2, height + 4);
        Canvas canvas = new Canvas(target);
        canvas.setDensity(source.getDensity());
        Rect r = new Rect(1, 2, width + 1, height + 2);
        Region transparent = patch.getTransparentRegion(r);
        check(transparent != null && transparent.getBounds().equals(new Rect(1, 2, 2, 4)));
        for (int mode = 0; mode < 5; mode++) {
          int before = canvas.getSaveCount();
          target.eraseColor(0);
          switch (mode) {
            case 0 -> patch.draw(canvas, r);
            case 1 -> patch.draw(canvas, r, p);
            case 2 -> patch.draw(canvas, new RectF(r));
            case 3 -> canvas.drawPatch(patch, r, null);
            case 4 -> canvas.drawPatch(patch, new RectF(r), p);
          }
          check(canvas.getSaveCount() == before);
          for (int y = 0; y < target.getHeight(); y++)
            for (int x = 0; x < target.getWidth(); x++)
              check(target.getPixel(x, y) == (r.contains(x, y) ? color(x - 1, y - 2, width, height) : 0));
        }
      }
    }
    // At three pixels only the borders remain. Below that size the fixed
    // regions share the available space, without negative or crossed spans.
    var small = image(4, 4);
    patch.draw(new Canvas(small), new Rect(1, 1, 3, 3));
    check(small.getPixel(1, 1) == 0 && small.getPixel(2, 1) == COLORS[2]);
    check(small.getPixel(1, 2) == COLORS[6] && small.getPixel(2, 2) == COLORS[8]);
  }

  private static void edges() throws Exception {
    var bitmap = image(5, 5);
    for (int y = 0; y < 5; y++)
      for (int x = 0; x < 5; x++) bitmap.setPixel(x, y, COLORS[x < 1 ? 1 : x < 3 ? 2 : x < 4 ? 3 : 4]);
    byte[] bytes = artwork(bitmap, new int[]{0, 1, 3, 4}, new int[]{0, 5},
        new int[]{COLORS[1], COLORS[2], COLORS[3], COLORS[4]});
    Bitmap source = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
    NinePatch patch = new NinePatch(source, source.getNinePatchChunk());
    Bitmap target = image(15, 9);
    patch.draw(new Canvas(target), new Rect(0, 0, 15, 9));
    for (int y = 0; y < 9; ++y)
      for (int x = 0; x < 15; ++x)
        check(target.getPixel(x, y) == COLORS[x < 6 ? 1 : x < 8 ? 2 : x < 14 ? 3 : 4]);
    check(patch.getTransparentRegion(new Rect(0, 0, 15, 9)) == null);
    byte[] plain = png(bitmap);
    Bitmap ordinary = BitmapFactory.decodeByteArray(plain, 0, plain.length);
    check(bitmap.sameAs(ordinary) && ordinary.getNinePatchChunk() == null);
    // A non-grid PNG remains usable even if an optional chunk is inconsistent.
    byte[] invalid = artwork(bitmap, new int[]{2, 1}, new int[]{0, 5}, new int[]{1, 1, 1});
    Bitmap decoded = BitmapFactory.decodeByteArray(invalid, 0, invalid.length);
    check(bitmap.sameAs(decoded) && decoded.getNinePatchChunk() == null);
  }

  private static void neutralColors() throws Exception {
    for (boolean alpha : new boolean[]{false, true}) {
      var bytes = new ByteArrayOutputStream();
      var png = new DataOutputStream(bytes);
      png.writeLong(0x89504e470d0a1a0aL);
      chunk(png, "IHDR", ByteBuffer.allocate(13).putInt(5).putInt(5)
          .put((byte) 8).put((byte) (alpha ? 4 : 0)).array());
      var data = new ByteArrayOutputStream();
      try (var z = new java.util.zip.DeflaterOutputStream(data)) {
        for (int y = 0; y < 5; ++y) {
          z.write(0);
          for (int x = 0; x < 5; ++x) {
            z.write(27);
            if (alpha) z.write(201);
          }
        }
      }
      chunk(png, "IDAT", data.toByteArray());
      chunk(png, "IEND", new byte[0]);
      byte[] file = artwork(bytes.toByteArray(), new int[]{0, 5}, new int[]{0, 5}, new int[]{1});
      Bitmap decoded = BitmapFactory.decodeByteArray(file, 0, file.length);
      check(decoded.getPixel(2, 2) == (alpha ? 0xc91b1b1b : 0xff1b1b1b));
    }
  }

  private static void properties() throws Exception {
    byte[] bytes = picture();
    Bitmap b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
    b.setDensity(160);
    var first = new NinePatchDrawable(b, b.getNinePatchChunk(), new Rect(1, 3, 2, 0), "art");
    first.setBounds(0, 0, 18, 14);
    check(first.getIntrinsicWidth() == 5 && first.getIntrinsicHeight() == 5);
    Rect padding = new Rect();
    check(first.getPadding(padding) && padding.equals(new Rect(1, 3, 2, 0)));
    check(first.getOpticalInsets().equals(Insets.of(2, 0, 1, 1)));
    var outline = new Outline();
    first.getOutline(outline);
    check(outline.getRect(padding) && padding.equals(new Rect(1, 2, 17, 14)));
    check(outline.getRadius() == 1.25f && Math.abs(outline.getAlpha() - .8f) < .0001f);
    var clone = (NinePatchDrawable) first.getConstantState().newDrawable();
    check(clone.getPaint() != first.getPaint() && clone.getBounds().isEmpty());
    clone.setAlpha(42);
    clone.setTargetDensity(320);
    clone.setAutoMirrored(true);
    clone.setLayoutDirection(android.view.View.LAYOUT_DIRECTION_RTL);
    check(clone.getIntrinsicWidth() == 10 && clone.getIntrinsicHeight() == 10);
    check(clone.getPadding(padding) && padding.equals(new Rect(4, 6, 2, 0)));
    check(clone.getOpticalInsets().equals(Insets.of(2, 0, 4, 2)));
    check(first.getAlpha() == 255 && first.getIntrinsicWidth() == 5 && !first.isAutoMirrored());
    Bitmap target = image(18, 14);
    Canvas canvas = new Canvas(target);
    first.setFilterBitmap(false);
    first.setDither(false);
    first.setTint(0xffff00ff);
    first.draw(canvas);
    check(target.getPixel(8, 8) == 0xffff00ff && target.getPixel(0, 0) == 0);
    check(first.getPaint().getColorFilter() == null);
    target.eraseColor(0);
    first.setAutoMirrored(true);
    first.setLayoutDirection(android.view.View.LAYOUT_DIRECTION_RTL);
    first.draw(canvas);
    check(target.getPixel(0, 0) == 0xffff00ff && target.getPixel(17, 0) == 0);
  }

  private static void ranges() throws Exception {
    byte[] src = picture();
    byte[] bytes = new byte[src.length + 37];
    System.arraycopy(src, 0, bytes, 15, src.length);
    Drawable patch = Drawable.createFromStream(new ByteArrayInputStream(src), "in memory");
    check(patch instanceof NinePatchDrawable && patch.getIntrinsicWidth() == 5);
    Drawable raw = Drawable.createFromStream(new ByteArrayInputStream(png(sample())), "plain.9.png");
    check(raw instanceof BitmapDrawable);
    var opts = new BitmapFactory.Options();
    opts.inJustDecodeBounds = true;
    check(BitmapFactory.decodeByteArray(bytes, 15, src.length, opts) == null && opts.outWidth == 5 && opts.outHeight == 5);
    check(BitmapFactory.decodeByteArray(bytes, 15, 7, opts) == null && opts.outWidth == -1 && opts.outHeight == -1);
    opts.inJustDecodeBounds = false;
    Bitmap bitmap = BitmapFactory.decodeByteArray(bytes, 15, src.length, opts);
    check(NinePatch.isNinePatchChunk(bitmap.getNinePatchChunk()) && bitmap.sameAs(sample()));
    java.util.Arrays.fill(bytes, (byte) 0);
    check(bitmap.sameAs(sample()));
    try {
      BitmapFactory.decodeByteArray(bytes, 15, Integer.MAX_VALUE, null);
      throw new AssertionError("invalid slice");
    } catch (ArrayIndexOutOfBoundsException expected) { ++checks; }
    var target = image(11, 13);
    var canvas = new Canvas(target);
    var drawable = new BitmapDrawable(null, bitmap);
    drawable.setFilterBitmap(false);
    drawable.setBounds(1, 2, 10, 11);
    drawable.setGravity(android.view.Gravity.CENTER);
    drawable.draw(canvas);
    check(target.getPixel(5, 6) == COLORS[4] && target.getPixel(9, 10) == 0);
    drawable.setGravity(android.view.Gravity.FILL);
    drawable.draw(canvas);
    check(target.getPixel(9, 10) == COLORS[8] && drawable.getBounds().equals(new Rect(1, 2, 10, 11)));
  }

  private static void densities() throws Exception {
    byte[] bytes = picture();
    var options = new BitmapFactory.Options();
    options.inDensity = 160;
    options.inTargetDensity = 320;
    options.inScaled = false;
    Rect padding = new Rect();
    Bitmap b = BitmapFactory.decodeStream(new ByteArrayInputStream(bytes), padding, options);
    check(b.getWidth() == 10 && b.getHeight() == 10 && b.getDensity() == 320);
    check(options.outWidth == 10 && options.outHeight == 10);
    check(padding.equals(new Rect(2, 6, 4, 0)));
    var grid = ByteBuffer.wrap(b.getNinePatchChunk()).order(ByteOrder.nativeOrder());
    check(grid.getInt(32) == 2 && grid.getInt(36) == 6 && grid.getInt(40) == 4 && grid.getInt(44) == 8);
    var d = new NinePatchDrawable(b, b.getNinePatchChunk(), padding, null);
    check(d.getOpticalInsets().equals(Insets.of(4, 0, 2, 2)));
    var outline = new Outline();
    d.setBounds(0, 0, 10, 10);
    d.getOutline(outline);
    var rect = new Rect();
    check(outline.getRect(rect) && rect.equals(new Rect(2, 4, 8, 10)) && outline.getRadius() == 2.5f);
    for (int y = 0; y < 10; ++y)
      for (int x = 0; x < 10; ++x) check(b.getPixel(x, y) == color(x / 2, y / 2, 5, 5));

    options.inScreenDensity = 160;
    b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
    check(b.getDensity() == 160 && b.getWidth() == 5);
    options = new BitmapFactory.Options();
    options.inSampleSize = 2;
    byte[] big = artwork(image(10, 12), new int[]{1, 2}, new int[]{0, 12}, new int[]{1, 1, 1});
    b = BitmapFactory.decodeByteArray(big, 0, big.length, options);
    new NinePatch(b, b.getNinePatchChunk());
    grid = ByteBuffer.wrap(b.getNinePatchChunk()).order(ByteOrder.nativeOrder());
    check(b.getWidth() == 5 && b.getHeight() == 6 && grid.getInt(32) == 1 && grid.getInt(36) == 2);
    check(grid.getInt(40) == 0 && grid.getInt(44) == 6);
    // With fewer pixels than runs, compact the grid and its color table.
    b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
    check(b.getWidth() == 2 && NinePatch.isNinePatchChunk(b.getNinePatchChunk()));
    grid = ByteBuffer.wrap(b.getNinePatchChunk()).order(ByteOrder.nativeOrder());
    check(grid.getInt(32) == 0 && grid.getInt(36) == 1 && grid.getInt(40) == 1 && grid.getInt(44) == 2);
    check(grid.get(3) == 4 && grid.capacity() == 64);
    options.inSampleSize = 5;
    b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
    var tiny = new NinePatch(b, b.getNinePatchChunk());
    var target = image(12, 13);
    tiny.draw(new Canvas(target), new Rect(0, 0, 12, 13));
    check(target.getPixel(11, 12) == COLORS[4]);

    var value = new android.util.TypedValue();
    value.density = 160;
    options = new BitmapFactory.Options();
    options.inTargetDensity = 320;
    Drawable direct = Drawable.createFromResourceStream(null, value, new ByteArrayInputStream(bytes), null, options);
    check(direct instanceof NinePatchDrawable && direct.getIntrinsicWidth() == 10);
    check(direct.getPadding(padding) && padding.equals(new Rect(2, 6, 4, 0)));
    value.density = android.util.TypedValue.DENSITY_NONE;
    b = BitmapFactory.decodeResourceStream(Resources.getSystem(), value, new ByteArrayInputStream(bytes), padding, null);
    check(b.getWidth() == 5 && b.getDensity() == Bitmap.DENSITY_NONE);
    var r = Resources.getSystem();
    var streams = new Resources(r.getAssets(), r.getDisplayMetrics(), r.getConfiguration()) {
      @Override public java.io.InputStream openRawResource(int id) { return new ByteArrayInputStream(bytes); }
      @Override public void getValue(int id, android.util.TypedValue out, boolean resolve) {
        throw new NotFoundException();
      }
    };
    b = BitmapFactory.decodeResource(streams, 31);
    check(b.getWidth() == 5 && NinePatch.isNinePatchChunk(b.getNinePatchChunk()));
  }

  private static void cachedImages() {
    Resources r = Resources.getSystem();
    for (String name : new String[]{"progressbar_indeterminate1", "btn_switch_to_on_mtrl_00001"}) {
      int id = r.getIdentifier(name, "drawable", "android");
      check(id != 0);
      Bitmap baseline = BitmapFactory.decodeResource(r, id, new BitmapFactory.Options());
      Bitmap first = BitmapFactory.decodeResource(r, id);
      Bitmap second = BitmapFactory.decodeResource(r, id);
      check(first != second && first.sameAs(baseline) && second.sameAs(first));
      check(first.getDensity() == baseline.getDensity());
      byte[] grid = baseline.getNinePatchChunk();
      check(java.util.Arrays.equals(first.getNinePatchChunk(), grid));
      first.eraseColor(0xffff00ff);
      first.setDensity(37);
      check(!first.sameAs(baseline) && second.sameAs(baseline));
      check(java.util.Arrays.equals(first.getNinePatchChunk(), grid));
      second.recycle();
      check(first.getWidth() == baseline.getWidth() && !first.isRecycled());
      check(BitmapFactory.decodeResource(r, id).sameAs(baseline));
    }
  }

  private static void resources() throws Exception {
    Resources r = Resources.getSystem();
    int id = r.getIdentifier("btn_switch_to_on_mtrl_00001", "drawable", "android");
    check(id != 0);
    Bitmap bitmap = BitmapFactory.decodeResource(r, id);
    check(NinePatch.isNinePatchChunk(bitmap.getNinePatchChunk()));
    Drawable d = r.getDrawable(id, null);
    check(d instanceof NinePatchDrawable);
    check(d.getIntrinsicWidth() > 0 && d.getIntrinsicHeight() > 0);
    check(d.getPadding(new Rect()) && !d.getOpticalInsets().equals(Insets.NONE));
    for (String tag : new String[]{"nine-patch", "bitmap"}) {
      var xml = Xml.newPullParser();
      xml.setInput(new StringReader("<" + tag + " xmlns:android='http://schemas.android.com/apk/res/android'"
          + " android:src='@android:drawable/btn_switch_to_on_mtrl_00001' android:alpha='0.5'/>"));
      Drawable nested = Drawable.createFromXml(r, xml);
      check(tag.equals("bitmap") ? nested instanceof BitmapDrawable : nested instanceof NinePatchDrawable);
      check(nested.getAlpha() == 128);
      if (nested instanceof BitmapDrawable image) {
        var mutable = image.getBitmap();
        byte[] grid = mutable.getNinePatchChunk();
        check(NinePatch.isNinePatchChunk(grid));
        mutable.setPixel(0, 0, 0xff112233);
        check(java.util.Arrays.equals(grid, mutable.getNinePatchChunk()));
        grid[0] = -1;
        check(NinePatch.isNinePatchChunk(mutable.getNinePatchChunk()));
        check(bitmap.getPixel(0, 0) != 0xff112233);
      }
    }
  }
  public static void main(String[] args) throws Exception {
    drawing();
    edges();
    neutralColors();
    properties();
    ranges();
    densities();
    cachedImages();
    resources();
    System.out.println("CASES nine-patch " + checks);
  }
}
