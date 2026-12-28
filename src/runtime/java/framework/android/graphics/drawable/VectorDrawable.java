package android.graphics.drawable;

import android.content.res.Resources;
import android.graphics.*;
import android.view.View;
import com.venture.runtime.BinaryResources.Node;

/** Android vector artwork rendered into a bitmap at the target canvas scale. */
public class VectorDrawable extends Drawable {
  private static final int MAX_CACHE_SIZE = 2048;
  public final Node definition;
  private VectorPicture picture;
  private int alpha = 255, width, height;
  private Insets insets = Insets.NONE;
  private ColorFilter colorFilter;
  private boolean mirrored;
  private Bitmap cache, previous, cropped;
  private int repeats, cropLeft, cropTop;
  private boolean dirty = true;
  private Paint paint;
  private Matrix matrix;
  private float[] values;

  public VectorDrawable() { definition = null; }
  // Keep the original node constructor available to the resource bridge.
  public VectorDrawable(Node root) {
    definition = root;
    if (root != null) {
      Resources res = Resources.getSystem();
      new DrawableInflater(res, null).apply(this, new DrawableAttrs(res, null, root));
    }
  }
  VectorDrawable(Node root, VectorPicture original) {
    definition = root;
    picture = original;
  }

  void inflateVector(DrawableAttrs a) {
    picture = new VectorPicture(a);
    dimensions(a.resources);
    dirty = true;
    previous = null;
    themeSource = !picture.themed ? null : definition == a.node ? a.node.copy() : a.node;
  }

  // Animated drawables install their own drawing commands once. The original
  // picture in ConstantState remains immutable and available to other copies.
  void bindAnimation(VectorPicture.Group root) {
    picture = new VectorPicture(picture, root);
    previous = null;
    dirty = true;
  }
  void animationChanged() {
    if (!dirty) {
      dirty = true;
      previous = null;
      invalidateSelf();
    }
  }

  private void dimensions(Resources resources) {
    if (picture == null) return;
    float scale = resources == null ? 1 : (float) resources.getDisplayMetrics().densityDpi / picture.density;
    width = Math.max(1, Math.round(picture.width * scale));
    height = Math.max(1, Math.round(picture.height * scale));
    Insets i = picture.insets;
    insets = scale == 1 ? i : Insets.of((int) (i.left * scale), (int) (i.top * scale),
        (int) (i.right * scale), (int) (i.bottom * scale));
  }

  @Override public int getIntrinsicWidth() { return width; }
  @Override public int getIntrinsicHeight() { return height; }
  @Override public Insets getOpticalInsets() { return insets; }

