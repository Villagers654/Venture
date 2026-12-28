package android.util;

import java.util.AbstractCollection;
import java.util.AbstractSet;
import java.util.Arrays;
import java.util.Collection;
import java.util.Iterator;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.function.BiConsumer;
import java.util.function.BiFunction;

/** An indexed map in signed key-hash order, with live collection views. */
public final class ArrayMap<K, V> implements Map<K, V> {
  private final ArrayStore<K> store;
  private Set<K> keys;
  private Collection<V> values;
  private Set<Entry<K, V>> entries;

  public ArrayMap() { this(0); }
  public ArrayMap(int capacity) { store = new ArrayStore<>(capacity, 2); }
  public ArrayMap(ArrayMap<K, V> map) {
    this();
    if (map != null) store.copyFrom(map.store);
  }

  @Override public int size() { return store.size; }
  @Override public boolean isEmpty() { return store.size == 0; }
  @Override public void clear() { store.clear(); }
  public void ensureCapacity(int minimumCapacity) { store.ensureCapacity(minimumCapacity); }

  public int indexOfKey(Object key) { return store.find(key); }
  public int indexOfValue(Object value) {
    for (int i = 0; i < store.size; ++i)
      if (Objects.equals(value, store.value(i))) return i;
    return -1;
  }

  @Override public boolean containsKey(Object key) { return indexOfKey(key) >= 0; }
  @Override public boolean containsValue(Object value) { return indexOfValue(value) >= 0; }
  public K keyAt(int index) {
    store.checkIndex(index);
    return store.key(index);
  }
  @SuppressWarnings("unchecked")
  private V value(int index) { return (V) store.value(index); }
  public V valueAt(int index) {
    store.checkIndex(index);
    return value(index);
  }
  public V setValueAt(int index, V item) {
    V previous = valueAt(index);
    store.value(index, item);
    return previous;
  }

  @Override public V get(Object key) {
    int index = store.find(key);
    return index < 0 ? null : value(index);
  }
  @Override public V put(K key, V item) {
    int index = store.insert(key);
    if (index >= 0) return setValueAt(index, item);
    store.value(~index, item);
    return null;
  }
  public void putAll(ArrayMap<? extends K, ? extends V> map) {
    if (map == this) return;
    if (isEmpty()) {
      store.copyFrom(map.store);
      return;
    }
    ensureCapacity(Math.addExact(size(), map.size()));
    for (int i = 0; i < map.size(); ++i) put(map.keyAt(i), map.valueAt(i));
  }
  @Override public void putAll(Map<? extends K, ? extends V> map) {
    ensureCapacity(Math.addExact(size(), map.size()));
    for (var e : map.entrySet()) put(e.getKey(), e.getValue());
  }
  @Override public V remove(Object key) {
    int index = indexOfKey(key);
    return index < 0 ? null : removeAt(index);
  }
  public V removeAt(int index) {
    V previous = valueAt(index);
    store.remove(index);
    return previous;
  }

  public boolean containsAll(Collection<?> collection) {
    for (Object key : collection) if (!containsKey(key)) return false;
    return true;
  }
  public boolean removeAll(Collection<?> collection) {
    int before = size();
    if (collection == keys && keys != null) clear();
    else for (Object key : collection) remove(key);
    return before != size();
  }
  public boolean retainAll(Collection<?> collection) {
    Objects.requireNonNull(collection);
    return store.removeIndicesIf(i -> !collection.contains(store.key(i)));
  }

  @Override public void forEach(BiConsumer<? super K, ? super V> action) {
    Objects.requireNonNull(action);
    int version = store.version;
    for (int i = 0; i < store.size; ++i) {
      action.accept(store.key(i), value(i));
      store.check(version);
    }
  }
  @Override public void replaceAll(BiFunction<? super K, ? super V, ? extends V> function) {
    Objects.requireNonNull(function);
    int version = store.version;
    for (int i = 0; i < store.size; ++i) {
      V item = function.apply(store.key(i), value(i));
      store.check(version);
      store.value(i, item);
    }
  }

