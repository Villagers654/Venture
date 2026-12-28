package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Outline;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.view.Gravity;
import java.util.Arrays;

/** Layers share a container, but keep independent insets, dimensions and levels. */
public class LayerDrawable extends Drawable implements Drawable.Callback {
  public static final int INSET_UNDEFINED = Integer.MIN_VALUE;
  public static final int PADDING_MODE_NEST = 0, PADDING_MODE_STACK = 1;

  // A constant state needs placement and the child's factory, never the
  // live child, its callback, or a second array indexed alongside this one.
  private record Definition(ConstantState state, int id, int width, int height, int gravity,
      int left, int top, int right, int bottom, int start, int end) {
    Definition(Layer layer, ConstantState state) {
      this(state, layer.id, layer.width, layer.height, layer.gravity, layer.left, layer.top,
          layer.right, layer.bottom, layer.start, layer.end);
    }
  }

  private static final class Layer {
    Drawable child;
    int id = -1, width = -1, height = -1, gravity;
    int left, top, right, bottom, start = INSET_UNDEFINED, end = INSET_UNDEFINED;

    Layer(Drawable child) { this.child = child; }
    void copyPlacement(Definition other) {
      id = other.id;
      width = other.width;
      height = other.height;
      gravity = other.gravity;
      left = other.left;
      top = other.top;
      right = other.right;
      bottom = other.bottom;
      start = other.start;
      end = other.end;
    }
    int left(boolean rtl) {
      int relative = rtl ? end : start;
      return relative == INSET_UNDEFINED ? left : relative;
    }
    int right(boolean rtl) {
      int relative = rtl ? start : end;
      return relative == INSET_UNDEFINED ? right : relative;
    }
    int gravity(int w, int h) {
      int g = gravity;
      if (!Gravity.isHorizontal(g)) g |= width < 0 ? Gravity.FILL_HORIZONTAL : Gravity.START;
      if (!Gravity.isVertical(g)) g |= height < 0 ? Gravity.FILL_VERTICAL : Gravity.TOP;
      if (w < 0) g |= Gravity.FILL_HORIZONTAL;
      if (h < 0) g |= Gravity.FILL_VERTICAL;
      return g;
    }
  }

  private Layer[] layers;
  private final Rect placement = new Rect(), frame = new Rect(), childPadding = new Rect();
  private final Rect padding = new Rect(-1, -1, -1, -1);
  private int paddingStart = -1, paddingEnd = -1, paddingMode, opacity = PixelFormat.UNKNOWN;
  private boolean mirrored, placing, layoutPending;

  public LayerDrawable(Drawable[] drawables) {
    layers = new Layer[drawables.length];
    for (int i = 0; i < layers.length; ++i) {
      Drawable child = drawables[i];
      layers[i] = new Layer(child);
      if (child != null) child.setCallback(this);
    }
  }
  void inflateLayers(DrawableAttrs a, DrawableInflater inflater) {
    paddingMode = a.option("paddingMode", paddingMode, "nest", "stack");
    padding.set(a.offset("paddingLeft", -1), a.offset("paddingTop", -1),
        a.offset("paddingRight", -1), a.offset("paddingBottom", -1));
    paddingStart = a.offset("paddingStart", -1);
    paddingEnd = a.offset("paddingEnd", -1);
    opacity = a.integer("opacity", PixelFormat.UNKNOWN);
    int count = 0;
    for (var child : a.node.children) if (child.name.equals("item")) ++count;
    // Size the array once. addLayer also lays out every older layer when
    // inflating into a drawable whose bounds have already been set.
    int index = layers.length;
    Layer[] result = Arrays.copyOf(layers, index + count);
    for (var child : a.node.children) {
      if (!child.name.equals("item")) continue;
      var item = a.child(child);
      Layer layer = new Layer(inflater.child(item));
      layer.id = item.id("id", -1);
      layer.gravity = item.gravity("gravity", 0);
      layer.width = item.size("width", -1);
      layer.height = item.size("height", -1);
      layer.left = item.offset("left", 0);
      layer.top = item.offset("top", 0);
      layer.right = item.offset("right", 0);
      layer.bottom = item.offset("bottom", 0);
      layer.start = item.offset("start", INSET_UNDEFINED);
      layer.end = item.offset("end", INSET_UNDEFINED);
      layer.child.setCallback(this);
      result[index++] = layer;
    }
    layers = result;
    if (!getBounds().isEmpty()) onBoundsChange(getBounds());
    invalidateSelf();
  }
  public int getNumberOfLayers() { return layers.length; }
  public Drawable getDrawable(int index) { return layers[index].child; }
  public int addLayer(Drawable child) {
    int index = layers.length;
    layers = Arrays.copyOf(layers, index + 1);
    layers[index] = new Layer(null);
    setDrawable(index, child);
    return index;
  }
  public int getId(int index) { return layers[index].id; }
  public void setId(int index, int id) { layers[index].id = id; }

