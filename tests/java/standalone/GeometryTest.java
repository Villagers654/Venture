import android.graphics.Insets;
import android.graphics.Point;
import android.graphics.PointF;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Parcel;
import android.os.Parcelable;

public final class GeometryTest {
  private static void check(boolean ok, String what) {
    if (!ok) throw new AssertionError(what);
  }
  private static <T extends Parcelable> void parcel(T value, Parcelable.Creator<T> creator) {
    Parcel p = Parcel.obtain();
    try {
      value.writeToParcel(p, 0);
      p.writeInt(97);
      p.setDataPosition(0);
      T copy = creator.createFromParcel(p);
      check(copy != value && copy.equals(value) && value.hashCode() == copy.hashCode(), "parcel copy");
      check(copy.describeContents() == 0 && p.readInt() == 97, "parcel extent");
      check(creator.newArray(2).getClass().getComponentType() == value.getClass(), "array type");
    } finally {
      p.recycle();
    }
  }

  private static void integers() {
    var extremes = new Rect(Integer.MIN_VALUE, -10, Integer.MAX_VALUE, 5);
    check(!extremes.isEmpty() && extremes.contains(0, 0) && extremes.width() == -1, "overflow");
    check(extremes.centerX() == -1 && extremes.exactCenterX() == -.5f, "negative center");
    check(Rect.unflattenFromString(extremes.flattenToString()).equals(extremes), "extreme coordinates");
    Rect r = new Rect(2, 3, 10, 20);
    check(!r.contains(10, 19) && r.contains(9, 19) && !r.contains(9, 20), "open edges");
    check(r.contains(r) && r.contains(3, 4, 5, 6) && !r.contains(0, 4, 5, 6), "containment");
    check(!r.intersect(10, 1, 11, 30) && r.equals(new Rect(2, 3, 10, 20)), "unchanged on miss");
    check(!r.setIntersect(r, new Rect()) && r.left == 2, "aliased miss");
    check(r.setIntersect(r, new Rect(1, 6, 7, 36)) && r.equals(new Rect(2, 6, 7, 20)), "aliased hit");
    check(Rect.intersects(r, new Rect(4, 7, 4, 8)), "embedded empty rectangle");
    r.inset(Insets.of(-1, -2, 3, 4));
    check(r.toShortString().equals("[1,4][4,16]"), "asymmetric inset");
    r.offsetTo(4, -2);
    r.union(0, 20);
    check(r.equals(new Rect(0, -2, 7, 20)), "offset and point union");
    r.union(100, 200, 99, 400);
    check(r.toString().equals("Rect(0, -2 - 7, 20)"), "ignore inverted union");
    r.set(8, 12, 3, 4);
    r.sort();
    check(r.flattenToString().equals("3 4 8 12"), "sort");
    check(Rect.unflattenFromString("-0001 -0 003 5").equals(new Rect(-1, 0, 3, 5)), "decimal");
    for (String invalid : new String[] {null, "", "1 2 3", " 1 2 3 4", "+1 2 3 4", "1  2 3 4",
        "0 2 3 4 ", "1 2 3 4\n", "1 - 3 4", "0 1 2 3 4", "1 2 3 ٤", "999999999999 2 3 ?" })
      check(Rect.unflattenFromString(invalid) == null, "invalid " + invalid);
    try {
      Rect.unflattenFromString("2147483648 2 3 4");
      throw new AssertionError("expected overflow");
    } catch (NumberFormatException expected) {}
    parcel(extremes, Rect.CREATOR);
  }

  private static void parcelReads() {
    Parcel p = Parcel.obtain();
    try {
      Rect r = new Rect(0, 1, 2, 3);
      p.writeInt(5);
      p.writeInt(6);
      p.setDataPosition(0);
      try {
        r.readFromParcel(p);
        throw new AssertionError("incomplete parcel");
      } catch (IndexOutOfBoundsException expected) {
        check(r.equals(new Rect(5, 6, 2, 3)), "read coordinates in order");
      }
    } finally {
      p.recycle();
    }
  }

  private static void fractions() {
    RectF sub = new RectF(0, 0, 1, 1) {
      @Override public void set(float l, float t, float r, float b) { throw new AssertionError("dispatch"); }
    };
    sub.set(new RectF(2, 2, 6, 6));
    check(sub.width() == 4 && !sub.equals(new RectF(sub)), "subclass");
    sub.setEmpty();
    RectF f = new RectF(-2.5f, -.5f, .5f, 1.5f);
    Rect r = new Rect();
    f.round(r);
    check(r.equals(new Rect(-2, 0, 1, 2)), "half pixels");
    f.roundOut(r);
    check(r.equals(new Rect(-3, -1, 1, 2)), "outward");
    f.set(1.5f, 4, 0, -1);
    f.sort();
    check(f.contains(0, -1, 1, 3) && f.contains(f) && !f.contains(1.5f, 4), "float containment");
    check(f.setIntersect(new RectF(1, -5, 3, 2), f) && f.equals(new RectF(1, -1, 1.5f, 2)), "alias");
    f.offsetTo(3, 4);
    f.union(-1, 0);
    check(f.toShortString().equals("[-1.0,0.0][3.5,7.0]"), "float point union");
    check(!f.intersect(new RectF(10, 10, 11, 11)) && f.equals(new RectF(-1, 0, 3.5f, 7)), "float miss");
    parcel(f, RectF.CREATOR);
    f.left = Float.NaN;
    check(f.equals(f) && !f.equals(new RectF(f)) && !RectF.intersects(f, f), "NaN");
    f.union(new RectF(0, 1, 2, 3));
    check(f.left == 0 && f.bottom == 3, "replace NaN bounds");
    PointF signed = new PointF(-0f, 2);
    check(signed.equals(0, 2) && !signed.equals(new PointF(0f, 2)), "signed zero");
    PointF v = new PointF(new Point(3, 4));
    check(v.length() == 5 && PointF.length(Float.MAX_VALUE, 0) == Float.MAX_VALUE, "stable length");
    PointF copy = new PointF(v);
    v.negate();
    v.offset(3, 4);
    check(v.equals(0, 0) && copy.equals(3, 4), "independent point");
    parcel(copy, PointF.CREATOR);
  }

  public static void main(String[] args) {
    integers();
    parcelReads();
    fractions();
    Point p = new Point(-1, 12);
    Point q = new Point(p);
    q.negate();
    q.offset(-1, 0);
    check(p.equals(-1, 12) && q.equals(0, -12), "copy and offset");
    parcel(p, Point.CREATOR);
    Insets a = Insets.of(new Rect(-1, 2, 3, 4)), b = Insets.of(5, 1, 3, 0);
    check(Insets.of(null) == Insets.NONE && Insets.subtract(a, a) == Insets.NONE, "none");
    check(Insets.min(a, b).equals(Insets.of(-1, 1, 3, 0)), "min");
    check(Insets.max(a, b).equals(Insets.of(5, 2, 3, 4)), "max");
    check(Insets.add(a, b).equals(Insets.of(4, 3, 6, 4)), "add");
    check(a.hashCode() == new Rect(-1, 2, 3, 4).hashCode(), "hash");
    parcel(a, Insets.CREATOR);
  }
}