  @Override public boolean equals(Object other) {
    if (this == other) return true;
    if (!(other instanceof Map<?, ?> map) || map.size() != size()) return false;
    try {
      for (int i = 0; i < store.size; ++i) {
        K key = store.key(i);
        Object val = store.value(i);
        if (!Objects.equals(val, map.get(key)) || (val == null && !map.containsKey(key))) return false;
      }
      return true;
    } catch (ClassCastException | NullPointerException incompatible) {
      return false;
    }
  }
  @Override public int hashCode() {
    int hash = 0;
    for (int i = 0; i < store.size; ++i) hash += store.hashAt(i) ^ Objects.hashCode(store.value(i));
    return hash;
  }
  @Override public String toString() {
    var out = new StringBuilder("{");
    for (int i = 0; i < store.size; ++i) {
      if (i > 0) out.append(", ");
      Object key = store.key(i), val = store.value(i);
      out.append(key == this ? "(this Map)" : key).append('=');
      if (val != null && val.getClass().isArray()) {
        String array = Arrays.deepToString(new Object[]{val});
        out.append(array, 1, array.length() - 1);
      } else out.append(val == this ? "(this Map)" : val);
    }
    return out.append('}').toString();
  }

  @Override public Set<K> keySet() {
    if (keys == null) keys = new AbstractSet<>() {
      @Override public int size() { return store.size; }
      @Override public void clear() { store.clear(); }
      @Override public boolean contains(Object key) { return containsKey(key); }
      @Override public Iterator<K> iterator() { return store.keys(); }
      @Override public boolean addAll(Collection<? extends K> c) { throw new UnsupportedOperationException(); }
      @Override public boolean remove(Object key) {
        int i = indexOfKey(key);
        if (i < 0) return false;
        store.remove(i);
        return true;
      }
      @Override public boolean removeAll(Collection<?> c) { return ArrayMap.this.removeAll(c); }
      @Override public boolean retainAll(Collection<?> c) { return ArrayMap.this.retainAll(c); }
    };
    return keys;
  }

  @Override public Collection<V> values() {
    if (values == null) values = new AbstractCollection<>() {
      @Override public int size() { return store.size; }
      @Override public void clear() { store.clear(); }
      @Override public boolean contains(Object val) { return containsValue(val); }
      @Override public boolean addAll(Collection<? extends V> c) { throw new UnsupportedOperationException(); }
      @Override public boolean removeAll(Collection<?> c) {
        Objects.requireNonNull(c);
        return store.removeIndicesIf(i -> c.contains(value(i)));
      }
      @Override public boolean retainAll(Collection<?> c) {
        Objects.requireNonNull(c);
        return store.removeIndicesIf(i -> !c.contains(value(i)));
      }
      @Override public Iterator<V> iterator() {
        return new ArrayStore.Cursor<>(store) {
          @Override public V next() { return value(nextIndex()); }
        };
      }
    };
    return values;
  }

  // As on Android, each iterator exposes a single entry valid until
  // the next advance or removal. setValue writes through to the map.
  private final class Entries extends ArrayStore.Cursor<Entry<K, V>> implements Entry<K, V> {
    Entries() { super(ArrayMap.this.store); }
    @Override public Entry<K, V> next() {
      nextIndex();
      return this;
    }
    @Override public K getKey() { return store.key(currentIndex()); }
    @Override public V getValue() { return value(currentIndex()); }
    @Override public V setValue(V value) { return setValueAt(currentIndex(), value); }
    @Override public boolean equals(Object other) {
      return other instanceof Entry<?, ?> e && Objects.equals(getKey(), e.getKey())
          && Objects.equals(getValue(), e.getValue());
    }
    @Override public int hashCode() { return Objects.hashCode(getKey()) ^ Objects.hashCode(getValue()); }
    @Override public String toString() { return getKey() + "=" + getValue(); }
  }

  @Override public Set<Entry<K, V>> entrySet() {
    if (entries == null) entries = new AbstractSet<>() {
      @Override public int size() { return store.size; }
      @Override public void clear() { store.clear(); }
      @Override public Iterator<Entry<K, V>> iterator() { return new Entries(); }
      @Override public boolean contains(Object item) {
        if (!(item instanceof Entry<?, ?> e)) return false;
        int index = indexOfKey(e.getKey());
        return index >= 0 && Objects.equals(store.value(index), e.getValue());
      }
      @Override public boolean addAll(Collection<? extends Entry<K, V>> c) {
        int before = size();
        for (var e : c) put(e.getKey(), e.getValue());
        return size() != before;
      }
      // Android supports removal through the iterator only.
      @Override public boolean remove(Object item) { throw new UnsupportedOperationException(); }
      @Override public boolean removeAll(Collection<?> c) { throw new UnsupportedOperationException(); }
      @Override public boolean retainAll(Collection<?> c) { throw new UnsupportedOperationException(); }
      @Override public Object[] toArray() { throw new UnsupportedOperationException(); }
      @Override public <T> T[] toArray(T[] a) { throw new UnsupportedOperationException(); }
    };
    return entries;
  }
}
