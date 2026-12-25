import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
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

  public static void main(String[] args) throws Exception {
    checkPackedPixels();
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
