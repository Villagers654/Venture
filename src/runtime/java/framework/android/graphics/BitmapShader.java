package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.NoninvertibleTransformException;
import java.util.Objects;

public class BitmapShader extends Shader {
  public static final int FILTER_MODE_DEFAULT = 0;
  public static final int FILTER_MODE_NEAREST = 1;
  public static final int FILTER_MODE_LINEAR = 2;
  private final Bitmap bitmap;
  private final TileMode tileX, tileY;
  private final int left, top, width, height;
  private int filterMode = FILTER_MODE_DEFAULT;
  private int maxAnisotropy;

  public BitmapShader(Bitmap bitmap, TileMode tileX, TileMode tileY) {
    this(bitmap, tileX, tileY, null);
  }
  BitmapShader(Bitmap bitmap, TileMode tileX, TileMode tileY, Rect subset) {
    if (bitmap == null) throw new IllegalArgumentException("Bitmap must be non-null");
    this.bitmap = bitmap;
    left = subset == null ? 0 : subset.left;
    top = subset == null ? 0 : subset.top;
    width = subset == null ? bitmap.getWidth() : subset.width();
    height = subset == null ? bitmap.getHeight() : subset.height();
    this.tileX = Objects.requireNonNull(tileX);
    this.tileY = Objects.requireNonNull(tileY);
  }
  // An adaptive icon owns its layer raster and replaces this shader
  // whenever it redraws that raster. Its fixed filter and clamp modes
  // let the canvas reuse sampled tiles for the same transform.
  public static BitmapShader ventureIconLayer(Bitmap image) {
    return new BitmapShader(image, TileMode.CLAMP, TileMode.CLAMP) {
      @Override boolean cacheable() { return true; }
    };
  }
  public int getFilterMode() { return filterMode; }
  public void setFilterMode(int mode) {
    if (filterMode == mode) return;
    filterMode = mode;
    maxAnisotropy = 0;
  }
  public int getMaxAnisotropy() { return maxAnisotropy; }
  public void setMaxAnisotropy(int max) {
    if (max > 0) {
      maxAnisotropy = max;
      filterMode = FILTER_MODE_DEFAULT;
    }
  }
  @Override Sampler sampler(AffineTransform device, boolean linear, int color) throws NoninvertibleTransformException {
    device.translate(left, top);
    var m = device.createInverse();
    Bitmap.PixelReader reader = bitmap.reader();
    boolean interpolate = filterMode == FILTER_MODE_LINEAR || maxAnisotropy > 0
        || filterMode == FILTER_MODE_DEFAULT && linear;
    int tint = bitmap.getConfig() == Bitmap.Config.ALPHA_8 ? color & 0xffffff : 0;
    return new Sampler() {
      private int[] columns;
      @Override public int color(double x, double y) {
        double u = m.getScaleX() * x + m.getShearX() * y + m.getTranslateX();
        double v = m.getShearY() * x + m.getScaleY() * y + m.getTranslateY();
        int argb = interpolate ? filtered(reader, u - .5, v - .5)
            : sample(reader, nearest(u, width, tileX), nearest(v, height, tileY));
        return argb | tint;
      }

      // Without shear, tiling only depends on one axis at a time.
      @Override public void shade(int[] out, int offset, int stride, int x, int y, int w, int h) {
        if (m.getShearX() != 0 || m.getShearY() != 0 || h < 2) {
          Sampler.super.shade(out, offset, stride, x, y, w, h);
          return;
        }
        int n = interpolate ? 3 * w : w;
        if (columns == null || columns.length < n) columns = new int[n];
        for (int i = 0; i < w; ++i) {
          double u = (x + i + .5) * m.getScaleX() + m.getTranslateX();
          if (!interpolate) {
            columns[i] = tile(nearest(u, width, tileX), width, tileX);
          } else {
            double start = Math.floor(u - .5);
            columns[i] = tile(start, width, tileX);
            columns[w + i] = tile(start + 1, width, tileX);
            columns[2 * w + i] = (int) ((u - .5 - start) * 256 + .5);
          }
        }
        for (int j = 0; j < h; ++j, offset += stride) {
          double v = (y + j + .5) * m.getScaleY() + m.getTranslateY();
          if (!interpolate) {
            int row = tile(nearest(v, height, tileY), height, tileY);
            for (int i = 0; i < w; ++i) out[offset + i] = pixel(reader, columns[i], row) | tint;
          } else {
            double start = Math.floor(v - .5);
            int dy = (int) ((v - .5 - start) * 256 + .5);
            int row = tile(start, height, tileY), next = tile(start + 1, height, tileY);
            for (int i = 0; i < w; ++i) {
              int a = columns[i], b = columns[w + i], dx = columns[2 * w + i];
              int p = pixel(reader, a, row);
              if ((dx | dy) != 0)
                p = mix(p, pixel(reader, b, row), pixel(reader, a, next), pixel(reader, b, next), dx, dy);
              out[offset + i] = p | tint;
            }
          }
        }
      }
    };
  }

