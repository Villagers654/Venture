package android.graphics;

import android.util.LruCache;
import android.view.LayoutlibRenderer;
import android.view.View;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.WeakHashMap;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Layoutlib replays its display lists on the CPU. Fading a panel can resample
 * several megapixels of unchanging artwork on every draw. Record those large
 * fills at panel resolution once and leave compositing and animation to HWUI.
 */
@SuppressWarnings("deprecation")
public final class VenturePanelRaster {
  private static final ThreadLocal<VenturePanelRaster> recording = new ThreadLocal<>();
  private final Map<RenderNode, Layer> layers = new WeakHashMap<>();
  private final List<RenderNode> restore = new ArrayList<>();
  private ScaledBitmap backdrop;
  private boolean submitting;
  private int width, height;
  private HardwareRenderer capture;
  private Layer fading;

  public void drawPanel(LayoutlibRenderer renderer, View root) {
    VenturePanelRaster previous = recording.get();
    recording.set(this);
    width = root.getWidth();
    height = root.getHeight();
    try {
      renderer.draw(List.of(root));
    } finally {
      // LayoutlibRenderer fences the RenderThread before returning. Restore
      // the app's clipping properties even when image acquisition fails.
      for (RenderNode node : restore) node.setClipToOutline(true);
      restore.clear();
      submitting = false;
      if (previous == null) recording.remove();
      else recording.set(previous);
      // Once the live list is back on the main renderer, release the
      // secondary renderer's reference to it and all its descendants.
      if (fading == null) close();
    }
  }

  public void close() {
    if (capture != null) capture.destroy();
    capture = null;
    fading = null;
  }

  // Neither a parent's display list nor its invalidation region describes
  // which of its children changed. Keep dependencies with each recorded
  // list, and allow a cached group only when its own opacity alone changed.
  private static final AtomicLong revision = new AtomicLong();

  static final class Content {
    long change = revision.incrementAndGet();
    long alpha, checked;
    List<RenderNode> children;
    Map<Bitmap, Integer> images;

    boolean unchanged(long since, long check, int depth) {
      if (depth > 64 || change > since || (depth > 0 && alpha > since)) return false;
      if (checked == check) return true;  // shared descendants
      if (images != null) for (var e : images.entrySet())
        if (e.getKey().isRecycled() || e.getKey().getGenerationId() != e.getValue()) return false;
      if (children != null) for (RenderNode child : children) {
        Content list = child.ventureContent;
        if (list == null || !child.hasDisplayList() || !list.unchanged(since, check, depth + 1)) return false;
      }
      checked = check;
      return true;
    }
  }

  static void begin(RenderNode node) {
    VenturePanelRaster panel = recording.get();
    node.ventureContent = panel == null || panel.submitting ? null : new Content();
  }

  static void uncacheable(RenderNode node) {
    if (node != null) node.ventureContent = null;
  }

  static void changed(boolean changed, RenderNode node, boolean alpha) {
    Content list = node.ventureContent;
    if (!changed || list == null) return;
    VenturePanelRaster panel = recording.get();
    if (panel != null && panel.submitting) return;
    if (alpha) list.alpha = revision.incrementAndGet();
    else list.change = revision.incrementAndGet();
  }

  static void noteBitmap(Canvas canvas, Bitmap image) {
    if (!(canvas instanceof RecordingCanvas c) || c.mNode == null || image == null) return;
    Content list = c.mNode.ventureContent;
    if (list == null || !image.isMutable()) return;
    if (list.images == null) list.images = new java.util.IdentityHashMap<>();
    list.images.put(image, image.getGenerationId());
  }

  private boolean fullPanel(RenderNode node) {
    long area = (long) width * height;
    return area >= 192 * 1024 && area <= 5 * 1024 * 1024 && node.getWidth() == width &&
        node.getHeight() == height && node.getLeft() == 0 && node.getTop() == 0 &&
        node.hasIdentityMatrix() && node.hasOverlappingRendering() && !node.getClipToBounds() &&
        !node.getClipToOutline() && !node.getUseCompositingLayer() && node.getElevation() == 0 &&
        node.getTranslationZ() == 0;
  }

