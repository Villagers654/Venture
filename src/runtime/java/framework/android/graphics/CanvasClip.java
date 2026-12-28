package android.graphics;

import java.awt.AlphaComposite;
import java.awt.Graphics2D;
import java.awt.Rectangle;
import java.awt.RenderingHints;
import java.awt.Shape;
import java.awt.geom.Path2D;
import java.awt.image.BufferedImage;
import java.awt.image.DataBufferByte;
import java.awt.image.DataBufferInt;
import java.awt.image.SinglePixelPackedSampleModel;
import java.util.Arrays;

/** A device-space clip shared by saved canvas states. A private hard rectangle can be recycled
 *  only by its owning save frame. Other clips keep immutable geometry.
 *  Java2D only clips to whole pixels, so retain fractional coverage at edges
 *  and apply it to the result of each draw, including clears and bitmaps. */
final class CanvasClip {
  private final Region region;
  final Rectangle bounds;
  private Shape pixels;
  private final int[] edges;
  private final int used;

  // Row-major triples. Leave room for the original pixel, captured for
  // each draw. Geometry and coverage are fixed once the clip is built.
  static final class Edges {
    private int[] edges;
    private int used;

    void addEdge(int index, int coverage) {
      if (edges == null) edges = new int[192];
      if (used == edges.length) edges = Arrays.copyOf(edges, used * 2);
      edges[used++] = index;
      edges[used++] = coverage;
      ++used;
    }
  }

  CanvasClip(Region covered) { this(covered, null); }
  private CanvasClip(Region covered, Edges partial) {
    edges = partial == null ? null : partial.edges;
    used = partial == null ? 0 : partial.used;
    region = covered;
    Rect r = covered.getBounds();
    bounds = new Rectangle(r.left, r.top, r.right - r.left, r.bottom - r.top);
    if (covered.isRect() || covered.isEmpty()) pixels = bounds;
  }

  // Only a rectangular clip owned by the current save can be updated.
  // Its pixels field already points to bounds and it has no edge data.
  boolean setRect(int l, int t, int r, int b) {
    boolean covered = region.set(l, t, r, b);
    if (covered) bounds.setBounds(l, t, r - l, b - t);
    else bounds.setBounds(0, 0, 0, 0);
    return covered;
  }
  // Consume the temporary input and keep the clip shared with saved states intact.
  CanvasClip hard(Region result, boolean difference, int stride) {
    result.op(region, result, difference ? Region.Op.DIFFERENCE : Region.Op.INTERSECT);
    if (result.equals(region)) return this;
    if (result.isEmpty() || used == 0) return new CanvasClip(result);
    var kept = new Edges();
    for (int i = 0; i < used; i += 3) {
      int p = edges[i];
      if (result.contains(p % stride, p / stride)) kept.addEdge(p, edges[i + 1]);
    }
    return new CanvasClip(result, kept);
  }

  CanvasClip path(Shape device, boolean difference, int stride) {
    if (region.isEmpty()) return this;
    Rectangle box = bounds.createIntersection(device.getBounds2D()).getBounds();
    if (box.isEmpty())
      return difference ? this : new CanvasClip(new Region());

    var coverage = new Edges();
    var runs = ConvexCoverage.raster(device, box, stride, difference, coverage);
    if (runs == null) runs = rasterize(device, box, stride, difference, coverage);
    Region result = runs;
    if (difference || !region.isRect()) {
      result = new Region();
      result.op(region, runs, difference ? Region.Op.DIFFERENCE : Region.Op.INTERSECT);
    }
    if (result.isEmpty()) return new CanvasClip(result);
    if (used != 0 || !region.isRect()) coverage = mergeEdges(result, coverage, stride);
    return new CanvasClip(result, coverage);
  }

