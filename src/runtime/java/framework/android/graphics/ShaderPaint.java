package android.graphics;

import java.awt.PaintContext;
import java.awt.Rectangle;
import java.awt.RenderingHints;
import java.awt.Transparency;
import java.awt.geom.AffineTransform;
import java.awt.geom.Rectangle2D;
import java.awt.image.ColorModel;
import java.awt.image.DataBufferInt;
import java.awt.image.Raster;
import java.awt.image.WritableRaster;
import java.util.ArrayList;

/** Java2D supplies coverage. Evaluate Android shaders at device pixel centers. */
final class ShaderPaint implements java.awt.Paint {
  private static final ColorModel ARGB = ColorModel.getRGBdefault();
  private static final int CACHE_LIMIT = 2 * 1024 * 1024;
  private final Shader shader;
  private final Matrix local;
  private final AffineTransform matrix;
  private final Shader.Sampler sampler;

  ShaderPaint(Paint paint, AffineTransform canvas) {
    shader = paint.getShader();
    local = shader.local();
    matrix = new AffineTransform(canvas);
    sampler = shader.prepare(matrix, paint.isFilterBitmap(), paint.getColor(), local);
  }
  boolean matches(Shader next, AffineTransform canvas) {
    return shader == next && local == next.local() && matrix.equals(canvas);
  }
  boolean opaque() { return sampler != Shader.EMPTY && shader.opaque(); }
  @Override public int getTransparency() {
    return opaque() ? Transparency.OPAQUE : Transparency.TRANSLUCENT;
  }

  // On repeated draws remember the requested tiles, without allocating
  // for empty space inside a stroke or outside a complex clip.
  private record Tile(int x, int y, Raster pixels) {
    boolean matches(int x, int y, int w, int h) {
      return this.x == x && this.y == y && pixels.getWidth() == w && pixels.getHeight() == h;
    }
  }
  private static final int SMALL_MASK = 96 * 96;
  private Rectangle previous;
  private boolean smallMask;
  private byte imageDraws;
  private ArrayList<Tile> tiles;
  private int cachedPixels;
  private int[] rectangle;

  private boolean repeated(int x, int y, int w, int h) {
    if (previous != null && previous.x == x && previous.y == y && previous.width == w && previous.height == h)
      return true;
    if (previous == null) previous = new Rectangle(x, y, w, h);
    else previous.setBounds(x, y, w, h);
    rectangle = null;
    return false;
  }

  // Solid axis-aligned fills can write straight into an ARGB bitmap.
  void fill(int[] target, int offset, int stride, int x, int y, int w, int h) {
    sampler.begin(w, h);
    smallMask = false;
    tiles = null;
    if (!repeated(x, y, w, h) || (long) w * h > CACHE_LIMIT) {
      sampler.shade(target, offset, stride, x, y, w, h);
      return;
    }
    if (rectangle == null) {
      rectangle = new int[w * h];
      sampler.shade(rectangle, 0, w, x, y, w, h);
    }
    if (stride == w) {
      System.arraycopy(rectangle, 0, target, offset, w * h);
    } else {
      for (int row = 0; row < h; ++row, offset += stride)
        System.arraycopy(rectangle, row * w, target, offset, w);
    }
  }

  @Override public PaintContext createContext(ColorModel model, Rectangle bounds, Rectangle2D user,
                                               AffineTransform transform, RenderingHints hints) {
    sampler.begin(bounds.width, bounds.height);
    boolean cache = shader.cacheable();
    if (cache && shader instanceof BitmapShader) {
      // Icon tiles belong to a single layer and transform. Wait for
      // the third use before allocating tiles. A moving zoom creates
      // a new sampler on each frame and needs no bounds history.
      if (tiles == null && ++imageDraws == 3) tiles = new ArrayList<>();
    } else if (cache) {
      // An arc can change its bounds without changing its shader. The
      // gradient belongs to device coordinates, independently of coverage.
      boolean small = (long) bounds.width * bounds.height <= SMALL_MASK;
      boolean reuse = smallMask && small;
      boolean same = repeated(bounds.x, bounds.y, bounds.width, bounds.height);
      smallMask = small;
      if (!same && !reuse) {
        tiles = null;
      } else if (tiles == null) {
        rectangle = null;
        cachedPixels = 0;
        tiles = new ArrayList<>();
      }
    }
    return new PaintContext() {
      private WritableRaster scratch;
      private int index;
      @Override public ColorModel getColorModel() { return ARGB; }
      @Override public void dispose() {}
      @Override public Raster getRaster(int x, int y, int width, int height) {
        int ordinal = index++;
        boolean append = false;
        if (tiles != null) {
          int size = tiles.size();
          if (ordinal < size) {
            Tile tile = tiles.get(ordinal);
            if (tile.matches(x, y, width, height)) return tile.pixels;
            // Small changing masks often reuse a tile in a different
            // position in the sequence. Bound the extra lookup work.
            if (size <= 32) {
              for (int i = 0; i < size; ++i) {
                Tile other = tiles.get(i);
                if (other.matches(x, y, width, height)) return other.pixels;
              }
              append = size < 32;
            }
          } else append = size < 4096;
        }
        if (append && (long) width * height <= CACHE_LIMIT - cachedPixels) {
          var pixels = ARGB.createCompatibleWritableRaster(width, height);
          render(pixels, x, y, width, height);
          tiles.add(new Tile(x, y, pixels));
          cachedPixels += width * height;
          return pixels;
        }
        if (scratch == null || scratch.getWidth() < width || scratch.getHeight() < height)
          scratch = ARGB.createCompatibleWritableRaster(width, height);
        render(scratch, x, y, width, height);
        return scratch;
      }
    };
  }
  private void render(WritableRaster raster, int x, int y, int width, int height) {
    int[] data = ((DataBufferInt) raster.getDataBuffer()).getData();
    sampler.shade(data, 0, raster.getWidth(), x, y, width, height);
  }
}
