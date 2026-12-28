package android.graphics.drawable;

import android.R;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.*;
import android.os.SystemClock;
import com.venture.runtime.BinaryResources;
import java.util.ArrayList;
import java.util.Objects;

/** Software touch feedback. Children provide content or alpha coverage. */
public class RippleDrawable extends LayerDrawable {
  public static final int RADIUS_AUTO = -1;
  private static final int ENTER = 225, FADE = 150, FOCUS = 80;
  private static final int MAX_EXITING = 10;

  private ColorStateList color, effect;
  private int radius = RADIUS_AUTO;
  private BinaryResources.Node source;
  private final Rect hotspot = new Rect(), dirty = new Rect();
  private float x = Float.NaN, y = Float.NaN;
  private boolean pressed;
  private float backgroundStart, backgroundTarget;
  private long backgroundTime;
  private Wave active;
  private ArrayList<Wave> exiting;
  private Paint paint, maskPaint;
  private Bitmap coverage;
  private boolean rebuild = true;
  private int boundsVersion;

  public RippleDrawable(ColorStateList color, Drawable content, Drawable mask) {
    this(color, content == null ? mask == null ? new Drawable[0] : new Drawable[]{mask}
        : mask == null ? new Drawable[]{content} : new Drawable[]{content, mask});
    if (mask != null) setId(getNumberOfLayers() - 1, R.id.mask);
  }
  private RippleDrawable(ColorStateList color, Drawable[] children) {
    super(children);
    this.color = Objects.requireNonNull(color);
    setPaddingMode(PADDING_MODE_STACK);
  }
  public void setColor(ColorStateList value) {
    color = Objects.requireNonNull(value);
    super.invalidateSelf();
  }
  public void setEffectColor(ColorStateList value) {
    effect = Objects.requireNonNull(value);
    super.invalidateSelf();
  }
  public ColorStateList getEffectColor() { return effect; }
  public void setRadius(int value) {
    if (radius == value) return;
    radius = value;
    super.invalidateSelf();
  }
  public int getRadius() { return radius; }
  @Override public boolean isStateful() { return true; }
  @Override public boolean hasFocusStateSpecified() { return true; }
  @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }

  @Override void inflateLayers(DrawableAttrs a, DrawableInflater inflater) {
    if (!a.has("color")) throw new IllegalArgumentException("Missing ripple color");
    source = a.themed() ? a.node : null;
    attributes(a);
    super.inflateLayers(a, inflater);
  }
  private void attributes(DrawableAttrs a) {
    ColorStateList tint = a.colors("color");
    if (tint != null) color = tint;
    if (a.has("effectColor")) effect = a.colors("effectColor");
    radius = a.size("radius", radius);
  }
  @Override public boolean canApplyTheme() { return source != null || super.canApplyTheme(); }
  @Override public void applyTheme(Resources.Theme theme) {
    if (source != null && theme != null) attributes(new DrawableAttrs(theme.getResources(), theme, source));
    super.applyTheme(theme);
  }
  @Override public ConstantState getConstantState() {
    ColorStateList tint = color, highlight = effect;
    int extent = radius;
    BinaryResources.Node attrs = source;
    return layerState(children -> {
      var copy = new RippleDrawable(tint, children);
      copy.effect = highlight;
      copy.radius = extent;
      copy.source = attrs;
      return copy;
    });
  }

  @Override public void setHotspot(float x, float y) {
    this.x = x;
    this.y = y;
    if (active != null) {
      active.x = x;
      active.y = y;
      super.invalidateSelf();
    }
    super.setHotspot(x, y);
  }
  @Override public void setHotspotBounds(int l, int t, int r, int b) {
    super.setHotspotBounds(l, t, r, b);
    super.invalidateSelf();
  }
  private float extent() {
    return radius < 0 ? (float) Math.hypot(hotspot.width(), hotspot.height()) * .5f : radius;
  }
  @Override public boolean isProjected() {
    if (getNumberOfLayers() > 0) return false;
    getHotspotBounds(hotspot);
    Rect b = getBounds();
    return radius < 0 || radius > Math.min(hotspot.width(), hotspot.height()) / 2
        || hotspot.left < b.left || hotspot.right > b.right || hotspot.top < b.top || hotspot.bottom > b.bottom;
  }
  @Override public Rect getDirtyBounds() {
    Rect b = getBounds();
    if (!isProjected()) return b;
    float cx = hotspot.exactCenterX(), cy = hotspot.exactCenterY(), r = extent() + 1;
    dirty.set(Math.min(b.left, (int) Math.floor(cx - r)), Math.min(b.top, (int) Math.floor(cy - r)),
        Math.max(b.right, (int) Math.ceil(cx + r)), Math.max(b.bottom, (int) Math.ceil(cy + r)));
    return dirty;
  }
  @Override public void getOutline(Outline out) {
    out.setEmpty();
    for (int i = 0; i < getNumberOfLayers(); ++i) {
      Drawable d = getDrawable(i);
      if (d == null || getId(i) == R.id.mask) continue;
      d.getOutline(out);
      if (!out.isEmpty()) return;
    }
  }

  private static final class Wave {
    long start, exit = Long.MAX_VALUE;
    float x, y;
    Wave(long now, float x, float y) {
      start = now;
      this.x = x;
      this.y = y;
    }
  }
  private float background(long now) {
    if (backgroundStart == backgroundTarget || now - backgroundTime >= FOCUS) return backgroundTarget;
    float t = Math.max(0, now - backgroundTime) / (float) FOCUS;
    return backgroundStart + (backgroundTarget - backgroundStart) * t;
  }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = super.onStateChange(state);
    boolean enabled = false, down = false, focus = false, hover = false;
    for (int flag : state) {
      if (flag == R.attr.state_enabled) enabled = true;
      if (flag == R.attr.state_pressed) down = true;
      if (flag == R.attr.state_focused) focus = true;
      if (flag == R.attr.state_hovered) hover = true;
    }
    long now = SystemClock.uptimeMillis();
    if (pressed != (enabled && down)) {
      pressed = enabled && down;
      if (pressed && isVisible()) {
        active = new Wave(now, x, y);
      } else if (active != null) {
        // Even a tap shorter than one frame gets a visible entry and exit.
        active.exit = Math.max(now, active.start + ENTER);
        if (exiting == null) exiting = new ArrayList<>(2);
        if (exiting.size() == MAX_EXITING) exiting.remove(0);
        exiting.add(active);
        active = null;
      }
      changed = true;
    }
    float target = focus ? .6f : enabled && hover ? .2f : 0;
    if (target != backgroundTarget) {
      backgroundStart = background(now);
      backgroundTime = now;
      backgroundTarget = target;
      changed = true;
    }
    if (changed || color.isStateful()) {
      // LayerDrawable already relaid out changed children. A wave or tint
      // change alone does not alter the cached shape of a static mask.
      super.invalidateSelf();
      return true;
    }
    return false;
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (changed || restart) {
      if (visible && pressed) active = new Wave(SystemClock.uptimeMillis(), x, y);
      else active = null;
      jumpToCurrentState();
    }
    return changed;
  }
  @Override public void jumpToCurrentState() {
    super.jumpToCurrentState();
    if (active != null) active.start = SystemClock.uptimeMillis() - ENTER;
    if (exiting != null) exiting.clear();
    backgroundStart = backgroundTarget;
    invalidateSelf();
  }

  @Override public void setId(int index, int id) {
    super.setId(index, id);
    invalidateSelf();
  }
  @Override protected void onBoundsChange(Rect bounds) {
    ++boundsVersion;
    rebuild = true;
    if (coverage != null) {
      // A move changes the shader's translation even at the same size.
      paint.setShader(null);
      if (coverage.getWidth() != bounds.width() || coverage.getHeight() != bounds.height()) coverage = null;
    }
    super.onBoundsChange(bounds);
  }
  @Override public void invalidateDrawable(Drawable who) {
    // An explicit mask is independent of the visible content. Keep its
    // coverage while a sibling animates, still invalidating the owner.
    if (!rebuild && coverage != null && getClass() == RippleDrawable.class) {
      Drawable mask = findDrawableByLayerId(R.id.mask);
      if (mask != null && who != null && who != mask && who.getCallback() == this) {
        super.invalidateSelf();
        return;
      }
    }
    super.invalidateDrawable(who);
  }
  @Override public void invalidateSelf() {
    rebuild = true;
    super.invalidateSelf();
  }

  private void content(Canvas canvas) {
    for (int i = 0; i < getNumberOfLayers(); ++i) {
      Drawable d = getDrawable(i);
      if (d != null && getId(i) != R.id.mask) d.draw(canvas);
    }
  }
  private boolean needsMask(Drawable mask) {
    Rect b = getBounds();
    if (mask != null) return mask.getOpacity() != PixelFormat.OPAQUE || !b.equals(mask.getBounds());
    for (int i = 0; i < getNumberOfLayers(); ++i) {
      Drawable d = getDrawable(i);
      if (d != null && d.getOpacity() == PixelFormat.OPAQUE && b.equals(d.getBounds())) return false;
    }
    return getNumberOfLayers() != 0;
  }
  private void drawMask(Canvas canvas, Drawable mask) {
    if (mask != null) mask.draw(canvas);
    else content(canvas);
  }
  // Cache alpha coverage, never the color or position of a wave. An explicit
  // mask takes precedence over the silhouettes of the visible layers.
  private boolean prepareMask(Drawable mask, Rect b, int density, int frame) {
    if (coverage == null) {
      coverage = Bitmap.createBitmap(b.width(), b.height(), Bitmap.Config.ALPHA_8);
      rebuild = true;
    }
    if (!rebuild && coverage.getDensity() == density && paint.getShader() != null) return true;
    coverage.setDensity(density);
    coverage.eraseColor(0);
    Canvas local = new Canvas(coverage);
    local.translate(-b.left, -b.top);
    rebuild = false;
    try {
      drawMask(local, mask);
    } catch (RuntimeException | Error failure) {
      rebuild = true;
      throw failure;
    }
    // A child may have changed our bounds and discarded the coverage
    // bitmap from inside drawMask. Do not install a stale shader.
    if (frame != boundsVersion) return false;
    // A regular BitmapShader reads the current alpha pixels at draw time.
    // Updating the pixels alone leaves its bitmap and translation unchanged.
    if (paint.getShader() == null) {
      BitmapShader shader = new BitmapShader(coverage, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP);
      if (b.left != 0 || b.top != 0) {
        Matrix matrix = new Matrix();
        matrix.setTranslate(b.left, b.top);
        shader.setLocalMatrix(matrix);
      }
      paint.setShader(shader);
    }
    return true;
  }

  private boolean idle() {
    return active == null && (exiting == null || exiting.isEmpty()) && backgroundTarget == 0 && backgroundStart == 0;
  }

  @Override public void draw(Canvas canvas) {
    // Empty and mask-only backgrounds have no content to clip between presses.
    int layers = getNumberOfLayers();
    if ((layers == 0 || layers == 1 && getId(0) == R.id.mask) && idle()) return;
    Rect b = getBounds();
    boolean bounded = layers != 0;
    if (bounded && b.isEmpty()) return;
    int save = bounded ? canvas.save() : 0;
    try {
      if (bounded && !canvas.clipRect(b)) return;
      int frame = boundsVersion;
      content(canvas);
      if (!isVisible() || frame != boundsVersion || idle()) return;
      long now = SystemClock.uptimeMillis();
      if (exiting != null) {
        for (int i = exiting.size() - 1; i >= 0; --i)
          if (now - exiting.get(i).exit >= FADE) exiting.remove(i);
      }
      float base = background(now);
      if (base == backgroundTarget) backgroundStart = base;
      if (active == null && (exiting == null || exiting.isEmpty()) && base == 0 && backgroundTarget == 0) return;

      if (paint == null) paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
      int argb = color.getColorForState(getState(), color.getDefaultColor());
      Drawable mask = findDrawableByLayerId(R.id.mask);
      boolean masked = needsMask(mask);
      boolean large = masked && (long) b.width() * b.height() > 1024 * 1024;
      if (masked && !large) {
        if (!prepareMask(mask, b, canvas.getDensity(), frame)) return;
        int rgb = argb | 0xff000000;
        if (!(paint.getColorFilter() instanceof BlendModeColorFilter f) || f.getColor() != rgb)
          paint.setColorFilter(new BlendModeColorFilter(rgb, BlendMode.SRC_IN));
      } else {
        paint.setShader(null);
        paint.setColorFilter(null);
        paint.setColor(argb);
      }
      // For oversized views let the canvas limit scratch space to its clip.
      if (large) canvas.saveLayer(b.left, b.top, b.right, b.bottom, null);
      boolean animate = waves(canvas, now, base, argb >>> 24);
      if (large) {
        if (maskPaint == null) {
          maskPaint = new Paint();
          maskPaint.setBlendMode(BlendMode.DST_IN);
        }
        canvas.saveLayer(b.left, b.top, b.right, b.bottom, maskPaint);
        drawMask(canvas, mask);
      }
      if (animate) super.invalidateSelf();
    } finally {
      if (bounded) canvas.restoreToCount(save);
    }
  }
  private boolean waves(Canvas canvas, long now, float base, int alpha) {
    getHotspotBounds(hotspot);
    float cx = hotspot.exactCenterX(), cy = hotspot.exactCenterY(), r = extent();
    if (base > 0) {
      paint.setAlpha(Math.round(alpha * base));
      canvas.drawCircle(cx, cy, r, paint);
    }
    if (exiting != null) for (int i = 0; i < exiting.size(); ++i)
      wave(canvas, exiting.get(i), now, cx, cy, r, alpha);
    if (active != null) wave(canvas, active, now, cx, cy, r, alpha);
    return active != null && now - active.start < ENTER || exiting != null && !exiting.isEmpty()
        || base != backgroundTarget;
  }
  private void wave(Canvas canvas, Wave wave, long now, float cx, float cy, float r, int alpha) {
    long elapsed = Math.max(0, now - wave.start);
    float t = Math.min(1, elapsed / (float) ENTER), u = 1 - t;
    float fade = now > wave.exit ? 1 - (now - wave.exit) / (float) FADE : 1;
    paint.setAlpha(Math.round(alpha * fade * Math.min(1, elapsed / 75f)));
    if (paint.getAlpha() == 0) return;
    if (u == 0) {
      canvas.drawCircle(cx, cy, r, paint);
      return;
    }
    // Expand towards the hotspot center. Clamp an outlying touch so the
    // entire circle remains within the projected dirty bounds.
    float dx = Float.isFinite(wave.x) ? wave.x - cx : 0;
    float dy = Float.isFinite(wave.y) ? wave.y - cy : 0;
    float distance = (float) Math.hypot(dx, dy);
    float remaining = .7f * r * u * u * u;
    if (distance > 0) {
      float scale = Math.min(1, .7f * r / distance) * u * u * u;
      cx += dx * scale;
      cy += dy * scale;
    }
    canvas.drawCircle(cx, cy, r - remaining, paint);
  }
}
