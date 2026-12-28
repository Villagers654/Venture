package android.graphics;

import android.os.BadParcelableException;
import android.os.Parcel;
import android.os.Parcelable;
import java.util.Arrays;
import java.util.Objects;

// AOSP graphics/java/android/graphics/Region.java. Store a single rectangle
// inline. A complex region has a canonical sequence of disjoint rectangles,
// ordered by vertical band then left edge. Once installed the array is
// immutable, so a copy or iterator can retain it across later edits.
public class Region implements Parcelable {
  public enum Op {
    DIFFERENCE, INTERSECT, UNION, XOR, REVERSE_DIFFERENCE, REPLACE
  }
  private static final int[] EMPTY = {};
  private int left, top, right, bottom;
  private int[] spans;

  public Region() {}
  public Region(Region region) { set(region); }
  public Region(Rect r) { set(r); }
  public Region(int left, int top, int right, int bottom) { set(left, top, right, bottom); }

  public void setEmpty() {
    left = top = right = bottom = 0;
    spans = null;
  }
  public boolean set(Region region) {
    left = region.left;
    top = region.top;
    right = region.right;
    bottom = region.bottom;
    spans = region.spans;
    // The Android Java wrapper always succeeds, even for an empty copy.
    return true;
  }
  public boolean set(Rect r) { return set(r.left, r.top, r.right, r.bottom); }
  private boolean clear() {
    setEmpty();
    return false;
  }
  public boolean set(int left, int top, int right, int bottom) {
    // SkRegion stores signed extents and reserves MAX_VALUE as its run terminator.
    if (left >= right || top >= bottom || right - left <= 0 || bottom - top <= 0 ||
        right == Integer.MAX_VALUE || bottom == Integer.MAX_VALUE) return clear();
    this.left = left;
    this.top = top;
    this.right = right;
    this.bottom = bottom;
    spans = null;
    return true;
  }
  public boolean setPath(Path path, Region clip) {
    return RegionRaster.fill(path, clip, this);
  }
  public boolean isEmpty() { return left >= right; }
  public boolean isRect() { return spans == null && left < right; }
  public boolean isComplex() { return spans != null; }
  public Rect getBounds() { return new Rect(left, top, right, bottom); }
  public boolean getBounds(Rect r) {
    r.set(left, top, right, bottom);
    return !isEmpty();
  }
  public Path getBoundaryPath() {
    var p = new Path();
    getBoundaryPath(p);
    return p;
  }
  public boolean getBoundaryPath(Path path) {
    path.rewind();
    path.setFillType(Path.FillType.WINDING);
    if (isEmpty()) return false;
    if (spans == null) path.addRect(left, top, right, bottom, Path.Direction.CW);
    else RegionSpans.trace(spans, path);
    return true;
  }

  public boolean contains(int x, int y) {
    if (x < left || x >= right || y < top || y >= bottom) return false;
    return spans == null || containsSpan(x, y);
  }
  private boolean containsSpan(int x, int y) {
    int[] a = spans;
    // One lower bound finds the first rectangle past both the row and
    // horizontal cut. No scan of a long row is needed.
    int lo = 0, hi = a.length >> 2;
    if (hi >= 32 && (a[3] == bottom || ((long) a[3] - top) * hi == (long) bottom - top)) {
      // Estimate the position once for regularly spaced rows and columns.
      // Irregular bands fall back to the binary search.
      boolean row = a[3] == bottom;
      long range = row ? (long) right - left : (long) bottom - top;
      long pos = row ? (long) x - left : (long) y - top;
      int probe = (int) (pos * hi / range) << 2;
      if (y >= a[probe + 1] && y < a[probe + 3] && x >= a[probe] && x < a[probe + 2]) return true;
      if (row && x >= a[probe + 2] && (probe + 4 == a.length || x < a[probe + 4])) return false;
      if (row && x < a[probe] && (probe == 0 || x >= a[probe - 2])) return false;
      if (!row && y >= a[probe + 1] && y < a[probe + 3] &&
          (probe == 0 || a[probe - 1] <= y) &&
          (probe + 4 == a.length || a[probe + 5] > y)) return false;
    }
    while (lo < hi) {
      int m = (lo + hi) >>> 1, i = m << 2;
      if (a[i + 3] <= y || (a[i + 1] <= y && a[i + 2] <= x)) lo = m + 1;
      else hi = m;
    }
    int i = lo << 2;
    return i < a.length && x >= a[i] && y >= a[i + 1];
  }
  public boolean quickContains(Rect r) { return quickContains(r.left, r.top, r.right, r.bottom); }
  public boolean quickContains(int l, int t, int r, int b) {
    return spans == null && l < r && t < b && left <= l && top <= t && right >= r && bottom >= b;
  }
  public boolean quickReject(Rect r) { return quickReject(r.left, r.top, r.right, r.bottom); }
  public boolean quickReject(Region r) {
    return isEmpty() || r.isEmpty() || right <= r.left || bottom <= r.top || left >= r.right || top >= r.bottom;
  }
  public boolean quickReject(int l, int t, int r, int b) {
    return isEmpty() || l >= r || t >= b || r - l <= 0 || b - t <= 0 ||
        right <= l || bottom <= t || left >= r || top >= b;
  }

