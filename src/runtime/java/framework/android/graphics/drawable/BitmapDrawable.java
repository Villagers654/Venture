package android.graphics.drawable;

import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Shader.TileMode;
import android.graphics.ColorFilter;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.util.DisplayMetrics;
import android.view.Gravity;

public class BitmapDrawable extends Drawable {
  private android.graphics.Bitmap bitmap;
  private TileMode tileX, tileY;
  private boolean rebuild;
  private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.DITHER_FLAG);
  @Deprecated public BitmapDrawable(android.graphics.Bitmap bitmap) { this(null, bitmap); }
  @Deprecated public BitmapDrawable() { this(null, (android.graphics.Bitmap) null); }
  public BitmapDrawable(android.content.res.Resources resources) { this(resources, (android.graphics.Bitmap) null); }
  public BitmapDrawable(android.content.res.Resources resources, android.graphics.Bitmap bitmap) {
    this.bitmap = bitmap;
    int dpi = resources == null ? 0 : resources.getDisplayMetrics().densityDpi;
    targetDensity = dpi > 0 ? dpi : DisplayMetrics.DENSITY_DEVICE_STABLE;
  }
  @Deprecated public BitmapDrawable(java.io.InputStream input) { this(null, input); }
  public BitmapDrawable(android.content.res.Resources resources, java.io.InputStream input) {
    this(resources, input == null ? null : android.graphics.BitmapFactory.decodeStream(input));
  }
  public android.graphics.Bitmap getBitmap() {
    return bitmap;
  }
  public void setBitmap(android.graphics.Bitmap image) {
    if (bitmap == image) return;
    bitmap = image;
    rebuild = true;
    invalidateSelf();
  }
  public TileMode getTileModeX() { return tileX; }
  public TileMode getTileModeY() { return tileY; }
  public void setTileModeX(TileMode x) { setTileModeXY(x, tileY); }
  public final void setTileModeY(TileMode y) { setTileModeXY(tileX, y); }
  public void setTileModeXY(TileMode x, TileMode y) {
    if (x == tileX && y == tileY) return;
    tileX = x;
    tileY = y;
    rebuild = true;
    invalidateSelf();
  }
  public final Paint getPaint() {
    return paint;
  }
  public void setTargetDensity(Canvas canvas) { setTargetDensity(canvas.getDensity()); }
  public void setTargetDensity(DisplayMetrics metrics) { setTargetDensity(metrics.densityDpi); }
  public void setTargetDensity(int density) {
    if (density <= 0) density = DisplayMetrics.DENSITY_DEFAULT;
    if (targetDensity == density) return;
    targetDensity = density;
    if (tileX != null || tileY != null) rebuild = true;
    invalidateSelf();
  }
  public int getIntrinsicWidth() {
    return bitmap == null ? -1 : bitmap.getScaledWidth(targetDensity);
  }
  public int getIntrinsicHeight() {
    return bitmap == null ? -1 : bitmap.getScaledHeight(targetDensity);
  }
  private Rect positioned;
  private int gravity = Gravity.FILL, targetDensity;
  private boolean autoMirrored;

  public void setGravity(int value) {
    if (gravity == value) return;
    gravity = value;
    invalidateSelf();
  }
  public int getGravity() { return gravity; }
  public void setAntiAlias(boolean value) {
    if (paint.isAntiAlias() == value) return;
    paint.setAntiAlias(value);
    invalidateSelf();
  }
  public boolean hasAntiAlias() { return paint.isAntiAlias(); }
  @Override public void setFilterBitmap(boolean value) {
    if (paint.isFilterBitmap() == value) return;
    paint.setFilterBitmap(value);
    invalidateSelf();
  }
  @Override public boolean isFilterBitmap() { return paint.isFilterBitmap(); }
  @Override public void setDither(boolean value) {
    if (paint.isDither() == value) return;
    paint.setDither(value);
    invalidateSelf();
  }
  @Override public void setAutoMirrored(boolean value) {
    if (autoMirrored == value) return;
    autoMirrored = value;
    invalidateSelf();
  }
  @Override public boolean isAutoMirrored() { return autoMirrored; }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    return autoMirrored || (gravity & Gravity.RELATIVE_LAYOUT_DIRECTION) != 0;
  }

  @Override public void draw(Canvas canvas) {
    if (bitmap == null || getBounds().isEmpty()) return;
    if (rebuild) {
      BitmapShader shader = null;
      if (tileX != null || tileY != null) {
        shader = new BitmapShader(bitmap, tileX == null ? TileMode.CLAMP : tileX,
            tileY == null ? TileMode.CLAMP : tileY);
        int src = bitmap.getDensity();
        if (src > 0 && src != targetDensity) {
          float scale = (float) targetDensity / src;
          var matrix = new android.graphics.Matrix();
          matrix.setScale(scale, scale);
          shader.setLocalMatrix(matrix);
        }
      }
      paint.setShader(shader);
      rebuild = false;
    }
    Rect target = getBounds();
    if (gravity != Gravity.FILL && tileX == null && tileY == null) {
      if (positioned == null) positioned = new Rect();
      Gravity.apply(gravity, getIntrinsicWidth(), getIntrinsicHeight(), target, positioned, getLayoutDirection());
      target = positioned;
    }
    boolean tint = paint.getColorFilter() == null && tintFilter() != null;
    if (tint) paint.setColorFilter(tintFilter());
    boolean mirror = autoMirrored && getLayoutDirection() == 1;
    int save = mirror ? canvas.save() : 0;
    try {
      if (mirror) {
        canvas.translate(target.left + target.right, 0);
        canvas.scale(-1, 1);
      }
      if (paint.getShader() == null) canvas.drawBitmap(bitmap, null, target, paint);
      else canvas.drawRect(target, paint);
    } finally {
      if (mirror) canvas.restoreToCount(save);
      if (tint) paint.setColorFilter(null);
    }
  }

  @Override public ConstantState getConstantState() {
    var source = bitmap;
    var original = new Paint(paint);
    int g = gravity, dpi = targetDensity;
    boolean mirror = autoMirrored;
    TileMode x = tileX, y = tileY;
    boolean dirty = rebuild;
    return snapshot(() -> {
      BitmapDrawable d = new BitmapDrawable(null, source);
      d.getPaint().set(original);
      d.gravity = g;
      d.targetDensity = dpi;
      d.tileX = x;
      d.tileY = y;
      d.rebuild = dirty || x != null || y != null;
      d.autoMirrored = mirror;
      return d;
    });
  }
  @Override void restoreDensity(android.content.res.Resources resources) {
    setTargetDensity(resources.getDisplayMetrics());
  }
  public void setAlpha(int alpha) {
    if (alpha != paint.getAlpha()) {
      paint.setAlpha(alpha);
      invalidateSelf();
    }
  }
  public int getAlpha() {
    return paint.getAlpha();
  }
  public void setColorFilter(ColorFilter filter) {
    if (paint.getColorFilter() == filter) return;
    paint.setColorFilter(filter);
    invalidateSelf();
  }
  public ColorFilter getColorFilter() {
    return paint.getColorFilter();
  }
  public int getOpacity() {
    return PixelFormat.TRANSLUCENT;
  }
}
