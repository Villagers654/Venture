package android.animation;

import android.graphics.Path;
import android.graphics.PointF;
import android.util.Property;
import java.lang.ref.WeakReference;
import java.util.Objects;
import java.util.StringJoiner;

@SuppressWarnings({"unchecked", "rawtypes"})
public final class ObjectAnimator extends ValueAnimator {
  private WeakReference<Object> target;
  private String name;
  private Property property;
  private boolean autoCancel;

  public ObjectAnimator() {}
  public static ObjectAnimator ofPropertyValuesHolder(Object target, PropertyValuesHolder... values) {
    var animator = new ObjectAnimator();
    if (target != null) animator.target = new WeakReference<>(target);
    animator.setValues(values);
    return animator;
  }

  static PropertyValuesHolder[] coordinates(Object x, Object y, Path path, boolean integral) {
    if (x == null && y == null) throw new IllegalArgumentException("Expected an X or Y property");
    var samples = new PathKeyframes(path);
    var values = new PropertyValuesHolder[x != null && y != null ? 2 : 1];
    if (x != null) values[0] = PropertyValuesHolder.coordinate(x, samples, 1, integral);
    if (y != null) values[values.length - 1] = PropertyValuesHolder.coordinate(y, samples, 2, integral);
    return values;
  }

  public static ObjectAnimator ofFloat(Object target, String name, float... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofFloat(name, values));
  }
  public static <T> ObjectAnimator ofFloat(T target, Property<T, Float> property, float... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofFloat(property, values));
  }
  public static ObjectAnimator ofFloat(Object target, String x, String y, Path path) {
    return ofPropertyValuesHolder(target, coordinates(x, y, path, false));
  }
  public static <T> ObjectAnimator ofFloat(T target,
      Property<T, Float> x, Property<T, Float> y, Path path) {
    return ofPropertyValuesHolder(target, coordinates(x, y, path, false));
  }
  public static ObjectAnimator ofMultiFloat(Object target, String name, float[][] values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiFloat(name, values));
  }
  public static ObjectAnimator ofMultiFloat(Object target, String name, Path path) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiFloat(name, path));
  }
  public static <T> ObjectAnimator ofMultiFloat(Object target, String name,
      TypeConverter<T, float[]> converter, TypeEvaluator<T> evaluator, T... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiFloat(name, converter, evaluator, values));
  }

  public static ObjectAnimator ofInt(Object target, String name, int... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofInt(name, values));
  }
  public static <T> ObjectAnimator ofInt(T target, Property<T, Integer> property, int... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofInt(property, values));
  }
  public static ObjectAnimator ofInt(Object target, String x, String y, Path path) {
    return ofPropertyValuesHolder(target, coordinates(x, y, path, true));
  }
  public static <T> ObjectAnimator ofInt(T target,
      Property<T, Integer> x, Property<T, Integer> y, Path path) {
    return ofPropertyValuesHolder(target, coordinates(x, y, path, true));
  }
  public static ObjectAnimator ofMultiInt(Object target, String name, int[][] values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiInt(name, values));
  }
  public static ObjectAnimator ofMultiInt(Object target, String name, Path path) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiInt(name, path));
  }
  public static <T> ObjectAnimator ofMultiInt(Object target, String name,
      TypeConverter<T, int[]> converter, TypeEvaluator<T> evaluator, T... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofMultiInt(name, converter, evaluator, values));
  }

  public static ObjectAnimator ofArgb(Object target, String name, int... values) {
    var animator = ofInt(target, name, values);
    animator.setEvaluator(ArgbEvaluator.INSTANCE);
    return animator;
  }
  public static <T> ObjectAnimator ofArgb(T target, Property<T, Integer> property, int... values) {
    var animator = ofInt(target, property, values);
    animator.setEvaluator(ArgbEvaluator.INSTANCE);
    return animator;
  }
  public static ObjectAnimator ofObject(Object target, String name, TypeEvaluator evaluator, Object... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofObject(name, evaluator, values));
  }
  public static <T, V> ObjectAnimator ofObject(T target, Property<T, V> property,
      TypeEvaluator<V> evaluator, V... values) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofObject(property, evaluator, values));
  }
  public static <T, V, P> ObjectAnimator ofObject(T target, Property<T, P> property,
      TypeConverter<V, P> converter, TypeEvaluator<V> evaluator, V... values) {
    return ofPropertyValuesHolder(target,
        PropertyValuesHolder.ofObject(property, converter, evaluator, values));
  }
  public static ObjectAnimator ofObject(Object target, String name,
      TypeConverter<PointF, ?> converter, Path path) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofObject(name, converter, path));
  }
  public static <T, V> ObjectAnimator ofObject(T target, Property<T, V> property,
      TypeConverter<PointF, V> converter, Path path) {
    return ofPropertyValuesHolder(target, PropertyValuesHolder.ofObject(property, converter, path));
  }

  public void setPropertyName(String value) {
    name = value;
    property = null;
    if (getValues().length > 0) getValues()[0].setPropertyName(value);
  }
  public void setProperty(Property value) {
    property = Objects.requireNonNull(value);
    name = value.getName();
    if (getValues().length > 0) getValues()[0].setProperty(value);
  }
  public String getPropertyName() {
    if (name != null) return name;
    var values = getValues();
    if (values.length == 0) return null;
    if (values.length == 1) return values[0].getPropertyName();
    var names = new StringJoiner(",");
    for (var holder : values) names.add(holder.getPropertyName());
    return names.toString();
  }
  @Override public void setIntValues(int... data) {
    if (data == null || data.length == 0) return;
    if (getValues().length != 0) super.setIntValues(data);
    else setValues(property != null ? PropertyValuesHolder.ofInt(property, data)
        : PropertyValuesHolder.ofInt(name, data));
  }
  @Override public void setFloatValues(float... data) {
    if (data == null || data.length == 0) return;
    if (getValues().length != 0) super.setFloatValues(data);
    else setValues(property != null ? PropertyValuesHolder.ofFloat(property, data)
        : PropertyValuesHolder.ofFloat(name, data));
  }
  @Override public void setObjectValues(Object... data) {
    if (data == null || data.length == 0) return;
    if (getValues().length != 0) super.setObjectValues(data);
    else setValues(property != null ? PropertyValuesHolder.ofObject(property, null, data)
        : PropertyValuesHolder.ofObject(name, null, data));
  }

  public Object getTarget() { return target == null ? null : target.get(); }
  @Override Object target() { return getTarget(); }
  @Override public void setTarget(Object object) {
    if (target == null ? object == null : object != null && target.refersTo(object)) return;
    if (isStarted()) cancel();
    target = object == null ? null : new WeakReference<>(object);
    for (var holder : getValues()) holder.unbind();
  }
  @Override void animateValue(float linear) {
    // A deliberately targetless animator can still report animated values.
    // Stop scheduling frames when a previously live target goes away.
    if (target != null && target.refersTo(null)) {
      if (isStarted()) cancel();
      return;
    }
    super.animateValue(linear);
  }
  @Override public void setupStartValues() { capture(false); }
  @Override public void setupEndValues() { capture(true); }
  private void capture(boolean end) {
    Object object = getTarget();
    if (object != null)
      for (var holder : getValues()) holder.capture(object, end);
  }

  public void setAutoCancel(boolean enabled) { autoCancel = enabled; }
  boolean shouldCancel(ObjectAnimator next) {
    if (!autoCancel || next.getTarget() != getTarget()) return false;
    var a = getValues();
    var b = next.getValues();
    if (a.length != b.length) return false;
    for (int i = 0; i < a.length; ++i) {
      String n = a[i].getPropertyName();
      if (n == null || !n.equals(b[i].getPropertyName())) return false;
    }
    return true;
  }
  @Override public void start() {
    requireLooper();
    AnimationHandler.getInstance().autoCancel(this);
    super.start();
  }
  @Override public ObjectAnimator setDuration(long millis) {
    super.setDuration(millis);
    return this;
  }
  @Override public ObjectAnimator clone() { return (ObjectAnimator) super.clone(); }
  @Override public String toString() { return super.toString() + ", target " + getTarget(); }
}
