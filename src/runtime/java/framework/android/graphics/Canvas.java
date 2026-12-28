package android.graphics;

import java.awt.*;
import java.awt.geom.*;

// A canvas over a Bitmap draws into its pixels with Java2D (apps render text and
// shapes into bitmaps they upload as textures). There is no host view renderer, so
// a canvas without a bitmap accepts drawing and discards it, keeping its matrix,
// clip and save depth.
public class Canvas {
  private Bitmap bitmap, root, spare;
  private ShaderPaint lastGradient;
  private StrokeCache lastStroke;
  private int originX, originY;
  private int width, height, density;
  private final AffineTransform matrix = new AffineTransform();
  private CanvasClip clip;  // device space; null = unclipped
  private record Layer(Bitmap parent, int x, int y, int alpha, BlendMode mode, ColorFilter filter) {}
  private static final class State {
    final AffineTransform matrix = new AffineTransform();
    CanvasClip clip, rectangle;
    Layer layer;
    State next;
  }
  private State saved, spareState;
  private int depth;
  public Canvas() {}
  public Canvas(Bitmap bitmap) {
    setBitmap(bitmap);
  }
  // AOSP: setBitmap resets the matrix and clip.
  public void setBitmap(Bitmap bitmap) {
    if (bitmap != null && !bitmap.isMutable())
      throw new IllegalStateException("Immutable bitmap passed to Canvas constructor");
    this.bitmap = root = bitmap;
    originX = originY = 0;
    lastGradient = null;
    lastStroke = null;
    spare = null;
    density = bitmap == null ? 0 : bitmap.getDensity();
    width = bitmap == null ? 0 : bitmap.getWidth();
    height = bitmap == null ? 0 : bitmap.getHeight();
    matrix.setToIdentity();
    clip = null;
    previousPath = null;
    saved = null;
    depth = 0;
  }
  public int getWidth() {
    return root == null ? 0 : root.getWidth();
  }
  public int getHeight() {
    return root == null ? 0 : root.getHeight();
  }
  public boolean isHardwareAccelerated() {
    return false;
  }
  public int save() { return push(null); }
  private int push(Layer layer) {
    State frame = spareState;
    if (frame == null) frame = new State();
    else spareState = frame.next;
    frame.matrix.setTransform(matrix);
    frame.clip = clip;
    frame.layer = layer;
    frame.next = saved;
    saved = frame;
    return ++depth;
  }
  public static final int ALL_SAVE_FLAG = 0x1f;

  public int saveLayer(RectF bounds, Paint paint) {
    return pushLayer(bounds, paint == null ? 255 : paint.getAlpha(),
        paint == null ? null : paint.getBlendMode(), paint == null ? null : paint.getColorFilter());
  }
  public int saveLayer(float left, float top, float right, float bottom, Paint paint) {
    return saveLayer(new RectF(left, top, right, bottom), paint);
  }
  public int saveLayerAlpha(RectF bounds, int alpha) {
    return pushLayer(bounds, Math.clamp(alpha, 0, 255), null, null);
  }
  public int saveLayerAlpha(float left, float top, float right, float bottom, int alpha) {
    return saveLayerAlpha(new RectF(left, top, right, bottom), alpha);
  }
  private static void checkFlags(int flags) {
    if (flags != ALL_SAVE_FLAG) throw new IllegalArgumentException("Only ALL_SAVE_FLAG is supported");
  }
  @Deprecated public int saveLayer(RectF bounds, Paint paint, int flags) {
    checkFlags(flags);
    return saveLayer(bounds, paint);
  }
  @Deprecated public int saveLayer(float l, float t, float r, float b, Paint paint, int flags) {
    checkFlags(flags);
    return saveLayer(l, t, r, b, paint);
  }
  @Deprecated public int saveLayerAlpha(RectF bounds, int alpha, int flags) {
    checkFlags(flags);
    return saveLayerAlpha(bounds, alpha);
  }
  @Deprecated public int saveLayerAlpha(float l, float t, float r, float b, int alpha, int flags) {
    checkFlags(flags);
    return saveLayerAlpha(l, t, r, b, alpha);
  }

