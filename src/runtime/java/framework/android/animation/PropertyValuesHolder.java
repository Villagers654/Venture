package android.animation;

import android.graphics.Path;
import android.graphics.PointF;
import android.util.FloatProperty;
import android.util.IntProperty;
import android.util.Property;
import java.util.Arrays;

/**
 * One animated property. An omitted start value stays associated with its target.
 * A clone owns the samples it can change, including all primitive output buffers.
 */
@SuppressWarnings({"rawtypes", "unchecked"})
public class PropertyValuesHolder implements Cloneable {
  private String name;
  private Property property;
  private Keyframe[] frames;
  private Class<?> type;
  private TypeConverter converter;
  private TypeEvaluator evaluator;
  private PathKeyframes path;
  private PointF point;
  private int axis;
  private Class<?> multi;
  private int arity;
  private boolean arrayEvaluator;

  private PropertyBinding binding;
  private Class<?> boundClass;
  private int whole;
  private float decimal;
  private Object result;

  private PropertyValuesHolder(String name) { this.name = name; }
  private PropertyValuesHolder(Property property) { setProperty(property); }
  public String getPropertyName() { return name; }
  public void setPropertyName(String name) {
    this.name = name;
    property = null;
    unbind();
  }
  public void setProperty(Property property) {
    this.property = property;
    name = property.getName();
    unbind();
  }

  public static PropertyValuesHolder ofInt(String name, int... values) {
    var holder = new PropertyValuesHolder(name);
    holder.setIntValues(values);
    return holder;
  }
  public static PropertyValuesHolder ofInt(Property<?, Integer> property, int... values) {
    var holder = new PropertyValuesHolder(property);
    holder.setIntValues(values);
    return holder;
  }
  public static PropertyValuesHolder ofFloat(String name, float... values) {
    var holder = new PropertyValuesHolder(name);
    holder.setFloatValues(values);
    return holder;
  }
  public static PropertyValuesHolder ofFloat(Property<?, Float> property, float... values) {
    var holder = new PropertyValuesHolder(property);
    holder.setFloatValues(values);
    return holder;
  }
  public static PropertyValuesHolder ofKeyframe(String name, Keyframe... frames) {
    var holder = new PropertyValuesHolder(name);
    holder.setKeyframes(frames);
    return holder;
  }
  public static PropertyValuesHolder ofKeyframe(Property property, Keyframe... frames) {
    var holder = new PropertyValuesHolder(property);
    holder.setKeyframes(frames);
    return holder;
  }
  public static PropertyValuesHolder ofObject(String name, TypeEvaluator evaluator, Object... values) {
    var holder = new PropertyValuesHolder(name);
    holder.setObjectValues(values);
    holder.setEvaluator(evaluator);
    return holder;
  }
  public static <V> PropertyValuesHolder ofObject(Property property, TypeEvaluator<V> evaluator, V... values) {
    var holder = new PropertyValuesHolder(property);
    holder.setObjectValues(values);
    holder.setEvaluator(evaluator);
    return holder;
  }
  public static <T, V> PropertyValuesHolder ofObject(Property<?, V> property,
      TypeConverter<T, V> converter, TypeEvaluator<T> evaluator, T... values) {
    var holder = ofObject(property, evaluator, values);
    holder.setConverter(converter);
    return holder;
  }
  public static PropertyValuesHolder ofObject(String name, TypeConverter<PointF, ?> converter, Path path) {
    return along(new PropertyValuesHolder(name), new PathKeyframes(path), converter);
  }
  public static <V> PropertyValuesHolder ofObject(Property<?, V> property,
      TypeConverter<PointF, V> converter, Path path) {
    return along(new PropertyValuesHolder(property), new PathKeyframes(path), converter);
  }
  private static PropertyValuesHolder along(PropertyValuesHolder holder,
      PathKeyframes path, TypeConverter converter) {
    holder.path = path;
    holder.point = new PointF();
    holder.type = PointF.class;
    holder.converter = converter;
    return holder;
  }
  static PropertyValuesHolder coordinate(Object property, PathKeyframes path, int axis, boolean integral) {
    var holder = property instanceof Property p
        ? new PropertyValuesHolder(p) : new PropertyValuesHolder((String) property);
    along(holder, path, null);
    holder.type = integral ? int.class : float.class;
    holder.axis = axis;
    return holder;
  }