  // On the CPU pipeline a full-panel antialiased clip masks every draw
  // in the subtree. Composite a large rounded panel once and cut off just
  // the four corners. Keep the original node and its live display list.
  private record Corners(int width, int height, float radius) {}
  private static final Map<RenderNode, Corners> outlines =
      Collections.synchronizedMap(new WeakHashMap<>());

  static void noteOutline(RenderNode node, Outline outline) {
    Rect r = outline != null && outline.mMode == Outline.MODE_ROUND_RECT ? outline.mRect : null;
    if (r != null && r.left == 0 && r.top == 0 && outline.mRadius >= 16 &&
        outline.mRadius <= Math.min(r.right, r.bottom) / 2f &&
        (long) r.right * r.bottom >= 16 * 1024) {
      outlines.put(node, new Corners(r.right, r.bottom, outline.mRadius));
    } else {
      outlines.remove(node);
    }
  }

  private static Corners corners(RenderNode node) {
    if (!node.getClipToOutline() || node.getLeft() != 0 || node.getTop() != 0 ||
        !node.hasIdentityMatrix() || node.getElevation() != 0 || node.getTranslationZ() != 0 ||
        node.getAlpha() != 1 || node.getUseCompositingLayer()) return null;
    Corners c = outlines.get(node);
    return c != null && c.width == node.getWidth() && c.height == node.getHeight() ? c : null;
  }

  static RenderNode panelLayer(RecordingCanvas canvas, RenderNode node) {
    VenturePanelRaster panel = recording.get();
    if (panel == null || panel.submitting || node == null) return node;
    Content parent = canvas.mNode == null ? null : canvas.mNode.ventureContent;
    if (parent != null) {
      if (parent.children == null) parent.children = new ArrayList<>();
      parent.children.add(node);
    }
    Layer layer = panel.layers.get(node);
    if (layer == null) {
      if (corners(node) == null && !panel.fullPanel(node)) return node;
      panel.layers.put(node, layer = new Layer());
    }
    return layer.wrapper;
  }

  // Called after the view hierarchy finishes recording, just before
  // syncAndDrawFrame. A property or bitmap can change independently of
  // the parent's display list, so check both on every submitted frame.
  public static void prepareLayers() {
    VenturePanelRaster panel = recording.get();
    if (panel == null || panel.submitting) return;
    panel.submitting = true;
    if (panel.backdrop != null) panel.backdrop.refresh();
    RenderNode candidate = null;
    for (var entry : panel.layers.entrySet()) {
      RenderNode node = entry.getKey();
      Layer layer = entry.getValue();
      Corners c = corners(node);
      float alpha = node.getAlpha();
      // Wait for consecutive opacity changes. A single translucent draw
      // costs less to render normally than to build a new layer.
      boolean moving = alpha > 0 && alpha < 1 && alpha != layer.alpha;
      boolean reuse = moving && layer.moving && candidate == null &&
          (panel.fading == null || panel.fading == layer) &&
          panel.fullPanel(node) && node.ventureContent != null && node.hasDisplayList() &&
          node.ventureContent.unchanged(layer.version, revision.incrementAndGet(), 0);
      layer.alpha = alpha;
      layer.moving = moving;
      layer.version = revision.get();
      if (reuse) candidate = node;
      if (!layer.wrapper.hasDisplayList()) layer.cached = false;
      if (!reuse || !layer.cached) layer.bind(node, c);
      if (c != null) {
        panel.restore.add(node);
        node.setClipToOutline(false);
      }
    }
    // Bind the live descendants, including rounded corners, before taking
    // a snapshot. Only one full-size bitmap can be active in a window.
    panel.fading = candidate == null ? null : panel.layers.get(candidate);
    if (candidate != null) panel.updateFade(candidate, panel.fading);
  }

  private void updateFade(RenderNode node, Layer layer) {
    if (!layer.cached) {
      Bitmap image;
      node.setAlpha(1);
      try {
        image = snapshot(node);
      } finally {
        node.setAlpha(layer.alpha);
      }
      if (image == null) { fading = null; return; }
      RecordingCanvas c = layer.wrapper.beginRecording();
      try {
        c.drawBitmap(image, null, new Rect(0, 0, width, height), null);
      } finally {
        layer.wrapper.endRecording();
      }
      layer.cached = true;
    }
    layer.wrapper.setAlpha(layer.alpha);
  }

