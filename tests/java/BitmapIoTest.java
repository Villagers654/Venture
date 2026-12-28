import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ReadOnlyBufferException;
import java.util.Random;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

public final class BitmapIoTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }

  private static final class Input extends ByteArrayInputStream {
    boolean closed;
    Input(byte[] data) { super(data); }
    @Override public void close() { closed = true; }
  }

  private static void checkBounds(Bitmap source, Bitmap.CompressFormat format) {
    var bytes = new ByteArrayOutputStream();
    check(source.compress(format, 90, bytes), "encode " + format);
    byte[] data = bytes.toByteArray();
    var in = new Input(data);
    var options = new BitmapFactory.Options();
    options.inSampleSize = 3;
    options.inJustDecodeBounds = true;
    check(BitmapFactory.decodeStream(in, null, options) == null, "bounds return no bitmap");
    check(options.outWidth == 257 && options.outHeight == 193, "original dimensions for " + format);
    check(!in.closed, "keep caller's stream open for " + format);
    check(in.available() > data.length / 2, "skip pixel data for " + format);

    byte[] unknown = new byte[32];
    check(BitmapFactory.decodeByteArray(unknown, 0, unknown.length, options) == null
        && options.outWidth == -1 && options.outHeight == -1, "clear stale bounds for unknown data");

    options.inJustDecodeBounds = false;
    var sampled = BitmapFactory.decodeByteArray(data, 0, data.length, options);
    check(sampled.getWidth() == 85 && sampled.getHeight() == 64, "sampled dimensions for " + format);
    check(options.outWidth == 257 && options.outHeight == 193, "report unscaled size for " + format);
    if (format == Bitmap.CompressFormat.PNG) {
      var decoded = BitmapFactory.decodeStream(new ByteArrayInputStream(data));
      check(decoded.getPixel(76, 33) == source.getPixel(76, 33), "lossless PNG round trip");
    }
  }

  // Hold the first read or write until an independent canvas has drawn a frame.
  private static void drawOnWorker(ExecutorService worker) {
    var draw = worker.submit(() -> {
      var target = Bitmap.createBitmap(2, 2, Bitmap.Config.ARGB_8888);
      new Canvas(target).drawColor(0xff123456);
      return target.getPixel(1, 1);
    });
    try {
      check(draw.get(10, TimeUnit.SECONDS) == 0xff123456, "independent draw color");
    } catch (Exception e) {
      throw new AssertionError("Drawing blocked during image I/O", e);
    }
  }

  private static void checkDrawingDuringIo(Bitmap source) {
    try (var worker = Executors.newSingleThreadExecutor()) {
      var output = new ByteArrayOutputStream() {
        boolean drew;
        @Override public void write(byte[] b, int off, int len) {
          if (!drew) drawOnWorker(worker);
          drew = true;
          super.write(b, off, len);
        }
      };
      check(source.compress(Bitmap.CompressFormat.PNG, 90, output) && output.drew, "draw during PNG save");
      var input = new ByteArrayInputStream(output.toByteArray()) {
        boolean drew;
        @Override public int read(byte[] b, int off, int len) {
          if (!drew) drawOnWorker(worker);
          drew = true;
          return super.read(b, off, len);
        }
      };
      check(BitmapFactory.decodeStream(input) != null && input.drew, "draw during PNG load");
    }
  }

  private static void checkLateRecycle() throws Exception {
    Bitmap[] images;
    try (var worker = Executors.newSingleThreadExecutor()) {
      images = worker.submit(() -> {
        var result = new Bitmap[100];
        for (int i = 0; i < result.length; ++i) {
          var bitmap = Bitmap.createBitmap(17, 13, Bitmap.Config.ARGB_8888);
          bitmap.setDensity(320);
          new Canvas(bitmap).drawColor(0xff001100 + i);
          result[i] = bitmap;
        }
        return result;
      }).get(10, TimeUnit.SECONDS);
    }
    // The producer is gone. A different thread can still draw and recycle.
    var target = Bitmap.createBitmap(17, 13, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(target);
    for (int i = 0; i < images.length; ++i) {
      var bitmap = images[i];
      canvas.drawBitmap(bitmap, 0, 0, null);
      check(target.getPixel(10, 8) == 0xff001100 + i, "pixels after producer exit");
      bitmap.recycle();
      bitmap.recycle();
      check(bitmap.isRecycled() && bitmap.getWidth() == 17 && bitmap.getHeight() == 13
          && bitmap.getDensity() == 320, "metadata after recycle");
      try {
        canvas.drawBitmap(bitmap, 0, 0, null);
        throw new AssertionError("Drew a recycled bitmap");
      } catch (IllegalStateException expected) {
        // A new drawing operation cannot use the released pixels.
      }
    }
  }

  private static void checkPackedPixels() {
    for (int type : new int[]{java.awt.image.BufferedImage.TYPE_INT_ARGB,
                             java.awt.image.BufferedImage.TYPE_INT_RGB,
                             java.awt.image.BufferedImage.TYPE_INT_ARGB_PRE,
                             java.awt.image.BufferedImage.TYPE_INT_BGR}) {
      var parent = new java.awt.image.BufferedImage(37, 19, type);
      var view = parent.getSubimage(3, 5, 23, 11);
      var bitmap = new Bitmap(view);
      var random = new Random(type);
      for (int y = 0; y < 11; ++y)
        for (int x = 0; x < 23; ++x) {
          parent.setRGB(x + 3, y + 5, random.nextInt());
          check(bitmap.getPixel(x, y) == view.getRGB(x, y), "subimage color and alpha");
          int color = random.nextInt();
          bitmap.setPixel(x, y, color);
          parent.setRGB(0, 0, color);
          check(parent.getRGB(x + 3, y + 5) == parent.getRGB(0, 0), "subimage pixel write");
        }
    }
  }

  private static int straight(int c, int a) {
    return a == 0 ? c : Math.min(255, (c * 255 + a / 2) / a);
  }

  private static void checkTransfers(boolean direct, ByteOrder order) {
    // Each channel sees every value at every alpha. Leave padding around
    // both the image and buffer, with a deliberately unaligned position.
    var parent = new java.awt.image.BufferedImage(263, 261, java.awt.image.BufferedImage.TYPE_INT_ARGB);
    var bitmap = new Bitmap(parent.getSubimage(3, 2, 256, 256));
    int size = 256 * 256 * 4;
    var storage = direct ? ByteBuffer.allocateDirect(size + 8) : ByteBuffer.allocate(size + 8);
    storage.order(order).put(2, (byte) 99).put(size + 3, (byte) 42).position(3);
    var expected = ByteBuffer.allocate(size);
    var source = ByteBuffer.allocate(size);
    for (int a = 0; a < 256; ++a) {
      for (int r = 0; r < 256; ++r) {
        int g = 255 - r, b = (r + 117) & 255;
        bitmap.setPixel(r, a, (a << 24) | (r << 16) | (g << 8) | b);
        expected.put((byte) (r * a / 255)).put((byte) (g * a / 255)).put((byte) (b * a / 255)).put((byte) a);
        source.put((byte) r).put((byte) g).put((byte) b).put((byte) a);
      }
    }
    bitmap.copyPixelsToBuffer(storage);
    check(storage.position() == size + 3 && storage.order() == order && storage.get(2) == 99
        && storage.get(size + 3) == 42, "export range and order");
    check(storage.slice(3, size).equals(expected.flip()), "premultiplied RGBA bytes");
    storage.position(3).put(source.flip()).position(3);
    var input = storage.asReadOnlyBuffer().order(order);
    bitmap.copyPixelsFromBuffer(input);
    check(input.position() == size + 3 && input.order() == order
        && input.slice(3, size).equals(source.rewind()), "source is unchanged except for position");
    for (int a = 0; a < 256; ++a) {
      for (int r = 0; r < 256; ++r) {
        int argb = (a << 24) | (straight(r, a) << 16) | (straight(255 - r, a) << 8)
            | straight((r + 117) & 255, a);
        check(parent.getRGB(r + 3, a + 2) == argb, "straight color and clamping");
      }
    }
    check(parent.getRGB(2, 8) == 0 && parent.getRGB(259, 8) == 0, "subimage padding");
    try {
      bitmap.copyPixelsToBuffer(input.position(3));
      throw new AssertionError("wrote read-only buffer");
    } catch (ReadOnlyBufferException expectedFailure) {
      check(input.position() == 3, "read-only destination position");
    }
    storage.limit(size + 2);
    try {
      bitmap.copyPixelsFromBuffer(storage);
      throw new AssertionError("accepted short input");
    } catch (RuntimeException expectedFailure) {
      check(storage.position() == 3, "short source position");
    }
  }

  private static void checkConfigs() {
    Bitmap.Config[] configs = {Bitmap.Config.ALPHA_8, Bitmap.Config.RGB_565, Bitmap.Config.ARGB_4444,
        Bitmap.Config.ARGB_8888, Bitmap.Config.RGBA_F16, Bitmap.Config.RGBA_1010102};
    int[] units = {1, 2, 4, 4, 8, 4};
    int[] formats = {0x1906, 0x1907, 0x1908, 0x1908, 0x881a, 0x8059};
    int[] types = {0x1401, 0x8363, 0x1401, 0x1401, 0x140b, 0x8368};
    for (int i = 0; i < configs.length; ++i) {
      var b = Bitmap.createBitmap(5, 3, configs[i]);
      var config = configs[i] == Bitmap.Config.ARGB_4444 ? Bitmap.Config.ARGB_8888 : configs[i];
      int size = 15 * units[i];
      check(b.getConfig() == config && b.getRowBytes() == 5 * units[i]
          && b.getByteCount() == size && b.getAllocationByteCount() == size, "layout " + config);
      check(android.opengl.GLUtils.getInternalFormat(b) == formats[i]
          && android.opengl.GLUtils.getType(b) == types[i], "GL layout " + config);
      b.setDensity(240);
      b.eraseColor(0xff123456);
      b.setPixel(4, 2, 0xffffffff);
      var bytes = ByteBuffer.allocate(size);
      b.copyPixelsToBuffer(bytes);
      var twin = Bitmap.createBitmap(5, 3, config);
      twin.copyPixelsFromBuffer(bytes.rewind());
      check(b.sameAs(twin), "same format round trip " + config);
      var immutable = b.copy(config, false);
      check(!immutable.isMutable() && immutable.sameAs(b), "immutable pixels " + config);
      var parcel = android.os.Parcel.obtain();
      try {
        immutable.writeToParcel(parcel, 0);
        parcel.setDataPosition(0);
        var restored = Bitmap.CREATOR.createFromParcel(parcel);
        check(restored.sameAs(immutable) && !restored.isMutable() && restored.getDensity() == 240,
            "config and bytes survive Parcel " + config);
      } finally { parcel.recycle(); }
      var part = Bitmap.createBitmap(b, 2, 1, 3, 2);
      check(part.getConfig() == config && part.getPixel(2, 1) == b.getPixel(4, 2), "crop " + config);
      var scaled = Bitmap.createScaledBitmap(b, 3, 3, true);
      check(scaled.getConfig() == config && scaled.getByteCount() == 9 * units[i], "scale " + config);
      var matrix = new android.graphics.Matrix();
      matrix.setRotate(90);
      var rotated = Bitmap.createBitmap(b, 0, 0, 5, 3, matrix, false);
      check(rotated.getConfig() == config && rotated.getWidth() == 3 && rotated.getHeight() == 5,
          "quarter turn " + config);
      matrix.setRotate(45);
      var tilted = Bitmap.createBitmap(b, 0, 0, 5, 3, matrix, true);
      check(tilted.getConfig() == (config == Bitmap.Config.RGBA_F16 ? config : Bitmap.Config.ARGB_8888),
          "transparent corners " + config);
      b.recycle();
      check(b.getByteCount() == 0 && b.getAllocationByteCount() == 0, "released bytes");
    }

    var mask = Bitmap.createBitmap(5, 3, Bitmap.Config.ALPHA_8);
    var paint = new android.graphics.Paint();
    paint.setColor(0x80ff0000);
    new Canvas(mask).drawRect(1, 1, 4, 3, paint);
    check(mask.getPixel(1, 1) == 0x80000000 && mask.getPixel(0, 1) == 0, "mask coverage");
    check(!mask.compress(Bitmap.CompressFormat.PNG, 100, new ByteArrayOutputStream()), "mask compression");
    for (var order : new ByteOrder[]{ByteOrder.BIG_ENDIAN, ByteOrder.LITTLE_ENDIAN}) {
      var backing = ByteBuffer.allocateDirect(24).order(order);
      backing.put(3, (byte) 7).put(19, (byte) 9);
      var words = backing.asIntBuffer().position(1).limit(5);
      mask.copyPixelsToBuffer(words);
      check(words.position() == 4 && backing.get(3) == 7 && backing.get(19) == 9, "partial final word");
      for (int i = 0; i < 15; ++i)
        check((backing.get(4 + i) & 255) == (i / 5 > 0 && i % 5 >= 1 && i % 5 <= 3 ? 128 : 0), "mask byte");
      var other = Bitmap.createBitmap(5, 3, Bitmap.Config.ALPHA_8);
      var input = words.position(1).asReadOnlyBuffer();
      other.copyPixelsFromBuffer(input);
      check(other.sameAs(mask) && input.position() == 4, "partial input");
      try {
        mask.copyPixelsToBuffer(words.limit(4));
        throw new AssertionError("short mask buffer");
      } catch (RuntimeException expected) { check(words.position() == 1, "no partial export"); }
    }
    var dest = Bitmap.createBitmap(5, 3, Bitmap.Config.ARGB_8888);
    dest.eraseColor(0xff334455);
    var alpha = dest.extractAlpha();
    check(alpha.getConfig() == Bitmap.Config.ALPHA_8 && alpha.getPixel(0, 0) == 0xff000000,
        "mask does not retain original color");
    paint.setColor(0xff114477);
    var canvas = new Canvas(dest);
    canvas.drawBitmap(alpha, 0, 0, paint);
    check(dest.getPixel(0, 0) == 0xff114477, "paint gives a mask its color");
    alpha.setPixel(0, 0, 0);
    dest.eraseColor(0xffffffff);
    canvas.drawBitmap(alpha, 0, 0, paint);
    check(dest.getPixel(0, 0) == 0xffffffff && dest.getPixel(1, 0) == 0xff114477, "reuse sees changed alpha");

    var rgb = Bitmap.createBitmap(1, 1, Bitmap.Config.RGB_565);
    rgb.setHasAlpha(true);
    check(!rgb.hasAlpha() && rgb.getPixel(0, 0) == 0xff000000, "opaque black");
    rgb.eraseColor(0xff123456);
    var shorts = java.nio.ShortBuffer.allocate(4);
    rgb.copyPixelsToBuffer(shorts);
    check(shorts.get(0) == 0x11aa && rgb.getPixel(0, 0) == 0xff103452, "565 quantization");
    dest.eraseColor(0x80ff0000);
    check(dest.copy(Bitmap.Config.RGB_565, true).getPixel(0, 0) == 0xff840000, "composite onto black");

    var wide = Bitmap.createBitmap(1, 1, Bitmap.Config.RGBA_F16);
    wide.setPixel(0, 0, 0x80ffffff);
    wide.copyPixelsToBuffer(shorts.clear());
    for (int i = 0; i < 4; ++i) check(shorts.get(i) == 0x3804, "premultiplied half-float");
    short[] hdr = {0x4000, (short) 0xbc00, 0x3800, 0x3c00};
    wide.copyPixelsFromBuffer(java.nio.ShortBuffer.wrap(hdr));
    check(wide.getPixel(0, 0) == 0xffff0080, "sRGB projection");
    wide.copy(Bitmap.Config.RGBA_F16, false).copyPixelsToBuffer(shorts.clear());
    check(java.util.Arrays.equals(shorts.array(), hdr), "copy preserves half-floats outside sRGB");
  }

  public static void main(String[] args) throws Exception {
    checkConfigs();
    checkPackedPixels();
    for (var order : new ByteOrder[]{ByteOrder.BIG_ENDIAN, ByteOrder.LITTLE_ENDIAN}) {
      checkTransfers(false, order);
      checkTransfers(true, order);
    }
    checkLateRecycle();
    int[] pixels = new Random(37).ints(257 * 193).map(color -> color | 0xff000000).toArray();
    var source = Bitmap.createBitmap(pixels, 257, 193, Bitmap.Config.ARGB_8888);
    checkBounds(source, Bitmap.CompressFormat.PNG);
    checkBounds(source, Bitmap.CompressFormat.JPEG);
    checkDrawingDuringIo(source);
    source.setDensity(320);
    var scaled = Bitmap.createScaledBitmap(source, 7, 11, true);
    source.recycle();
    check(scaled.getWidth() == 7 && scaled.getHeight() == 11 && scaled.getDensity() == 320,
        "scaled copy retains dimensions and density");
    try {
      Bitmap.createScaledBitmap(source, 7, 11, false);
      throw new AssertionError("Scaled a recycled bitmap");
    } catch (IllegalArgumentException expected) {
      // Android rejects a recycled source before copying.
    }
  }
}
