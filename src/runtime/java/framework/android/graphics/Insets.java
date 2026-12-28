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

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/Insets.java.
package android.graphics;

import android.os.Parcel;
import android.os.Parcelable;

public final class Insets implements Parcelable {
  public final int left, top, right, bottom;
  public static final Insets NONE = new Insets(0, 0, 0, 0);
  private Insets(int l, int t, int r, int b) {
    left = l;
    top = t;
    right = r;
    bottom = b;
  }
  public static Insets of(int l, int t, int r, int b) {
    return (l | t | r | b) == 0 ? NONE : new Insets(l, t, r, b);
  }
  public static Insets of(Rect r) {
    return r == null ? NONE : of(r.left, r.top, r.right, r.bottom);
  }
  public Rect toRect() { return new Rect(left, top, right, bottom); }
  public static Insets add(Insets a, Insets b) {
    return of(a.left + b.left, a.top + b.top, a.right + b.right, a.bottom + b.bottom);
  }
  public static Insets subtract(Insets a, Insets b) {
    return of(a.left - b.left, a.top - b.top, a.right - b.right, a.bottom - b.bottom);
  }
  public static Insets min(Insets a, Insets b) {
    return of(Math.min(a.left, b.left), Math.min(a.top, b.top),
        Math.min(a.right, b.right), Math.min(a.bottom, b.bottom));
  }
  public static Insets max(Insets a, Insets b) {
    return of(Math.max(a.left, b.left), Math.max(a.top, b.top),
        Math.max(a.right, b.right), Math.max(a.bottom, b.bottom));
  }
  @Override public boolean equals(Object value) {
    return value instanceof Insets i && left == i.left && top == i.top && right == i.right
        && bottom == i.bottom;
  }
  @Override public int hashCode() { return 31 * (31 * (31 * left + top) + right) + bottom; }
  @Override public String toString() {
    return "Insets{left=" + left + ", top=" + top + ", right=" + right + ", bottom=" + bottom + "}";
  }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    out.writeInt(left);
    out.writeInt(top);
    out.writeInt(right);
    out.writeInt(bottom);
  }
  public static final Parcelable.Creator<Insets> CREATOR = new Parcelable.Creator<>() {
    @Override public Insets createFromParcel(Parcel in) {
      return new Insets(in.readInt(), in.readInt(), in.readInt(), in.readInt());
    }
    @Override public Insets[] newArray(int size) { return new Insets[size]; }
  };
}
