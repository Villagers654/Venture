package android.util;

import java.util.Arrays;
import java.util.BitSet;
import java.util.ConcurrentModificationException;
import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.function.IntPredicate;

/** Sorted hashes with one object per set member or two per map entry. */
final class ArrayStore<K> {
  private static final int[] NO_HASHES = {};
  private static final Object[] EMPTY = {};

  private final int stride;
  private final boolean immutable;
  private int[] hashes = NO_HASHES;
  private Object[] data = EMPTY;
  int size, version;

  ArrayStore(int capacity, int stride) {
    this.stride = stride;
    immutable = capacity < 0 && stride == 2;
    if (capacity < 0 && !immutable) throw new NegativeArraySizeException();
    ensureCapacity(capacity);
  }

  void ensureCapacity(int count) {
    if (count <= hashes.length) return;
    if (immutable) throw new UnsupportedOperationException("ArrayMap is immutable");
    resize(count);
  }

  private void resize(int count) {
    int length = Math.multiplyExact(count, stride);
    int[] newHashes = new int[count];
    Object[] newData = new Object[length];
    if (size > 0) {
      System.arraycopy(hashes, 0, newHashes, 0, size);
      System.arraycopy(data, 0, newData, 0, size * stride);
    }
    hashes = newHashes;
    data = newData;
  }

  void clear() {
    if (size == 0) return;
    hashes = NO_HASHES;
    data = EMPTY;
    size = 0;
    version++;
  }

  void copyFrom(ArrayStore<? extends K> source) {
    assert size == 0 && stride == source.stride;
    if (source.size == 0) return;
    ensureCapacity(source.size);
    System.arraycopy(source.hashes, 0, hashes, 0, source.size);
    System.arraycopy(source.data, 0, data, 0, source.size * stride);
    size = source.size;
    version++;
  }

  void check(int expected) {
    if (version != expected) throw new ConcurrentModificationException();
  }

  void checkIndex(int index) {
    if (index < 0 || index >= size) throw new ArrayIndexOutOfBoundsException(index);
  }

  int hashAt(int index) { return hashes[index]; }
  @SuppressWarnings("unchecked")
  K key(int index) { return (K) data[index * stride]; }
  Object value(int index) { return data[index * 2 + 1]; }
  void value(int index, Object value) { data[index * 2 + 1] = value; }

  int find(Object key) {
    int before = version;
    int index = locate(key, key == null ? 0 : key.hashCode());
    check(before);
    return index;
  }

  private int locate(Object key, int hash) {
    int n = size;
    int[] h = hashes;
    if (n == 0 || hash > h[n - 1]) return ~n;
    int i = hash - h[0];
    // Dense hashes can be indexed directly. A gap or signed overflow
    // falls back to binary search.
    if (i < 0 || i >= n || h[i] != hash) {
      i = Arrays.binarySearch(h, 0, n, hash);
      if (i < 0) return i;
    }
    Object[] items = data;
    Object item = items[i * stride];
    if (key == item || (key != null && key.equals(item))) return i;
    return collision(key, hash, i, n, h, items);
  }

  // Keep the original arrays until the version check in case equals()
  // reenters the collection. Append after the entire equal-hash run.
  private int collision(Object key, int hash, int hit, int n, int[] h, Object[] items) {
    int end = hit + 1;
    while (end < n && h[end] == hash) {
      Object item = items[end * stride];
      if (key == null ? item == null : key.equals(item)) return end;
      ++end;
    }
    for (int i = hit - 1; i >= 0 && h[i] == hash; --i) {
      Object item = items[i * stride];
      if (key == null ? item == null : key.equals(item)) return i;
    }
    return ~end;
  }

  // Return the existing index or the complement of the newly inserted one.
  int insert(K key) {
    int before = version;
    int hash = key == null ? 0 : key.hashCode();
    int found = locate(key, hash);
    check(before);
    if (found < 0) insertAt(~found, hash, key);
    return found;
  }

  private void insertAt(int index, int hash, K key) {
    if (size == hashes.length) ensureCapacity(size < 4 ? 4 : size < 8 ? 8 : size + (size >> 1));
    int tail = size - index;
    if (tail != 0) {
      System.arraycopy(hashes, index, hashes, index + 1, tail);
      System.arraycopy(data, index * stride, data, (index + 1) * stride, tail * stride);
    }
    hashes[index] = hash;
    data[index * stride] = key;
    ++size;
    ++version;
  }

  void remove(int index) {
    checkIndex(index);
    int tail = --size - index;
    if (tail > 0) {
      System.arraycopy(hashes, index + 1, hashes, index, tail);
      System.arraycopy(data, (index + 1) * stride, data, index * stride, tail * stride);
    }
    data[size * stride] = null;
    if (stride == 2) value(size, null);
    if (hashes.length > 8 && size < hashes.length / 3) resize(Math.max(8, size + (size >> 1)));
    ++version;
  }

  // Evaluate callbacks before moving any entries. A failed predicate must
  // not leave holes or move one key on top of another.
  boolean removeIndicesIf(IntPredicate filter) {
    BitSet removed = null;
    int before = version;
    for (int i = 0; i < size; ++i) {
      if (filter.test(i)) {
        if (removed == null) removed = new BitSet(size);
        removed.set(i);
      }
      check(before);
    }
    if (removed == null) return false;
    int dest = removed.nextSetBit(0);
    for (int i = dest + 1; i < size; ++i) {
      if (removed.get(i)) continue;
      hashes[dest] = hashes[i];
      data[dest * stride] = data[i * stride];
      if (stride == 2) value(dest, value(i));
      ++dest;
    }
    Arrays.fill(data, dest * stride, size * stride, null);
    size = dest;
    ++version;
    if (hashes.length > 8 && size < hashes.length / 3) resize(Math.max(8, size + (size >> 1)));
    return true;
  }

  static abstract class Cursor<T> implements Iterator<T> {
    private final ArrayStore<?> store;
    private int expected;
    private int next;
    private int end;
    private int current = -1;

    Cursor(ArrayStore<?> store) {
      this.store = store;
      expected = store.version;
      end = store.size;
    }

    @Override public boolean hasNext() { return next < end; }
    int nextIndex() {
      store.check(expected);
      if (!hasNext()) throw new NoSuchElementException();
      current = next++;
      return current;
    }
    int currentIndex() {
      store.check(expected);
      if (current < 0) throw new IllegalStateException();
      return current;
    }
    @Override public void remove() {
      store.remove(currentIndex());
      expected = store.version;
      --next;
      --end;
      current = -1;
    }
  }

  Iterator<K> elements() {
    // A set stores one object per entry. Keep this loop at unit stride.
    return new Cursor<>(this) {
      @Override @SuppressWarnings("unchecked")
      public K next() {
        int index = nextIndex();
        return (K) data[index];
      }
    };
  }

  Iterator<K> keys() {
    return new Cursor<>(this) {
      @Override public K next() { return key(nextIndex()); }
    };
  }
}
