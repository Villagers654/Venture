package android.util;

import java.util.Arrays;

/** Sorted long keys with identity-based value lookup. */
public class LongSparseArray<E> implements Cloneable {
  private static final Object DELETED = new Object();
  private static final int CLEAN = -1, SCATTERED = -2;
  private long[] keys;
  private Object[] values;
  // Like Android, successive removeAt calls use the original indices until a
  // size or indexed query compacts the array. size includes pending deletions.
  private int size;
  // A deleted run [removedFrom, removedTo) takes two array copies to close.
  // Separate runs or partially restored slots require a scan instead.
  private int removedFrom = CLEAN, removedTo;

  public LongSparseArray() { this(10); }
  public LongSparseArray(int capacity) {
    keys = new long[capacity];
    values = new Object[capacity];
  }
  @Override @SuppressWarnings("unchecked") public LongSparseArray<E> clone() {
    try {
      LongSparseArray<E> copy = (LongSparseArray<E>) super.clone();
      copy.keys = keys.clone(); copy.values = values.clone();
      return copy;
    } catch (CloneNotSupportedException impossible) { throw new AssertionError(impossible); }
  }
  public E get(long key) { return get(key, null); }
  @SuppressWarnings("unchecked") public E get(long key, E fallback) {
    int index = findKey(key);
    return index < 0 || values[index] == DELETED ? fallback : (E) values[index];
  }
  private int deletionIndex(long key) {
    if (removedFrom == SCATTERED) return Arrays.binarySearch(keys, 0, size, key);
    // Deletions often progress in order along one edge of the gap.
    if (removedFrom >= 0) {
      if (removedTo < size && keys[removedTo] == key) return removedTo;
      if (removedFrom > 0 && keys[removedFrom - 1] == key) return removedFrom - 1;
    }
    return findKey(key);
  }
  public void delete(long key) {
    int index = deletionIndex(key);
    if (index >= 0) removeAt(index);
  }
  public void remove(long key) { delete(key); }
  public void removeAt(int index) {
    checkIndex(index);
    if (values[index] == DELETED) return;
    values[index] = DELETED;
    if (removedFrom == CLEAN) {
      removedFrom = index;
      removedTo = index + 1;
    } else if (index + 1 == removedFrom) {
      removedFrom = index;
    } else if (removedFrom >= 0 && index == removedTo) {
      removedTo++;
    } else {
      removedFrom = SCATTERED;
    }
  }
  private void compact() {
    int out;
    if (removedFrom != SCATTERED) {
      out = removedFrom;
      int rest = size - removedTo;
      if (rest > 0) {
        System.arraycopy(keys, removedTo, keys, out, rest);
        System.arraycopy(values, removedTo, values, out, rest);
        out += rest;
      }
    } else {
      out = 0;
      for (int i = 0; i < size; i++) {
        if (values[i] == DELETED) continue;
        keys[out] = keys[i];
        values[out++] = values[i];
      }
    }
    Arrays.fill(values, out, size, null);
    size = out;
    removedFrom = CLEAN;
  }
  public void put(long key, E value) {
    int index = removedFrom >= 0 && keys[removedFrom] == key ? removedFrom : findKey(key);
    if (index >= 0) {
      if (values[index] == DELETED) restore(index);
      values[index] = value;
      return;
    }
    index = ~index;
    if (removedFrom != CLEAN) {
      if (index < size && values[index] == DELETED) {
        restore(index);
        keys[index] = key;
        values[index] = value;
        return;
      }
      if (size == keys.length) {
        compact();
        index = ~findKey(key);
      } else if (index < removedFrom) {
        removedFrom++;
        removedTo++;
      }
    }
    if (size == keys.length) grow();
    if (index < size) {
      System.arraycopy(keys, index, keys, index + 1, size - index);
      System.arraycopy(values, index, values, index + 1, size - index);
    }
    keys[index] = key; values[index] = value; size++;
  }
  private void restore(int index) {
    removedFrom = index == removedFrom && removedTo == index + 1 ? CLEAN : SCATTERED;
  }
  public void append(long key, E value) {
    if (size != 0 && key <= keys[size - 1]) {
      put(key, value);
      return;
    }
    if (size == keys.length) {
      if (removedFrom != CLEAN) compact();
      if (size == keys.length) grow();
    }
    keys[size] = key;
    values[size] = value;
    ++size;
  }
  private void grow() {
    int capacity = Math.max(8, Math.addExact(size, size));
    keys = Arrays.copyOf(keys, capacity);
    values = Arrays.copyOf(values, capacity);
  }
  public int size() { if (removedFrom != CLEAN) compact(); return size; }
  public long keyAt(int index) { checkLiveIndex(index); return keys[index]; }
  @SuppressWarnings("unchecked") public E valueAt(int index) { checkLiveIndex(index); return (E) values[index]; }
  public void setValueAt(int index, E value) { checkLiveIndex(index); values[index] = value; }
  // Ordered puts, edge replacements and out-of-range queries can skip the search.
  private int findKey(long key) {
    if (size == 0) return -1;
    long last = keys[size - 1], first = keys[0];
    if (key >= last) return key == last ? size - 1 : ~size;
    if (key <= first) return key == first ? 0 : -1;
    // Distinct sorted keys with this span must be consecutive. A wider span
    // that overflows long is negative and cannot equal size - 1.
    if (last - first == size - 1) return (int) (key - first);
    return Arrays.binarySearch(keys, 0, size, key);
  }
  public int indexOfKey(long key) {
    if (removedFrom != CLEAN) compact();
    return findKey(key);
  }
  public int indexOfValue(E value) {
    if (removedFrom != CLEAN) compact();
    for (int i = 0; i < size; i++) if (values[i] == value) return i;
    return -1;
  }
  public void clear() {
    Arrays.fill(values, 0, size, null);
    size = 0;
    removedFrom = CLEAN;
  }
  private void checkIndex(int index) {
    if (index < 0 || index >= size) throw new ArrayIndexOutOfBoundsException(index);
  }
  private void checkLiveIndex(int index) {
    if (removedFrom != CLEAN) compact();
    checkIndex(index);
  }
  @Override public String toString() {
    if (removedFrom != CLEAN) compact();
    StringBuilder result = new StringBuilder("{");
    for (int i = 0; i < size; i++) {
      if (i != 0) result.append(", ");
      result.append(keys[i]).append('=').append(values[i] == this ? "(this Map)" : values[i]);
    }
    return result.append('}').toString();
  }
}
