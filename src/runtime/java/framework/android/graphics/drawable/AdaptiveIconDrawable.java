package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Matrix;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Region;
import android.graphics.Shader;
import android.util.PathParser;

/** Adaptive artwork uses a 108 dp layer viewport behind a 72 dp mask.
 * The optional monochrome layer is for themed launchers, never a third overlay. */
public class AdaptiveIconDrawable extends Drawable implements Drawable.Callback {
  private static final float VIEWPORT = 2f / 3;
  private static final int SMALL_ICON = 256 * 256;
  private static final int MAX_PIXELS = 1024 * 1024;
  private final Drawable[] layers = new Drawable[2];
  private final Path mask = new Path();
  private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
  private Drawable monochrome;
  private boolean mirrored, dirty = true;
  private boolean layingOut, deferred;
  private Bitmap image, stamped;
  private int repeat;
  private int opacity = PixelFormat.UNKNOWN;

  public AdaptiveIconDrawable(Drawable background, Drawable foreground) {
    this(background, foreground, null);
  }
  public AdaptiveIconDrawable(Drawable background, Drawable foreground, Drawable monochrome) {
    replace(background, foreground, monochrome);
  }
  public Drawable getBackground() { return layers[0]; }
  public Drawable getForeground() { return layers[1]; }
  public Drawable getMonochrome() { return monochrome; }
  public static float getExtraInsetFraction() { return .25f; }

  private static class Shape {
    static final Path ICON = load();
    private static Path load() {
      Resources r = Resources.getSystem();
      int id = r.getIdentifier("config_icon_mask", "string", "android");
      if (id != 0) {
        Path path = PathParser.createPathFromPathData(r.getString(id));
        if (path != null && !path.isEmpty()) return path;
      }
      Path circle = new Path();
      circle.addCircle(50, 50, 50, Path.Direction.CW);
      return circle;
    }
  }
  public Path getIconMask() {
    Path copy = new Path(mask);
    copy.offset(getBounds().left, getBounds().top);
    return copy;
  }
  @Override public void getOutline(Outline out) {
    out.setPath(getIconMask());
    out.setAlpha(1);
  }
  @Override public Region getTransparentRegion() {
    Region outside = new Region(getBounds());
    Region inside = new Region();
    inside.setPath(getIconMask(), outside);
    outside.op(inside, Region.Op.DIFFERENCE);
    return outside;
  }

  void inflateIcon(DrawableAttrs a, DrawableInflater inflater) {
    Drawable back = getBackground(), front = getForeground(), mono = monochrome;
    for (var tag : a.node.children) {
      switch (tag.name) {
        case "background" -> back = inflater.child(a.child(tag));
        case "foreground" -> front = inflater.child(a.child(tag));
        case "monochrome" -> mono = inflater.child(a.child(tag));
      }
    }
    replace(back, front, mono);
  }
  private void replace(Drawable back, Drawable front, Drawable mono) {
    for (Drawable d : layers) if (d != null) d.setCallback(null);
    layers[0] = back;
    layers[1] = front;
    monochrome = mono;
    for (Drawable d : layers) if (d != null) {
      d.setVisible(isVisible(), true);
      d.setLevel(getLevel());
      d.setState(getState());
      d.setLayoutDirection(getLayoutDirection());
      d.setAutoMirrored(mirrored);
      d.setCallback(this);
    }
    onBoundsChange(getBounds());
    invalidateSelf();
  }
  @Override public void setBounds(int left, int top, int right, int bottom) {
    // A translation moves only the destination. Keep the layer viewport
    // and its local mask, but still notify the owner of the old location.
    Rect b = getBounds();
    int w = right - left, h = bottom - top;
    if (getClass() == AdaptiveIconDrawable.class && w > 0 && h > 0 && b.width() == w && b.height() == h) {
      if (b.left == left && b.top == top) return;
      super.invalidateSelf();
      // A callback is allowed to change the size during invalidation.
      if (b.width() == w && b.height() == h) {
        b.set(left, top, right, bottom);
        return;
      }
    }
    super.setBounds(left, top, right, bottom);
  }
  @Override protected void onBoundsChange(Rect bounds) {
    // Moving a layer can invalidate its previous bounds. Notify the
    // owner once, after both children and the mask agree. A child that
    // resizes us directly needs one more pass at the new dimensions.
    if (layingOut) return;
    layingOut = true;
    deferred = false;
    try {
      int w, h;
      do {
        w = bounds.width();
        h = bounds.height();
        layoutLayers(w, h);
      } while (w != bounds.width() || h != bounds.height());
    } finally {
      layingOut = false;
    }
    if (deferred) super.invalidateSelf();
  }
  private void layoutLayers(int w, int h) {
    if (image != null && (w != image.getWidth() || h != image.getHeight())) {
      image = stamped = null;
      paint.setShader(null);
    }
    if (w <= 0 || h <= 0) {
      mask.reset();
      return;
    }
    // Child coordinates are local to the icon even when the mask is offset.
    int dx = (int) (w / (2 * VIEWPORT)), dy = (int) (h / (2 * VIEWPORT));
    for (Drawable d : layers) if (d != null)
      d.setBounds(w / 2 - dx, h / 2 - dy, w / 2 + dx, h / 2 + dy);
    Matrix scale = new Matrix();
    scale.setScale(w / 100f, h / 100f);
    Shape.ICON.transform(scale, mask);
    dirty = true;
  }
  @Override public int getIntrinsicWidth() { return intrinsic(true); }
  @Override public int getIntrinsicHeight() { return intrinsic(false); }
  private int intrinsic(boolean width) {
    int size = -1;
    for (Drawable d : layers) if (d != null)
      size = Math.max(size, width ? d.getIntrinsicWidth() : d.getIntrinsicHeight());
    return size < 0 ? -1 : (int) (size * VIEWPORT);
  }

