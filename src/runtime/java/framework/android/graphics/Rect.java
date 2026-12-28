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

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/Rect.java.
package android.graphics;

public final class Rect implements android.os.Parcelable {
  public int left, top, right, bottom;
  public Rect() {}
  public Rect(Rect r) {
    if (r != null)
      set(r.left, r.top, r.right, r.bottom);
  }
  public Rect(int l, int t, int r, int b) {
    set(l, t, r, b);
  }
  public void offset(int dx, int dy) { left += dx; right += dx; top += dy; bottom += dy; }
  public void set(int l, int t, int r, int b) {
    left = l;
    top = t;
    right = r;
    bottom = b;
  }
  public void set(Rect src) {
    set(src.left, src.top, src.right, src.bottom);
  }
  public void setEmpty() {
    set(0, 0, 0, 0);
  }
  @Override public boolean equals(Object o) {
    return o instanceof Rect r && left == r.left && top == r.top && right == r.right && bottom == r.bottom;
  }
  @Override public int hashCode() {
    return 31 * (31 * (31 * left + top) + right) + bottom;
  }
  public int width() {
    return right - left;
  }
  public int height() {
    return bottom - top;
  }
  public boolean isEmpty() {
    return left >= right || top >= bottom;
  }
  public int centerX() { return (left + right) >> 1; }
  public int centerY() { return (top + bottom) >> 1; }
  public float exactCenterX() { return (left + right) * 0.5f; }
  public float exactCenterY() { return (top + bottom) * 0.5f; }
  public void inset(int dx, int dy) { inset(dx, dy, dx, dy); }
  public void inset(Insets insets) { inset(insets.left, insets.top, insets.right, insets.bottom); }
  public void inset(int l, int t, int r, int b) {
    left += l;
    top += t;
    right -= r;
    bottom -= b;
  }
  // Empty rectangles contain nothing; right and bottom are exclusive.
  public boolean contains(int x, int y) {
    return left < right && top < bottom && x >= left && x < right && y >= top && y < bottom;
  }
  public void offsetTo(int x, int y) {
    right += x - left;
    bottom += y - top;
    left = x;
    top = y;
  }
  public boolean contains(int l, int t, int r, int b) {
    return left < right && top < bottom && left <= l && top <= t && right >= r && bottom >= b;
  }
  public boolean contains(Rect r) {
    return left < right && top < bottom && left <= r.left && top <= r.top
        && right >= r.right && bottom >= r.bottom;
  }

  // Android compares opposing edges directly, even for inverted inputs.
  public boolean intersects(int l, int t, int r, int b) {
    return left < r && l < right && top < b && t < bottom;
  }
  public static boolean intersects(Rect a, Rect b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
  }
  public boolean intersect(int l, int t, int r, int b) {
    if (!(left < r && l < right && top < b && t < bottom)) return false;
    if (left < l) left = l;
    if (top < t) top = t;
    if (right > r) right = r;
    if (bottom > b) bottom = b;
    return true;
  }
  public boolean intersect(Rect r) { return intersect(r.left, r.top, r.right, r.bottom); }
  public boolean setIntersect(Rect a, Rect b) {
    if (!intersects(a, b)) return false;
    left = Math.max(a.left, b.left);
    top = Math.max(a.top, b.top);
    right = Math.min(a.right, b.right);
    bottom = Math.min(a.bottom, b.bottom);
    return true;
  }

  public void union(int l, int t, int r, int b) {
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
  public void union(Rect r) { union(r.left, r.top, r.right, r.bottom); }
  public void union(int x, int y) {
    if (x < left) left = x;
    else if (x > right) right = x;
    if (y < top) top = y;
    else if (y > bottom) bottom = y;
  }
  public void sort() {
    if (left > right) {
      int tmp = left;
      left = right;
      right = tmp;
    }
    if (top > bottom) {
      int tmp = top;
      top = bottom;
      bottom = tmp;
    }
  }

  @Override public String toString() {
    return "Rect(" + left + ", " + top + " - " + right + ", " + bottom + ")";
  }
  public String toShortString() { return "[" + left + "," + top + "][" + right + "," + bottom + "]"; }
  public String flattenToString() { return left + " " + top + " " + right + " " + bottom; }

  // Validate all four fields before parsing. A malformed string returns null.
  // Only a syntactically valid but out-of-range integer throws.
  public static Rect unflattenFromString(String text) {
    if (text == null) return null;
    int a = endOfNumber(text, 0);
    if (a < 0 || a == text.length()) return null;
    int b = endOfNumber(text, a + 1);
    if (b < 0 || b == text.length()) return null;
    int c = endOfNumber(text, b + 1);
    if (c < 0 || c == text.length() || endOfNumber(text, c + 1) != text.length()) return null;
    return new Rect(Integer.parseInt(text, 0, a, 10), Integer.parseInt(text, a + 1, b, 10),
        Integer.parseInt(text, b + 1, c, 10), Integer.parseInt(text, c + 1, text.length(), 10));
  }

  private static int endOfNumber(String s, int start) {
    int n = s.length();
    if (start < n && s.charAt(start) == '-') start++;
    int i = start;
    while (i < n && s.charAt(i) >= '0' && s.charAt(i) <= '9') i++;
    return i > start && (i == n || s.charAt(i) == ' ') ? i : -1;
  }

  public int describeContents() { return 0; }
  public void writeToParcel(android.os.Parcel out, int flags) {
    out.writeInt(left);
    out.writeInt(top);
    out.writeInt(right);
    out.writeInt(bottom);
  }
  public void readFromParcel(android.os.Parcel in) {
    left = in.readInt();
    top = in.readInt();
    right = in.readInt();
    bottom = in.readInt();
  }
  public static final android.os.Parcelable.Creator<Rect> CREATOR = new android.os.Parcelable.Creator<>() {
    public Rect createFromParcel(android.os.Parcel in) {
      Rect r = new Rect();
      r.readFromParcel(in);
      return r;
    }
    public Rect[] newArray(int size) { return new Rect[size]; }
  };
}
