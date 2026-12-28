package android.animation;

public class IntArrayEvaluator implements TypeEvaluator<int[]> {
  private final int[] reuse;
  public IntArrayEvaluator() { this(null); }
  public IntArrayEvaluator(int[] reuse) { this.reuse = reuse; }

  @Override public int[] evaluate(float fraction, int[] start, int[] end) {
    int[] result = reuse == null ? new int[start.length] : reuse;
    for (int i = 0; i < result.length; ++i)
      result[i] = (int) (start[i] + (end[i] - start[i]) * fraction);
    return result;
  }
}