  // Skia treats bounds as a hint. If transparent source pixels could
  // change the destination the layer must cover the entire current clip.
  private static boolean fullLayer(BlendMode mode, ColorFilter filter) {
    if (filter != null && filter.filter(0) >>> 24 != 0) return true;
    return switch (mode) {
      case CLEAR, SRC, SRC_IN, DST_IN, SRC_OUT, DST_ATOP, MODULATE -> true;
      default -> false;
    };
  }
  private boolean translationOnly() {
    return (matrix.getType() & ~AffineTransform.TYPE_TRANSLATION) == 0;
  }
  private Rectangle layerArea(RectF bounds, Rectangle device) {
    float w = bounds.width(), h = bounds.height();
    if (w <= 0 || h <= 0) return new Rectangle();
    if (translationOnly() && Float.isFinite(w) && Float.isFinite(h)) {
      // The device clip already has integral edges. Intersect it with
      // the layer rounded out, keeping the original float dimensions.
      double x = matrix.getTranslateX(), y = matrix.getTranslateY();
      double left = Math.max(device.x, bounds.left + x);
      double top = Math.max(device.y, bounds.top + y);
      double right = Math.min(device.getMaxX(), (double) bounds.left + w + x);
      double bottom = Math.min(device.getMaxY(), (double) bounds.top + h + y);
      if (!(left < right && top < bottom)) return new Rectangle();
      int l = (int) Math.floor(left), t = (int) Math.floor(top);
      return new Rectangle(l, t, (int) Math.ceil(right) - l, (int) Math.ceil(bottom) - t);
    }
    var local = new Rectangle2D.Float(bounds.left, bounds.top, w, h);
    return device.createIntersection(matrix.createTransformedShape(local).getBounds2D()).getBounds();
  }
  private int pushLayer(RectF bounds, int alpha, BlendMode mode, ColorFilter filter) {
    if (bitmap == null) return save();
    if (mode == null) mode = BlendMode.SRC_OVER;
    Rectangle area = clip == null ? new Rectangle(width, height) : clip.bounds;
    if (bounds != null && !fullLayer(mode, filter)) area = layerArea(bounds, area);
    if (area.isEmpty()) {
      int depth = save();
      clip = new CanvasClip(new Region());
      return depth;
    }
    Bitmap surface;
    if (spare != null && spare.getWidth() == area.width && spare.getHeight() == area.height) {
      surface = spare;
      spare = null;
      surface.eraseColor(0);
    } else {
      surface = Bitmap.createBitmap(area.width, area.height, Bitmap.Config.ARGB_8888);
    }
    var layer = new Layer(bitmap, area.x, area.y, alpha, mode, filter);
    push(layer);
    bitmap = surface;
    width = area.width;
    height = area.height;
    originX += area.x;
    originY += area.y;
    // push() already copied the parent's transform. A change of device
    // origin leaves the linear part of this matrix intact.
    if (area.x != 0 || area.y != 0)
      matrix.setTransform(matrix.getScaleX(), matrix.getShearY(), matrix.getShearX(), matrix.getScaleY(),
          matrix.getTranslateX() - area.x, matrix.getTranslateY() - area.y);
    // Apply the parent clip once at restore, including partial edge coverage.
    clip = null;
    previousPath = null;
    return depth;
  }
  private void restoreLayer(Layer layer) {
    Bitmap surface = bitmap;
    bitmap = layer.parent;
    width = bitmap.getWidth();
    height = bitmap.getHeight();
    originX -= layer.x;
    originY -= layer.y;
    previousPath = null;
    var g = bitmap.pixels().createGraphics();
    try {
      if (clip != null) clip.apply(g, bitmap);
      g.setComposite(BitmapComposite.of(layer.mode, layer.alpha, layer.filter));
      g.drawImage(surface.pixels(), layer.x, layer.y, null);
    } finally {
      finish(g);
    }
    // Hold at most one small, private surface between frames. A new target
    // drops it and no user bitmap ever enters the pool.
    if ((long) surface.getWidth() * surface.getHeight() <= 1024 * 1024) spare = surface;
  }
  public int getSaveCount() {
    return depth + 1;
  }
  public void restore() {
    State frame = saved;
    if (frame == null) throw new IllegalStateException("Underflow in restore");
    saved = frame.next;
    matrix.setTransform(frame.matrix);
    clip = frame.clip;
    Layer layer = frame.layer;
    // A view draw saves once per descendant. Reuse the shallow frames
    // without keeping a single app bitmap, filter or clip alive.
    if (--depth < 32) {
      frame.clip = null;
      frame.layer = null;
      frame.next = spareState;
      spareState = frame;
    }
    if (layer != null) restoreLayer(layer);
  }
  public void restoreToCount(int count) {
    if (count < 1 || count > getSaveCount()) throw new IllegalArgumentException("Bad save count " + count);
    while (getSaveCount() > count) restore();
  }
  public void translate(float dx, float dy) { matrix.translate(dx, dy); }
  public void scale(float sx, float sy) { matrix.scale(sx, sy); }
  public final void scale(float sx, float sy, float px, float py) {
    translate(px, py);
    scale(sx, sy);
    translate(-px, -py);
  }
  public void rotate(float degrees) { matrix.rotate(Math.toRadians(degrees)); }
  public final void rotate(float degrees, float px, float py) {
    matrix.rotate(Math.toRadians(degrees), px, py);
  }
  public void skew(float sx, float sy) { matrix.shear(sx, sy); }
  public void concat(Matrix m) {
    if (m != null) matrix.concatenate(m.transform());
  }
  public void setMatrix(Matrix m) {
    matrix.setToTranslation(-originX, -originY);
    if (m != null) matrix.concatenate(m.transform());
  }
  public final Matrix getMatrix() {
    var result = new Matrix();
    getMatrix(result);
    return result;
  }
  public void getMatrix(Matrix out) {
    out.transform().setToTranslation(originX, originY);
    out.transform().concatenate(matrix);
  }
  // ClipDrawable can shorten the fill itself when hard clipping and
  // rectangle rasterization agree. Fractional edges round differently.
  public final boolean ventureIsPixelAligned() {
    return getClass() == Canvas.class && translationOnly()
        && matrix.getTranslateX() == (int) matrix.getTranslateX()
        && matrix.getTranslateY() == (int) matrix.getTranslateY();
  }
  private CanvasClip currentClip() {
    return clip != null ? clip : new CanvasClip(new Region(0, 0, width, height));
  }
  private boolean limit(Region region, boolean subtract) {
    // The incoming region is new and already confined to the device.
    clip = clip == null && !subtract ? new CanvasClip(region) : currentClip().hard(region, subtract, width);
    return !clip.bounds.isEmpty();
  }
  private static boolean subtract(Region.Op op) {
    return switch (op) {
      case INTERSECT -> false;
      case DIFFERENCE -> true;
      default -> throw new IllegalArgumentException("Only INTERSECT and DIFFERENCE are allowed");
    };
  }
  private static boolean inverse(Path path) {
    return switch (path.getFillType()) {
      case INVERSE_EVEN_ODD, INVERSE_WINDING -> true;
      default -> false;
    };
  }
  private static int round(double n) { return (int) Math.floor(n + 0.5); }
  private boolean intersectRect(int l, int t, int r, int b) {
    if (clip != null) {
      Rectangle a = clip.bounds;
      int right = a.x + a.width, bottom = a.y + a.height;
      if (l <= a.x && t <= a.y && r >= right && b >= bottom) return !a.isEmpty();
      if (!clip.solidRect()) return limit(new Region(l, t, r, b), false);
      l = Math.max(l, a.x);
      t = Math.max(t, a.y);
      r = Math.min(r, right);
      b = Math.min(b, bottom);
    }
    if (saved == null) {
      clip = new CanvasClip(new Region(l, t, r, b));
      return !clip.bounds.isEmpty();
    }
    // Each depth owns its rectangle. A nested save must never edit its
    // parent's clip, or a path result that retains the old clip identity.
    if (saved.rectangle == null) saved.rectangle = new CanvasClip(new Region());
    clip = saved.rectangle;
    if (previousPath != null && (previousPath.previous == clip || previousPath.result == clip))
      previousPath = null;
    return clip.setRect(l, t, r, b);
  }
  private boolean limitRect(float left, float top, float right, float bottom, boolean subtract) {
    if (!(left < right && top < bottom)) return limit(new Region(), subtract);
    if (matrix.getShearX() == 0 && matrix.getShearY() == 0) {
      // Skia rounds hard clips after the transformation. Clamp each edge
      // before subtracting so even a very large rectangle cannot overflow.
      int x0 = round(left * matrix.getScaleX() + matrix.getTranslateX());
      int x1 = round(right * matrix.getScaleX() + matrix.getTranslateX());
      int y0 = round(top * matrix.getScaleY() + matrix.getTranslateY());
      int y1 = round(bottom * matrix.getScaleY() + matrix.getTranslateY());
      int x = Math.max(0, Math.min(x0, x1)), y = Math.max(0, Math.min(y0, y1));
      int r = Math.min(width, Math.max(x0, x1)), b = Math.min(height, Math.max(y0, y1));
      return subtract ? limit(new Region(x, y, r, b), true) : intersectRect(x, y, r, b);
    }
    float[] xy = {left, top, right, top, right, bottom, left, bottom};
    matrix.transform(xy, 0, xy, 0, 4);
    Path polygon = new Path();
    polygon.moveTo(xy[0], xy[1]);
    for (int i = 2; i < xy.length; i += 2) polygon.lineTo(xy[i], xy[i + 1]);
    polygon.close();
    Region rotated = new Region();
    rotated.setPath(polygon, new Region(0, 0, width, height));
    return limit(rotated, subtract);
  }
  public boolean clipRect(Rect rect) {
    return clipRect(rect.left, rect.top, rect.right, rect.bottom);
  }
  public boolean clipRect(RectF rect) {
    return clipRect(rect.left, rect.top, rect.right, rect.bottom);
  }
  public boolean clipRect(float left, float top, float right, float bottom) {
    return limitRect(left, top, right, bottom, false);
  }
  public boolean clipRect(int left, int top, int right, int bottom) {
    return clipRect((float) left, top, right, bottom);
  }
  public boolean clipRect(Rect rect, Region.Op op) {
    return clipRect(rect.left, rect.top, rect.right, rect.bottom, op);
  }
  public boolean clipRect(RectF rect, Region.Op op) {
    return clipRect(rect.left, rect.top, rect.right, rect.bottom, op);
  }
  public boolean clipRect(float left, float top, float right, float bottom, Region.Op op) {
    return limitRect(left, top, right, bottom, subtract(op));
  }
  public boolean clipOutRect(Rect rect) {
    return clipOutRect(rect.left, rect.top, rect.right, rect.bottom);
  }
  public boolean clipOutRect(RectF rect) {
    return clipOutRect(rect.left, rect.top, rect.right, rect.bottom);
  }
  public boolean clipOutRect(float left, float top, float right, float bottom) {
    return limitRect(left, top, right, bottom, true);
  }
  public boolean clipOutRect(int left, int top, int right, int bottom) {
    return clipOutRect((float) left, top, right, bottom);
  }
  // Paths are mutable and a provider can also construct a fresh, identical
  // path every frame. Compare the geometry, including the winding rule,
  // before reusing the last rasterization. No bitmap is retained.
  private record CachedPath(CanvasClip previous, boolean difference, AffineTransform matrix,
      Path2D.Float shape, CanvasClip result) {
    boolean matches(CanvasClip parent, boolean subtract, AffineTransform transform, Shape path) {
      if (parent != previous || difference != subtract || !matrix.equals(transform)) return false;
      var x = shape.getPathIterator(null);
      var y = path.getPathIterator(null);
      if (x.getWindingRule() != y.getWindingRule()) return false;
      float[] a = new float[6], b = new float[6];
      while (!x.isDone() && !y.isDone()) {
        if (x.currentSegment(a) != y.currentSegment(b) || !java.util.Arrays.equals(a, b)) return false;
        x.next();
        y.next();
      }
      return x.isDone() && y.isDone();
    }
  }
  private CachedPath previousPath;
  public boolean clipPath(Path path, Region.Op op) {
    boolean difference = subtract(op) ^ inverse(path);
    Shape local = path.shape();
    if (previousPath != null && previousPath.matches(clip, difference, matrix, local)) {
      clip = previousPath.result;
    } else {
      var parent = clip;
      var copy = new Path2D.Float(local);
      if (!matrix.isIdentity()) copy.transform(matrix);
      clip = currentClip().path(copy, difference, width);
      previousPath = new CachedPath(parent, difference, new AffineTransform(matrix),
          matrix.isIdentity() ? copy : new Path2D.Float(local), clip);
    }
    return !clip.bounds.isEmpty();
  }
  public boolean clipPath(Path path) { return clipPath(path, Region.Op.INTERSECT); }
  public boolean clipOutPath(Path path) { return clipPath(path, Region.Op.DIFFERENCE); }

