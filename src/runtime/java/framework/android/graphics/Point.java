/*
 * Copyright (C) 2007 The Android Open Source Project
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

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/Point.java.
package android.graphics;

import android.os.Parcel;
import android.os.Parcelable;

public class Point implements Parcelable {
  public int x, y;
  public Point() {}
  public Point(int x, int y) {
    this.x = x;
    this.y = y;
  }
  public Point(Point p) { this(p.x, p.y); }
  public void set(int x, int y) {
    this.x = x;
    this.y = y;
  }
  public void set(Point p) { set(p.x, p.y); }
  public final void negate() { x = -x; y = -y; }
  public final void offset(int dx, int dy) { x += dx; y += dy; }

  public final boolean equals(int x, int y) { return this.x == x && this.y == y; }
  @Override public boolean equals(Object o) {
    if (this == o) return true;
    if (o == null || getClass() != o.getClass()) return false;
    Point p = (Point) o;
    return x == p.x && y == p.y;
  }
  @Override public int hashCode() {
    return 31 * x + y;
  }
  @Override public String toString() { return "Point(" + x + ", " + y + ")"; }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    out.writeInt(x);
    out.writeInt(y);
  }
  public void readFromParcel(Parcel in) {
    x = in.readInt();
    y = in.readInt();
  }
  public static final Parcelable.Creator<Point> CREATOR = new Parcelable.Creator<>() {
    @Override public Point createFromParcel(Parcel in) {
      return new Point(in.readInt(), in.readInt());
    }
    @Override public Point[] newArray(int size) { return new Point[size]; }
  };
}
