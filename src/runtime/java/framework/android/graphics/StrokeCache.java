package android.graphics;

import java.awt.BasicStroke;
import java.awt.RenderingHints;
import java.awt.Shape;
import java.awt.geom.AffineTransform;
import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;

/** One outline per canvas. Coverage is independent of an opaque stroke's color. */
final class StrokeCache {
  private int generation, left, top, width, height, hits;
  private BasicStroke stroke;
  private Shape outline;
  private int[] coverage;
  private int pixels;
  private int warmup = 5;
  private double phaseX, phaseY;

  private void select(Path path, BasicStroke next) {
    int id = path.data().id();
    if (generation == id && stroke == next) return;
    generation = id;
    stroke = next;
    // If the last raster expired almost immediately, wait for a longer
    // streak before spending time and memory on its replacement.
    if (coverage != null) warmup = hits - warmup < 3 ? Math.min(32, warmup * 2) : 5;
    coverage = null;
    outline = null;
    width = hits = 0;
  }

  Shape transformed(Path path, BasicStroke next) {
    select(path, next);
    if (outline == null) outline = stroke.createStrokedShape(path.shape());
    return outline;
  }

  boolean draw(Bitmap dst, Path path, Paint paint, AffineTransform matrix) {
    select(path, paint.stroke());
    // The same subpixel phase gives identical coverage under a whole
    // pixel move. Restart if the stroke moves by a fractional pixel.
    double tx = matrix.getTranslateX(), ty = matrix.getTranslateY();
    double dx = Math.floor(tx), dy = Math.floor(ty);
    if (phaseX != tx - dx || phaseY != ty - dy) {
      phaseX = tx - dx;
      phaseY = ty - dy;
      coverage = null;
      width = hits = 0;
    }
    if (hits < 0 || ++hits < warmup) return false;
    if (width == 0 && !measure(path)) {
      hits = -1;
      return false;
    }
    double x = dx + left, y = dy + top;
    if (x + width <= 0 || y + height <= 0 || x >= dst.getWidth() || y >= dst.getHeight())
      return !dst.isRecycled();
    // Java2D can change curve tessellation at device edges. Do not
    // substitute pixels from a full outline for a partially clipped one.
    if (x != (int) x || y != (int) y || x < 0 || y < 0
        || x + width > dst.getWidth() || y + height > dst.getHeight()) return false;
    if (coverage == null) rasterize(path.shape());
    return dst.overlay((int) x, (int) y, coverage, pixels, paint.getColor());
  }

  private boolean measure(Path path) {
    var shape = path.shape();
    var local = shape.getBounds2D();
    if (local.getWidth() > 32768 || local.getHeight() > 32768) return false;
    var bounds = outline != null ? outline.getBounds2D() : stroke.createStrokedShape(shape).getBounds2D();
    double l = Math.floor(bounds.getMinX() + phaseX) - 1, t = Math.floor(bounds.getMinY() + phaseY) - 1;
    double w = Math.ceil(bounds.getMaxX() + phaseX) + 1 - l, h = Math.ceil(bounds.getMaxY() + phaseY) + 1 - t;
    if (!(w > 0 && h > 0 && w <= 4096 && h <= 4096 && w * h <= 32768
        && Math.abs(l) < 65536 && Math.abs(t) < 65536)) return false;
    left = (int) l;
    top = (int) t;
    width = (int) w;
    height = (int) h;
    return true;
  }

  private void rasterize(Shape shape) {
    var stamp = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB_PRE);
    var g = stamp.createGraphics();
    try {
      g.translate(phaseX - left, phaseY - top);
      g.setColor(java.awt.Color.WHITE);
      g.setStroke(stroke);
      g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
      g.setRenderingHint(RenderingHints.KEY_STROKE_CONTROL, RenderingHints.VALUE_STROKE_PURE);
      g.draw(shape);
    } finally {
      g.dispose();
    }
    coverage = ((DataBufferInt) stamp.getRaster().getDataBuffer()).getData();
    // Most of a stroke's bounding rectangle is empty. Pack just the
    // covered samples in place as alpha (8 bits), y (12) and x (12).
    pixels = 0;
    for (int y = 0, i = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        int alpha = coverage[i++] & 0xff000000;
        if (alpha != 0) coverage[pixels++] = alpha | y << 12 | x;
      }
    }
  }
}
