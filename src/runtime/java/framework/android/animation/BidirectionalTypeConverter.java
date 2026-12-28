package android.animation;

public abstract class BidirectionalTypeConverter<T, V> extends TypeConverter<T, V> {
  private BidirectionalTypeConverter<V, T> inverse;

  public BidirectionalTypeConverter(Class<T> fromClass, Class<V> toClass) {
    super(fromClass, toClass);
  }
  public abstract T convertBack(V value);

  public BidirectionalTypeConverter<V, T> invert() {
    if (inverse == null) {
      inverse = new BidirectionalTypeConverter<>(destination, source) {
        @Override public T convert(V v) { return BidirectionalTypeConverter.this.convertBack(v); }
        @Override public V convertBack(T v) { return BidirectionalTypeConverter.this.convert(v); }
        @Override public BidirectionalTypeConverter<T, V> invert() { return BidirectionalTypeConverter.this; }
      };
    }
    return inverse;
  }
}
