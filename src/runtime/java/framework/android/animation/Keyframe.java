package android.animation;

/** The interpolator on a keyframe controls the interval leading up to it. */
public abstract class Keyframe implements Cloneable {
  private float fraction;
  private Class<?> type;
  private TimeInterpolator interpolator;
  boolean present, fromTarget;

  public Keyframe() {}
  private Keyframe(float fraction, Class<?> type, boolean present) {
    this.fraction = fraction;
    this.type = type;
    this.present = present;
  }
  public float getFraction() { return fraction; }
  public void setFraction(float fraction) { this.fraction = fraction; }
  public TimeInterpolator getInterpolator() { return interpolator; }
  public void setInterpolator(TimeInterpolator value) { interpolator = value; }
  public Class getType() { return type; }
  public boolean hasValue() { return present; }
  public abstract Object getValue();
  public abstract void setValue(Object value);
  @Override public abstract Keyframe clone();
  final Keyframe copy() {
    try {
      return (Keyframe) super.clone();
    } catch (CloneNotSupportedException e) {
      throw new AssertionError(e);
    }
  }

  public static Keyframe ofFloat(float fraction) { return new Decimal(fraction, 0, false); }
  public static Keyframe ofFloat(float fraction, float value) { return new Decimal(fraction, value, true); }
  public static Keyframe ofInt(float fraction) { return new Whole(fraction, 0, false); }
  public static Keyframe ofInt(float fraction, int value) { return new Whole(fraction, value, true); }
  public static Keyframe ofObject(float fraction) { return new Any(fraction, null); }
  public static Keyframe ofObject(float fraction, Object value) { return new Any(fraction, value); }

  static final class Decimal extends Keyframe {
    float value;
    Decimal(float fraction, float value, boolean present) {
      super(fraction, float.class, present);
      this.value = value;
    }
    @Override public Float getValue() { return value; }
    @Override public void setValue(Object v) {
      if (v instanceof Float f) {
        value = f;
        present = true;
        fromTarget = false;
      }
    }
    @Override public Keyframe clone() { return copy(); }
  }

  static final class Whole extends Keyframe {
    int value;
    Whole(float fraction, int value, boolean present) {
      super(fraction, int.class, present);
      this.value = value;
    }
    @Override public Integer getValue() { return value; }
    @Override public void setValue(Object v) {
      if (v instanceof Integer i) {
        value = i;
        present = true;
        fromTarget = false;
      }
    }
    @Override public Keyframe clone() { return copy(); }
  }

  private static final class Any extends Keyframe {
    private Object value;
    Any(float fraction, Object value) {
      super(fraction, value == null ? Object.class : value.getClass(), value != null);
      this.value = value;
    }
    @Override public Object getValue() { return value; }
    @Override public void setValue(Object v) {
      value = v;
      present = v != null;
      fromTarget = false;
    }
    @Override public Keyframe clone() { return copy(); }
  }
}