  @Override public void setAlpha(int value) {
    value = Math.clamp(value, 0, 255);
    if (alpha != value) {
      alpha = value;
      invalidateSelf();
    }
  }
  @Override public int getAlpha() { return alpha; }
  @Override public void setColorFilter(ColorFilter filter) {
    if (colorFilter != filter) {
      colorFilter = filter;
      invalidateSelf();
    }
  }
  @Override public ColorFilter getColorFilter() { return colorFilter; }
  @Override public int getOpacity() {
    return alpha == 0 ? PixelFormat.TRANSPARENT : PixelFormat.TRANSLUCENT;
  }
  @Override public void setAutoMirrored(boolean value) {
    if (mirrored != value) {
      mirrored = value;
      invalidateSelf();
    }
  }
  @Override public boolean isAutoMirrored() { return mirrored; }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    if (mirrored) invalidateSelf();
    return mirrored;
  }
  @Override public boolean isStateful() {
    return super.isStateful() || picture != null && picture.stateful;
  }
  @Override public boolean hasFocusStateSpecified() {
    return super.hasFocusStateSpecified() || picture != null && picture.focus;
  }
  @Override protected boolean onStateChange(int[] states) {
    boolean changed = super.onStateChange(states);
    if (picture != null && picture.stateful) {
      previous = null;
      dirty = true;
      changed = true;
    }
    return changed;
  }

  // Icons can have a wide transparent border. After repeated draws at
  // one size, spend the small second-raster budget on the visible part.
  private void trim(int w, int h) {
    int l = w, t = h, r = 0, b = 0;
    for (int y = 0; y < h; ++y) {
      int x = 0;
      while (x < w && cache.getPixel(x, y) >>> 24 == 0) ++x;
      if (x == w) continue;
      l = Math.min(x, l);
      t = Math.min(y, t);
      b = y + 1;
      x = w;
      while (x > r && cache.getPixel(x - 1, y) >>> 24 == 0) --x;
      r = x;
    }
    if (l < r && 8 * (r - l) * (b - t) <= 7 * w * h) {
      previous = null;
      cropped = Bitmap.createBitmap(cache, l, t, r - l, b - t);
      cropLeft = l;
      cropTop = t;
    }
  }

  @Override public void draw(Canvas canvas) {
    Rect bounds = getBounds();
    int width = bounds.width(), height = bounds.height();
    if (width <= 0 || height <= 0 || alpha == 0 || picture == null) return;
    int w = width, h = height;
    boolean aligned = canvas.ventureIsPixelAligned();
    if (!aligned) {
      if (matrix == null) {
        matrix = new Matrix();
        values = new float[9];
      }
      canvas.getMatrix(matrix);
      matrix.getValues(values);
      if (values[Matrix.MSKEW_X] == 0 && values[Matrix.MSKEW_Y] == 0) {
        w = (int) (width * Math.abs(values[Matrix.MSCALE_X]));
        h = (int) (height * Math.abs(values[Matrix.MSCALE_Y]));
        if (w == 0 || h == 0) return;
      }
    }
    w = Math.min(w, MAX_CACHE_SIZE);
    h = Math.min(h, MAX_CACHE_SIZE);
    boolean resize = cache == null || cache.getWidth() != w || cache.getHeight() != h;
    if (dirty || resize) {
      cropped = null;
      repeats = 0;
    }
    if (resize) {
      // Keep at most one additional icon-sized raster for controls
      // which alternate between their resting and pressed dimensions.
      Bitmap old = dirty ? null : cache;
      if (previous != null && previous.getWidth() == w && previous.getHeight() == h) {
        cache = previous;
        dirty = false;
      } else {
        cache = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        // Already sized for the destination. A trimmed copy inherits this.
        cache.setDensity(Bitmap.DENSITY_NONE);
        dirty = true;
      }
      previous = old != null && old.getByteCount() <= 32768 ? old : null;
    } else if (dirty) cache.eraseColor(0);
    if (dirty) {
      picture.draw(cache, getState());
      dirty = false;
    }

    // Apply root alpha and tint once to the composite, including overlapping paths.
    if (paint == null) paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    paint.setAlpha(alpha);
    paint.setColorFilter(colorFilter != null ? colorFilter : tintFilter());
    boolean flip = mirrored && getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
    int save = 0;
    if (flip) {
      save = canvas.save();
      canvas.translate((float) bounds.left + bounds.right, 0);
      canvas.scale(-1, 1);
    }
    try {
      // A color filter can change transparent pixels. Keep the full
      // image when resampling or outside the range of exact float offsets.
      if (!flip && aligned && width == w && height == h && paint.getColorFilter() == null && cache.getByteCount() <= 32768
          && bounds.left > -8388608 && bounds.top > -8388608 && bounds.right < 8388608 && bounds.bottom < 8388608) {
        if (repeats < 8 && ++repeats == 8) trim(w, h);
        if (cropped != null) {
          canvas.drawBitmap(cropped, bounds.left + cropLeft, bounds.top + cropTop, paint);
          return;
        }
      }
      if (width == w && height == h) canvas.drawBitmap(cache, bounds.left, bounds.top, paint);
      else canvas.drawBitmap(cache, null, bounds, paint);
    } finally {
      if (flip) canvas.restoreToCount(save);
    }
  }

  @Override public ConstantState getConstantState() { return snapshotVector(definition); }

  // AnimatedVectorDrawable owns its theme source and never exposes its child.
  // Its copies can therefore omit the editable XML tree entirely.
  ConstantState animationState() { return snapshotVector(null); }

  ConstantState snapshotVector(Node source) {
    VectorPicture original = picture;
    int opacity = alpha;
    boolean mirror = mirrored;
    return new VectorState(snapshot(() -> {
      VectorDrawable d = new VectorDrawable(source == null ? null : source.copy(), original);
      d.alpha = opacity;
      d.mirrored = mirror;
      return d;
    }));
  }

  private static final class VectorState extends ConstantState {
    final ConstantState state;
    VectorState(ConstantState state) { this.state = state; }
    @Override public int getChangingConfigurations() { return state.getChangingConfigurations(); }
    @Override public boolean canApplyTheme() { return state.canApplyTheme(); }
    @Override public Drawable newDrawable() { return newDrawable(null); }
    @Override public Drawable newDrawable(Resources resources) {
      VectorDrawable d = (VectorDrawable) state.newDrawable();
      d.dimensions(resources);
      return d;
    }
  }
}
