/*
 * Copyright (C) 2006 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/RectF.java.
// Rounding follows core/java/com/android/internal/util/FastMath.java (AOSP, 2007).
package android.graphics;

/** Floating-point rectangle, with the same exclusive right/bottom edges as Rect. */
public class RectF implements android.os.Parcelable {
  public float left, top, right, bottom;
  public RectF() {}
  public RectF(float left, float top, float right, float bottom) { assign(left, top, right, bottom); }
  public RectF(RectF rectangle) {
    if (rectangle != null) assign(rectangle.left, rectangle.top, rectangle.right, rectangle.bottom);
  }
  public RectF(Rect rectangle) {
    if (rectangle != null) assign(rectangle.left, rectangle.top, rectangle.right, rectangle.bottom);
  }
  // Construction and copy overloads must not dispatch to a subclass setter.
  private void assign(float left, float top, float right, float bottom) {
    this.left = left; this.top = top; this.right = right; this.bottom = bottom;
  }
  public void set(float l, float t, float r, float b) { assign(l, t, r, b); }
  public void set(RectF rectangle) { assign(rectangle.left, rectangle.top, rectangle.right, rectangle.bottom); }
  public void set(Rect rectangle) { assign(rectangle.left, rectangle.top, rectangle.right, rectangle.bottom); }
  public void setEmpty() { left = top = right = bottom = 0; }
  public final float width() { return right - left; }
  public final float height() { return bottom - top; }
  public final float centerX() { return (left + right) * 0.5f; }
  public final float centerY() { return (top + bottom) * 0.5f; }
  public final boolean isEmpty() { return left >= right || top >= bottom; }
  public boolean contains(float x, float y) {
    return left < right && top < bottom && x >= left && x < right && y >= top && y < bottom;
  }
  public void offset(float dx, float dy) { left += dx; right += dx; top += dy; bottom += dy; }
  public void inset(float dx, float dy) { left += dx; right -= dx; top += dy; bottom -= dy; }
  public void offsetTo(float x, float y) {
    right += x - left;
    bottom += y - top;
    left = x;
    top = y;
  }
  public boolean contains(float l, float t, float r, float b) {
    return left < right && top < bottom && left <= l && top <= t && right >= r && bottom >= b;
  }
  public boolean contains(RectF r) {
    return left < right && top < bottom && left <= r.left && top <= r.top
        && right >= r.right && bottom >= r.bottom;
  }

  // Android compares opposing edges directly, even for inverted inputs.
  public boolean intersects(float l, float t, float r, float b) {
    return left < r && l < right && top < b && t < bottom;
  }
  public static boolean intersects(RectF a, RectF b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
  }
  public boolean intersect(float l, float t, float r, float b) {
    if (!(left < r && l < right && top < b && t < bottom)) return false;
    if (left < l) left = l;
    if (top < t) top = t;
    if (right > r) right = r;
    if (bottom > b) bottom = b;
    return true;
  }
  public boolean intersect(RectF r) { return intersect(r.left, r.top, r.right, r.bottom); }
  public boolean setIntersect(RectF a, RectF b) {
    if (!intersects(a, b)) return false;
    left = Math.max(a.left, b.left);
    top = Math.max(a.top, b.top);
    right = Math.min(a.right, b.right);
    bottom = Math.min(a.bottom, b.bottom);
    return true;
  }

  public void union(float l, float t, float r, float b) {
    if (!(l < r && t < b)) return;
    if (left < right && top < bottom) {
      if (left > l) left = l;
      if (top > t) top = t;
      if (right < r) right = r;
      if (bottom < b) bottom = b;
    } else {
      left = l;
      top = t;
      right = r;
      bottom = b;
    }
  }
  public void union(RectF r) { union(r.left, r.top, r.right, r.bottom); }
  public void union(float x, float y) {
    if (x < left) left = x;
    else if (x > right) right = x;
    if (y < top) top = y;
    else if (y > bottom) bottom = y;
  }
  public void sort() {
    if (left > right) {
      float tmp = left;
      left = right;
      right = tmp;
    }
    if (top > bottom) {
      float tmp = top;
      top = bottom;
      bottom = tmp;
    }
  }

  @Override public String toString() {
    return "RectF(" + left + ", " + top + ", " + right + ", " + bottom + ")";
  }
  public String toShortString() { return "[" + left + "," + top + "][" + right + "," + bottom + "]"; }

  public void round(Rect dst) {
    dst.set(roundEdge(left), roundEdge(top), roundEdge(right), roundEdge(bottom));
  }
  // Match Android's 24-bit fixed-point rounding, including near half pixels.
  private static int roundEdge(float v) {
    return (int) (((long) (v * 0x1.0p24f) + 0x800000L) >> 24);
  }
  public void roundOut(Rect dst) {
    dst.set((int) Math.floor(left), (int) Math.floor(top), (int) Math.ceil(right), (int) Math.ceil(bottom));
  }
  @Override public boolean equals(Object o) {
    if (this == o) return true;
    if (o == null || getClass() != o.getClass()) return false;
    RectF r = (RectF) o;
    return left == r.left && top == r.top && right == r.right && bottom == r.bottom;
  }
  @Override public int hashCode() {
    int result = left != +0.0f ? Float.floatToIntBits(left) : 0;
    result = 31 * result + (top != +0.0f ? Float.floatToIntBits(top) : 0);
    result = 31 * result + (right != +0.0f ? Float.floatToIntBits(right) : 0);
    return 31 * result + (bottom != +0.0f ? Float.floatToIntBits(bottom) : 0);
  }
  public int describeContents() { return 0; }
  public void writeToParcel(android.os.Parcel parcel, int flags) {
    parcel.writeFloat(left); parcel.writeFloat(top); parcel.writeFloat(right); parcel.writeFloat(bottom);
  }
  public void readFromParcel(android.os.Parcel parcel) {
    left = parcel.readFloat();
    top = parcel.readFloat();
    right = parcel.readFloat();
    bottom = parcel.readFloat();
  }
  public static final android.os.Parcelable.Creator<RectF> CREATOR = new android.os.Parcelable.Creator<>() {
    public RectF createFromParcel(android.os.Parcel parcel) {
      var rectangle = new RectF(); rectangle.readFromParcel(parcel); return rectangle;
    }
    public RectF[] newArray(int size) { return new RectF[size]; }
  };
}
