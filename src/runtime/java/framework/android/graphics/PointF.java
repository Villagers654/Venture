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

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/PointF.java.
package android.graphics;

import android.os.Parcel;
import android.os.Parcelable;

public class PointF implements Parcelable {
  public float x, y;
  public PointF() {}
  public PointF(float x, float y) {
    this.x = x;
    this.y = y;
  }
  public PointF(Point p) { this(p.x, p.y); }
  public PointF(PointF p) { this(p.x, p.y); }
  public final void set(float x, float y) {
    this.x = x;
    this.y = y;
  }
  public final void set(PointF p) { set(p.x, p.y); }
  public final void negate() { x = -x; y = -y; }
  public final void offset(float dx, float dy) { x += dx; y += dy; }
  public final float length() { return length(x, y); }
  public static float length(float x, float y) { return (float) Math.hypot(x, y); }

  public final boolean equals(float x, float y) { return this.x == x && this.y == y; }
  @Override public boolean equals(Object o) {
    if (this == o) return true;
    if (o == null || getClass() != o.getClass()) return false;
    PointF p = (PointF) o;
    return Float.compare(x, p.x) == 0 && Float.compare(y, p.y) == 0;
  }
  @Override public int hashCode() {
    return 31 * (x == 0 ? 0 : Float.floatToIntBits(x)) + (y == 0 ? 0 : Float.floatToIntBits(y));
  }
  @Override public String toString() { return "PointF(" + x + ", " + y + ")"; }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    out.writeFloat(x);
    out.writeFloat(y);
  }
  public void readFromParcel(Parcel in) {
    x = in.readFloat();
    y = in.readFloat();
  }
  public static final Parcelable.Creator<PointF> CREATOR = new Parcelable.Creator<>() {
    @Override public PointF createFromParcel(Parcel in) {
      return new PointF(in.readFloat(), in.readFloat());
    }
    @Override public PointF[] newArray(int size) { return new PointF[size]; }
  };
}