  @Override public void draw(Canvas canvas) {
    Rect b = getBounds();
    if (b.isEmpty() || paint.getAlpha() == 0) return;
    int w = b.width(), h = b.height();
    if ((long) w * h > MAX_PIXELS) {
      // Avoid allocating a texture the size of an unbounded parent.
      int save = canvas.save();
      try {
        canvas.translate(b.left, b.top);
        if (!canvas.clipPath(mask)) return;
        if (paint.getAlpha() < 255) canvas.saveLayerAlpha(0, 0, w, h, paint.getAlpha());
        drawLayers(canvas);
      } finally {
        canvas.restoreToCount(save);
      }
      return;
    }
    if (image == null) {
      image = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
      dirty = true;
    }
    if (dirty || image.getDensity() != canvas.getDensity()) {
      repeat = 0;
      // A fresh shader key keeps old samples out of every destination
      // canvas, even when the backing bitmap keeps its dimensions.
      paint.setShader(w * h <= SMALL_ICON ? BitmapShader.ventureIconLayer(image)
          : new BitmapShader(image, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP));
      image.setDensity(canvas.getDensity());
      image.eraseColor(0);
      // An animated child can invalidate the next frame while drawing this one.
      dirty = false;
      Bitmap frame = image;
      try {
        drawLayers(new Canvas(frame));
      } catch (RuntimeException | Error failure) {
        dirty = true;
        throw failure;
      }
      // A child can resize its owner while drawing. That discards the
      // shader with the old viewport. Wait for the next frame to draw it.
      if (image != frame) return;
    }
    // Materialize the masked pixels only for a small static icon seen
    // repeatedly at its native size. Resampling still uses the vector mask.
    if (!dirty && paint.getAlpha() == 255 && w * h <= SMALL_ICON && canvas.ventureIsPixelAligned()) {
      if (repeat == 2) {
        if (stamped == null) {
          stamped = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
          stamped.setDensity(Bitmap.DENSITY_NONE);
        } else stamped.eraseColor(0);
        new Canvas(stamped).drawPath(mask, paint);
      }
      if (repeat < 3) ++repeat;
      if (repeat == 3) {
        canvas.drawBitmap(stamped, b.left, b.top, null);
        return;
      }
    }
    int save = canvas.save();
    try {
      canvas.translate(b.left, b.top);
      canvas.drawPath(mask, paint);
    } finally {
      canvas.restoreToCount(save);
    }
  }
  private void drawLayers(Canvas canvas) {
    for (Drawable d : layers) if (d != null) d.draw(canvas);
  }
  @Override public void invalidateSelf() {
    dirty = true;
    if (layingOut) deferred = true;
    else super.invalidateSelf();
  }
  @Override public void invalidateDrawable(Drawable who) { invalidateSelf(); }
  @Override public void scheduleDrawable(Drawable who, Runnable what, long when) { scheduleSelf(what, when); }
  @Override public void unscheduleDrawable(Drawable who, Runnable what) { unscheduleSelf(what); }

