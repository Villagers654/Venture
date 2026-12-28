package android.animation;

/** Android 16 interpolates RGB in linear light with a 2.2 gamma. Alpha is linear. */
public class ArgbEvaluator implements TypeEvaluator {
  static final ArgbEvaluator INSTANCE = new ArgbEvaluator();
  private static final float[] LINEAR = new float[256];
  static {
    for (int i = 0; i < LINEAR.length; ++i) LINEAR[i] = (float) Math.pow(i / 255f, 2.2);
  }
  private static int rgb(int a, int b, float f) {
    float from = LINEAR[a & 255];
    float mixed = from + f * (LINEAR[b & 255] - from);
    return Math.round((float) Math.pow(mixed, 1 / 2.2) * 255f);
  }
  static int blend(float fraction, int a, int b) {
    float alpha = (a >>> 24) / 255f;
    int opacity = Math.round(255f * (alpha + fraction * ((b >>> 24) / 255f - alpha)));
    return (opacity << 24) | (rgb(a >> 16, b >> 16, fraction) << 16)
        | (rgb(a >> 8, b >> 8, fraction) << 8) | rgb(a, b, fraction);
  }
  @Override public Object evaluate(float fraction, Object startValue, Object endValue) {
    return blend(fraction, (Integer) startValue, (Integer) endValue);
  }
}
