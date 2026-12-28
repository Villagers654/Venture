package android.animation;

public class FloatArrayEvaluator implements TypeEvaluator<float[]> {
  private final float[] reuse;
  public FloatArrayEvaluator() { this(null); }
  public FloatArrayEvaluator(float[] reuse) { this.reuse = reuse; }

  @Override public float[] evaluate(float fraction, float[] start, float[] end) {
    float[] result = reuse == null ? new float[start.length] : reuse;
    for (int i = 0; i < result.length; ++i)
      result[i] = start[i] + (end[i] - start[i]) * fraction;
    return result;
  }
}