  @Override public void setAlpha(int alpha) {
    if (paint.getAlpha() != alpha) {
      paint.setAlpha(alpha);
      super.invalidateSelf();
    }
  }
  @Override public int getAlpha() { return paint.getAlpha(); }
  @Override public void setColorFilter(ColorFilter filter) {
    for (Drawable d : layers) if (d != null) d.setColorFilter(filter);
    invalidateSelf();
  }
  @Override public void setTintList(ColorStateList tint) {
    for (Drawable d : layers) if (d != null) d.setTintList(tint);
    invalidateSelf();
  }
  @Override public void setTintBlendMode(BlendMode mode) {
    for (Drawable d : layers) if (d != null) d.setTintBlendMode(mode);
    invalidateSelf();
  }
  @Override public void setAutoMirrored(boolean value) {
    mirrored = value;
    for (Drawable d : layers) if (d != null) d.setAutoMirrored(value);
    invalidateSelf();
  }
  @Override public boolean isAutoMirrored() { return mirrored; }
  @Override public void setDither(boolean value) {
    for (Drawable d : layers) if (d != null) d.setDither(value);
    invalidateSelf();
  }
  @Override public boolean isStateful() {
    for (Drawable d : layers) if (d != null && d.isStateful()) return true;
    return false;
  }
  @Override public boolean hasFocusStateSpecified() {
    for (Drawable d : layers) if (d != null && d.hasFocusStateSpecified()) return true;
    return false;
  }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = false;
    for (Drawable d : layers) if (d != null) changed |= d.setState(state);
    dirty |= changed;
    return changed;
  }
  @Override protected boolean onLevelChange(int level) {
    boolean changed = false;
    for (Drawable d : layers) if (d != null) changed |= d.setLevel(level);
    dirty |= changed;
    return changed;
  }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    boolean changed = false;
    for (Drawable d : layers) if (d != null) changed |= d.setLayoutDirection(direction);
    dirty = true;
    return changed;
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    for (Drawable d : layers) if (d != null) changed |= d.setVisible(visible, restart);
    dirty |= changed;
    return changed;
  }
  @Override public void jumpToCurrentState() {
    for (Drawable d : layers) if (d != null) d.jumpToCurrentState();
    dirty = true;
  }
  @Override public void setHotspot(float x, float y) {
    for (Drawable d : layers) if (d != null) d.setHotspot(x, y);
  }
  @Override public void setHotspotBounds(int left, int top, int right, int bottom) {
    super.setHotspotBounds(left, top, right, bottom);
    for (Drawable d : layers) if (d != null) d.setHotspotBounds(left, top, right, bottom);
  }
  @Override public boolean isProjected() {
    for (Drawable d : layers) if (d != null && d.isProjected()) return true;
    return false;
  }
  public void setOpacity(int value) { opacity = value; }
  @Override public int getOpacity() {
    if (opacity != PixelFormat.UNKNOWN) return opacity;
    // The icon mask leaves transparent corners even for opaque artwork.
    // A parent using this drawable as a mask must still sample its coverage.
    if (paint.getAlpha() == 0) return PixelFormat.TRANSPARENT;
    for (Drawable layer : layers)
      if (layer != null && layer.getOpacity() != PixelFormat.TRANSPARENT) return PixelFormat.TRANSLUCENT;
    return PixelFormat.TRANSPARENT;
  }
  @Override public boolean canApplyTheme() {
    for (Drawable d : layers) if (d != null && d.canApplyTheme()) return true;
    return monochrome != null && monochrome.canApplyTheme();
  }
  @Override public void applyTheme(Resources.Theme theme) {
    for (Drawable d : layers) if (d != null && d.canApplyTheme()) d.applyTheme(theme);
    if (monochrome != null && monochrome.canApplyTheme()) monochrome.applyTheme(theme);
    invalidateSelf();
  }
  @Override public int getChangingConfigurations() {
    int config = super.getChangingConfigurations();
    for (Drawable d : layers) if (d != null) config |= d.getChangingConfigurations();
    return monochrome == null ? config : config | monochrome.getChangingConfigurations();
  }
  @Override public Drawable mutate() {
    for (Drawable d : layers) if (d != null) d.mutate();
    if (monochrome != null) monochrome.mutate();
    return this;
  }
  @Override public ConstantState getConstantState() {
    ConstantState back = layers[0] == null ? null : layers[0].getConstantState();
    ConstantState front = layers[1] == null ? null : layers[1].getConstantState();
    ConstantState mono = monochrome == null ? null : monochrome.getConstantState();
    if (layers[0] != null && back == null || layers[1] != null && front == null
        || monochrome != null && mono == null) return null;
    int override = opacity;
    boolean mirror = mirrored;
    return snapshot(() -> {
      var d = new AdaptiveIconDrawable(back == null ? null : back.newDrawable(),
          front == null ? null : front.newDrawable(), mono == null ? null : mono.newDrawable());
      d.setOpacity(override);
      d.setAutoMirrored(mirror);
      return d;
    });
  }
}