  // Layoutlib's CPU renderer has no createHardwareBitmap implementation.
  // Keep the original list attached while the main renderer draws its
  // bitmap. Detaching the last parent would discard the live display list.
  private Bitmap snapshot(RenderNode node) {
    if (capture == null) capture = new HardwareRenderer();
    try (var reader = android.media.ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 1)) {
      capture.setOpaque(false);
      capture.setSurface(reader.getSurface());
      try {
        capture.setContentRoot(node);
        capture.forceDrawNextFrame();
        capture.createRenderRequest().setWaitForPresent(true).syncAndDraw();
        capture.fence();
        try (var image = reader.acquireNextImage()) {
          if (image == null) return null;
          var plane = image.getPlanes()[0];
          // Only consume a complete, tightly packed RGBA frame.
          if (plane.getRowStride() != width * 4 || plane.getPixelStride() != 4 ||
              plane.ventureRawBuffer().remaining() < width * height * 4) return null;
          Bitmap copy = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
          copy.ventureRawPixelsFromBuffer(plane.ventureRawBuffer());
          return copy;
        }
      } finally {
        capture.setSurface(null);
      }
    }
  }

  private static final class Layer {
    final RenderNode wrapper = new RenderNode("Panel layer");
    Corners previous;
    long version;
    float alpha = 1;
    boolean moving, cached;

    Layer() {
      wrapper.setClipToBounds(false);
      wrapper.setHasOverlappingRendering(false);
    }

    void bind(RenderNode node, Corners corners) {
      wrapper.setPosition(0, 0, node.getWidth(), node.getHeight());
      if (!cached && wrapper.hasDisplayList() && Objects.equals(previous, corners)) return;
      wrapper.setAlpha(1);
      cached = false;
      RecordingCanvas c = wrapper.beginRecording();
      try {
        if (corners == null) c.drawRenderNode(node);
        else drawRounded(c, node, corners);
      } finally {
        wrapper.endRecording();
      }
      previous = corners;
    }

    private static void drawRounded(RecordingCanvas c, RenderNode node, Corners corners) {
      int w = corners.width, h = corners.height;
      int count = c.saveLayer(0, 0, w, h, null);
      c.clipRect(0, 0, w, h);
      c.drawRenderNode(node);
      Path cut = new Path();
      cut.addRoundRect(0, 0, w, h, corners.radius, corners.radius, Path.Direction.CW);
      cut.toggleInverseFillType();
      Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
      p.setBlendMode(BlendMode.DST_OUT);
      int side = (int) Math.ceil(corners.radius) + 1;
      if (side * 2 >= Math.min(w, h)) {
        // A circle or capsule has touching corners. Mask each pixel once.
        c.drawPath(cut, p);
      } else for (int i = 0; i < 4; i++) {
        int x = (i & 1) == 0 ? 0 : w - side, y = i < 2 ? 0 : h - side;
        c.save();
        c.clipRect(x, y, x + side, y + side);
        c.drawPath(cut, p);
        c.restore();
      }
      c.restoreToCount(count);
    }
  }

  // A mutable image may change even if the display list is replayed
  // without re-recording. Keep one such backdrop per window, updating
  // the bitmap already referenced by the display list in place.
  private static final class ScaledBitmap {
    final WeakReference<Bitmap> source;
    final Bitmap image;
    int generation;

    ScaledBitmap(Bitmap src, int w, int h) {
      source = new WeakReference<>(src);
      image = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
      redraw(src);
    }

    void refresh() {
      Bitmap src = source.get();
      if (src != null && !src.isRecycled() && generation != src.getGenerationId()) redraw(src);
    }

    void redraw(Bitmap src) {
      generation = src.getGenerationId();
      Paint copy = new Paint(Paint.FILTER_BITMAP_FLAG);
      copy.setBlendMode(BlendMode.SRC);
      Canvas canvas = new Canvas(image);
      canvas.drawBitmap(src, null, new Rect(0, 0, image.getWidth(), image.getHeight()), copy);
      canvas.setBitmap(null);
    }
  }

  private Bitmap scaled(Bitmap src, int w, int h) {
    if ((long) w * h > 3 * 1024 * 1024) return null;
    if (backdrop == null || backdrop.source.get() == null) backdrop = new ScaledBitmap(src, w, h);
    return backdrop.source.refersTo(src) && backdrop.image.getWidth() == w &&
        backdrop.image.getHeight() == h ? backdrop.image : null;
  }

  // Bound immutable fills across all the virtual displays. A live display
  // list may still draw an evicted image, so never recycle it on eviction.
  private record Key(int id, Rect crop) {}
  private record Entry(WeakReference<Object> source, long version, Bitmap image) {}
  private static final LruCache<Key, Entry> rasters = new LruCache<>(48 << 20) {
    @Override protected int sizeOf(Key key, Entry entry) {
      return entry.image.getAllocationByteCount();
    }
  };

  private static Bitmap find(Object source, Rect crop, long version, int width, int height) {
    Entry e = rasters.get(new Key(System.identityHashCode(source), crop));
    return e != null && e.source.refersTo(source) && e.version == version &&
        e.image.getWidth() == width && e.image.getHeight() == height ? e.image : null;
  }

  private static void store(Object source, Rect crop, long version, Bitmap image) {
    Key key = new Key(System.identityHashCode(source), crop == null ? null : new Rect(crop));
    rasters.put(key, new Entry(new WeakReference<>(source), version, image));
  }

  private static boolean panelFill(Canvas canvas, int width, int height) {
    long pixels = (long) width * height;
    if (width <= 0 || height <= 0 || pixels < 16 * 1024 || pixels > 5 * 1024 * 1024 ||
        recording.get() == null || !(canvas instanceof RecordingCanvas c) || c.mNode == null ||
        width != c.mNode.getWidth() || height < c.mNode.getHeight() || !c.mNode.hasIdentityMatrix())
      return false;
    Matrix matrix = c.getMatrix();
    if (matrix.isIdentity()) return true;
    // A centered crop can translate a full-width picture by whole rows.
    // Keep fractional placement, rotation and scaling on the original path.
    float[] values = new float[9];
    matrix.getValues(values);
    matrix.setTranslate((int) values[Matrix.MTRANS_X], (int) values[Matrix.MTRANS_Y]);
    return matrix.equals(c.getMatrix());
  }

  // A pure RGB multiplier leaves alpha unchanged and commutes with bilinear
  // interpolation. Apply it to a thumbnail once instead of running a color
  // filter on the entire panel on every replay. An additive term can clip
  // before interpolation, so leave those filters on the final draw.
  private static Bitmap multiply(Bitmap src, LightingColorFilter filter) {
    int w = src.getWidth(), h = src.getHeight();
    Bitmap result = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    Paint copy = new Paint();
    copy.setBlendMode(BlendMode.SRC);
    copy.setColorFilter(filter);
    Canvas canvas = new Canvas(result);
    canvas.drawBitmap(src, null, new Rect(0, 0, w, h), copy);
    canvas.setBitmap(null);
    return result;
  }

  // Thumbnails decoded as RGBA often contain only opaque pixels. Check
  // small immutable sources once when scaling, never the panel itself.
  private static boolean opaqueThumbnail(Bitmap src) {
    if (!src.hasAlpha()) return true;
    int w = src.getWidth(), h = src.getHeight();
    if ((long) w * h > 65536) return false;
    int[] pixels = new int[w * h];
    src.getPixels(pixels, 0, w, 0, 0, w, h);
    for (int pixel : pixels) if ((pixel >>> 24) != 255) return false;
    return true;
  }

  static boolean drawBitmap(Canvas canvas, Bitmap src, Rect from, Rect to, Paint paint) {
    if (src == null || to == null || to.left != 0 || to.top != 0 || src.isRecycled() ||
        to.right <= src.getWidth() || to.bottom <= src.getHeight() || paint == null ||
        !paint.isFilterBitmap() || src.getConfig() != Bitmap.Config.ARGB_8888 ||
        src.getColorSpace() == null || !src.getColorSpace().isSrgb() || src.hasGainmap() ||
        !panelFill(canvas, to.right, to.bottom)) return false;
    Rect crop = from != null && (from.left != 0 || from.top != 0 || from.right != src.getWidth() ||
        from.bottom != src.getHeight()) ? from : null;
    if (crop != null && (src.isMutable() || crop.isEmpty() || crop.left < 0 || crop.top < 0 ||
        crop.right > src.getWidth() || crop.bottom > src.getHeight())) return false;
    Bitmap image;
    if (src.isMutable()) {
      // Reserve the one mutable backdrop for large fills. Immutable posters
      // can share the bounded cache whether cropped or shown in full.
      if ((long) to.right * to.bottom < 512 * 1024) return false;
      image = recording.get().scaled(src, to.right, to.bottom);
      if (image == null) return false;
    } else {
      LightingColorFilter tint = paint.getColorFilter() instanceof LightingColorFilter light &&
          (light.getColorAdd() & 0xffffff) == 0 && (long) src.getWidth() * src.getHeight() <= 65536 &&
          paint.getMaskFilter() == null && paint.getShader() == null && !paint.hasShadowLayer() ? light : null;
      int rgb = tint == null ? 0xffffff : tint.getColorMultiply() & 0xffffff;
      int shade = rgb & 255;
      boolean dim = tint != null && rgb == shade * 0x010101 && paint.getAlpha() == 255 &&
          paint.getXfermode() == null;
      long version = ((long) src.getGenerationId() << 24) | (dim ? 0xffffff : rgb);
      image = find(src, crop, version, to.right, to.bottom);
      if (image == null) {
        Bitmap input = dim || rgb == 0xffffff ? src : multiply(src, tint);
        image = Bitmap.createBitmap(to.right, to.bottom, Bitmap.Config.ARGB_8888);
        Canvas raster = new Canvas(image);
        raster.drawBitmap(input, crop, to, new Paint(Paint.FILTER_BITMAP_FLAG));
        raster.setBitmap(null);
        if (opaqueThumbnail(src)) image.setHasAlpha(false);
        store(src, crop, version, image);
      }
      if (tint != null && (!dim || !image.hasAlpha())) {
        paint = new Paint(paint);
        paint.setColorFilter(null);
        // A black overlay is an RGB multiplier on an opaque background.
        // Animate just its opacity while reusing the same scaled pixels.
        if (dim && shade != 255) {
          canvas.drawBitmap(image, null, to, paint);
          Paint dark = new Paint();
          dark.setColor((255 - shade) << 24);
          canvas.drawRect(to, dark);
          return true;
        }
      }
    }
    // An exact-size blit takes the normal drawBitmap branch above. Retain
    // the caller's paint, including the current animation opacity.
    canvas.drawBitmap(image, null, to, paint);
    return true;
  }

  static boolean drawRect(Canvas canvas, float left, float top, float right, float bottom, Paint paint) {
    if (left != 0 || top != 0 || right * bottom < 512 * 1024 ||
        right != (int) right || bottom != (int) bottom ||
        paint == null || !(paint.getShader() instanceof LinearGradient gradient) ||
        paint.getStyle() != Paint.Style.FILL ||
        paint.getAlpha() != 255 || paint.getXfermode() != null || paint.getColorFilter() != null ||
        paint.getMaskFilter() != null || paint.getPathEffect() != null || paint.hasShadowLayer() ||
        gradient.colorSpace() == null || !gradient.colorSpace().isSrgb() ||
        !panelFill(canvas, (int) right, (int) bottom) || gradient.getLocalMatrix(new Matrix())) return false;
    int width = (int) right, height = (int) bottom;
    Bitmap image = find(gradient, null, paint.getFlags(), width, height);
    if (image == null) {
      image = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
      Canvas raster = new Canvas(image);
      raster.drawRect(left, top, right, bottom, paint);
      raster.setBitmap(null);
      store(gradient, null, paint.getFlags(), image);
    }
    canvas.drawBitmap(image, null, new Rect(0, 0, width, height), null);
    return true;
  }
}
