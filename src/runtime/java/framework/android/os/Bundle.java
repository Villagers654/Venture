package android.os;

import java.util.*;

public class Bundle extends BaseBundle implements Parcelable, Cloneable {
  // Most bundles hold just a few strings and values. The table doubles as
  // the backing set for keySet(), so a live view needs no separate index.
  private static final class Entries extends AbstractSet<String> {
    private static final int MAX_BUCKETS = 1024;
    private static final int MAX_CHAIN = 8;
    // A single empty bucket lets absent-key lookups use the normal path.
    private static final Node[] EMPTY_TABLE = new Node[1];

    private static final class Node {
      final int hash;
      final String key;
      Object value;
      Node next;

      Node(int hash, String key, Object value) {
        this.hash = hash;
        this.key = key;
        this.value = value;
      }
    }

    private Node[] table = EMPTY_TABLE;
    private HashMap<String, Object> fallback;
    private int count, version;
    // Before the first insertion this holds the requested bucket count.
    // Once allocated, grow the table when it is more than 3/4 full.
    private int threshold;

    Entries() { threshold = 16; }

    Entries(int capacity) {
      if (capacity < 0) throw new IllegalArgumentException("Illegal initial capacity: " + capacity);
      if (capacity > MAX_BUCKETS) fallback = new HashMap<>(capacity);
      else threshold = capacity <= 2 ? 2 : Integer.highestOneBit(capacity - 1) << 1;
    }

    Entries(Entries source) {
      if (source.fallback != null) {
        fallback = new HashMap<>(source.fallback);
        return;
      }
      if (source.count == 0) {
        threshold = 16;
        return;
      }
      if (limit(source.table.length / 2) >= source.count) {
        // Avoid retaining a large table after removals.
        threshold = 2;
        putAll(source);
        return;
      }
      // The source already has the smallest suitable table. Copy its chains
      // without rehashing or comparing keys, sharing only the keys and values.
      table = new Node[source.table.length];
      threshold = source.threshold;
      count = source.count;
      for (int i = 0; i < table.length; ++i) {
        Node n = source.table[i];
        if (n == null) continue;
        Node tail = table[i] = new Node(n.hash, n.key, n.value);
        for (n = n.next; n != null; n = n.next) {
          tail.next = new Node(n.hash, n.key, n.value);
          tail = tail.next;
        }
      }
    }

    private static int limit(int length) {
      return (length >>> 1) + (length >>> 2);
    }

    private static int hash(Object key) {
      int h = key == null ? 0 : key.hashCode();
      return h ^ (h >>> 16);
    }

    private Node find(Object key) {
      Node[] buckets = table;
      int hash = hash(key);
      for (Node n = buckets[hash & (buckets.length - 1)]; n != null; n = n.next) {
        if (key == n.key || (hash == n.hash && key != null && key.equals(n.key))) return n;
      }
      return null;
    }

    @Override public int size() { return fallback == null ? count : fallback.size(); }

    @Override public boolean contains(Object key) {
      return fallback == null ? find(key) != null : fallback.containsKey(key);
    }

    Object get(String key) {
      if (fallback != null) return fallback.get(key);
      Node n = find(key);
      return n == null ? null : n.value;
    }

    void put(String key, Object value) {
      if (fallback != null) {
        fallback.put(key, value);
        return;
      }
      Node[] buckets = table;
      if (buckets == EMPTY_TABLE) {
        table = buckets = new Node[threshold];
        threshold = limit(buckets.length);
      }
      int hash = hash(key);
      int index = hash & (buckets.length - 1);
      Node head = buckets[index];
      if (head == null) buckets[index] = new Node(hash, key, value);
      else if (!append(head, hash, key, value)) return;
      ++version;
      if (++count > threshold) resize();
    }

