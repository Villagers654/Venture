import android.graphics.*;
import java.awt.image.BufferedImage;
import java.util.Random;

/** Host storage details that a client compiled against the Android SDK cannot select. */
public class CanvasStorageTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("storage check " + checks);
    ++checks;
  }

  private static void premultiplied() {
    var image = new BufferedImage(3, 3, BufferedImage.TYPE_INT_ARGB_PRE);
    var dst = new Bitmap(image);
    Canvas c = new Canvas(dst);
    var src = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
    src.setPixel(0, 0, 0xc4c2fb0a);
    var p = new Paint();
    p.setBlendMode(BlendMode.COLOR_DODGE);
    dst.setPixel(1, 2, 0xd39002bb);
    c.drawBitmap(src, 1, 2, p);
    // Skia 144.1. Green is sensitive to an extra round trip through straight RGB.
    int packed = ((int[]) image.getRaster().getDataElements(1, 2, null))[0];
    for (int shift = 0; shift <= 24; shift += 8)
      check(Math.abs((packed >> shift & 255) - (0xf5d784a1 >> shift & 255)) <= 1);

    dst.eraseColor(0x7f010101);
    c.drawColor(0xffffffff, BlendMode.COLOR_DODGE);
    check(dst.getPixel(1, 1) == 0xff808080);
    dst.eraseColor(0x7ffefefe);
    c.drawColor(0xff000000, BlendMode.COLOR_BURN);
    check(dst.getPixel(2, 0) == 0xff7f7f7f);
  }

  private static void crops() {
    var rng = new Random(15701);
    for (int type : new int[]{BufferedImage.TYPE_INT_ARGB, BufferedImage.TYPE_INT_ARGB_PRE,
        BufferedImage.TYPE_INT_RGB, BufferedImage.TYPE_4BYTE_ABGR}) {
      var image = new BufferedImage(31, 27, type);
      var dst = new Bitmap(image.getSubimage(2, 3, 27, 19));
      var c = new Canvas(dst);
      var p = new Paint();
      var source = Bitmap.createBitmap(19, 17, Bitmap.Config.ARGB_8888);
      for (int i = 0; i < 50; ++i) {
        int fill = rng.nextInt() | 0xff000000;
        int copy = rng.nextInt() | 0xff000000;
        int x = rng.nextInt(26) - 8, y = rng.nextInt(23) - 8;
        dst.eraseColor(fill);
        source.eraseColor(copy);
        int save = c.save();
        c.clipOutRect(7, 7, 14, 14);
        c.drawBitmap(source, x, y, p);
        c.restoreToCount(save);
        for (int row = 0; row < 27; ++row) {
          for (int col = 0; col < 31; ++col) {
            int u = col - 2, v = row - 3;
            boolean visible = u >= 0 && v >= 0 && u < 27 && v < 19;
            boolean hole = u >= 7 && u < 14 && v >= 7 && v < 14;
            int expected = type == BufferedImage.TYPE_INT_RGB ? 0xff000000 : 0;
            if (visible) expected = !hole && u >= x && v >= y && u < x + 19 && v < y + 17 ? copy : fill;
            check(image.getRGB(col, row) == expected);
          }
        }
      }
    }
  }

  public static void main(String[] args) {
    premultiplied();
    crops();
    System.out.println("CASES canvas storage checks " + checks);
  }
}
