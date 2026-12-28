package android.animation;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.Arrays;
import java.util.concurrent.ConcurrentHashMap;

/** Public JavaBean access for animators that specify a property by name. */
final class PropertyBinding {
  private static final Class<?>[] FLOATS = {
      float.class, Float.class, double.class, Double.class, int.class, Integer.class};
  private static final Class<?>[] INTS = {
      int.class, Integer.class, float.class, Float.class, double.class, Double.class};
  private static final ClassValue<ConcurrentHashMap<Key, PropertyBinding>> CACHE = new ClassValue<>() {
    @Override protected ConcurrentHashMap<Key, PropertyBinding> computeValue(Class<?> type) {
      return new ConcurrentHashMap<>();
    }
  };
  private record Key(String name, Class<?> type, int arity) {}
  private final MethodHandle setter;
  private final MethodHandle getter;

  static PropertyBinding find(Class<?> owner, String name, Class<?> type, int arity) {
    if (name == null || name.isEmpty()) return null;
    // Cache common signatures per target class. Don't retain arbitrary object
    // argument classes (which may belong to another application) in this map.
    if (!type.isPrimitive() && type != Float.class && type != Integer.class && arity == 0)
      return new PropertyBinding(owner, name, type, arity);
    var cache = CACHE.get(owner);
    Key key = new Key(name, type, arity);
    var result = cache.get(key);
    if (result == null) {
      result = new PropertyBinding(owner, name, type, arity);
      if (result.setter != null && cache.size() < 64) cache.putIfAbsent(key, result);
    }
    return result;
  }
  private static MethodHandle method(Class<?> owner, String name, Class<?>... args) {
    try {
      Method method = owner.getMethod(name, args);
      return Modifier.isStatic(method.getModifiers()) ? null : MethodHandles.publicLookup().unreflect(method);
    } catch (NoSuchMethodException | IllegalAccessException e) {
      return null;
    }
  }
  private PropertyBinding(Class<?> owner, String name, Class<?> type, int arity) {
    String suffix = Character.toUpperCase(name.charAt(0)) + name.substring(1);
    if (arity > 0) {
      Class<?>[] args = new Class<?>[arity];
      Arrays.fill(args, type.getComponentType());
      MethodHandle write = method(owner, "set" + suffix, args);
      if (write == null) write = method(owner, name, args);
      setter = write == null ? null : write.asSpreader(type, arity)
          .asType(MethodType.methodType(void.class, Object.class, Object.class));
      getter = null;
      return;
    }

    MethodHandle read = method(owner, "get" + suffix);
    getter = read == null ? null : read.asType(MethodType.methodType(Object.class, Object.class));
    Class<?>[] choices = type == float.class || type == Float.class ? FLOATS
        : type == int.class || type == Integer.class ? INTS : new Class<?>[] {type};
    MethodHandle write = null;
    for (Class<?> parameter : choices) {
      write = method(owner, "set" + suffix, parameter);
      if (write == null) continue;
      // Adapt a setter once, preserving primitive dispatch for later frames.
      Class<?> scalar = MethodType.methodType(parameter).unwrap().returnType();
      if (scalar == int.class || scalar == float.class || scalar == double.class) {
        write = write.asType(MethodType.methodType(void.class, Object.class, scalar));
        Class<?> numeric = MethodType.methodType(type).unwrap().returnType();
        if (numeric != scalar)
          write = MethodHandles.explicitCastArguments(write,
              MethodType.methodType(void.class, Object.class, numeric));
      }
      Class<?> argument = type == int.class || type == float.class ? type : Object.class;
      write = write.asType(MethodType.methodType(void.class, Object.class, argument));
      break;
    }
    setter = write;
  }

  boolean canRead() { return getter != null; }
  Object get(Object target) {
    try { return getter.invokeExact(target); }
    catch (Throwable e) { throw failure(e); }
  }
  void setFloat(Object target, float value) {
    try { if (setter != null) setter.invokeExact(target, value); }
    catch (Throwable e) { throw failure(e); }
  }
  void setInt(Object target, int value) {
    try { if (setter != null) setter.invokeExact(target, value); }
    catch (Throwable e) { throw failure(e); }
  }
  void set(Object target, Object value) {
    try { if (setter != null) setter.invokeExact(target, value); }
    catch (Throwable e) { throw failure(e); }
  }
  private static RuntimeException failure(Throwable e) {
    if (e instanceof Error error) throw error;
    return e instanceof RuntimeException failure ? failure : new RuntimeException(e);
  }
}