    // Return true only if a new node was added to this table.
    private boolean append(Node tail, int hash, String key, Object value) {
      for (int depth = 1; ; ++depth) {
        if (key == tail.key || (hash == tail.hash && key != null && key.equals(tail.key))) {
          tail.value = value;
          return false;
        }
        if (tail.next == null) {
          if (depth >= MAX_CHAIN) {
            promote();
            fallback.put(key, value);
            return false;
          }
          tail.next = new Node(hash, key, value);
          return true;
        }
        tail = tail.next;
      }
    }

    private void resize() {
      int length = table.length;
      if (length == MAX_BUCKETS) {
        promote();
        return;
      }
      Node[] next = new Node[length * 2];
      for (int i = 0; i < length; ++i) {
        // Doubling exposes one hash bit. Split each chain in a single pass,
        // preserving iteration order within each of the two new buckets.
        Node low = null, high = null;
        for (Node n = table[i]; n != null; n = n.next) {
          if ((n.hash & length) == 0) {
            if (low == null) next[i] = n;
            else low.next = n;
            low = n;
          } else {
            if (high == null) next[i + length] = n;
            else high.next = n;
            high = n;
          }
        }
        if (low != null) low.next = null;
        if (high != null) high.next = null;
      }
      table = next;
      threshold = limit(next.length);
    }

    // Let HashMap handle large bundles and long collision chains. Keep this
    // Entries instance in place so previously published key sets stay live.
    private void promote() {
      HashMap<String, Object> map = HashMap.newHashMap(count + 1);
      for (Node head : table) {
        for (Node n = head; n != null; n = n.next) map.put(n.key, n.value);
      }
      fallback = map;
      table = EMPTY_TABLE;
      count = 0;
      ++version;
    }

    void putAll(Entries source) {
      if (source.fallback != null) {
        if (fallback != null) fallback.putAll(source.fallback);
        else source.fallback.forEach(this::put);
        return;
      }
      if (fallback == null && table == EMPTY_TABLE) {
        while (threshold < MAX_BUCKETS && limit(threshold) < source.count) threshold *= 2;
      }
      for (Node head : source.table) {
        for (Node n = head; n != null; n = n.next) put(n.key, n.value);
      }
    }

    void removeKey(String key) {
      if (fallback != null) {
        fallback.remove(key);
        return;
      }
      int i = hash(key) & (table.length - 1);
      Node prev = null;
      for (Node n = table[i]; n != null; n = n.next) {
        if (Objects.equals(key, n.key)) {
          if (prev == null) table[i] = n.next;
          else prev.next = n.next;
          --count;
          ++version;
          return;
        }
        prev = n;
      }
    }

    @Override public void clear() {
      if (fallback != null) {
        fallback.clear();
      } else if (count != 0) {
        Arrays.fill(table, null);
        count = 0;
        ++version;
      }
    }

    @Override public Iterator<String> iterator() {
      if (fallback != null) return fallback.keySet().iterator();
      return new Iterator<>() {
        private final int expected = version;
        private int index;
        private Node next = count == 0 ? null : nextBucket();

        private Node nextBucket() {
          while (index < table.length) {
            Node n = table[index++];
            if (n != null) return n;
          }
          return null;
        }

        @Override public boolean hasNext() { return next != null; }

        @Override public String next() {
          if (expected != version) throw new ConcurrentModificationException();
          if (next == null) throw new NoSuchElementException();
          String result = next.key;
          next = next.next != null ? next.next : nextBucket();
          return result;
        }
      };
    }

    String asMapString() {
      if (fallback != null) return fallback.toString();
      var out = new StringBuilder("{");
      boolean comma = false;
      for (String key : this) {
        if (comma) out.append(", ");
        out.append(key).append('=').append(get(key));
        comma = true;
      }
      return out.append('}').toString();
    }
  }

  // Default-constructed bundles share the empty table until a write or a
  // request for a live key set. Only the public EMPTY instance is read-only.
  private static final Entries INITIAL = new Entries();
  public static final Bundle EMPTY = new Bundle();
  // Parcel copies may share a map until an edit. Once keySet is
  // published, its owner needs an exclusive map to keep the view live.
  private Entries values;
  private boolean shared, keysExposed;
  // A false value lets deepCopy skip inspecting the entries. Removing
  // the last container may leave this true until clear().
  private boolean mayHaveContainers;
  private ClassLoader loader;
  private boolean explicitLoader;