  // Android draws back to front. A lookup returns the topmost match,
  // whereas index lookup and replacement use the first matching index.
  public Drawable findDrawableByLayerId(int id) {
    for (int i = layers.length - 1; i >= 0; --i) if (layers[i].id == id) return layers[i].child;
    return null;
  }
  public int findIndexByLayerId(int id) {
    for (int i = 0; i < layers.length; ++i) if (layers[i].id == id) return i;
    return -1;
  }
  public boolean setDrawableByLayerId(int id, Drawable drawable) {
    int i = findIndexByLayerId(id);
    if (i < 0) return false;
    setDrawable(i, drawable);
    return true;
  }
  public void setDrawable(int index, Drawable child) {
    Layer layer = layers[index];
    Drawable previous = layer.child;
    if (previous == child) return;
    layer.child = child;
    if (previous != null && previous.getCallback() == this && !contains(previous)) {
      previous.setVisible(false, false);
      previous.setCallback(null);
    }
    if (child != null) {
      child.setLayoutDirection(getLayoutDirection());
      if (child.isStateful()) child.setState(getState());
      if (mirrored) child.setAutoMirrored(true);
      child.setCallback(this);
      child.setVisible(isVisible(), true);
    }
    geometryChanged();
  }
  private boolean contains(Drawable child) {
    for (Layer layer : layers) if (layer.child == child) return true;
    return false;
  }

  public int getLayerWidth(int index) { return layers[index].width; }
  public int getLayerHeight(int index) { return layers[index].height; }
  public void setLayerWidth(int index, int width) { setLayerSize(index, width, layers[index].height); }
  public void setLayerHeight(int index, int height) { setLayerSize(index, layers[index].width, height); }
  public void setLayerSize(int index, int width, int height) {
    Layer layer = layers[index];
    if (layer.width == width && layer.height == height) return;
    layer.width = width;
    layer.height = height;
    geometryChanged();
  }
  public int getLayerGravity(int index) { return layers[index].gravity; }
  public void setLayerGravity(int index, int gravity) {
    if (layers[index].gravity == gravity) return;
    layers[index].gravity = gravity;
    geometryChanged();
  }
  public void setLayerInset(int index, int l, int t, int r, int b) {
    setInsets(layers[index], l, t, r, b, INSET_UNDEFINED, INSET_UNDEFINED);
  }
  public void setLayerInsetRelative(int index, int start, int top, int end, int bottom) {
    setInsets(layers[index], 0, top, 0, bottom, start, end);
  }
  private void setInsets(Layer a, int l, int t, int r, int b, int start, int end) {
    a.left = l;
    a.top = t;
    a.right = r;
    a.bottom = b;
    a.start = start;
    a.end = end;
    geometryChanged();
  }
  public int getLayerInsetLeft(int index) { return layers[index].left; }
  public void setLayerInsetLeft(int index, int value) {
    layers[index].left = value;
    geometryChanged();
  }
  public int getLayerInsetTop(int index) { return layers[index].top; }
  public void setLayerInsetTop(int index, int value) {
    layers[index].top = value;
    geometryChanged();
  }
  public int getLayerInsetRight(int index) { return layers[index].right; }
  public void setLayerInsetRight(int index, int value) {
    layers[index].right = value;
    geometryChanged();
  }
  public int getLayerInsetBottom(int index) { return layers[index].bottom; }
  public void setLayerInsetBottom(int index, int value) {
    layers[index].bottom = value;
    geometryChanged();
  }
  public int getLayerInsetStart(int index) { return layers[index].start; }
  public void setLayerInsetStart(int index, int value) {
    layers[index].start = value;
    geometryChanged();
  }
  public int getLayerInsetEnd(int index) { return layers[index].end; }
  public void setLayerInsetEnd(int index, int value) {
    layers[index].end = value;
    geometryChanged();
  }