  public boolean getClipBounds(Rect out) {
    Rectangle bounds = clip == null ? null : clip.bounds;
    int w = bounds == null ? width : bounds.width, h = bounds == null ? height : bounds.height;
    if (w > 0 && h > 0) {
      // Scrolled lists and saved view frames usually have only a translation.
      // Subtract it before rounding each edge, including negative half pixels.
      if (translationOnly()) {
        int left = bounds == null ? 0 : bounds.x, top = bounds == null ? 0 : bounds.y;
        double dx = matrix.getTranslateX(), dy = matrix.getTranslateY();
        out.set(round(left - dx), round(top - dy), round(left + w - dx), round(top + h - dy));
        return true;
      }
      Rectangle device = bounds == null ? new Rectangle(w, h) : bounds;
      try {
        Rectangle2D local = matrix.createInverse().createTransformedShape(device).getBounds2D();
        out.set(round(local.getMinX()), round(local.getMinY()),
                round(local.getMaxX()), round(local.getMaxY()));
        return true;
      } catch (NoninvertibleTransformException ignored) {
        // There is no local rectangle for a singular transformation.
      }
    }
    out.setEmpty();
    return false;
  }
  public final Rect getClipBounds() {
    Rect bounds = new Rect();
    getClipBounds(bounds);
    return bounds;
  }

