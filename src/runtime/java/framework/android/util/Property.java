package android.util;

import java.lang.invoke.MethodType;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;

/** A named property with a typed getter and optional setter. */
public abstract class Property<T, V> {
  private final String name;
  private final Class<V> type;

  public Property(Class<V> type, String name) {
    this.name = name;
    this.type = type;
  }
  public Class<V> getType() { return type; }
  public String getName() { return name; }
  public abstract V get(T object);
  public boolean isReadOnly() { return false; }
  public void set(T object, V value) {
    throw new UnsupportedOperationException("Property " + name + " is read-only");
  }
  public static <T, V> Property<T, V> of(Class<T> host, Class<V> type, String name) {
    return new Accessor<>(host, type, name);
  }

  // Property.of requires a readable public accessor or field. In contrast,
  // an ObjectAnimator named by a string can work with a write-only setter.
  private static final class Accessor<T, V> extends Property<T, V> {
    private final Method read, write;
    private final Field field;

    Accessor(Class<T> host, Class<V> type, String name) {
      super(type, name);
      String suffix = Character.toUpperCase(name.charAt(0)) + name.substring(1);
      Method getter = find(host, "get" + suffix);
      read = getter != null ? getter : find(host, "is" + suffix);
      if (read != null) {
        write = find(host, "set" + suffix, read.getReturnType());
        field = null;
      } else {
        write = null;
        try {
          field = host.getField(name);
        } catch (NoSuchFieldException e) {
          throw new NoSuchPropertyException("Missing property " + host.getName() + "." + name);
        }
      }
      Class<?> actual = read == null ? field.getType() : read.getReturnType();
      if (actual != type && MethodType.methodType(actual).wrap().returnType() != type)
        throw new NoSuchPropertyException("Property " + name + " has type " + actual + ", expected " + type);
    }
    private static Method find(Class<?> host, String method, Class<?>... args) {
      try {
        return host.getMethod(method, args);
      } catch (NoSuchMethodException e) {
        return null;
      }
    }
    @Override public boolean isReadOnly() {
      return field != null ? Modifier.isFinal(field.getModifiers()) : write == null;
    }
    @Override @SuppressWarnings("unchecked")
    public V get(T object) {
      try {
        return (V) (field != null ? field.get(object) : read.invoke(object));
      } catch (IllegalAccessException e) {
        throw new NoSuchPropertyException(e.getMessage());
      } catch (InvocationTargetException e) {
        throw new RuntimeException(e.getCause());
      }
    }
    @Override public void set(T object, V value) {
      try {
        if (isReadOnly()) super.set(object, value);
        else if (field != null) field.set(object, value);
        else write.invoke(object, value);
      } catch (IllegalAccessException e) {
        throw new NoSuchPropertyException(e.getMessage());
      } catch (InvocationTargetException e) {
        throw new RuntimeException(e.getCause());
      }
    }
  }
}