  public void setPaddingMode(int mode) {
    if (paddingMode == mode) return;
    paddingMode = mode;
    geometryChanged();
  }
  public int getPaddingMode() { return paddingMode; }
  public void setPadding(int left, int top, int right, int bottom) {
    padding.set(left, top, right, bottom);
    paddingStart = paddingEnd = -1;
    invalidateSelf();
  }
  public void setPaddingRelative(int start, int top, int end, int bottom) {
    padding.set(-1, top, -1, bottom);
    paddingStart = start;
    paddingEnd = end;
    invalidateSelf();
  }
  public int getLeftPadding() { return padding.left; }
  public int getTopPadding() { return padding.top; }
  public int getRightPadding() { return padding.right; }
  public int getBottomPadding() { return padding.bottom; }
  public int getStartPadding() { return paddingStart; }
  public int getEndPadding() { return paddingEnd; }
  @Override public boolean getPadding(Rect out) {
    out.setEmpty();
    for (Layer layer : layers) {
      if (layer.child == null || !layer.child.getPadding(childPadding)) continue;
      if (paddingMode == PADDING_MODE_NEST) {
        out.left += childPadding.left;
        out.top += childPadding.top;
        out.right += childPadding.right;
        out.bottom += childPadding.bottom;
      } else {
        out.left = Math.max(out.left, childPadding.left);
        out.top = Math.max(out.top, childPadding.top);
        out.right = Math.max(out.right, childPadding.right);
        out.bottom = Math.max(out.bottom, childPadding.bottom);
      }
    }
    boolean rtl = getLayoutDirection() == 1;
    int left = rtl ? paddingEnd : paddingStart, right = rtl ? paddingStart : paddingEnd;
    if (left >= 0 || padding.left >= 0) out.left = left >= 0 ? left : padding.left;
    if (right >= 0 || padding.right >= 0) out.right = right >= 0 ? right : padding.right;
    if (padding.top >= 0) out.top = padding.top;
    if (padding.bottom >= 0) out.bottom = padding.bottom;
    return (out.left | out.top | out.right | out.bottom) != 0;
  }

