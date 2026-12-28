package android.os;

import android.util.SparseArray;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

/** In-process container ownership for Bundle.deepCopy and Parcel slots. */
final class BundleValues {
  private final boolean parcel;
  private final ClassLoader loader;
  private final IdentityHashMap<Object, Object> copies = new IdentityHashMap<>(4);
  private final ArrayDeque<Object> pending = new ArrayDeque<>(4);
  private PendingKeys pendingKeys;

  // A list or map key is hashable only once every collection contributing
  // to its hash is filled. The input may also reference those collections
  // elsewhere, so reverse encounter order alone cannot guarantee this.
  private static final class PendingKeys {
    private record Entry(Object key, Object value) {}
    private final IdentityHashMap<Map<?, ?>, ArrayList<Entry>> pending = new IdentityHashMap<>();
    private final IdentityHashMap<Object, Boolean> ready = new IdentityHashMap<>();

    void add(Map<Object, Object> map, Object key, Object value) {
      pending.computeIfAbsent(map, ignored -> new ArrayList<>()).add(new Entry(key, value));
    }
    void finish() {
      for (var map : new ArrayList<>(pending.keySet())) fill(map);
    }
    @SuppressWarnings("unchecked")
    private void fill(Map<?, ?> map) {
      var entries = pending.remove(map);
      if (entries == null) return;
      for (Entry entry : entries) {
        prepare(entry.key);
        ((Map<Object, Object>) map).put(entry.key, entry.value);
      }
    }
    // Follow only the same dependencies as a collection's hashCode.
    // Ordinary map values, including cycles, need no such traversal.
    private void prepare(Object key) {
      if (!(key instanceof Map<?, ?> || key instanceof List<?>)) return;
      Boolean done = ready.putIfAbsent(key, false);
      if (done != null) {
        if (!done) throw new BadParcelableException("Cyclic collection key");
        return;
      }
      if (key instanceof Map<?, ?> map) {
        fill(map);
        for (var entry : map.entrySet()) {
          prepare(entry.getKey());
          prepare(entry.getValue());
        }
      } else {
        for (Object item : (List<?>) key) prepare(item);
      }
      ready.put(key, true);
    }
  }

  private BundleValues(boolean parcel, ClassLoader loader) {
    this.parcel = parcel;
    this.loader = loader;
  }

  static BaseBundle deepCopy(BaseBundle bundle) {
    if (bundle instanceof Bundle b && !b.hasContainers()) return new Bundle(b);
    return (BaseBundle) new BundleValues(false, null).copy(bundle);
  }

  // A new writeValue or typed write owns its container graph. Keep this
  // distinction with the slot across rewind, appendFrom and reader changes.
  record Snapshot(Object value) {
    Object read(ClassLoader loader) { return snapshot(value, loader); }
  }

  private static boolean plainArray(Object value) {
    return value != null && value.getClass().isArray()
        && (!(value instanceof Object[]) || value instanceof String[]);
  }

  private static boolean overwrite(Object value, Object target) {
    int n = java.lang.reflect.Array.getLength(value);
    if (java.lang.reflect.Array.getLength(target) != n) return false;
    System.arraycopy(value, 0, target, 0, n);
    return true;
  }

  static Object storedArray(Object value, Object previous) {
    if (value == null) return null;
    if (previous != null && previous.getClass() == value.getClass() && overwrite(value, previous))
      return previous;
    return copyArray(value);
  }

  static Object store(Object value, Object previous) {
    if (plainArray(value)) return storedArray(value, previous);
    return container(value, true) ? new Snapshot(snapshot(value, null)) : value;
  }

  // Venture keeps arbitrary Parcelables in process. Holding the object preserves
  // its exact type, including non-public classes, without a name-based cache.
  static Object snapshot(Object value, ClassLoader loader) {
    if (value instanceof Snapshot saved) return saved.read(loader);
    if (value instanceof Bundle b && !b.hasContainers()) return flat(b, loader);
    if (value instanceof Parcelable && !(value instanceof BaseBundle)) return value;
    if (value instanceof SparseArray<?> sparse) {
      int i = 0, size = sparse.size();
      if (size == 0) return new SparseArray<>(0);
      while (i < size && !container(sparse.valueAt(i), true)) ++i;
      if (i == size) return sparse.clone();
    }
    if (plainArray(value)) return copyArray(value);
    if (!container(value, true)) return value;
    return new BundleValues(true, loader).copy(value);
  }

  static Object copyArray(Object value) {
    if (value instanceof byte[] v) return v.clone();
    if (value instanceof int[] v) return v.clone();
    if (value instanceof long[] v) return v.clone();
    if (value instanceof short[] v) return v.clone();
    if (value instanceof boolean[] v) return v.clone();
    if (value instanceof char[] v) return v.clone();
    if (value instanceof double[] v) return v.clone();
    if (value instanceof float[] v) return v.clone();
    return ((Object[]) value).clone();
  }

  private static Bundle flat(Bundle source, ClassLoader loader) {
    Bundle copy = source.parcelCopy();
    if (loader != null) copy.setClassLoader(loader);
    return copy;
  }

  static boolean container(Object v, boolean parcel) {
    if (v == null || v instanceof String || v instanceof Integer || v instanceof Boolean || v instanceof Long)
      return false;
    // App Parcelables may themselves implement a collection interface.
    // A generic slot must preserve their concrete class and object identity.
    if (v instanceof BaseBundle) return true;
    if (v instanceof Parcelable) return false;
    return v instanceof ArrayList<?> || v.getClass().isArray()
        || (parcel && (v instanceof SparseArray<?> || v instanceof Map<?, ?> || v instanceof List<?>));
  }

