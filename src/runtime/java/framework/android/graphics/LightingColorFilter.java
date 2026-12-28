package android.graphics;

public class LightingColorFilter extends ColorFilter {
  private final int multiply, add;

  public LightingColorFilter(int multiply, int add) {
    this.multiply = multiply;
    this.add = add;
  }
  public int getColorMultiply() { return multiply; }
  public int getColorAdd() { return add; }
  @Override int filter(int argb) {
    int result = argb & 0xff000000;
    for (int shift = 0; shift <= 16; shift += 8) {
      int scaled = ((argb >> shift & 255) * (multiply >> shift & 255) + 127) / 255;
      result |= Math.min(255, scaled + (add >> shift & 255)) << shift;
    }
    return result;
  }
}