  // Resolve nearest-neighbor ties toward the preceding texel. At an
  // exact repeat boundary the new period starts at the first texel.
  private static double nearest(double v, int n, TileMode mode) {
    double i = Math.floor(v);
    if (i != v || v == 0) return i;
    if ((mode == TileMode.REPEAT && v % n == 0) || (mode == TileMode.DECAL && v == n)) return i;
    return i - 1;
  }

  private static int tile(double i, int length, TileMode mode) {
    if (i >= 0 && i < length) return (int) i;
    return switch (mode) {
      case DECAL -> -1;
      case CLAMP -> i < 0 ? 0 : length - 1;
      case REPEAT -> Math.floorMod((long) i, length);
      case MIRROR -> {
        long j = Math.floorMod((long) i, 2L * length);
        yield (int) (j < length ? j : 2L * length - 1 - j);
      }
    };
  }
  private int sample(Bitmap.PixelReader reader, double u, double v) {
    return pixel(reader, tile(u, width, tileX), tile(v, height, tileY));
  }
  private int pixel(Bitmap.PixelReader reader, int x, int y) {
    return (x | y) < 0 ? 0 : reader.read(left + x, top + y);
  }

  // Tile each tap independently. Weight premultiplied values so transparent
  // texels and DECAL edges cannot leak hidden RGB into the visible color.
  private int filtered(Bitmap.PixelReader reader, double u, double v) {
    double x = Math.floor(u), y = Math.floor(v);
    int dx = (int) ((u - x) * 256 + .5), dy = (int) ((v - y) * 256 + .5);
    int a = sample(reader, x, y);
    if ((dx | dy) == 0) return a;
    int b = sample(reader, x + 1, y), c = sample(reader, x, y + 1), d = sample(reader, x + 1, y + 1);
    return mix(a, b, c, d, dx, dy);
  }
  private static int mix(int a, int b, int c, int d, int dx, int dy) {
    if ((a & b & c & d) >>> 24 == 255) {
      int wa = (256 - dx) * (256 - dy), wb = dx * (256 - dy), wc = (256 - dx) * dy, wd = dx * dy;
      int result = 0xff000000;
      for (int shift = 0; shift <= 16; shift += 8) {
        int sum = (a >> shift & 255) * wa + (b >> shift & 255) * wb
            + (c >> shift & 255) * wc + (d >> shift & 255) * wd;
        result |= ((sum + 32768) >> 16) << shift;
      }
      return result;
    }
    long wa = (a >>> 24) * (256 - dx) * (256 - dy), wb = (b >>> 24) * dx * (256 - dy);
    long wc = (c >>> 24) * (256 - dx) * dy, wd = (d >>> 24) * dx * dy;
    long w = wa + wb + wc + wd;
    int result = (int) ((w + 32768) >> 16) << 24;
    if (result == 0) return 0;
    for (int shift = 0; shift <= 16; shift += 8) {
      long sum = (a >> shift & 255) * wa + (b >> shift & 255) * wb
          + (c >> shift & 255) * wc + (d >> shift & 255) * wd;
      result |= (int) ((sum + w / 2) / w) << shift;
    }
    return result;
  }
}
