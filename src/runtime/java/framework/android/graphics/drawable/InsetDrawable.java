package android.graphics.drawable;

import android.graphics.Insets;
import android.graphics.PixelFormat;
import android.graphics.Rect;

public class InsetDrawable extends DrawableWrapper {
  record Edge(int pixels, float fraction) {
    int resolve(int size) { return pixels + (int) (size * fraction); }
    int intrinsic(int child, Edge other) {
      float total = fraction + other.fraction;
      if (child < 0 || total >= 1) return -1;
      return pixels + other.pixels + (int) (child / (1 - total));
    }
  }

  private Edge left, top, right, bottom;
  private final Rect resolved = new Rect();

  public InsetDrawable(Drawable drawable, int inset) { this(drawable, inset, inset, inset, inset); }
  public InsetDrawable(Drawable drawable, float inset) { this(drawable, inset, inset, inset, inset); }
  public InsetDrawable(Drawable drawable, int l, int t, int r, int b) {
    this(drawable, new Edge(l, 0), new Edge(t, 0), new Edge(r, 0), new Edge(b, 0));
  }
  public InsetDrawable(Drawable drawable, float l, float t, float r, float b) {
    this(drawable, new Edge(0, l), new Edge(0, t), new Edge(0, r), new Edge(0, b));
  }
  InsetDrawable(Drawable drawable, Edge l, Edge t, Edge r, Edge b) {
    super(null);
    left = l;
    top = t;
    right = r;
    bottom = b;
    setDrawable(drawable);
  }
  private static Edge edge(DrawableAttrs a, String name, Edge fallback) {
    var v = a.value(name);
    if (v == null) return fallback;
    if (!DrawableAttrs.fraction(v)) return new Edge((int) a.number(v, 0), 0);
    float fraction = a.number(v, 0);
    if (fraction >= 1) throw new IllegalArgumentException("Inset fraction must be less than 100%");
    return new Edge(0, fraction);
  }
  void inflateInsets(DrawableAttrs a) {
    Edge all = edge(a, "inset", null);
    left = edge(a, "insetLeft", all != null ? all : left);
    right = edge(a, "insetRight", all != null ? all : right);
    top = edge(a, "insetTop", all != null ? all : top);
    bottom = edge(a, "insetBottom", all != null ? all : bottom);
  }
  @Override public void setDrawable(Drawable child) {
    super.setDrawable(child);
    if (child != null) onBoundsChange(getBounds());
  }
  @Override protected void onBoundsChange(Rect bounds) {
    int width = bounds.width(), height = bounds.height();
    resolved.set(left.resolve(width), top.resolve(height), right.resolve(width), bottom.resolve(height));
    if (getDrawable() != null) getDrawable().setBounds(bounds.left + resolved.left, bounds.top + resolved.top,
        bounds.right - resolved.right, bounds.bottom - resolved.bottom);
  }
  @Override public int getIntrinsicWidth() { return left.intrinsic(super.getIntrinsicWidth(), right); }
  @Override public int getIntrinsicHeight() { return top.intrinsic(super.getIntrinsicHeight(), bottom); }
  @Override public boolean getPadding(Rect out) {
    boolean hasPadding = super.getPadding(out);
    out.left += resolved.left;
    out.top += resolved.top;
    out.right += resolved.right;
    out.bottom += resolved.bottom;
    return hasPadding || (resolved.left | resolved.top | resolved.right | resolved.bottom) != 0;
  }
  @Override public Insets getOpticalInsets() {
    Insets original = super.getOpticalInsets();
    return Insets.of(original.left + resolved.left, original.top + resolved.top,
        original.right + resolved.right, original.bottom + resolved.bottom);
  }
  @Override public int getOpacity() {
    int opacity = super.getOpacity();
    if (opacity == PixelFormat.OPAQUE && (resolved.left > 0 || resolved.top > 0
        || resolved.right > 0 || resolved.bottom > 0)) return PixelFormat.TRANSLUCENT;
    return opacity;
  }
  @Override public ConstantState getConstantState() {
    ConstantState child = getDrawable() == null ? null : getDrawable().getConstantState();
    Edge l = left, t = top, r = right, b = bottom;
    return child == null ? null : snapshot(() -> new InsetDrawable(child.newDrawable(), l, t, r, b));
  }
}
