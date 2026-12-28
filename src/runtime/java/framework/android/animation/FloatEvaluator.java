package android.animation;

public class FloatEvaluator implements TypeEvaluator<Number> {
  @Override public Float evaluate(float fraction, Number startValue, Number endValue) {
    float from = startValue.floatValue();
    return from + (endValue.floatValue() - from) * fraction;
  }
}