  public void translate(int dx, int dy) { translate(dx, dy, this); }
  private static int pin(int min, int max, int offset) {
    if ((long) min + offset < Integer.MIN_VALUE) return Integer.MIN_VALUE - min;
    if ((long) max + offset > Integer.MAX_VALUE) return Integer.MAX_VALUE - max;
    return offset;
  }
  public void translate(int dx, int dy, Region dst) {
    if (dst == null) dst = this;
    if (isEmpty() || (dx == 0 && dy == 0)) {
      dst.set(this);
      return;
    }
    dx = pin(left, right, dx);
    dy = pin(top, bottom, dy);
    if (spans == null) {
      dst.set(Math.max(-Integer.MAX_VALUE, left + dx), Math.max(-Integer.MAX_VALUE, top + dy),
              right + dx, bottom + dy);
      return;
    }
    int[] moved = new int[spans.length];
    for (int i = 0; i < moved.length; i += 2) {
      moved[i] = spans[i] + dx;
      moved[i + 1] = spans[i + 1] + dy;
    }
    dst.left = left + dx;
    dst.top = top + dy;
    dst.right = right + dx;
    dst.bottom = bottom + dy;
    dst.spans = moved;
  }

  public final boolean union(Rect r) { return op(r, Op.UNION); }
  public boolean op(Rect r, Op op) {
    return op(r.left, r.top, r.right, r.bottom, op);
  }
  public boolean op(int l, int t, int r, int b, Op op) {
    if (op == Op.REPLACE) return set(l, t, r, b);
    if (op == Op.INTERSECT && spans == null) {
      if (r - l <= 0 || b - t <= 0 || r == Integer.MAX_VALUE || b == Integer.MAX_VALUE)
        return clear();
      return set(Math.max(left, l), Math.max(top, t), Math.min(right, r), Math.min(bottom, b));
    }
    return op(this, new Region(l, t, r, b), op);
  }
  public boolean op(Region r, Op op) { return op(this, r, op); }
  public boolean op(Rect r, Region other, Op op) {
    return op(new Region(r), other, op);
  }
  private boolean copy(Region source) {
    set(source);
    return !isEmpty();
  }

  public boolean op(Region a, Region b, Op op) {
    Objects.requireNonNull(a);
    Objects.requireNonNull(b);
    Objects.requireNonNull(op);
    if (op == Op.REPLACE) return copy(b);
    if (op == Op.REVERSE_DIFFERENCE) return op(b, a, Op.DIFFERENCE);
    if (a == b) return op == Op.DIFFERENCE || op == Op.XOR ? clear() : copy(a);
    if (op == Op.INTERSECT && a.spans == null && b.spans == null) {
      return set(Math.max(a.left, b.left), Math.max(a.top, b.top),
                 Math.min(a.right, b.right), Math.min(a.bottom, b.bottom));
    }
    if (a.isEmpty()) return op == Op.DIFFERENCE || op == Op.INTERSECT ? clear() : copy(b);
    if (b.isEmpty()) return op == Op.INTERSECT ? clear() : copy(a);
    if (a.quickReject(b)) {
      if (op == Op.DIFFERENCE) return copy(a);
      if (op == Op.INTERSECT) return clear();
    }
    if (a.quickContains(b.left, b.top, b.right, b.bottom)) {
      if (op == Op.UNION) return copy(a);
      if (op == Op.INTERSECT) return copy(b);
    }
    if (b.quickContains(a.left, a.top, a.right, a.bottom)) {
      if (op == Op.UNION) return copy(b);
      if (op == Op.INTERSECT) return copy(a);
      if (op == Op.DIFFERENCE) return clear();
    }
    return RegionSpans.combine(a.rectangles(), b.rectangles(), op, this);
  }

  int[] rectangles() {
    if (spans != null) return spans;
    return isEmpty() ? EMPTY : new int[] {left, top, right, bottom};
  }
  boolean install(int[] a) {
    if (a.length == 0) return clear();
    if (a.length == 4) return set(a[0], a[1], a[2], a[3]);
    left = a[0];
    top = a[1];
    right = a[2];
    bottom = a[a.length - 1];
    for (int i = 4; i < a.length; i += 4) {
      left = Math.min(left, a[i]);
      right = Math.max(right, a[i + 2]);
    }
    spans = a;
    return true;
  }

  @Override public boolean equals(Object other) {
    return this == other || other instanceof Region r && left == r.left && top == r.top &&
        right == r.right && bottom == r.bottom && Arrays.equals(spans, r.spans);
  }
  @Override public int hashCode() {
    return 31 * (((left * 31 + top) * 31 + right) * 31 + bottom) + Arrays.hashCode(spans);
  }
  @Override public String toString() {
    var s = new StringBuilder("SkRegion(");
    int[] a = rectangles();
    for (int i = 0; i < a.length; i += 4) {
      s.append('(').append(a[i]).append(',').append(a[i + 1]).append(',')
          .append(a[i + 2]).append(',').append(a[i + 3]).append(')');
    }
    return s.append(')').toString();
  }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) {
    // Android 16 libs/hwui/jni/Region.cpp writes the iterator's int vector.
    dest.writeIntArray(rectangles());
  }
  public static final Parcelable.Creator<Region> CREATOR = new Parcelable.Creator<>() {
    @Override public Region createFromParcel(Parcel in) {
      int[] a = in.createIntArray();
      if (a == null || a.length % 4 != 0) throw new BadParcelableException("Invalid region");
      Region result = new Region();
      if (RegionSpans.canonical(a)) result.install(a);
      else for (int i = 0; i < a.length; i += 4)
        result.op(a[i], a[i + 1], a[i + 2], a[i + 3], Op.UNION);
      return result;
    }
    @Override public Region[] newArray(int size) { return new Region[size]; }
  };
}