  public enum EdgeType { BW, AA }
  private boolean outside(double left, double top, double right, double bottom) {
    Rectangle bounds = clip == null ? null : clip.bounds;
    int x = bounds == null ? 0 : bounds.x, y = bounds == null ? 0 : bounds.y;
    int w = bounds == null ? width : bounds.width, h = bounds == null ? height : bounds.height;
    // Allow one pixel of antialias coverage on each side.
    return w <= 0 || h <= 0 || !(left < right && top < bottom && right > x - 1.0 && bottom > y - 1.0
        && left < x + w + 1.0 && top < y + h + 1.0);
  }
  private boolean outside(Shape shape) {
    Rectangle2D r = matrix.createTransformedShape(shape).getBounds2D();
    return outside(r.getMinX(), r.getMinY(), r.getMaxX(), r.getMaxY());
  }
  public boolean quickReject(float left, float top, float right, float bottom) {
    float w = right - left, h = bottom - top;
    if (translationOnly()) {
      double dx = matrix.getTranslateX(), dy = matrix.getTranslateY();
      return outside(left + dx, top + dy, (double) left + w + dx, (double) top + h + dy);
    }
    return outside(new Rectangle2D.Float(left, top, w, h));
  }
  public boolean quickReject(float left, float top, float right, float bottom, EdgeType type) {
    return quickReject(left, top, right, bottom);
  }
  public boolean quickReject(RectF r) { return quickReject(r.left, r.top, r.right, r.bottom); }
  public boolean quickReject(RectF r, EdgeType type) { return quickReject(r); }
  public boolean quickReject(Path path) {
    return !inverse(path) && outside(path.shape().getBounds2D());
  }
  public boolean quickReject(Path path, EdgeType type) { return quickReject(path); }
  private void finish(Graphics2D g) {
    g.dispose();
    if (clip != null) clip.finish(bitmap);
  }
  // A Graphics2D for one drawing call, or null without a bitmap.
  private Graphics2D graphics(Paint paint) { return graphics(paint, false); }
  private Graphics2D graphics(Paint paint, boolean image) {
    if (bitmap == null) return null;
    Graphics2D g = bitmap.pixels().createGraphics();
    if (clip != null) clip.apply(g, bitmap);
    g.transform(matrix);
    if (paint != null) {
      if (!image) {
        boolean smooth = paint.isAntiAlias();
        g.setRenderingHint(RenderingHints.KEY_ANTIALIASING,
            smooth ? RenderingHints.VALUE_ANTIALIAS_ON : RenderingHints.VALUE_ANTIALIAS_OFF);
      }
      int alpha = image ? paint.getAlpha() : 255;
      ColorFilter filter = paint.getColorFilter();
      Shader shader = image ? null : paint.getShader();
      if (image || shader != null)
        g.setRenderingHint(RenderingHints.KEY_INTERPOLATION, (paint.getFlags() & Paint.FILTER_BITMAP_FLAG) != 0
            ? RenderingHints.VALUE_INTERPOLATION_BILINEAR : RenderingHints.VALUE_INTERPOLATION_NEAREST_NEIGHBOR);
      if (shader != null) {
        g.setPaint(shaderPaint(paint));
        alpha = paint.getAlpha();
      } else if (!image) {
        int color = paint.getColor();
        g.setColor(new java.awt.Color(filter == null ? color : filter.filter(color), true));
        filter = null;
      }
      if (paint.getXfermode() != null || filter != null || alpha != 255)
        g.setComposite(BitmapComposite.of(paint.getBlendMode(), alpha, filter));
    }
    return g;
  }
  private void draw(Shape shape, Paint paint) {
    Graphics2D g = graphics(paint);
    if (g == null) return;
    try {
      Paint.Style style = paint.getStyle();
      if (style != Paint.Style.STROKE) g.fill(shape);
      if (style != Paint.Style.FILL) {
        // Java2D otherwise snaps antialiased stroke centers to half pixels,
        // shifting the outline by up to half a device pixel. Android preserves
        // the path coordinates. Keep Java2D's normalization for hairlines.
        if (paint.isAntiAlias() && paint.getStrokeWidth() > 0)
          g.setRenderingHint(RenderingHints.KEY_STROKE_CONTROL, RenderingHints.VALUE_STROKE_PURE);
        g.setStroke(paint.stroke());
        g.draw(shape);
      }
    } finally {
      finish(g);
    }
  }
  private boolean replace(long l, long t, long r, long b, int color) {
    if (l >= width || t >= height || r <= 0 || b <= 0 || r <= l || b <= t) return true;
    int left = (int) Math.max(0, l), top = (int) Math.max(0, t);
    int right = (int) Math.min(width, r), bottom = (int) Math.min(height, b);
    return clip == null ? bitmap.replace(left, top, right, bottom, color, null)
                        : clip.replace(bitmap, left, top, right, bottom, color);
  }
  private boolean colorRect(long l, long t, long r, long b, int color) {
    if (color >>> 24 == 255) return replace(l, t, r, b, color);
    if (clip != null) {
      if (!clip.solidRect()) return false;
      Rectangle bounds = clip.bounds;
      l = Math.max(l, bounds.x);
      t = Math.max(t, bounds.y);
      r = Math.min(r, bounds.x + bounds.width);
      b = Math.min(b, bounds.y + bounds.height);
    }
    l = Math.max(0, l);
    t = Math.max(0, t);
    r = Math.min(width, r);
    b = Math.min(height, b);
    return l >= r || t >= b || bitmap.overlay((int) l, (int) t, (int) r, (int) b, color);
  }
  public void drawColor(long color) {
    drawColor(Color.toPaintArgb(color));
  }
  public void drawColor(int color) {
    drawColor(color, BlendMode.SRC_OVER);
  }
  public void drawColor(long color, BlendMode mode) {
    drawColor(Color.toPaintArgb(color), mode);
  }
  public void drawColor(int color, PorterDuff.Mode mode) {
    drawColor(color, BlendMode.from(mode));
  }
  public void drawColor(int color, BlendMode mode) {
    java.util.Objects.requireNonNull(mode);
    if (bitmap == null) return;
    if (mode == BlendMode.SRC_OVER && colorRect(0, 0, width, height, color)) return;
    if ((mode == BlendMode.SRC || mode == BlendMode.CLEAR)
        && replace(0, 0, width, height, mode == BlendMode.CLEAR ? 0 : color)) return;
    if (clip != null && clip.complex()) {
      clip.fill(bitmap, color, mode, null);
      return;
    }
    Graphics2D g = graphics(null);
    try {
      g.setTransform(new AffineTransform());
      if (mode != BlendMode.SRC_OVER) g.setComposite(BitmapComposite.of(mode, 255, null));
      g.setColor(new java.awt.Color(color, true));
      g.fillRect(0, 0, width, height);
    } finally {
      finish(g);
    }
  }
  public void drawARGB(int a, int r, int g, int b) {
    drawColor((a << 24) | (r << 16) | (g << 8) | b);
  }
  public void drawRGB(int r, int g, int b) {
    drawARGB(255, r, g, b);
  }
  private ShaderPaint shaderPaint(Paint paint) {
    Shader shader = paint.getShader();
    ShaderPaint source = lastGradient;
    if (source == null || !source.matches(shader, matrix)) {
      source = new ShaderPaint(paint, matrix);
      lastGradient = shader.cacheable() ? source : null;
    }
    return source;
  }
  // Integer device-space rectangles have no partial coverage. Asking
  // Java2D to antialias their edges can round filtered colors differently
  // at the boundary of each dirty rectangle.
  private void paintRect(Paint paint, long l, long t, long r, long b) {
    if (clip != null) {
      Rectangle bounds = clip.bounds;
      l = Math.max(l, bounds.x);
      t = Math.max(t, bounds.y);
      r = Math.min(r, bounds.x + bounds.width);
      b = Math.min(b, bounds.y + bounds.height);
    }
    l = Math.max(0, l);
    t = Math.max(0, t);
    r = Math.min(width, r);
    b = Math.min(height, b);
    if (r <= l || b <= t) return;
    int x = (int) l, y = (int) t, w = (int) (r - l), h = (int) (b - t);
    boolean shader = paint != null && paint.getShader() != null;
    if (shader && paint.getShader().opaque() && paint.getAlpha() == 255 && paint.getXfermode() == null
        && paint.getColorFilter() == null && (clip == null || clip.solidRect())) {
      ShaderPaint source = shaderPaint(paint);
      if (source.opaque() && bitmap.shade(source, x, y, w, h)) return;
    }
    Graphics2D g = graphics(paint);
    try {
      if (shader && paint.isAntiAlias())
        g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_OFF);
      g.setTransform(new AffineTransform());
      g.fillRect(x, y, w, h);
    } finally {
      finish(g);
    }
  }
  public void drawPaint(Paint paint) {
    if (bitmap == null) return;
    if (paint != null && paint.getShader() == null && paint.getColorFilter() == null
        && paint.getXfermode() == null && (paint.getAlpha() == 255 || !paint.isAntiAlias())
        && colorRect(0, 0, width, height, paint.getColor())) return;
    paintRect(paint, 0, 0, width, height);
  }
  public void drawRect(Rect rect, Paint paint) {
    drawRect(rect.left, rect.top, rect.right, rect.bottom, paint);
  }
  public void drawRect(RectF rect, Paint paint) {
    drawRect(rect.left, rect.top, rect.right, rect.bottom, paint);
  }
  public void drawRect(float left, float top, float right, float bottom, Paint paint) {
    if (bitmap == null) return;
    if ((matrix.getType() & ~AffineTransform.TYPE_TRANSLATION) == 0
        && matrix.getTranslateX() == (int) matrix.getTranslateX()
        && matrix.getTranslateY() == (int) matrix.getTranslateY()
        && paint.getStyle() == Paint.Style.FILL
        && (paint.getShader() != null || paint.getColorFilter() == null && paint.getXfermode() == null)
        && left == (int) left && top == (int) top && right == (int) right && bottom == (int) bottom
        && right - left < Integer.MAX_VALUE && bottom - top < Integer.MAX_VALUE) {
      if (left >= right || top >= bottom) return;
      long dx = (int) matrix.getTranslateX(), dy = (int) matrix.getTranslateY();
      if (paint.getShader() != null) {
        paintRect(paint, (int) left + dx, (int) top + dy, (int) right + dx, (int) bottom + dy);
        return;
      }
      if (colorRect((int) left + dx, (int) top + dy, (int) right + dx, (int) bottom + dy, paint.getColor())) return;
      int w = (int) right - (int) left, h = (int) bottom - (int) top;
      if (clip != null && clip.complex()) {
        Rectangle area = new Rectangle((int) left, (int) top, w, h);
        area.translate((int) matrix.getTranslateX(), (int) matrix.getTranslateY());
        clip.fill(bitmap, paint.getColor(), BlendMode.SRC_OVER, area);
      } else {
        Graphics2D g = bitmap.pixels().createGraphics();
        try {
          if (clip != null) clip.apply(g, bitmap);
          g.translate(matrix.getTranslateX(), matrix.getTranslateY());
          g.setColor(new java.awt.Color(paint.getColor(), true));
          g.fillRect((int) left, (int) top, w, h);
        } finally {
          finish(g);
        }
      }
      return;
    }
    draw(new Rectangle2D.Float(left, top, right - left, bottom - top), paint);
  }
  public void drawRoundRect(RectF rect, float rx, float ry, Paint paint) {
    drawRoundRect(rect.left, rect.top, rect.right, rect.bottom, rx, ry, paint);
  }
  public void drawRoundRect(float left, float top, float right, float bottom, float rx, float ry, Paint paint) {
    if (rx <= 0 || ry <= 0) drawRect(left, top, right, bottom, paint);
    else draw(new RoundRectangle2D.Float(left, top, right - left, bottom - top, 2 * rx, 2 * ry), paint);
  }
  public void drawDoubleRoundRect(RectF outer, float outerRx, float outerRy, RectF inner,
      float innerRx, float innerRy, Paint paint) {
    Path path = new Path();
    path.setFillType(Path.FillType.EVEN_ODD);
    path.addRoundRect(outer, outerRx, outerRy, Path.Direction.CW);
    path.addRoundRect(inner, innerRx, innerRy, Path.Direction.CCW);
    drawPath(path, paint);
  }
  public void drawDoubleRoundRect(RectF outer, float[] outerRadii, RectF inner, float[] innerRadii, Paint paint) {
    Path path = new Path();
    path.setFillType(Path.FillType.EVEN_ODD);
    path.addRoundRect(outer, outerRadii, Path.Direction.CW);
    path.addRoundRect(inner, innerRadii, Path.Direction.CCW);
    drawPath(path, paint);
  }
  public void drawOval(RectF oval, Paint paint) {
    drawOval(oval.left, oval.top, oval.right, oval.bottom, paint);
  }
  public void drawOval(float left, float top, float right, float bottom, Paint paint) {
    draw(new Ellipse2D.Float(left, top, right - left, bottom - top), paint);
  }
  public void drawCircle(float cx, float cy, float radius, Paint paint) {
    draw(new Ellipse2D.Float(cx - radius, cy - radius, 2 * radius, 2 * radius), paint);
  }
  // Android angles run clockwise from 3 o'clock (y down); Java2D's run the other way.
  public void drawArc(RectF oval, float startAngle, float sweepAngle, boolean useCenter, Paint paint) {
    drawArc(oval.left, oval.top, oval.right, oval.bottom, startAngle, sweepAngle, useCenter, paint);
  }
  public void drawArc(float left, float top, float right, float bottom, float startAngle, float sweepAngle,
      boolean useCenter, Paint paint) {
    draw(new Arc2D.Float(left, top, right - left, bottom - top, -startAngle, -sweepAngle,
        useCenter ? Arc2D.PIE : Arc2D.OPEN), paint);
  }
  public void drawPath(Path path, Paint paint) {
    if (bitmap != null && paint.getStyle() == Paint.Style.STROKE
        && paint.isAntiAlias() && paint.getStrokeWidth() > 0 && paint.getAlpha() == 255
        && paint.getShader() == null && paint.getColorFilter() == null
        && paint.getXfermode() == null && clip == null && getClass() == Canvas.class) {
      if (lastStroke == null) lastStroke = new StrokeCache();
      if (translationOnly()) {
        if (lastStroke.draw(bitmap, path, paint, matrix)) return;
      } else if ((matrix.getShearX() != 0 || matrix.getShearY() != 0)
          && paint.getPathEffect() == null && path.data().size <= 256) {
        Shape outline = lastStroke.transformed(path, paint.stroke());
        var g = graphics(paint);
        try {
          g.fill(outline);
        } finally {
          finish(g);
        }
        return;
      }
    }
    if (!inverse(path) || paint.getStyle() == Paint.Style.STROKE) {
      draw(path.shape(), paint);
      return;
    }
    if (bitmap == null) return;
    Area outside = new Area(new Rectangle(width, height));
    outside.subtract(new Area(matrix.createTransformedShape(path.shape())));
    Graphics2D g = graphics(paint);
    try {
      g.setTransform(new AffineTransform());
      g.fill(outside);
      if (paint.getStyle() == Paint.Style.FILL_AND_STROKE) {
        g.setTransform(matrix);
        g.setStroke(paint.stroke());
        g.draw(path.shape());
      }
    } finally {
      finish(g);
    }
  }
  private Path2D.Double lineBox;
  private void line(Graphics2D g, Line2D.Float line, Paint paint) {
    if ((line.x1 == line.x2 || line.y1 == line.y2) && paint.getPathEffect() == null
        && ventureIsPixelAligned() && rule(line.x1, line.y1, line.x2, line.y2, paint, g)) return;
    if (paint.getStrokeWidth() == 0 || matrix.getShearX() == 0 && matrix.getShearY() == 0) {
      g.draw(line);
      return;
    }
    // A device clip can shorten a Java2D line before capping it. Outline
    // in local space first, so the same pixels survive any turned clip.
    if (paint.getPathEffect() != null) {
      g.fill(paint.stroke().createStrokedShape(line));
      return;
    }
    double x = line.x1, y = line.y1, endX = line.x2, endY = line.y2;
    double dx = endX - x, dy = endY - y;
    double length = Math.sqrt(dx * dx + dy * dy);
    double half = paint.getStrokeWidth() * .5;
    double tx = length == 0 ? half : dx * half / length;
    double ty = length == 0 ? 0 : dy * half / length;
    if (lineBox == null) lineBox = new Path2D.Double(Path2D.WIND_NON_ZERO, 12);
    lineBox.reset();
    lineBox.moveTo(x + ty, y - tx);
    lineBox.lineTo(endX + ty, endY - tx);
    cap(paint.getStrokeCap(), endX, endY, tx, ty);
    lineBox.lineTo(endX - ty, endY + tx);
    lineBox.lineTo(x - ty, y + tx);
    cap(paint.getStrokeCap(), x, y, -tx, -ty);
    lineBox.closePath();
    g.fill(lineBox);
  }
  private void cap(Paint.Cap cap, double x, double y, double tx, double ty) {
    if (cap == Paint.Cap.SQUARE) {
      lineBox.lineTo(x + ty + tx, y - tx + ty);
      lineBox.lineTo(x - ty + tx, y + tx + ty);
    } else if (cap == Paint.Cap.ROUND) {
      // Two quarter-circle cubics in the frame of the line.
      double k = .5522847498307936;
      lineBox.curveTo(x + ty + k * tx, y - tx + k * ty, x + tx + k * ty, y + ty - k * tx, x + tx, y + ty);
      lineBox.curveTo(x + tx - k * ty, y + ty + k * tx, x - ty + k * tx, y + tx + k * ty, x - ty, y + tx);
    }
  }
  private boolean solidRule(Paint paint) {
    return paint.getShader() == null && paint.getColorFilter() == null
        && paint.getXfermode() == null && paint.getPathEffect() == null
        && (clip == null || clip.solidRect()) && ventureIsPixelAligned();
  }
  private boolean rule(float x1, float y1, float x2, float y2, Paint paint, Graphics2D g) {
    boolean horizontal = y1 == y2, vertical = x1 == x2;
    if (horizontal == vertical) return false;
    // Hairlines occupy one device pixel across and end before the last
    // pixel on their long axis. The cap applies to wider strokes.
    boolean hairline = paint.getStrokeWidth() == 0;
    double half = hairline ? .5 : paint.getStrokeWidth() * .5;
    boolean extend = !hairline && paint.getStrokeCap() != Paint.Cap.BUTT;
    double padX = extend || vertical ? half : 0, padY = extend || horizontal ? half : 0;
    double l = Math.min(x1, x2) - padX, r = Math.max(x1, x2) + padX;
    double t = Math.min(y1, y2) - padY, b = Math.max(y1, y2) + padY;
    if (extend && paint.getStrokeCap() == Paint.Cap.ROUND) {
      if (g == null) {
        return paint.getAlpha() == 255 && !paint.isAntiAlias() && roundRule(l, t, r, b, half, paint.getColor());
      }
      g.fill(new RoundRectangle2D.Double(l, t, r - l, b - t, 2 * half, 2 * half));
      return true;
    }
    if (!paint.isAntiAlias()) {
      l = round(l);
      r = round(r);
      t = round(t);
      b = round(b);
    }
    if (g != null) {
      if (l == (int) l && t == (int) t && r - l == (int) (r - l) && b - t == (int) (b - t))
        g.fillRect((int) l, (int) t, (int) (r - l), (int) (b - t));
      else g.fill(new Rectangle2D.Double(l, t, r - l, b - t));
      return true;
    }
    if (l != (int) l || t != (int) t || r != (int) r || b != (int) b) return false;
    long dx = (int) matrix.getTranslateX(), dy = (int) matrix.getTranslateY();
    if (paint.getAlpha() != 255 && paint.isAntiAlias()) return false;
    return colorRect((int) l + dx, (int) t + dy, (int) r + dx, (int) b + dy, paint.getColor());
  }
  private boolean roundRule(double left, double top, double right, double bottom, double radius, int color) {
    left += matrix.getTranslateX();
    right += matrix.getTranslateX();
    top += matrix.getTranslateY();
    bottom += matrix.getTranslateY();
    int x = Math.max(0, round(left)), y = Math.max(0, round(top));
    int endX = Math.min(width, round(right)), endY = Math.min(height, round(bottom));
    if (x >= endX || y >= endY) return true;
    // Coalesce runs through the middle of a vertical stroke. Only the
    // circular ends need a square root for each visible row.
    int midTop = Math.min(endY, Math.max(y, round(top + radius)));
    int midEnd = Math.min(endY, Math.max(midTop, round(bottom - radius)));
    if (midEnd > midTop && !replace(x, midTop, endX, midEnd, color)) return false;
    while (y < endY) {
      if (y == midTop) {
        y = midEnd;
        if (y >= endY) break;
      }
      double dy = Math.max(top + radius - y - .5, y + .5 - bottom + radius);
      double inset = radius - Math.sqrt(Math.max(0, radius * radius - dy * dy));
      if (!replace(round(left + inset), y, round(right - inset), y + 1, color)) return false;
      ++y;
    }
    return true;
  }
  public void drawLine(float startX, float startY, float stopX, float stopY, Paint paint) {
    if (bitmap == null) return;
    if ((startX == stopX || startY == stopY) && solidRule(paint)
        && rule(startX, startY, stopX, stopY, paint, null)) return;
    Graphics2D g = graphics(paint);
    try {
      g.setStroke(paint.stroke());
      line(g, new Line2D.Float(startX, startY, stopX, stopY), paint);
    } finally {
      finish(g);
    }
  }
  public void drawLines(float[] pts, Paint paint) { drawLines(pts, 0, pts.length, paint); }
  public void drawLines(float[] pts, int offset, int count, Paint paint) {
    java.util.Objects.checkFromIndexSize(offset, count, pts.length);
    if (count < 4 || bitmap == null) return;
    if (solidRule(paint)) {
      while (rule(pts[offset], pts[offset + 1], pts[offset + 2], pts[offset + 3], paint, null)) {
        offset += 4;
        count -= 4;
        if (count < 4) return;
      }
    }
    Graphics2D g = graphics(paint);
    try {
      // Keep independent subsegments so dash phase, cap style and blending
      // at intersections match separate drawLine calls.
      g.setStroke(paint.stroke());
      Line2D.Float line = new Line2D.Float();
      for (int i = offset, end = offset + count - 3; i < end; i += 4) {
        line.setLine(pts[i], pts[i + 1], pts[i + 2], pts[i + 3]);
        line(g, line, paint);
      }
    } finally {
      finish(g);
    }
  }
  public void drawPoint(float x, float y, Paint paint) {
    if (bitmap == null) return;
    drawPoints(null, 0, 2, x, y, paint);
  }
  public void drawPoints(float[] pts, Paint paint) { drawPoints(pts, 0, pts.length, paint); }
  public void drawPoints(float[] pts, int offset, int count, Paint paint) {
    java.util.Objects.checkFromIndexSize(offset, count, pts.length);
    if (count >= 2 && bitmap != null) drawPoints(pts, offset, count, 0, 0, paint);
  }
  private void drawPoints(float[] pts, int offset, int count, float x, float y, Paint paint) {
    Graphics2D g = graphics(paint);
    try {
      float size = paint.getStrokeWidth(), radius = size * .5f;
      RectangularShape dot = paint.getStrokeCap() == Paint.Cap.ROUND
          ? new Ellipse2D.Float() : new Rectangle2D.Float();
      if (size == 0) g.setTransform(new AffineTransform());
      for (int i = offset, end = offset + count - 1; i < end; i += 2) {
        if (pts != null) {
          x = pts[i];
          y = pts[i + 1];
        }
        if (size == 0) {
          int dx = (int) Math.floor(matrix.getScaleX() * x + matrix.getShearX() * y + matrix.getTranslateX());
          int dy = (int) Math.floor(matrix.getScaleY() * y + matrix.getShearY() * x + matrix.getTranslateY());
          g.fillRect(dx, dy, 1, 1);
        } else {
          dot.setFrame(x - radius, y - radius, size, size);
          g.fill(dot);
        }
      }
    } finally {
      finish(g);
    }
  }
  private static boolean shaderMask(Bitmap source, Paint paint) {
    return paint != null && paint.getShader() != null && source.getConfig() == Bitmap.Config.ALPHA_8;
  }

  // An alpha bitmap modulates the shader before paint alpha, color filtering
  // and blending. No destination-sized image or intermediate layer is needed.
  private void mask(Bitmap source, Rect src, AffineTransform placement, Paint paint) {
    Rect area = new Rect(0, 0, source.getWidth(), source.getHeight());
    boolean whole = src == null || src.equals(area);
    if (!whole) {
      area.set(Math.max(src.left, 0), Math.max(src.top, 0),
          Math.min(src.right, area.right), Math.min(src.bottom, area.bottom));
      if (area.isEmpty()) return;
    }
    var mask = new BitmapShader(source, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP, area);
    var fill = new Paint(paint);
    fill.setStyle(Paint.Style.FILL);
    fill.setShader(new ComposeShader(paint.getShader(), mask, BlendMode.DST_IN));
    if (whole) {
      // A whole image places the paint in bitmap coordinates.
      int count = save();
      try {
        matrix.concatenate(placement);
        drawRect(area, fill);
      } finally {
        restoreToCount(count);
      }
    } else {
      // A cropped image uses the canvas coordinates of the destination.
      Matrix local = new Matrix();
      local.transform().setTransform(placement);
      mask.setLocalMatrix(local);
      draw(placement.createTransformedShape(
          new Rectangle(area.left, area.top, area.width(), area.height())), fill);
    }
  }
  private void image(Bitmap source, Rect src, RectF dst, Paint paint) {
    if (bitmap == null) return;
    int sx = src == null ? 0 : src.left, sy = src == null ? 0 : src.top;
    int sw = src == null ? source.getWidth() : src.right - src.left;
    int sh = src == null ? source.getHeight() : src.bottom - src.top;
    if (sw <= 0 || sh <= 0) return;
    var at = new AffineTransform();
    at.translate(dst.left, dst.top);
    at.scale((dst.right - dst.left) / sw, (dst.bottom - dst.top) / sh);
    at.translate(-sx, -sy);
    if (shaderMask(source, paint)) {
      mask(source, src, at, paint);
      return;
    }
    Graphics2D g = graphics(paint, true);
    if (g == null) return;
    try {
      crop(g, source.drawn(paint), at, sx, sy, sw, sh);
    } finally {
      finish(g);
    }
  }
  private static void crop(Graphics2D g, java.awt.image.BufferedImage image, AffineTransform at,
                           int x, int y, int w, int h) {
    Graphics2D target = (Graphics2D) g.create();
    try {
      target.transform(at);
      target.clipRect(x, y, w, h);
      target.drawImage(image, 0, 0, null);
    } finally {
      target.dispose();
    }
  }

  // Reuse the paint and source pixels for a whole grid. A soft clip blends
  // coverage after each cell, and alpha masks need individual source bounds.
  void drawGrid(Bitmap source, int[] x, int[] y, float[] dx, float[] dy, Paint paint) {
    boolean separate = source == bitmap || shaderMask(source, paint) || clip != null && !clip.solidRect();
    boolean direct = !separate && matrix.isIdentity()
        && dx[0] == (int) dx[0] && dx[dx.length - 1] == (int) dx[dx.length - 1]
        && dy[0] == (int) dy[0] && dy[dy.length - 1] == (int) dy[dy.length - 1];
    Graphics2D g = separate ? null : graphics(paint, true);
    try {
      var pixels = separate ? null : source.drawn(paint);
      var at = new AffineTransform();
      for (int j = 0; j < y.length - 1; ++j) {
        if (dy[j] == dy[j + 1]) continue;
        int h = y[j + 1] - y[j];
        float sy = (dy[j + 1] - dy[j]) / h;
        for (int i = 0; i < x.length - 1; ++i) {
          if (dx[i] == dx[i + 1]) continue;
          if (separate) {
            image(source, new Rect(x[i], y[j], x[i + 1], y[j + 1]),
                new RectF(dx[i], dy[j], dx[i + 1], dy[j + 1]), paint);
            continue;
          }
          int w = x[i + 1] - x[i];
          if (direct && dx[i + 1] - dx[i] == w && dy[j + 1] - dy[j] == h) {
            g.drawImage(pixels, (int) dx[i], (int) dy[j], (int) dx[i + 1], (int) dy[j + 1],
                x[i], y[j], x[i + 1], y[j + 1], null);
            continue;
          }
          at.setToTranslation(dx[i], dy[j]);
          at.scale((dx[i + 1] - dx[i]) / w, sy);
          at.translate(-x[i], -y[j]);
          crop(g, pixels, at, x[i], y[j], w, h);
        }
      }
    } finally {
      if (g != null) finish(g);
    }
  }

  public int getDensity() { return density; }
  public void setDensity(int density) {
    this.density = density;
    if (root != null) root.setDensity(density);
  }
  public void drawPatch(NinePatch patch, Rect dst, Paint paint) {
    if (bitmap != null) patch.render(this, dst.left, dst.top, dst.right, dst.bottom, paint);
  }
  public void drawPatch(NinePatch patch, RectF dst, Paint paint) {
    if (bitmap != null) patch.render(this, dst.left, dst.top, dst.right, dst.bottom, paint);
  }

  public void drawBitmap(Bitmap bitmap, float left, float top, Paint paint) {
    if (this.bitmap == null) return;
    int src = bitmap.getDensity();
    if (density != src && density > 0 && src > 0) {
      // Only the position overload uses density. Explicit rectangles
      // and matrices already describe the caller's destination.
      float scale = (float) density / src;
      if (paint == null) paint = new Paint(Paint.FILTER_BITMAP_FLAG);
      else if (!paint.isFilterBitmap()) {
        paint = new Paint(paint);
        paint.setFilterBitmap(true);
      }
      image(bitmap, null, new RectF(left, top, left + bitmap.getWidth() * scale,
          top + bitmap.getHeight() * scale), paint);
      return;
    }
    if (shaderMask(bitmap, paint)) {
      mask(bitmap, null, AffineTransform.getTranslateInstance(left, top), paint);
      return;
    }
    boolean aligned = (matrix.getType() & ~AffineTransform.TYPE_TRANSLATION) == 0
        && matrix.getTranslateX() == (int) matrix.getTranslateX()
        && matrix.getTranslateY() == (int) matrix.getTranslateY();
    if ((paint == null || aligned) && left == (int) left && top == (int) top) {
      if (aligned && (paint == null || paint.getXfermode() == null)) {
        int alpha = paint == null ? 255 : paint.getAlpha();
        ColorFilter filter = paint == null ? null : paint.getColorFilter();
        if ((alpha == 255 || filter != null) && CanvasClip.copyBitmap(clip, this.bitmap, bitmap,
            left + matrix.getTranslateX(), top + matrix.getTranslateY(), filter, alpha)) return;
      }
      Graphics2D g = graphics(paint, true);
      if (g == null) return;
      try {
        g.drawImage(bitmap.drawn(paint), (int) left, (int) top, null);
      } finally {
        finish(g);
      }
      return;
    }
    image(bitmap, null, new RectF(left, top, left + bitmap.getWidth(), top + bitmap.getHeight()), paint);
  }
  public void drawBitmap(Bitmap bitmap, Rect src, Rect dst, Paint paint) {
    image(bitmap, src, new RectF(dst.left, dst.top, dst.right, dst.bottom), paint);
  }
  public void drawBitmap(Bitmap bitmap, Rect src, RectF dst, Paint paint) {
    image(bitmap, src, dst, paint);
  }
  public void drawBitmap(Bitmap bitmap, Matrix m, Paint paint) {
    if (this.bitmap != null && shaderMask(bitmap, paint)) {
      mask(bitmap, null, m.transform(), paint);
      return;
    }
    Graphics2D g = graphics(paint, true);
    if (g == null) return;
    try {
      g.drawImage(bitmap.drawn(paint), m.transform(), null);
    } finally {
      finish(g);
    }
  }
  public void drawText(String text, float x, float y, Paint paint) {
    if (bitmap == null) return;
    if (text != null && text.isEmpty() && paint != null && paint.usesPlatformText()
        && paint.getShader() == null && paint.getColorFilter() == null && paint.getXfermode() == null) {
      bitmap.source(); // Preserve the recycled-bitmap check without detaching shared pixels.
      return;
    }
    Graphics2D g = graphics(paint);
    if (g == null || text.isEmpty()) {
      if (g != null) finish(g);
      return;
    }
    try {
      if (!TextWidths.HOST_FONTS) {
        // App-defined measurements still run when glyph rendering is unavailable.
        if (!paint.usesPlatformText()) paint.measureText(text);
        return;
      }
      g.setRenderingHint(RenderingHints.KEY_TEXT_ANTIALIASING,
          paint.isAntiAlias() ? RenderingHints.VALUE_TEXT_ANTIALIAS_ON : RenderingHints.VALUE_TEXT_ANTIALIAS_OFF);
      g.setRenderingHint(RenderingHints.KEY_FRACTIONALMETRICS, (paint.getFlags() & Paint.SUBPIXEL_TEXT_FLAG) != 0
          ? RenderingHints.VALUE_FRACTIONALMETRICS_ON : RenderingHints.VALUE_FRACTIONALMETRICS_OFF);
      var font = paint.font();
      Typeface.Scaled.prepareGlyphs(font, text);
      g.setFont(font);
      // Left-aligned fills do not need a separate advance or an outline.
      // Keep the measurement callback for app-defined Paint subclasses.
      float advance = paint.usesPlatformText() && paint.getTextAlign() == Paint.Align.LEFT
          ? 0 : paint.measureText(text);
      float origin = switch (paint.getTextAlign()) {
        case CENTER -> x - advance / 2;
        case RIGHT -> x - advance;
        default -> x;
      };
      // Graphics2D can place individual glyphs differently under scale,
      // rotation or shear. Limit direct fills to one-to-one pixel mapping.
      if (paint.usesPlatformText() && paint.getStyle() == Paint.Style.FILL
          && ventureIsPixelAligned() && Paint.simpleText(text) && !paint.font().hasLayoutAttributes()) {
        g.drawString(text, origin, y);
        return;
      }
      var glyphs = new java.awt.font.TextLayout(text, paint.font(), g.getFontRenderContext());
      if (paint.getStyle() == Paint.Style.FILL) {
        glyphs.draw(g, origin, y);
      } else {
        Shape outline = glyphs.getOutline(AffineTransform.getTranslateInstance(origin, y));
        if (paint.getStyle() == Paint.Style.FILL_AND_STROKE) g.fill(outline);
        g.setStroke(paint.stroke());
        g.draw(outline);
      }
    } finally {
      finish(g);
    }
  }
  public void drawText(String text, int start, int end, float x, float y, Paint paint) {
    drawText(text.substring(start, end), x, y, paint);
  }
  public void drawText(CharSequence text, int start, int end, float x, float y, Paint paint) {
    drawText(android.text.TextUtils.substring(text, start, end), x, y, paint);
  }
  public void drawText(char[] text, int index, int count, float x, float y, Paint paint) {
    drawText(new String(text, index, count), x, y, paint);
  }
}
