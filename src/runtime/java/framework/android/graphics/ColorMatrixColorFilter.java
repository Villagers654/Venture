package android.graphics;

public class ColorMatrixColorFilter extends ColorFilter {
  private final float[] matrix = new float[20];

  public ColorMatrixColorFilter(ColorMatrix source) { this(source.getArray()); }
  public ColorMatrixColorFilter(float[] source) { System.arraycopy(source, 0, matrix, 0, 20); }
  public void getColorMatrix(ColorMatrix result) { result.set(matrix); }

  private int channel(int i, int r, int g, int b, int a) {
    float x = matrix[i] * r + matrix[i + 1] * g + matrix[i + 2] * b
        + matrix[i + 3] * a + matrix[i + 4];
    return Math.clamp(Math.round(x), 0, 255);
  }
  @Override int filter(int c) {
    int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255, a = c >>> 24;
    return channel(15, r, g, b, a) << 24 | channel(0, r, g, b, a) << 16
        | channel(5, r, g, b, a) << 8 | channel(10, r, g, b, a);
  }
}