  private Object allocate(Object source) {
    if (!container(source, parcel)) return source;
    Object known = copies.get(source);
    if (known != null) return known;
    Object result;
    if (source instanceof Bundle b) {
      if (!b.hasContainers()) {
        Bundle copy = flat(b, loader);
        copies.put(source, copy);
        return copy;
      }
      Bundle fresh = new Bundle(b.size());
      fresh.setClassLoader(loader == null ? b.getClassLoader() : loader);
      result = fresh;
    } else if (source instanceof PersistableBundle b) {
      result = new PersistableBundle(b.size());
    } else if (source instanceof List<?> list) {
      result = new ArrayList<>(list.size());
    } else if (source instanceof SparseArray<?> sparse) {
      result = new SparseArray<>(sparse.size());
    } else if (source instanceof Map<?, ?> map) {
      result = HashMap.newHashMap(map.size());
    } else {
      // Android's deepCopy clones object arrays shallowly. Parcel also owns
      // copies of the nested containers in such an array.
      if (parcel && source instanceof Object[] items && !(source instanceof String[])) {
        Class<?> type = storedType(items.getClass().getComponentType());
        result = java.lang.reflect.Array.newInstance(type, items.length);
      } else {
        result = copyArray(source);
        copies.put(source, result);
        return result;
      }
    }
    copies.put(source, result);
    pending.add(source);
    return result;
  }

  // Parcel materializes lists and maps as ArrayList and HashMap. A
  // LinkedList[] or TreeMap[] cannot store these, even for nested arrays.
  private static Class<?> storedType(Class<?> type) {
    if (type.isArray()) return storedType(type.getComponentType()).arrayType();
    if (Parcelable.class.isAssignableFrom(type)) return type;
    if (Map.class.isAssignableFrom(type)) return type.isAssignableFrom(HashMap.class) ? type : Map.class;
    if (List.class.isAssignableFrom(type)) return type.isAssignableFrom(ArrayList.class) ? type : List.class;
    if (SparseArray.class.isAssignableFrom(type)) return SparseArray.class;
    return type;
  }

  // A work list avoids blowing the Java stack on deeply nested state and
  // preserves shared subgraphs without exposing a parcel's stored copy.
  @SuppressWarnings("unchecked")
  private Object copy(Object value) {
    Object root = allocate(value);
    while (!pending.isEmpty()) {
      Object source = pending.remove();
      Object target = copies.get(source);
      if (source instanceof BaseBundle b) {
        BaseBundle out = (BaseBundle) target;
        for (String key : b instanceof Bundle bundle ? bundle.internalKeys() : b.keySet()) out.putValue(key, allocate(b.get(key)));
      } else if (source instanceof List<?> list) {
        var out = (ArrayList<Object>) target;
        for (Object item : list) out.add(allocate(item));
      } else if (source instanceof Object[] array) {
        var out = (Object[]) target;
        Class<?> type = out.getClass().getComponentType();
        for (int i = 0; i < array.length; ++i) {
          Object item = allocate(array[i]);
          if (item != null && !type.isInstance(item)) throw new BadParcelableException("Incompatible array element");
          out[i] = item;
        }
      } else if (source instanceof SparseArray<?> sparse) {
        var out = (SparseArray<Object>) target;
        for (int i = 0; i < sparse.size(); ++i) out.append(sparse.keyAt(i), allocate(sparse.valueAt(i)));
      } else if (source instanceof Map<?, ?> map) {
        var out = (HashMap<Object, Object>) target;
        for (var entry : map.entrySet()) {
          Object key = allocate(entry.getKey());
          Object mapped = allocate(entry.getValue());
          if (key != entry.getKey() && (key instanceof List<?> || key instanceof Map<?, ?>)) {
            if (pendingKeys == null) pendingKeys = new PendingKeys();
            pendingKeys.add(out, key, mapped);
          } else {
            out.put(key, mapped);
          }
        }
      }
    }
    if (pendingKeys != null) pendingKeys.finish();
    return root;
  }

  static boolean hasFileDescriptors(Object value) {
    if (value == null) return false;
    var queue = new ArrayDeque<Object>();
    var seen = new IdentityHashMap<Object, Boolean>();
    queue.add(value);
    while (!queue.isEmpty()) {
      Object item = queue.remove();
      if (seen.put(item, true) != null) continue;
      if (item instanceof Snapshot saved) {
        add(queue, saved.value());
      } else if (item instanceof Bundle b) {
        for (String key : b.internalKeys()) add(queue, b.get(key));
      } else if (item instanceof BaseBundle b) {
        for (String key : b.keySet()) add(queue, b.get(key));
      } else if (item instanceof Parcelable p) {
        if ((p.describeContents() & Parcelable.CONTENTS_FILE_DESCRIPTOR) != 0) return true;
      } else if (item instanceof SparseArray<?> sparse) {
        for (int i = 0; i < sparse.size(); ++i) add(queue, sparse.valueAt(i));
      } else if (item instanceof Object[] array) {
        for (Object child : array) add(queue, child);
      } else if (item instanceof java.util.List<?> list) {
        for (Object child : list) add(queue, child);
      } else if (item instanceof Map<?, ?> map) {
        for (var entry : map.entrySet()) {
          add(queue, entry.getKey());
          add(queue, entry.getValue());
        }
      }
    }
    return false;
  }

  private static void add(ArrayDeque<Object> queue, Object value) {
    if (value != null) queue.add(value);
  }
}
