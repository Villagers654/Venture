package android.graphics.drawable;

import android.content.res.Resources;
import android.graphics.*;
import android.util.DisplayMetrics;

/** Stretchable PNG artwork. Each instance owns its paint, bounds and target density. */
public class NinePatchDrawable extends Drawable {
  private NinePatch patch;
  private Insets padding;
  private int density;
  private boolean mirrored;
  private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.DITHER_FLAG);

  NinePatchDrawable() {}
  public NinePatchDrawable(Resources resources, Bitmap bitmap, byte[] chunk, Rect padding, String name) {
    this(resources, new NinePatch(bitmap, chunk, name));
    if (padding != null) this.padding = Insets.of(padding);
  }
  public NinePatchDrawable(Bitmap bitmap, byte[] chunk, Rect padding, String name) {
    this(null, bitmap, chunk, padding, name);
  }
  public NinePatchDrawable(NinePatch patch) { this(null, patch); }
  public NinePatchDrawable(Resources resources, NinePatch patch) {
    this.patch = patch;
    padding = patch.getPadding();
    density = resources == null ? patch.getDensity() : resources.getDisplayMetrics().densityDpi;
    if (density == 0) density = DisplayMetrics.DENSITY_DEFAULT;
  }

  Bitmap bitmap() { return patch.getBitmap(); }
  void inflatePatch(DrawableAttrs a, Drawable source) {
    if (!(source instanceof NinePatchDrawable d)) throw new IllegalArgumentException("Missing nine-patch source");
    patch = d.patch;
    padding = d.padding;
    density = d.density;
    setFilterBitmap(a.flag("filter", isFilterBitmap()));
  }

  public void setTargetDensity(Canvas canvas) { setTargetDensity(canvas.getDensity()); }
  public void setTargetDensity(DisplayMetrics metrics) { setTargetDensity(metrics.densityDpi); }
  public void setTargetDensity(int target) {
    if (target == 0) target = DisplayMetrics.DENSITY_DEFAULT;
    if (density != target) {
      density = target;
      invalidateSelf();
    }
  }
  private float scale() {
    int src = patch.getDensity();
    return src == 0 ? 1 : (float) density / src;
  }
  @Override public int getIntrinsicWidth() { return Math.max(1, Math.round(patch.getWidth() * scale())); }
  @Override public int getIntrinsicHeight() { return Math.max(1, Math.round(patch.getHeight() * scale())); }
  private boolean flip() { return mirrored && getLayoutDirection() == 1; }
  @Override public boolean getPadding(Rect out) {
    float f = scale();
    boolean rtl = flip();
    out.set(Math.round((rtl ? padding.right : padding.left) * f), Math.round(padding.top * f),
        Math.round((rtl ? padding.left : padding.right) * f), Math.round(padding.bottom * f));
    return (out.left | out.top | out.right | out.bottom) != 0;
  }
  @Override public Insets getOpticalInsets() {
    Insets i = patch.getOpticalInsets();
    if (i == Insets.NONE) return i;
    float f = scale();
    boolean rtl = flip();
    return Insets.of(Math.round((rtl ? i.right : i.left) * f), Math.round(i.top * f),
        Math.round((rtl ? i.left : i.right) * f), Math.round(i.bottom * f));
  }
  @Override public void getOutline(Outline outline) {
    Insets i = patch.getOutlineInsets();
    Rect r = getBounds();
    if (i == null || r.isEmpty()) {
      super.getOutline(outline);
      return;
    }
    float f = scale();
    outline.setRoundRect(r.left + (int) Math.ceil(i.left * f), r.top + (int) Math.ceil(i.top * f),
        r.right - (int) Math.ceil(i.right * f), r.bottom - (int) Math.ceil(i.bottom * f), patch.getOutlineRadius() * f);
    outline.setAlpha(patch.getOutlineAlpha() * getAlpha() / 255f);
  }
  @Override public Region getTransparentRegion() { return patch.getTransparentRegion(getBounds()); }

  @Override public void draw(Canvas canvas) {
    Rect bounds = getBounds();
    if (bounds.isEmpty()) return;
    boolean tint = paint.getColorFilter() == null && tintFilter() != null;
    if (tint) paint.setColorFilter(tintFilter());
    boolean rtl = flip();
    float factor = canvas.getDensity() == 0 ? scale() : 1;
    int save = rtl || factor != 1 ? canvas.save() : 0;
    try {
      if (rtl) {
        canvas.translate((float) bounds.left + bounds.right, 0);
        canvas.scale(-1, 1);
      }
      if (factor == 1) canvas.drawPatch(patch, bounds, paint);
      else {
        canvas.translate(bounds.left, bounds.top);
        canvas.scale(factor, factor);
        canvas.drawPatch(patch, new RectF(0, 0, bounds.width() / factor, bounds.height() / factor), paint);
      }
    } finally {
      if (save != 0) canvas.restoreToCount(save);
      if (tint) paint.setColorFilter(null);
    }
  }
  public Paint getPaint() { return paint; }
  @Override public int getAlpha() { return paint.getAlpha(); }
  @Override public void setAlpha(int value) {
    if (value != paint.getAlpha()) {
      paint.setAlpha(value);
      invalidateSelf();
    }
  }
  @Override public void setColorFilter(ColorFilter colorFilter) {
    if (colorFilter != paint.getColorFilter()) {
      paint.setColorFilter(colorFilter);
      invalidateSelf();
    }
  }
  @Override public ColorFilter getColorFilter() { return paint.getColorFilter(); }
  @Override public void setFilterBitmap(boolean filter) {
    if (paint.isFilterBitmap() != filter) {
      paint.setFilterBitmap(filter);
      invalidateSelf();
    }
  }
  @Override public boolean isFilterBitmap() { return paint.isFilterBitmap(); }
  @Override public void setDither(boolean dither) {
    if (paint.isDither() != dither) {
      paint.setDither(dither);
      invalidateSelf();
    }
  }
  @Override public void setAutoMirrored(boolean mirror) {
    if (mirror != mirrored) {
      mirrored = mirror;
      invalidateSelf();
    }
  }
  @Override public boolean isAutoMirrored() { return mirrored; }
  @Override public int getOpacity() {
    return patch.hasAlpha() || getAlpha() < 255 ? PixelFormat.TRANSLUCENT : PixelFormat.OPAQUE;
  }

  @Override public ConstantState getConstantState() {
    NinePatch original = patch;
    Insets insets = padding;
    int dpi = density;
    boolean mirror = mirrored;
    Paint saved = new Paint(paint);
    return snapshot(() -> {
      var d = new NinePatchDrawable(original);
      d.padding = insets;
      d.density = dpi;
      d.mirrored = mirror;
      d.paint.set(saved);
      return d;
    });
  }
  @Override void restoreDensity(Resources resources) {
    setTargetDensity(resources.getDisplayMetrics());
  }
}
