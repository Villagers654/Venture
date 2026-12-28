import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.BlendModeColorFilter;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;

/** Straight-color reference for bitmap tints, including two separate alpha roundings. */
public final class BitmapTintTest {
  private static int checks;
  private static int tint(int pixel, int opacity, int color, int dst) {
    int coverage = ((pixel >>> 24) * opacity + 127) / 255;
    int alpha = (coverage * (color >>> 24) + 127) / 255;
    if (alpha == 0) return dst;
    int under = (255 - alpha) * (dst >>> 24);
    int over = 255 * alpha;
    int weight = under + over;
    int result = (weight + 127) / 255 << 24;
    for (int shift = 0; shift <= 16; shift += 8) {
      int channel = (dst >> shift & 255) * under + (color >> shift & 255) * over;
      result |= (channel + weight / 2) / weight << shift;
    }
    return result;
  }

  private static void pixel(int actual, int expected) {
    if (actual != expected)
      throw new AssertionError("bitmap tint " + checks + " expected " + Integer.toHexString(expected)
          + " got " + Integer.toHexString(actual));
    ++checks;
  }

  private static void variants(Bitmap source, boolean scale, boolean clip, int filter) {
    int factor = scale ? 3 : 1;
    int w = 16 * factor + 8, h = 16 * factor + 7;
    var target = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(target);
    if (clip) canvas.clipRect(6, 3, w - 3, h - 6);
    int[] before = new int[w * h], actual = new int[w * h];
    for (int i = 0; i < before.length; ++i) before[i] = i * 0x71acf31b;
    var paint = new Paint();
    paint.setFilterBitmap(false);
    var dst = new Rect(4, 2, w - 4, h - 5);
    for (int opacity : new int[]{0, 1, 53, 128, 254, 255}) {
      for (int color : new int[]{0x008effba, 0x014387ef, 0x7fb2742c, 0xfea31327, 0xff60e21a}) {
        if (filter > 1 && color >>> 24 != 255) continue;
        target.setPixels(before, 0, w, 0, 0, w, h);
        paint.setAlpha(opacity);
        paint.setColorFilter(switch (filter) {
          case 0 -> new BlendModeColorFilter(color, BlendMode.SRC_IN);
          case 1 -> new PorterDuffColorFilter(color, PorterDuff.Mode.SRC_IN);
          case 2 -> new BlendModeColorFilter(color, BlendMode.SRC_ATOP);
          default -> new PorterDuffColorFilter(color, PorterDuff.Mode.SRC_ATOP);
        });
        if (scale) canvas.drawBitmap(source, null, dst, paint);
        else canvas.drawBitmap(source, dst.left, dst.top, paint);
        target.getPixels(actual, 0, w, 0, 0, w, h);
        for (int y = 0; y < h; ++y) {
          for (int x = 0; x < w; ++x) {
            int at = y * w + x, expected = before[at];
            if (dst.contains(x, y) && (!clip || x >= 6 && y >= 3 && x < w - 3 && y < h - 6)) {
              int src = source.getPixel((x - dst.left) / factor, (y - dst.top) / factor);
              expected = tint(src, opacity, color, expected);
            }
            pixel(actual[at], expected);
          }
        }
      }
    }
  }

  public static void main(String[] args) {
    Bitmap source = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
    for (int i = 0; i < 256; ++i)
      source.setPixel(i % 16, i / 16, i << 24 | (i * 0x0987cdef & 0xffffff));
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) variants(source, (j & 1) != 0, (j & 2) != 0, i);
    System.out.println("CASES bitmap tints " + checks);
  }
}