  // On a cut, only fully covered pixels leave the region. On an
  // intersection every nonzero pixel is a candidate. In either case
  // combine coincident edges by multiplying their remaining coverage.
  private Edges mergeEdges(Region result, Edges other, int stride) {
    var combined = new Edges();
    RegionSpans clear = null;
    int i = 0, j = 0;
    while (i < used || j < other.used) {
      int p = i < used ? edges[i] : Integer.MAX_VALUE;
      int q = j < other.used ? other.edges[j] : Integer.MAX_VALUE;
      int index = Math.min(p, q);
      int a = p <= q ? edges[i + 1] : 255;
      int b = q <= p ? other.edges[j + 1] : 255;
      if (p <= q) i += 3;
      if (q <= p) j += 3;
      int x = index % stride, y = index / stride;
      if (!result.contains(x, y)) continue;
      int alpha = (a * b + 127) / 255;
      if (alpha != 0) combined.addEdge(index, alpha);
      else {
        if (clear == null) clear = new RegionSpans(16);
        clear.add(x, y, x + 1, y + 1);
      }
    }
    if (clear == null) return combined;
    Region empty = new Region();
    clear.finish(empty);
    result.op(empty, Region.Op.DIFFERENCE);
    return combined;
  }

  // Limit scratch space to a strip of the clipped bounds, then keep
  // coalesced bands of covered pixels and only partial edges.
  private static Region rasterize(Shape shape, Rectangle box, int stride,
                                  boolean difference, Edges edges) {
    int w = box.width, h = Math.min(box.height, Math.max(1, 262144 / w));
    var mask = new BufferedImage(w, h, BufferedImage.TYPE_BYTE_GRAY);
    byte[] coverage = ((DataBufferByte) mask.getRaster().getDataBuffer()).getData();
    var spans = new RegionSpans(64);
    Graphics2D g = mask.createGraphics();
    try {
      g.setComposite(AlphaComposite.Src);
      g.setColor(java.awt.Color.WHITE);
      g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
      g.translate(-box.x, -box.y);
      for (int top = 0; top < box.height; top += h) {
        if (top != 0) {
          Arrays.fill(coverage, (byte) 0);
          g.translate(0, -h);
        }
        g.fill(shape);
        int rows = Math.min(h, box.height - top);
        for (int j = 0; j < rows; j++) {
          int y = box.y + top + j;
          int begin = spans.size(), start = -1;
          for (int x = 0; x < w; ++x) {
            int value = coverage[j * w + x] & 255;
            if (value > 0 && value < 255)
              edges.addEdge(y * stride + box.x + x, difference ? 255 - value : value);
            if (difference ? value == 255 : value != 0) {
              if (start == -1) start = box.x + x;
            } else if (start != -1) {
              spans.add(start, y, box.x + x, y + 1);
              start = -1;
            }
          }
          if (start != -1) spans.add(start, y, box.x + w, y + 1);
          spans.finishBand(begin);
        }
      }
    } finally {
      g.dispose();
    }
    Region result = new Region();
    spans.finish(result);
    return result;
  }
  private Shape pixelShape() {
    var path = new Path2D.Float();
    int[] a = region.rectangles();
    for (int i = 0; i < a.length; i += 4) {
      path.moveTo(a[i], a[i + 1]);
      path.lineTo(a[i + 2], a[i + 1]);
      path.lineTo(a[i + 2], a[i + 3]);
      path.lineTo(a[i], a[i + 3]);
      path.closePath();
    }
    return path;
  }
  void apply(Graphics2D g, Bitmap bitmap) {
    if (pixels == null) pixels = pixelShape();
    g.setClip(pixels);
    capture(bitmap);
  }
  boolean replace(Bitmap bitmap, int left, int top, int right, int bottom, int color) {
    int[] spans = null;
    if (region.isComplex()) {
      spans = region.rectangles();
    } else {
      left = Math.max(left, bounds.x);
      top = Math.max(top, bounds.y);
      right = Math.min(right, bounds.x + bounds.width);
      bottom = Math.min(bottom, bounds.y + bounds.height);
    }
    capture(bitmap);
    if (!bitmap.replace(left, top, right, bottom, color, spans)) return false;
    finish(bitmap);
    return true;
  }
  boolean complex() { return region.isComplex(); }
  boolean solidRect() { return used == 0 && !region.isComplex(); }
  // A solid fill needs only the horizontal spans. Avoid converting all
  // of them to a path and scan-converting that path on every frame.
  void fill(Bitmap bitmap, int color, BlendMode mode, Rectangle area) {
    Graphics2D g = bitmap.pixels().createGraphics();
    try {
      if (mode != BlendMode.SRC_OVER) g.setComposite(BitmapComposite.of(mode, 255, null));
      g.setColor(new java.awt.Color(color, true));
      capture(bitmap);
      if (area != null) g.setClip(area);
      int[] a = region.rectangles();
      for (int i = 0; i < a.length; i += 4)
        g.fillRect(a[i], a[i + 1], a[i + 2] - a[i], a[i + 3] - a[i + 1]);
    } finally {
      g.dispose();
    }
    finish(bitmap);
  }
  // An integer-aligned bitmap can be copied directly when opaque, or
  // used directly for the Android SRC_IN and SRC_ATOP tints.
  static boolean copyBitmap(CanvasClip clip, Bitmap dst, Bitmap src, double dx, double dy,
                            ColorFilter filter, int opacity) {
    int tint = 0;
    boolean atop = false;
    if (filter != null) {
      if (clip != null && !clip.solidRect()) return false;
      if (filter instanceof BlendModeColorFilter blend) {
        atop = blend.getMode() == BlendMode.SRC_ATOP;
        if (!atop && blend.getMode() != BlendMode.SRC_IN) return false;
        tint = blend.getColor();
      } else if (filter.getClass() == PorterDuffColorFilter.class) {
        var legacy = (PorterDuffColorFilter) filter;
        atop = legacy.mode == PorterDuff.Mode.SRC_ATOP;
        if (!atop && legacy.mode != PorterDuff.Mode.SRC_IN) return false;
        tint = legacy.color;
      } else return false;
    }
    int x = (int) dx, y = (int) dy;
    if (dx != x || dy != y) return false;
    int left = Math.max(0, x), top = Math.max(0, y);
    int right = (int) Math.min(dst.getWidth(), dx + src.getWidth());
    int bottom = (int) Math.min(dst.getHeight(), dy + src.getHeight());
    if (clip != null) {
      Rectangle bounds = clip.bounds;
      left = Math.max(left, bounds.x);
      top = Math.max(top, bounds.y);
      right = Math.min(right, bounds.x + bounds.width);
      bottom = Math.min(bottom, bounds.y + bounds.height);
    }
    if (left >= right || top >= bottom) return false;
    var input = src.source();
    var output = dst.pixels();
    if (input.getClass() != BufferedImage.class || output.getClass() != BufferedImage.class
        || input.getType() != BufferedImage.TYPE_INT_ARGB || output.getType() != BufferedImage.TYPE_INT_ARGB
        || input.isAlphaPremultiplied() || output.isAlphaPremultiplied()) return false;
    var from = input.getRaster();
    var to = output.getRaster();
    if (from.getDataBuffer() == to.getDataBuffer()
        || !(from.getSampleModel() instanceof SinglePixelPackedSampleModel s)
        || !(to.getSampleModel() instanceof SinglePixelPackedSampleModel d)
        || !(from.getDataBuffer() instanceof DataBufferInt source)
        || !(to.getDataBuffer() instanceof DataBufferInt target)) return false;
    int srcPitch = s.getScanlineStride(), dstPitch = d.getScanlineStride();
    int start = source.getOffset() + s.getOffset(-from.getSampleModelTranslateX() - x,
                                               -from.getSampleModelTranslateY() - y);
    int dest = target.getOffset() + d.getOffset(-to.getSampleModelTranslateX(), -to.getSampleModelTranslateY());
    int[] in = source.getData();
    if (filter != null) {
      int[] out = target.getData();
      if (in == out) return false;
      for (int j = top; j < bottom; ++j)
        tintRow(in, start + j * srcPitch + left, out, dest + j * dstPitch + left, right - left, opacity, tint, atop);
      return true;
    }
    for (int j = top; j < bottom; ++j) {
      int i = start + j * srcPitch + left, end = i + right - left, alpha = -1;
      if (in[i] >>> 24 != 255) return false;
      for (; i < end; ++i) alpha &= in[i];
      if ((alpha >>> 24) != 255) return false;
    }
    int[] out = target.getData();
    if (in == out) return false;
    if (clip != null) clip.capture(dst);
    if (clip == null || !clip.complex()) {
      for (int j = top; j < bottom; ++j)
        System.arraycopy(in, start + j * srcPitch + left, out, dest + j * dstPitch + left, right - left);
    } else {
      int[] a = clip.region.rectangles();
      for (int i = 0; i < a.length; i += 4) {
        int l = Math.max(left, a[i]), count = Math.min(right, a[i + 2]) - l;
        if (count <= 0) continue;
        int end = Math.min(bottom, a[i + 3]);
        for (int j = Math.max(top, a[i + 1]); j < end; ++j)
          System.arraycopy(in, start + j * srcPitch + l, out, dest + j * dstPitch + l, count);
      }
    }
    if (clip != null) clip.finish(dst);
    return true;
  }
  private void capture(Bitmap bitmap) {
    if (used == 0) return;
    int stride = bitmap.getWidth();
    for (int i = 0; i < used; i += 3) {
      int index = edges[i];
      edges[i + 2] = bitmap.getPixel(index % stride, index / stride);
    }
  }
  void finish(Bitmap bitmap) {
    if (used == 0) return;
    int stride = bitmap.getWidth();
    for (int i = 0; i < used; i += 3) {
      int x = edges[i] % stride, y = edges[i] / stride;
      int before = edges[i + 2], after = bitmap.getPixel(x, y);
      if (before != after) bitmap.setPixel(x, y, mix(before, after, edges[i + 1]));
    }
  }
  // Interpolate in premultiplied space, then return straight ARGB to Bitmap.
  static int mix(int before, int after, int coverage) {
    int a = (before >>> 24) * (255 - coverage), b = (after >>> 24) * coverage;
    int alpha = (a + b + 127) / 255;
    if (alpha == 0) return 0;
    if (a == 0) return alpha << 24 | (after & 0xffffff);
    if (b == 0) return alpha << 24 | (before & 0xffffff);
    int color = alpha << 24;
    for (int n = 0; n <= 16; n += 8) {
      int v = (before >> n & 255) * a + (after >> n & 255) * b;
      color |= ((v + (a + b) / 2) / (a + b)) << n;
    }
    return color;
  }

  private static void tintRow(int[] in, int start, int[] out, int dest, int length, int opacity, int tint,
                              boolean atop) {
    int rgb = tint & 0xffffff, tintAlpha = tint >>> 24;
    for (int i = 0; i < length; ++i) {
      int src = in[start + i];
      int a = src >>> 24;
      if (a == 0) continue;
      // BitmapComposite applies paint alpha before filtering. Preserve
      // both rounding steps for partially transparent tints.
      if (opacity != 255) a = (a * opacity + 127) / 255;
      int color;
      if (atop && tintAlpha != 255) {
        if (a == 0) continue;
        color = PixelBlend.apply(BlendMode.SRC_ATOP, tint, a << 24 | (src & 0xffffff));
      } else {
        if (tintAlpha != 255) a = (a * tintAlpha + 127) / 255;
        if (a == 0) continue;
        color = a << 24 | rgb;
      }
      int under = out[dest + i];
      out[dest + i] = a == 255 || under >>> 24 == 0 ? color : PixelBlend.apply(BlendMode.SRC_OVER, color, under);
    }
  }
}
