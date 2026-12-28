package android.graphics;
/** A copied path or round rectangle, independent of its provider. */
public final class Outline {
  private final Rect bounds = new Rect();
  private float radius = Float.NEGATIVE_INFINITY, alpha;
  private Path path;
  public Outline() {}
  public Outline(Outline src) { set(src); }
  public void set(Outline src) {
    bounds.set(src.bounds);
    radius = src.radius;
    alpha = src.alpha;
    path = src.path == null ? null : new Path(src.path);
  }
  public void setRect(int left, int top, int right, int bottom) { setRoundRect(left, top, right, bottom, 0); }
  public void setRect(Rect rect) { setRect(rect.left, rect.top, rect.right, rect.bottom); }
  // AOSP: an empty rectangle makes an empty outline.
  public void setRoundRect(int left, int top, int right, int bottom, float radius) {
    if (left >= right || top >= bottom) {
      setEmpty();
      return;
    }
    bounds.set(left, top, right, bottom);
    this.radius = radius;
    path = null;
  }
  public void setRoundRect(Rect rect, float radius) { setRoundRect(rect.left, rect.top, rect.right, rect.bottom, radius); }
  // AOSP: a circle is a round rect of half its size; any other oval is a convex path.
  public void setOval(int left, int top, int right, int bottom) {
    if (left >= right || top >= bottom) {
      setEmpty();
      return;
    }
    if (right - left == bottom - top) {
      setRoundRect(left, top, right, bottom, (right - left) / 2.0f);
      return;
    }
    Path oval = new Path();
    oval.addOval(left, top, right, bottom, Path.Direction.CW);
    setPath(oval);
  }
  public void setOval(Rect rect) { setOval(rect.left, rect.top, rect.right, rect.bottom); }
  public void setConvexPath(Path path) { setPath(path); }
  public void setPath(Path path) {
    if (path.isEmpty()) {
      setEmpty();
      return;
    }
    bounds.setEmpty();
    radius = Float.NEGATIVE_INFINITY;
    this.path = new Path(path);
  }
  public void offset(int dx, int dy) {
    if (path != null) path.offset(dx, dy);
    else if (!bounds.isEmpty()) bounds.offset(dx, dy);
  }
  public void setEmpty() {
    bounds.setEmpty();
    radius = Float.NEGATIVE_INFINITY;
    path = null;
  }
  public boolean isEmpty() { return path == null && bounds.isEmpty(); }
  // Android 13 added clipping for arbitrary path outlines.
  public boolean canClip() { return path == null || android.os.Build.VERSION.SDK_INT >= 33; }

  public void ventureClip(Canvas canvas) {
    if (isEmpty() || !canClip()) return;
    if (path != null) {
      canvas.clipPath(path);
    } else if (radius > 0) {
      Path rounded = new Path();
      rounded.addRoundRect(bounds.left, bounds.top, bounds.right, bounds.bottom,
                           radius, radius, Path.Direction.CW);
      canvas.clipPath(rounded);
    } else {
      canvas.clipRect(bounds);
    }
  }
  public void setAlpha(float alpha) { this.alpha = alpha; }
  public float getAlpha() { return alpha; }
  public float getRadius() { return radius; }
  public boolean getRect(Rect out) {
    if (path != null || bounds.isEmpty()) return false;
    out.set(bounds);
    return true;
  }
}