  public static PropertyValuesHolder ofMultiInt(String name, int[][] values) {
    int arity = validate(values);
    var holder = ofObject(name, new IntArrayEvaluator(new int[arity]), (Object[]) values);
    holder.arrayEvaluator = true;
    return holder.multi(int[].class, null);
  }
  public static PropertyValuesHolder ofMultiInt(String name, Path path) {
    return ofObject(name, null, path).multi(int[].class, null);
  }
  public static <V> PropertyValuesHolder ofMultiInt(String name, TypeConverter<V, int[]> converter,
      TypeEvaluator<V> evaluator, V... values) {
    return ofObject(name, evaluator, values).multi(int[].class, converter);
  }
  public static <T> PropertyValuesHolder ofMultiInt(String name, TypeConverter<T, int[]> converter,
      TypeEvaluator<T> evaluator, Keyframe... values) {
    var holder = ofKeyframe(name, values);
    holder.setEvaluator(evaluator);
    return holder.multi(int[].class, converter);
  }

  public static PropertyValuesHolder ofMultiFloat(String name, float[][] values) {
    int arity = validate(values);
    var holder = ofObject(name, new FloatArrayEvaluator(new float[arity]), (Object[]) values);
    holder.arrayEvaluator = true;
    return holder.multi(float[].class, null);
  }
  public static PropertyValuesHolder ofMultiFloat(String name, Path path) {
    return ofObject(name, null, path).multi(float[].class, null);
  }
  public static <V> PropertyValuesHolder ofMultiFloat(String name, TypeConverter<V, float[]> converter,
      TypeEvaluator<V> evaluator, V... values) {
    return ofObject(name, evaluator, values).multi(float[].class, converter);
  }
  public static <T> PropertyValuesHolder ofMultiFloat(String name, TypeConverter<T, float[]> converter,
      TypeEvaluator<T> evaluator, Keyframe... values) {
    var holder = ofKeyframe(name, values);
    holder.setEvaluator(evaluator);
    return holder.multi(float[].class, converter);
  }
  private static int validate(Object[] values) {
    if (values.length < 2) throw new IllegalArgumentException("Expected at least two values");
    int arity = -1;
    for (Object row : values) {
      if (row == null) throw new IllegalArgumentException("Missing property values");
      int length = row instanceof int[] i ? i.length : ((float[]) row).length;
      if (length == 0 || arity >= 0 && length != arity)
        throw new IllegalArgumentException("Expected equally sized, nonempty values");
      arity = length;
    }
    return arity;
  }
  private PropertyValuesHolder multi(Class<?> array, TypeConverter converter) {
    multi = array;
    this.converter = converter;
    return this;
  }

  public void setIntValues(int... values) {
    if (values == null || values.length == 0) return;
    int n = Math.max(values.length, 2);
    Keyframe[] keys = new Keyframe[n];
    if (values.length == 1) keys[0] = Keyframe.ofInt(0);
    for (int i = n - values.length; i < n; ++i)
      keys[i] = Keyframe.ofInt((float) i / (n - 1), values[i - n + values.length]);
    replace(keys, int.class);
  }
  public void setFloatValues(float... values) {
    if (values == null || values.length == 0) return;
    int n = Math.max(values.length, 2);
    Keyframe[] keys = new Keyframe[n];
    if (values.length == 1) keys[0] = Keyframe.ofFloat(0);
    for (int i = n - values.length; i < n; ++i)
      keys[i] = Keyframe.ofFloat((float) i / (n - 1), values[i - n + values.length]);
    replace(keys, float.class);
  }
  public void setObjectValues(Object... values) {
    if (values == null || values.length == 0) return;
    int n = Math.max(values.length, 2);
    Keyframe[] keys = new Keyframe[n];
    if (values.length == 1) keys[0] = Keyframe.ofObject(0);
    for (int i = n - values.length; i < n; ++i)
      keys[i] = Keyframe.ofObject((float) i / (n - 1), values[i - n + values.length]);
    replace(keys, values[0] == null ? Object.class : values[0].getClass());
  }
  public void setKeyframes(Keyframe... values) {
    if (values.length == 0) throw new IllegalArgumentException("Expected keyframes");
    Class<?> valueType = values[0].getType();
    for (Keyframe frame : values) {
      if (frame.getType() != valueType) valueType = Object.class;
    }
    replace(values.clone(), valueType);
  }
  private void replace(Keyframe[] keys, Class<?> valueType) {
    frames = keys;
    type = valueType;
    path = null;
    point = null;
    axis = 0;
    result = null;
    unbind();
  }
  public void setConverter(TypeConverter converter) {
    this.converter = converter;
    unbind();
  }
  public void setEvaluator(TypeEvaluator evaluator) {
    this.evaluator = evaluator;
    arrayEvaluator = false;
  }

