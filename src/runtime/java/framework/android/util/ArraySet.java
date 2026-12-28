package android.util;

import java.lang.reflect.Array;
import java.util.Collection;
import java.util.Iterator;
import java.util.Objects;
import java.util.Set;
import java.util.function.Consumer;
import java.util.function.Predicate;

/** Set indices follow the same hash order as ArrayMap, without value slots. */
public final class ArraySet<E> implements Collection<E>, Set<E> {
  private final ArrayStore<E> store;

  public ArraySet() { this(0); }
  public ArraySet(int capacity) { store = new ArrayStore<>(capacity, 1); }
  public ArraySet(ArraySet<E> other) {
    this();
    if (other != null) store.copyFrom(other.store);
  }
  public ArraySet(Collection<? extends E> values) {
    this();
    if (values != null) addAll(values);
  }
  public ArraySet(E[] values) {
    this(values == null ? 0 : values.length);
    if (values != null) for (E value : values) add(value);
  }

  @Override public int size() { return store.size; }
  @Override public boolean isEmpty() { return store.size == 0; }
  @Override public void clear() { store.clear(); }
  public void ensureCapacity(int minimumCapacity) { store.ensureCapacity(minimumCapacity); }
  public int indexOf(Object value) { return store.find(value); }
  public E valueAt(int index) {
    store.checkIndex(index);
    return store.key(index);
  }
  @Override public boolean contains(Object value) { return indexOf(value) >= 0; }
  @Override public boolean containsAll(Collection<?> c) {
    for (Object value : c) if (!contains(value)) return false;
    return true;
  }

  @Override public boolean add(E value) { return store.insert(value) < 0; }
  public void addAll(ArraySet<? extends E> set) {
    if (set == this) return;
    if (isEmpty()) {
      store.copyFrom(set.store);
      return;
    }
    ensureCapacity(Math.addExact(size(), set.size()));
    for (int i = 0; i < set.size(); ++i) add(set.valueAt(i));
  }
  @Override public boolean addAll(Collection<? extends E> c) {
    int before = size();
    ensureCapacity(Math.addExact(before, c.size()));
    for (E value : c) add(value);
    return before != size();
  }
  @Override public boolean remove(Object value) {
    int index = indexOf(value);
    if (index < 0) return false;
    store.remove(index);
    return true;
  }
  public E removeAt(int index) {
    E previous = valueAt(index);
    store.remove(index);
    return previous;
  }
  public boolean removeAll(ArraySet<? extends E> set) { return removeAll((Collection<?>) set); }
  @Override public boolean removeAll(Collection<?> c) {
    int before = size();
    if (c == this) clear();
    else for (Object value : c) remove(value);
    return before != size();
  }
  @Override public boolean retainAll(Collection<?> c) {
    Objects.requireNonNull(c);
    return removeIf(value -> !c.contains(value));
  }
  @Override public boolean removeIf(Predicate<? super E> filter) {
    Objects.requireNonNull(filter);
    return store.removeIndicesIf(i -> filter.test(store.key(i)));
  }

  @Override public Iterator<E> iterator() { return store.elements(); }
  @Override public void forEach(Consumer<? super E> action) {
    Objects.requireNonNull(action);
    int version = store.version;
    for (int i = 0; i < store.size; ++i) {
      action.accept(store.key(i));
      store.check(version);
    }
  }
  @Override public Object[] toArray() { return toArray(new Object[size()]); }
  @SuppressWarnings("unchecked")
  @Override public <T> T[] toArray(T[] a) {
    if (a.length < size()) a = (T[]) Array.newInstance(a.getClass().getComponentType(), size());
    for (int i = 0; i < size(); ++i) a[i] = (T) store.key(i);
    if (a.length > size()) a[size()] = null;
    return a;
  }

  @Override public boolean equals(Object other) {
    if (this == other) return true;
    if (!(other instanceof Set<?> set) || size() != set.size()) return false;
    try {
      for (int i = 0; i < store.size; ++i) if (!set.contains(store.key(i))) return false;
      return true;
    } catch (ClassCastException | NullPointerException incompatible) {
      return false;
    }
  }
  @Override public int hashCode() {
    int hash = 0;
    for (int i = 0; i < store.size; ++i) hash += store.hashAt(i);
    return hash;
  }
  @Override public String toString() {
    var out = new StringBuilder("{");
    for (int i = 0; i < store.size; ++i) {
      if (i > 0) out.append(", ");
      Object value = store.key(i);
      out.append(value == this ? "(this Set)" : value);
    }
    return out.append('}').toString();
  }
}