  private void geometryChanged() {
    if (!getBounds().isEmpty()) onBoundsChange(getBounds());
    invalidateSelf();
  }
  @Override protected void onBoundsChange(Rect bounds) {
    // A child can resize its parent while we place it. Finish with the
    // latest geometry before sending stale bounds to the next layer.
    if (placing) {
      layoutPending = true;
      return;
    }
    placing = true;
    try {
      do {
        layoutPending = false;
        placeLayers(bounds);
      } while (layoutPending);
    } finally {
      placing = false;
    }
  }
  private void placeLayers(Rect bounds) {
    int direction = getLayoutDirection();
    boolean rtl = direction == 1;
    int left = bounds.left, top = bounds.top, right = bounds.right, bottom = bounds.bottom;
    for (Layer layer : layers) {
      Drawable child = layer.child;
      if (child == null) continue;
      frame.set(left + layer.left(rtl), top + layer.top, right - layer.right(rtl), bottom - layer.bottom);
      if (layer.gravity == Gravity.NO_GRAVITY && layer.width < 0 && layer.height < 0) {
        // Both axes fill the inset frame. Asking a nested drawable for
        // its intrinsic size would walk its children without using it.
        child.setBounds(frame);
      } else {
        int w = layer.width >= 0 ? layer.width : child.getIntrinsicWidth();
        int h = layer.height >= 0 ? layer.height : child.getIntrinsicHeight();
        Gravity.apply(layer.gravity(w, h), w, h, frame, placement, direction);
        child.setBounds(placement);
      }
      if (layoutPending) return;
      if (paddingMode == PADDING_MODE_NEST && child.getPadding(childPadding)) {
        left += childPadding.left;
        top += childPadding.top;
        right -= childPadding.right;
        bottom -= childPadding.bottom;
      }
    }
  }
  private int intrinsic(boolean horizontal) {
    int size = -1, extra = 0;
    boolean rtl = getLayoutDirection() == 1;
    for (Layer layer : layers) {
      if (layer.child == null) continue;
      int childSize = horizontal ? layer.width : layer.height;
      if (childSize < 0)
        childSize = horizontal ? layer.child.getIntrinsicWidth() : layer.child.getIntrinsicHeight();
      if (childSize >= 0) {
        int inset = horizontal ? layer.left(rtl) + layer.right(rtl) : layer.top + layer.bottom;
        size = Math.max(size, childSize + inset + extra);
      }
      if (paddingMode == PADDING_MODE_NEST && layer.child.getPadding(childPadding))
        extra += horizontal ? childPadding.left + childPadding.right : childPadding.top + childPadding.bottom;
    }
    return size;
  }
  @Override public int getIntrinsicWidth() { return intrinsic(true); }
  @Override public int getIntrinsicHeight() { return intrinsic(false); }
  @Override public void draw(Canvas canvas) {
    for (Layer layer : layers) if (layer.child != null) layer.child.draw(canvas);
  }
  @Override public void invalidateDrawable(Drawable who) {
    if (!placing) invalidateSelf();
  }
  @Override public void scheduleDrawable(Drawable who, Runnable task, long when) { scheduleSelf(task, when); }
  @Override public void unscheduleDrawable(Drawable who, Runnable task) { unscheduleSelf(task); }
  @Override public void setAlpha(int alpha) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setAlpha(alpha);
  }
  @Override public int getAlpha() {
    for (Layer layer : layers) if (layer.child != null) return layer.child.getAlpha();
    return super.getAlpha();
  }
  @Override public void setColorFilter(ColorFilter filter) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setColorFilter(filter);
  }
  @Override public void setTintList(ColorStateList tint) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setTintList(tint);
  }
  @Override public void setTintBlendMode(BlendMode mode) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setTintBlendMode(mode);
  }
  @Override public void setDither(boolean value) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setDither(value);
  }
  @Override public void setAutoMirrored(boolean value) {
    mirrored = value;
    for (Layer layer : layers) if (layer.child != null) layer.child.setAutoMirrored(value);
  }
  @Override public boolean isAutoMirrored() { return mirrored; }
  @Override public boolean isProjected() {
    for (Layer layer : layers) if (layer.child != null && layer.child.isProjected()) return true;
    return false;
  }
  @Override public boolean isStateful() {
    for (Layer layer : layers) if (layer.child != null && layer.child.isStateful()) return true;
    return false;
  }
  @Override public boolean hasFocusStateSpecified() {
    for (Layer layer : layers) if (layer.child != null && layer.child.hasFocusStateSpecified()) return true;
    return false;
  }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = false;
    for (Layer layer : layers)
      if (layer.child != null && layer.child.isStateful()) changed |= layer.child.setState(state);
    if (changed) onBoundsChange(getBounds());
    return changed;
  }
  @Override protected boolean onLevelChange(int level) {
    boolean changed = false;
    for (Layer layer : layers) if (layer.child != null) changed |= layer.child.setLevel(level);
    if (changed) onBoundsChange(getBounds());
    return changed;
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    for (Layer layer : layers) if (layer.child != null) changed |= layer.child.setVisible(visible, restart);
    return changed;
  }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setLayoutDirection(direction);
    onBoundsChange(getBounds());
    return true;
  }
  @Override public void jumpToCurrentState() {
    for (Layer layer : layers) if (layer.child != null) layer.child.jumpToCurrentState();
  }
  public void setOpacity(int value) { opacity = value; }
  @Override public int getOpacity() {
    if (opacity != PixelFormat.UNKNOWN) return opacity;
    int value = PixelFormat.TRANSPARENT;
    boolean first = true;
    for (Layer layer : layers) {
      if (layer.child == null) continue;
      value = first ? layer.child.getOpacity() : resolveOpacity(value, layer.child.getOpacity());
      first = false;
    }
    return value;
  }
  @Override public void getOutline(Outline outline) {
    for (Layer layer : layers) {
      if (layer.child == null) continue;
      layer.child.getOutline(outline);
      if (!outline.isEmpty()) return;
    }
  }
  @Override public void setHotspot(float x, float y) {
    for (Layer layer : layers) if (layer.child != null) layer.child.setHotspot(x, y);
  }
  @Override public void setHotspotBounds(int l, int t, int r, int b) {
    super.setHotspotBounds(l, t, r, b);
    for (Layer layer : layers) if (layer.child != null) layer.child.setHotspotBounds(l, t, r, b);
  }
  @Override public int getChangingConfigurations() {
    int flags = super.getChangingConfigurations();
    for (Layer layer : layers) if (layer.child != null) flags |= layer.child.getChangingConfigurations();
    return flags;
  }
  @Override public Drawable mutate() {
    for (Layer layer : layers) if (layer.child != null) layer.child.mutate();
    return this;
  }
  @Override public void applyTheme(Resources.Theme theme) {
    for (Layer layer : layers) if (layer.child != null) layer.child.applyTheme(theme);
    geometryChanged();
  }
  @Override public boolean canApplyTheme() {
    for (Layer layer : layers) if (layer.child != null && layer.child.canApplyTheme()) return true;
    return false;
  }
  @Override public ConstantState getConstantState() {
    return layerState(LayerDrawable::new);
  }
  final ConstantState layerState(java.util.function.Function<Drawable[], LayerDrawable> factory) {
    var definitions = new Definition[layers.length];
    for (int i = 0; i < layers.length; ++i) {
      Layer layer = layers[i];
      ConstantState state = layer.child == null ? null : layer.child.getConstantState();
      if (layer.child != null && state == null) return null;
      definitions[i] = new Definition(layer, state);
    }
    Rect pad = new Rect(padding);
    int start = paddingStart, end = paddingEnd, mode = paddingMode, alphaMode = opacity;
    boolean mirror = mirrored;
    return snapshot(() -> {
      Drawable[] children = new Drawable[definitions.length];
      for (int i = 0; i < children.length; ++i) {
        ConstantState state = definitions[i].state;
        if (state != null) children[i] = state.newDrawable();
      }
      LayerDrawable d = factory.apply(children);
      for (int i = 0; i < children.length; ++i) d.layers[i].copyPlacement(definitions[i]);
      d.padding.set(pad);
      d.paddingStart = start;
      d.paddingEnd = end;
      d.paddingMode = mode;
      d.opacity = alphaMode;
      d.mirrored = mirror;
      return d;
    });
  }
}