  void unbind() {
    binding = null;
    boundClass = null;
    arity = 0;
  }
  void prepare(Object target) {
    if (target == null || target.getClass() == boundClass) return;
    Class<?> owner = target.getClass();
    if (property == null && multi == null) {
      Class<?> argument = converter == null ? type : converter.destination;
      binding = PropertyBinding.find(owner, name, argument, 0);
    }
    if (frames != null) {
      Object value = null;
      boolean read = false;
      for (Keyframe frame : frames) {
        if (frame.hasValue() && !frame.fromTarget) continue;
        if (!read) {
          value = current(target);
          read = true;
        }
        setCaptured(frame, value);
        frame.fromTarget = true;
      }
    }
    boundClass = owner;
  }
  private static void setCaptured(Keyframe frame, Object value) {
    // Numeric setters with no matching getter start at zero, even if the
    // holder was previously bound to a different target with a getter.
    if (frame instanceof Keyframe.Whole)
      frame.setValue(value instanceof Number n ? n.intValue() : 0);
    else if (frame instanceof Keyframe.Decimal)
      frame.setValue(value instanceof Number n ? n.floatValue() : 0f);
    else frame.setValue(value);
  }
  private Object current(Object target) {
    if (property == null && (binding == null || !binding.canRead())) return null;
    Object value = property == null ? binding.get(target) : property.get(target);
    if (converter == null) return value;
    if (converter instanceof BidirectionalTypeConverter reverse) return reverse.convertBack(value);
    throw new IllegalArgumentException("Reading " + name + " requires a BidirectionalTypeConverter");
  }
  void capture(Object target, boolean end) {
    prepare(target);
    if (frames != null && (property != null || binding != null && binding.canRead()))
      setCaptured(frames[end ? frames.length - 1 : 0], current(target));
  }

  // All holders are evaluated before any setters run. A listener sees the
  // current animated values and the previous frame's target, as on Android.
  void calculate(float fraction, PropertyValuesHolder previous) {
    if (path != null) {
      if (previous != null && previous.path == path && axis != 0) point.set(previous.point);
      else path.sample(fraction, point);
      if (axis != 0) {
        float coordinate = axis == 1 ? point.x : point.y;
        if (type == int.class) whole = Math.round(coordinate);
        else decimal = coordinate;
        result = null;
      } else if (multi == int[].class) {
        int[] pair = result instanceof int[] existing ? existing : new int[2];
        pair[0] = Math.round(point.x);
        pair[1] = Math.round(point.y);
        result = pair;
      } else if (multi == float[].class) {
        float[] pair = result instanceof float[] existing ? existing : new float[2];
        pair[0] = point.x;
        pair[1] = point.y;
        result = pair;
      } else result = point;
    } else {
      sample(fraction);
    }
    if (converter != null) result = converter.convert(rawValue());
  }

