package android.graphics;

import java.util.Arrays;

/** Four rows of red, green, blue, alpha and an offset in 8-bit units. */
public class ColorMatrix {
  private final float[] data = new float[20];

  public ColorMatrix() { reset(); }
  public ColorMatrix(ColorMatrix source) { set(source); }
  public ColorMatrix(float[] source) { set(source); }
  public final float[] getArray() { return data; }
  public void set(ColorMatrix other) { set(other.data); }
  public void set(float[] other) { System.arraycopy(other, 0, data, 0, 20); }
  public void reset() { setScale(1, 1, 1, 1); }

  public void setScale(float r, float g, float b, float a) {
    Arrays.fill(data, 0);
    data[0] = r;
    data[6] = g;
    data[12] = b;
    data[18] = a;
  }
  public void setRotate(int axis, float degrees) {
    reset();
    if (axis < 0 || axis > 2) throw new RuntimeException("Invalid color axis");
    double radians = Math.toRadians(degrees);
    int x = (axis + 1) % 3, y = (axis + 2) % 3;
    data[x * 6] = data[y * 6] = (float) Math.cos(radians);
    data[5 * x + y] = (float) Math.sin(radians);
    data[5 * y + x] = -data[5 * x + y];
  }
  public void setSaturation(float saturation) {
    reset();
    float gray = 1 - saturation;
    for (int i = 0; i < 15; i += 5) {
      data[i] = .213f * gray;
      data[i + 1] = .715f * gray;
      data[i + 2] = .072f * gray;
    }
    data[0] += saturation;
    data[6] += saturation;
    data[12] += saturation;
  }
  public void setRGB2YUV() {
    set(new float[]{
        .299f, .587f, .114f, 0, 0,
        -.16874f, -.33126f, .5f, 0, 0,
        .5f, -.41869f, -.08131f, 0, 0,
        0, 0, 0, 1, 0});
  }
  public void setYUV2RGB() {
    set(new float[]{
        1, 0, 1.402f, 0, 0,
        1, -.34414f, -.71414f, 0, 0,
        1, 1.772f, 0, 0, 0,
        0, 0, 0, 1, 0});
  }
  public void preConcat(ColorMatrix before) { setConcat(this, before); }
  public void postConcat(ColorMatrix after) { setConcat(after, this); }
  public void setConcat(ColorMatrix after, ColorMatrix before) {
    float[] a = after.data, b = before.data;
    float[] out = this == after || this == before ? new float[20] : data;
    for (int i = 0; i < 20; i += 5) {
      for (int j = 0; j < 5; ++j)
        out[i + j] = a[i] * b[j] + a[i + 1] * b[j + 5] + a[i + 2] * b[j + 10] + a[i + 3] * b[j + 15];
      out[i + 4] += a[i + 4];
    }
    if (out != data) set(out);
  }
  @Override public boolean equals(Object other) {
    if (this == other) return true;
    if (!(other instanceof ColorMatrix m)) return false;
    for (int i = 0; i < data.length; ++i)
      if (data[i] != m.data[i]) return false;
    return true;
  }
  @Override public int hashCode() {
    int hash = 1;
    for (float value : data) hash = 31 * hash + (value == 0 ? 0 : Float.floatToIntBits(value));
    return hash;
  }
}
