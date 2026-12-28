package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.util.AttributeSet;
import com.venture.runtime.BinaryResources;
import java.io.IOException;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import android.graphics.BlendMode;
import android.graphics.BlendModeColorFilter;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Insets;
import android.graphics.Outline;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;

// AOSP graphics/java/android/graphics/drawable/Drawable.java: bounds, state, level,
// visibility, callback and tint bookkeeping. Subclasses draw into a Canvas; a Canvas
// without a bitmap discards the drawing (there is no host view renderer).
public abstract class Drawable {
  private static final int[] WILD_CARD = new int[0];
  static final BlendMode DEFAULT_TINT_MODE = BlendMode.SRC_IN;
  static final int MAX_LEVEL = 10000;
  private int[] stateSet = WILD_CARD;
  private int level;
  private int changingConfigurations;
  private boolean visible = true;
  private int layoutDirection;
  private java.lang.ref.WeakReference<Callback> callback;
  private final Rect bounds = new Rect();
  public Drawable() {}
  public static Drawable createFromXml(Resources resources, XmlPullParser parser)
      throws XmlPullParserException, IOException {
    return createFromXml(resources, parser, null);
  }
  public static Drawable createFromXml(Resources resources, XmlPullParser parser, Resources.Theme theme)
      throws XmlPullParserException, IOException {
    int token = parser.getEventType();
    while (token != XmlPullParser.START_TAG && token != XmlPullParser.END_DOCUMENT) token = parser.next();
    if (token != XmlPullParser.START_TAG) throw new XmlPullParserException("No drawable start tag");
    return createFromXmlInner(resources, parser, parser instanceof AttributeSet set ? set : null, theme);
  }
  public static Drawable createFromXmlInner(Resources resources, XmlPullParser parser, AttributeSet attrs)
      throws XmlPullParserException, IOException {
    return createFromXmlInner(resources, parser, attrs, null);
  }
  public static Drawable createFromXmlInner(Resources resources, XmlPullParser parser, AttributeSet attrs,
                                            Resources.Theme theme) throws XmlPullParserException, IOException {
    return new DrawableInflater(resources, null).inflateFromXml(parser.getName(), parser, attrs, theme);
  }
  public void inflate(Resources resources, XmlPullParser parser, AttributeSet attrs)
      throws XmlPullParserException, IOException {
    inflate(resources, parser, attrs, null);
  }
  public void inflate(Resources resources, XmlPullParser parser, AttributeSet attrs, Resources.Theme theme)
      throws XmlPullParserException, IOException {
    var a = new DrawableAttrs(resources, theme, BinaryResources.readElement(parser));
    new DrawableInflater(resources, null).apply(this, a);
  }
  public static Drawable createFromStream(java.io.InputStream input, String name) {
    return createFromResourceStream(null, null, input, name, null);
  }
  public static Drawable createFromResourceStream(android.content.res.Resources resources,
      android.util.TypedValue value, java.io.InputStream input, String name) {
    return createFromResourceStream(resources, value, input, name, null);
  }
  public static Drawable createFromResourceStream(android.content.res.Resources resources,
      android.util.TypedValue value, java.io.InputStream input, String name, android.graphics.BitmapFactory.Options options) {
    if (input == null) return null;
    var bitmap = resources == null && value == null
        ? android.graphics.BitmapFactory.decodeStream(input, null, options)
        : android.graphics.BitmapFactory.decodeResourceStream(resources, value, input, null, options);
    if (bitmap == null) return null;
    byte[] grid = bitmap.getNinePatchChunk();
    return grid == null ? new BitmapDrawable(resources, bitmap)
        : new NinePatchDrawable(resources, bitmap, grid, null, name);
  }
  public abstract void draw(Canvas canvas);
  public void setBounds(int l, int t, int r, int b) {
    if (bounds.left != l || bounds.top != t || bounds.right != r || bounds.bottom != b) {
      if (!bounds.isEmpty()) invalidateSelf();
      bounds.set(l, t, r, b);
      onBoundsChange(bounds);
    }
  }
  public void setBounds(Rect r) {
    setBounds(r.left, r.top, r.right, r.bottom);
  }
  public final void copyBounds(Rect out) {
    out.set(bounds);
  }
  public final Rect copyBounds() {
    return new Rect(bounds);
  }
  public final Rect getBounds() {
    return bounds;
  }
  public Rect getDirtyBounds() {
    return getBounds();
  }
  public int getChangingConfigurations() {
    return changingConfigurations;
  }
  public void setChangingConfigurations(int c) {
    changingConfigurations = c;
  }
  @Deprecated
  public void setDither(boolean dither) {}
  public void setFilterBitmap(boolean filter) {}
  public boolean isFilterBitmap() {
    return false;
  }
  public final void setCallback(Callback cb) {
    callback = cb == null ? null : new java.lang.ref.WeakReference<>(cb);
  }
  public Callback getCallback() {
    return callback == null ? null : callback.get();
  }
  public void invalidateSelf() {
    Callback cb = getCallback();
    if (cb != null) cb.invalidateDrawable(this);
  }
  public void scheduleSelf(Runnable what, long when) {
    Callback cb = getCallback();
    if (cb != null) cb.scheduleDrawable(this, what, when);
  }
  public void unscheduleSelf(Runnable what) {
    Callback cb = getCallback();
    if (cb != null) cb.unscheduleDrawable(this, what);
  }
  public int getLayoutDirection() {
    return layoutDirection;
  }
  public final boolean setLayoutDirection(int direction) {
    if (layoutDirection != direction) {
      layoutDirection = direction;
      return onLayoutDirectionChanged(direction);
    }
    return false;
  }
  public boolean onLayoutDirectionChanged(int direction) {
    return false;
  }
  public abstract void setAlpha(int alpha);
  public int getAlpha() {
    return 0xFF;
  }
  public abstract void setColorFilter(ColorFilter colorFilter);
  @Deprecated
  public void setColorFilter(int color, PorterDuff.Mode mode) {
    if (getColorFilter() instanceof PorterDuffColorFilter filter && filter.color == color && filter.mode == mode)
      return;
    setColorFilter(new PorterDuffColorFilter(color, mode));
  }
  public ColorFilter getColorFilter() {
    return null;
  }
  public void clearColorFilter() {
    setColorFilter(null);
  }
  public void setTint(int tintColor) {
    setTintList(ColorStateList.valueOf(tintColor));
  }
  public void setTintMode(PorterDuff.Mode tintMode) {
    setTintBlendMode(tintMode == null ? null : BlendMode.from(tintMode));
  }
  private ColorStateList tint;
  private BlendMode tintMode = DEFAULT_TINT_MODE;
  private BlendModeColorFilter tintFilter;
  public void setTintList(ColorStateList value) {
    if (tint == value) return;
    tint = value;
    tintFilter = updateTintFilter(tintFilter, tint, tintMode);
    invalidateSelf();
  }
  public void setTintBlendMode(BlendMode mode) {
    if (tintMode == mode) return;
    tintMode = mode;
    tintFilter = updateTintFilter(tintFilter, tint, mode);
    invalidateSelf();
  }
  final ColorFilter tintFilter() { return tintFilter; }
  public void setHotspot(float x, float y) {}
  private Rect hotspot;
  public void setHotspotBounds(int left, int top, int right, int bottom) {
    if (hotspot == null) hotspot = new Rect();
    hotspot.set(left, top, right, bottom);
  }
  public void getHotspotBounds(Rect outRect) {
    outRect.set(hotspot == null ? getBounds() : hotspot);
  }
  public boolean isProjected() {
    return false;
  }
  public boolean isStateful() {
    return tint != null && tint.isStateful();
  }
  public boolean hasFocusStateSpecified() {
    return tint != null && tint.hasFocusStateSpecified();
  }
  public boolean setState(int[] stateSet) {
    if (!java.util.Arrays.equals(this.stateSet, stateSet)) {
      this.stateSet = stateSet;
      return onStateChange(stateSet);
    }
    return false;
  }
  public int[] getState() {
    return stateSet;
  }
  public void jumpToCurrentState() {}
  public Drawable getCurrent() {
    return this;
  }
  public final boolean setLevel(int level) {
    if (this.level != level) {
      this.level = level;
      return onLevelChange(level);
    }
    return false;
  }
  public final int getLevel() {
    return level;
  }
  public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = this.visible != visible;
    if (changed) {
      this.visible = visible;
      invalidateSelf();
    }
    return changed;
  }
  public final boolean isVisible() {
    return visible;
  }
  public void setAutoMirrored(boolean mirrored) {}
  public boolean isAutoMirrored() {
    return false;
  }
  // Keep only the typed source for theme-dependent paint attributes.
  // Holding a Theme here would also retain its Resources and context.
  BinaryResources.Node themeSource;
  public boolean canApplyTheme() { return themeSource != null; }
  public void applyTheme(Resources.Theme t) {
    if (themeSource == null || t == null) return;
    Resources r = t.getResources();
    new DrawableInflater(r, null).apply(this, new DrawableAttrs(r, t, themeSource));
    invalidateSelf();
  }
  @Deprecated
  public abstract int getOpacity();
  public static int resolveOpacity(int op1, int op2) {
    if (op1 == op2) return op1;
    if (op1 == PixelFormat.UNKNOWN || op2 == PixelFormat.UNKNOWN) return PixelFormat.UNKNOWN;
    if (op1 == PixelFormat.TRANSLUCENT || op2 == PixelFormat.TRANSLUCENT) return PixelFormat.TRANSLUCENT;
    if (op1 == PixelFormat.TRANSPARENT || op2 == PixelFormat.TRANSPARENT) return PixelFormat.TRANSPARENT;
    return PixelFormat.OPAQUE;
  }
  protected boolean onStateChange(int[] state) {
    if (tint == null) return false;
    BlendModeColorFilter next = updateTintFilter(tintFilter, tint, tintMode);
    if (next == tintFilter) return false;
    tintFilter = next;
    return true;
  }
  protected boolean onLevelChange(int level) {
    return false;
  }
  protected void onBoundsChange(Rect bounds) {}
  public int getIntrinsicWidth() {
    return -1;
  }
  public int getIntrinsicHeight() {
    return -1;
  }
  public int getMinimumWidth() {
    int width = getIntrinsicWidth();
    return width > 0 ? width : 0;
  }
  public int getMinimumHeight() {
    int height = getIntrinsicHeight();
    return height > 0 ? height : 0;
  }
  public boolean getPadding(Rect padding) {
    padding.set(0, 0, 0, 0);
    return false;
  }
  public android.graphics.Region getTransparentRegion() { return null; }
  public Insets getOpticalInsets() {
    return Insets.NONE;
  }
  public void getOutline(Outline outline) {
    outline.setRect(getBounds());
    outline.setAlpha(0);
  }
  public Drawable mutate() {
    return this;
  }
  public void clearMutated() {}
  public ConstantState getConstantState() {
    return null;
  }
  // The tint filter for the current state, reusing the old one when it still matches.
  final BlendModeColorFilter updateTintFilter(BlendModeColorFilter filter, ColorStateList tint, BlendMode mode) {
    if (tint == null || mode == null) return null;
    int color = tint.getColorForState(getState(), 0);
    if (filter != null && filter.getColor() == color && filter.getMode() == mode) return filter;
    return new BlendModeColorFilter(color, mode);
  }

  // A fresh instance shares immutable colors, never its bounds, callback,
  // state, level or a paint that the caller may have modified.
  final ConstantState snapshot(java.util.function.Supplier<Drawable> factory) {
    return new Snapshot(factory, getChangingConfigurations(), tint, tintMode, themeSource, canApplyTheme());
  }
  // Bitmap and nine-patch snapshots rebind their display density only
  // when a caller supplies a replacement Resources.
  void restoreDensity(Resources resources) {}

  private static final class Snapshot extends ConstantState {
    private final java.util.function.Supplier<Drawable> factory;
    private final int configurations;
    private final ColorStateList tint;
    private final BlendMode mode;
    private final BinaryResources.Node source;
    private final boolean themed;
    Snapshot(java.util.function.Supplier<Drawable> factory, int configurations, ColorStateList tint, BlendMode mode,
             BinaryResources.Node source, boolean themed) {
      this.source = source;
      this.themed = themed;
      this.factory = factory;
      this.configurations = configurations;
      this.tint = tint;
      this.mode = mode;
    }
    @Override public Drawable newDrawable() {
      Drawable d = factory.get();
      d.themeSource = source;
      d.setChangingConfigurations(configurations);
      if (tint != null) d.setTintList(tint);
      if (mode != DEFAULT_TINT_MODE) d.setTintBlendMode(mode);
      return d;
    }
    @Override public Drawable newDrawable(Resources resources) {
      Drawable d = newDrawable();
      if (resources != null) d.restoreDensity(resources);
      return d;
    }
    @Override public boolean canApplyTheme() { return themed; }
    @Override public int getChangingConfigurations() { return configurations; }
  }
  public static abstract class ConstantState {
    public abstract Drawable newDrawable();
    public Drawable newDrawable(android.content.res.Resources r) {
      return newDrawable();
    }
    public Drawable newDrawable(android.content.res.Resources r, android.content.res.Resources.Theme theme) {
      Drawable d = newDrawable(r);
      if (theme != null && d.canApplyTheme()) d.applyTheme(theme);
      return d;
    }
    public abstract int getChangingConfigurations();
    public boolean canApplyTheme() {
      return false;
    }
  }
  public interface Callback {
    void invalidateDrawable(Drawable d);
    void scheduleDrawable(Drawable d, Runnable r, long when);
    void unscheduleDrawable(Drawable d, Runnable r);
  }
}