  private void sample(float fraction) {
    int count = frames.length;
    if (count == 1) {
      take(frames[0]);
      return;
    }
    // Android's two-object evaluator always spans the entire animation.
    // Numeric keyframes retain their explicit times even when there are two.
    if (count == 2 && (type != int.class && type != float.class
        || frames[0].getFraction() == 0 && frames[1].getFraction() == 1)) {
      TimeInterpolator curve = frames[1].getInterpolator();
      interpolate(frames[0], frames[1], curve == null ? fraction : curve.getInterpolation(fraction));
      return;
    }
    boolean outside = fraction <= 0 || fraction >= 1;
    int next = 1;
    if (fraction >= 1) next = count - 1;
    else if (fraction > 0) {
      while (next < count && fraction >= frames[next].getFraction()) ++next;
      if (next == count) {
        take(frames[count - 1]);
        return;
      }
    }
    Keyframe a = frames[next - 1], b = frames[next];
    TimeInterpolator curve = b.getInterpolator();
    // At either edge Android curves the full animation fraction before
    // projecting it onto the interval. Inside the range it curves local time.
    if (outside && curve != null) fraction = curve.getInterpolation(fraction);
    float span = b.getFraction() - a.getFraction();
    float t = span == 0 ? 1 : (fraction - a.getFraction()) / span;
    if (!outside && curve != null) t = curve.getInterpolation(t);
    interpolate(a, b, t);
  }
  private void take(Keyframe key) {
    result = key.getValue();
    if (type == int.class) whole = (Integer) result;
    else if (type == float.class) decimal = (Float) result;
  }
  private void interpolate(Keyframe a, Keyframe b, float t) {
    result = null;
    if (type == int.class) {
      int start = ((Keyframe.Whole) a).value, end = ((Keyframe.Whole) b).value;
      // Truncate the distance traveled, which matters for decreasing values.
      if (evaluator == null) whole = start + (int) (t * (end - start));
      else if (evaluator == ArgbEvaluator.INSTANCE) whole = ArgbEvaluator.blend(t, start, end);
      else whole = ((Number) evaluator.evaluate(t, start, end)).intValue();
    } else if (type == float.class) {
      float start = ((Keyframe.Decimal) a).value, end = ((Keyframe.Decimal) b).value;
      decimal = evaluator == null ? start + t * (end - start)
          : ((Number) evaluator.evaluate(t, start, end)).floatValue();
    } else {
      Object start = a.getValue(), end = b.getValue();
      if (evaluator != null) result = evaluator.evaluate(t, start, end);
      else if (start instanceof Float x && end instanceof Float y) result = x + t * (y - x);
      else if (start instanceof Integer x && end instanceof Integer y) result = (int) (x + t * (y - x));
      else result = t < 1 ? start : end;
    }
  }
  private Object rawValue() {
    if (type == float.class) return decimal;
    if (type == int.class) return whole;
    return result;
  }
  Object animatedValue() {
    if (result == null && converter == null) result = rawValue();
    return result;
  }

  void apply(Object target) {
    if (multi != null) {
      int count = result instanceof int[] a ? a.length : ((float[]) result).length;
      if (count == 0) return;
      if (count != arity) {
        binding = PropertyBinding.find(target.getClass(), name, multi, count);
        arity = count;
      }
      if (binding != null) binding.set(target, result);
    } else if (type == float.class && converter == null && property instanceof FloatProperty p) {
      p.setValue(target, decimal);
    } else if (type == int.class && converter == null && property instanceof IntProperty p) {
      p.setValue(target, whole);
    } else if (property != null) {
      property.set(target, animatedValue());
    } else if (binding != null) {
      Class<?> argument = converter == null ? type : converter.destination;
      if (argument == float.class)
        binding.setFloat(target, converter == null ? decimal : ((Number) result).floatValue());
      else if (argument == int.class)
        binding.setInt(target, converter == null ? whole : ((Number) result).intValue());
      else binding.set(target, animatedValue());
    }
  }

  @Override public PropertyValuesHolder clone() {
    try {
      var copy = (PropertyValuesHolder) super.clone();
      copy.unbind();
      if (frames != null) {
        copy.frames = new Keyframe[frames.length];
        for (int i = 0; i < frames.length; ++i) copy.frames[i] = frames[i].clone();
      }
      if (point != null) copy.point = new PointF();
      copy.result = null;
      if (evaluator instanceof AnimatorInflater.PathEvaluator) copy.evaluator = new AnimatorInflater.PathEvaluator();
      if (arrayEvaluator) {
        Object row = frames[0].getValue();
        copy.evaluator = row instanceof int[] numbers ? new IntArrayEvaluator(new int[numbers.length])
            : new FloatArrayEvaluator(new float[((float[]) row).length]);
      }
      return copy;
    } catch (CloneNotSupportedException e) {
      throw new AssertionError(e);
    }
  }
  @Override public String toString() {
    return name + ": " + (path != null ? "path" : Arrays.toString(frames));
  }
}