  public Bundle() {
    values = INITIAL;
    shared = true;
  }
  public Bundle(ClassLoader loader) {
    this();
    if (loader != null) setClassLoader(loader);
  }
  public Bundle(PersistableBundle other) {
    this(other.size());
    putAll(other);
  }
  public Bundle(int capacity) {
    values = new Entries(capacity);
  }
  public Bundle(Bundle other) {
    shared = other.shared;
    values = shared ? other.values : new Entries(other.values);
    mayHaveContainers = other.mayHaveContainers;
    loader = other.loader;
    explicitLoader = other.explicitLoader;
  }

  // The local Parcel contract copies the mappings and retains nested
  // values. Read-only round trips can share the mappings until an edit.
  Bundle parcelCopy() {
    if (keysExposed || this == EMPTY) return new Bundle(this);
    Bundle copy = new Bundle(values);
    if (!shared) shared = true;
    copy.shared = true;
    copy.mayHaveContainers = mayHaveContainers;
    copy.loader = loader;
    copy.explicitLoader = explicitLoader;
    return copy;
  }
  private Bundle(Entries map) {
    values = map;
  }
  private void detach() {
    if (this == EMPTY) throw new UnsupportedOperationException();
    values = values == INITIAL ? new Entries() : new Entries(values);
    shared = false;
  }
  private void put(String key, Object value) {
    if (shared) detach();
    values.put(key, value);
  }
  boolean hasContainers() { return mayHaveContainers; }
  Set<String> internalKeys() { return values; }
  public Object get(String key) { return values.get(key); }
  public void putAll(Bundle other) {
    if (other == this || other.isEmpty() || values == other.values) return;
    if (shared) detach();
    values.putAll(other.values);
    mayHaveContainers |= other.mayHaveContainers;
  }
  public boolean containsKey(String key) {
    return values.contains(key);
  }
  public Set<String> keySet() {
    if (this == EMPTY) return Collections.unmodifiableSet(Collections.emptySet());
    if (shared) detach();
    keysExposed = true;
    return Collections.unmodifiableSet(values);
  }
  public int size() {
    return values.size();
  }
  public boolean isEmpty() {
    return values.isEmpty();
  }
  public void clear() {
    if (shared) {
      values = INITIAL;
    } else {
      values.clear();
    }
    mayHaveContainers = false;
  }
  public void remove(String key) {
    if (shared) {
      if (!values.contains(key)) return;
      detach();
    }
    values.removeKey(key);
  }
  public void setClassLoader(ClassLoader loader) {
    this.loader = loader;
    explicitLoader = true;
  }
  public void putString(String k, String v) {
    put(k, v);
  }
  public void putCharSequence(String k, CharSequence v) { putValue(k, v); }
  public CharSequence getCharSequence(String k) { return getCharSequence(k, null); }
  public CharSequence getCharSequence(String k, CharSequence fallback) {
    Object value = get(k); return value instanceof CharSequence chars ? chars : fallback;
  }
  public String getString(String k) {
    return getString(k, null);
  }
  public String getString(String k, String d) {
    Object v = get(k);
    return v instanceof String ? (String) v : d;
  }
  public void putInt(String k, int v) {
    put(k, v);
  }
  public int getInt(String k) {
    return getInt(k, 0);
  }
  public int getInt(String k, int d) {
    Object v = get(k);
    return v instanceof Integer ? (Integer) v : d;
  }
  public void putLong(String k, long v) {
    put(k, v);
  }
  public long getLong(String k) {
    return getLong(k, 0);
  }
  public long getLong(String k, long d) {
    Object v = get(k);
    return v instanceof Long ? (Long) v : d;
  }
  public void putBoolean(String k, boolean v) {
    put(k, v);
  }
  public boolean getBoolean(String k) {
    return getBoolean(k, false);
  }
  public boolean getBoolean(String k, boolean d) {
    Object v = get(k);
    return v instanceof Boolean ? (Boolean) v : d;
  }
  public void putFloat(String k, float v) {
    put(k, v);
  }
  public float getFloat(String k) { return getFloat(k, 0); }
  public float getFloat(String k, float d) {
    Object v = get(k);
    return v instanceof Float ? (Float) v : d;
  }
  public void putDouble(String k, double v) {
    put(k, v);
  }
  public double getDouble(String k) {
    return getDouble(k, 0);
  }
  public double getDouble(String k, double d) {
    Object v = get(k);
    return v instanceof Double ? (Double) v : d;
  }
  public void putBundle(String k, Bundle v) {
    putValue(k, v);
  }
  public Bundle getBundle(String k) {
    return get(k) instanceof Bundle v ? v : null;
  }
  public void putByteArray(String k, byte[] v) {
    putValue(k, v);
  }
  public byte[] getByteArray(String k) {
    return get(k) instanceof byte[] v ? v : null;
  }
  public void putParcelable(String k, Parcelable v) {
    putValue(k, v);
  }
  @SuppressWarnings("unchecked")
  public <T extends Parcelable> T getParcelable(String k) {
    return get(k) instanceof Parcelable v ? (T) v : null;
  }
  @Override void putValue(String key, Object value) {
    put(key, value);
    if (!mayHaveContainers) mayHaveContainers = BundleValues.container(value, true);
  }
  public ClassLoader getClassLoader() {
    if (explicitLoader) return loader;
    var environment = com.venture.runtime.RuntimeEnvironment.current();
    return environment == null ? Bundle.class.getClassLoader() : environment.loader;
  }
  public void putByte(String k, byte v) { put(k, v); }
  public void putChar(String k, char v) { put(k, v); }
  public void putShort(String k, short v) { put(k, v); }
  public void putCharArray(String k, char[] v) { putValue(k, v); }
  public void putShortArray(String k, short[] v) { putValue(k, v); }
  public void putFloatArray(String k, float[] v) { putValue(k, v); }
  public void putCharSequenceArray(String k, CharSequence[] v) { putValue(k, v); }
  public void putParcelableArray(String k, Parcelable[] v) { putValue(k, v); }
  public void putIntegerArrayList(String k, ArrayList<Integer> v) { putValue(k, v); }
  public void putStringArrayList(String k, ArrayList<String> v) { putValue(k, v); }
  public void putCharSequenceArrayList(String k, ArrayList<CharSequence> v) { putValue(k, v); }
  public void putParcelableArrayList(String k, ArrayList<? extends Parcelable> v) { putValue(k, v); }
  public void putSparseParcelableArray(String k, android.util.SparseArray<? extends Parcelable> v) { putValue(k, v); }
  public void putSize(String k, android.util.Size v) { putValue(k, v); }
  public void putSizeF(String k, android.util.SizeF v) { putValue(k, v); }
  public void putBinder(String k, IBinder v) { putValue(k, v); }
  public byte getByte(String k) { return getByte(k, (byte) 0); }
  public Byte getByte(String k, byte d) { return get(k) instanceof Byte v ? v : d; }
  public char getChar(String k) { return getChar(k, (char) 0); }
  public char getChar(String k, char d) { return get(k) instanceof Character v ? v : d; }
  public short getShort(String k) { return getShort(k, (short) 0); }
  public short getShort(String k, short d) { return get(k) instanceof Short v ? v : d; }
  public char[] getCharArray(String k) { return get(k) instanceof char[] v ? v : null; }
  public short[] getShortArray(String k) { return get(k) instanceof short[] v ? v : null; }
  public float[] getFloatArray(String k) { return get(k) instanceof float[] v ? v : null; }
  public CharSequence[] getCharSequenceArray(String k) { return get(k) instanceof CharSequence[] v ? v : null; }
  public Parcelable[] getParcelableArray(String k) { return get(k) instanceof Parcelable[] v ? v : null; }
  @SuppressWarnings("unchecked")
  public <T> T[] getParcelableArray(String k, Class<T> type) {
    Parcelable[] all = getParcelableArray(k);
    if (all == null) return null;
    if (type.isAssignableFrom(all.getClass().getComponentType())) return (T[]) all;
    // An app may have supplied a Parcelable[] and still hold it. A narrower
    // view must not disconnect the stored value from that caller.
    for (Parcelable item : all) if (item != null && !type.isInstance(item)) return null;
    T[] out = (T[]) java.lang.reflect.Array.newInstance(type, all.length);
    System.arraycopy(all, 0, out, 0, all.length);
    return out;
  }
  @SuppressWarnings("unchecked")
  private <T> ArrayList<T> list(String k) { return get(k) instanceof ArrayList<?> v ? (ArrayList<T>) v : null; }
  public ArrayList<Integer> getIntegerArrayList(String k) { return list(k); }
  public ArrayList<String> getStringArrayList(String k) { return list(k); }
  public ArrayList<CharSequence> getCharSequenceArrayList(String k) { return list(k); }
  public <T extends Parcelable> ArrayList<T> getParcelableArrayList(String k) { return list(k); }
  public <T> ArrayList<T> getParcelableArrayList(String k, Class<? extends T> type) {
    ArrayList<T> all = list(k);
    if (all != null)
      for (T value : all)
        if (value != null && !type.isInstance(value)) return null;
    return all;
  }
  @SuppressWarnings("unchecked")
  public <T extends Parcelable> android.util.SparseArray<T> getSparseParcelableArray(String k) {
    return get(k) instanceof android.util.SparseArray<?> v ? (android.util.SparseArray<T>) v : null;
  }
  @SuppressWarnings("unchecked")
  public <T> android.util.SparseArray<T> getSparseParcelableArray(String k, Class<? extends T> type) {
    if (!(get(k) instanceof android.util.SparseArray<?> all)) return null;
    for (int i = 0; i < all.size(); ++i) {
      Object value = all.valueAt(i);
      if (value != null && !type.isInstance(value)) return null;
    }
    return (android.util.SparseArray<T>) all;
  }
  public android.util.Size getSize(String k) { return get(k) instanceof android.util.Size v ? v : null; }
  public android.util.SizeF getSizeF(String k) { return get(k) instanceof android.util.SizeF v ? v : null; }
  public IBinder getBinder(String k) { return get(k) instanceof IBinder v ? v : null; }
  public <T> T getParcelable(String k, Class<T> type) {
    Object value = get(k);
    return type.isInstance(value) ? type.cast(value) : null;
  }
  public <T extends java.io.Serializable> T getSerializable(String k, Class<T> type) {
    Object value = get(k);
    return type.isInstance(value) ? type.cast(value) : null;
  }
  public void putSerializable(String k, java.io.Serializable v) {
    putValue(k, v);
  }
  public java.io.Serializable getSerializable(String k) {
    return get(k) instanceof java.io.Serializable v ? v : null;
  }
  public Object clone() {
    return new Bundle(this);
  }
  public Bundle deepCopy() { return (Bundle) BundleValues.deepCopy(this); }
  public boolean hasFileDescriptors() { return BundleValues.hasFileDescriptors(this); }
  public int describeContents() {
    return hasFileDescriptors() ? CONTENTS_FILE_DESCRIPTOR : 0;
  }
  public void readFromParcel(Parcel in) {
    Bundle data = in.readBundle(getClassLoader());
    clear();
    if (data != null) putAll(data);
  }
  @Override public String toString() { return "Bundle[" + values.asMapString() + "]"; }
  public void writeToParcel(Parcel out, int flags) {
    out.writeBundle(this);
  }
  public static final Creator<Bundle> CREATOR = new Creator<>() {
    public Bundle createFromParcel(Parcel p) {
      return p.readBundle();
    }
    public Bundle[] newArray(int n) {
      return new Bundle[n];
    }
  };
}
