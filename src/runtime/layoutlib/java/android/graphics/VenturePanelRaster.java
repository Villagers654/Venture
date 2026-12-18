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

  public void drawPanel(LayoutlibRenderer renderer, View root) {
    VenturePanelRaster previous = recording.get();
    recording.set(this);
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
    }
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
        outline.mRadius < Math.min(r.right, r.bottom) / 4 &&
        (long) r.right * r.bottom >= 1200000) {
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

  static RenderNode panelLayer(RenderNode node) {
    VenturePanelRaster panel = recording.get();
    if (panel == null || panel.submitting || node == null) return node;
    Layer layer = panel.layers.get(node);
    if (layer == null) {
      if (corners(node) == null) return node;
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
    panel.layers.forEach((node, layer) -> {
      Corners c = corners(node);
      layer.bind(node, c);
      if (c != null) {
        panel.restore.add(node);
        node.setClipToOutline(false);
      }
    });
  }

  private static final class Layer {
    final RenderNode wrapper = new RenderNode("Rounded panel");
    Corners previous;

    Layer() { wrapper.setClipToBounds(false); }

    void bind(RenderNode node, Corners corners) {
      if (wrapper.hasDisplayList() && Objects.equals(previous, corners)) return;
      int w = node.getWidth(), h = node.getHeight();
      wrapper.setPosition(0, 0, w, h);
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
      for (int i = 0; i < 4; i++) {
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
  private record Entry(WeakReference<Object> source, long version, Bitmap image) {}
  private static final LruCache<Integer, Entry> rasters = new LruCache<>(48 << 20) {
    @Override protected int sizeOf(Integer key, Entry entry) {
      return entry.image.getAllocationByteCount();
    }
  };

  private static Bitmap find(Object source, long version, int width, int height) {
    Entry e = rasters.get(System.identityHashCode(source));
    return e != null && e.source.refersTo(source) && e.version == version &&
        e.image.getWidth() == width && e.image.getHeight() == height ? e.image : null;
  }

  private static void store(Object source, long version, Bitmap image) {
    rasters.put(System.identityHashCode(source), new Entry(new WeakReference<>(source), version, image));
  }

  private static boolean panelFill(Canvas canvas, int width, int height) {
    long pixels = (long) width * height;
    if (width <= 0 || height <= 0 || pixels < 512 * 1024 || pixels > 5 * 1024 * 1024 ||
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

  static boolean drawBitmap(Canvas canvas, Bitmap src, Rect from, Rect to, Paint paint) {
    if (src == null || to == null || to.left != 0 || to.top != 0 || src.isRecycled() ||
        to.right <= src.getWidth() || to.bottom <= src.getHeight() || paint == null ||
        !paint.isFilterBitmap() || src.getConfig() != Bitmap.Config.ARGB_8888 ||
        src.getColorSpace() == null || !src.getColorSpace().isSrgb() || src.hasGainmap() ||
        (from != null && (from.left != 0 || from.top != 0 || from.right != src.getWidth() ||
                          from.bottom != src.getHeight())) ||
        !panelFill(canvas, to.right, to.bottom)) return false;
    Bitmap image;
    if (src.isMutable()) {
      image = recording.get().scaled(src, to.right, to.bottom);
      if (image == null) return false;
    } else {
      LightingColorFilter tint = paint.getColorFilter() instanceof LightingColorFilter light &&
          (light.getColorAdd() & 0xffffff) == 0 && (long) src.getWidth() * src.getHeight() <= 65536 &&
          paint.getMaskFilter() == null && paint.getShader() == null && !paint.hasShadowLayer() ? light : null;
      int rgb = tint == null ? 0xffffff : tint.getColorMultiply() & 0xffffff;
      long version = ((long) src.getGenerationId() << 24) | rgb;
      image = find(src, version, to.right, to.bottom);
      if (image == null) {
        Bitmap input = rgb == 0xffffff ? src : multiply(src, tint);
        image = Bitmap.createScaledBitmap(input, to.right, to.bottom, true);
        store(src, version, image);
      }
      if (tint != null) {
        paint = new Paint(paint);
        paint.setColorFilter(null);
      }
    }
    // An exact-size blit takes the normal drawBitmap branch above. Retain
    // the caller's paint, including the current animation opacity.
    canvas.drawBitmap(image, null, to, paint);
    return true;
  }

  static boolean drawRect(Canvas canvas, float left, float top, float right, float bottom, Paint paint) {
    if (left != 0 || top != 0 || right != (int) right || bottom != (int) bottom ||
        paint == null || !(paint.getShader() instanceof LinearGradient gradient) ||
        paint.getStyle() != Paint.Style.FILL ||
        paint.getAlpha() != 255 || paint.getXfermode() != null || paint.getColorFilter() != null ||
        paint.getMaskFilter() != null || paint.getPathEffect() != null || paint.hasShadowLayer() ||
        gradient.colorSpace() == null || !gradient.colorSpace().isSrgb() ||
        !panelFill(canvas, (int) right, (int) bottom) || gradient.getLocalMatrix(new Matrix())) return false;
    int width = (int) right, height = (int) bottom;
    Bitmap image = find(gradient, paint.getFlags(), width, height);
    if (image == null) {
      image = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
      Canvas raster = new Canvas(image);
      raster.drawRect(left, top, right, bottom, paint);
      raster.setBitmap(null);
      store(gradient, paint.getFlags(), image);
    }
    canvas.drawBitmap(image, null, new Rect(0, 0, width, height), null);
    return true;
  }
}
