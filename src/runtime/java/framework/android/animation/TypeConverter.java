package android.animation;

public abstract class TypeConverter<T, V> {
  final Class<T> source;
  final Class<V> destination;

  public TypeConverter(Class<T> fromClass, Class<V> toClass) {
    source = fromClass;
    destination = toClass;
  }
  public abstract V convert(T value);
}
