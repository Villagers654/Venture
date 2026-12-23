package android.util;

import java.util.Arrays;

/** Sorted integer keys; identity-based value lookup, like AOSP SparseArray. */
public class SparseArray<E> implements Cloneable {
  private static final Object DELETED = new Object();
  private static final int CLEAN = -1, SCATTERED = -2;
  private int[] keys;
  private Object[] values;
  // Like Android, successive removeAt calls use the original indices until a
  // size or indexed query compacts the array. size includes pending deletions.
  private int size;
  // A deleted run [removedFrom, removedTo) takes two array copies to close.
  // Separate runs or partially restored slots require a scan instead.
  private int removedFrom = CLEAN, removedTo;
  public SparseArray() { this(10); }
  public SparseArray(int capacity) { keys = new int[capacity]; values = new Object[capacity]; }
  @SuppressWarnings("unchecked") public SparseArray<E> clone() {
    try {
      SparseArray<E> copy = (SparseArray<E>) super.clone();
      copy.keys = keys.clone(); copy.values = values.clone();
      return copy;
    } catch (CloneNotSupportedException impossible) { throw new AssertionError(impossible); }
  }
  public E get(int key) { return get(key, null); }
  @SuppressWarnings("unchecked") public E get(int key, E fallback) {
    int index = findKey(keys, size, key);
    return index < 0 || values[index] == DELETED ? fallback : (E) values[index];
  }
  private int deletionIndex(int key) {
    if (removedFrom == SCATTERED) return Arrays.binarySearch(keys, 0, size, key);
    // Deletions often progress in order along one edge of the gap.
    if (removedFrom >= 0) {
      if (removedTo < size && keys[removedTo] == key) return removedTo;
      if (removedFrom > 0 && keys[removedFrom - 1] == key) return removedFrom - 1;
    }
    return findKey(keys, size, key);
  }
  public void delete(int key) {
    int index = deletionIndex(key);
    if (index >= 0) removeAt(index);
  }
  public void remove(int key) { delete(key); }
  public void removeAt(int index) {
    checkIndex(index);
    values[index] = DELETED;
    // Backward removeAt loops can just extend the existing run.
    if (index + 1 == removedFrom) removedFrom = index;
    else if (removedFrom != SCATTERED) markRemoved(index, index + 1);
  }
  public void removeAtRange(int index, int count) {
    if (count <= 0 || index >= size) return;
    checkIndex(index);
    int end = index + Math.min(count, size - index);
    Arrays.fill(values, index, end, DELETED);
    markRemoved(index, end);
  }
  private void markRemoved(int start, int end) {
    if (removedFrom == SCATTERED) return;
    if (removedFrom == CLEAN) {
      removedFrom = start;
      removedTo = end;
    } else if (start > removedTo || end < removedFrom) {
      removedFrom = SCATTERED;
    } else {
      removedFrom = Math.min(removedFrom, start);
      removedTo = Math.max(removedTo, end);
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
  public void put(int key, E value) {
    int index = removedFrom >= 0 && keys[removedFrom] == key ? removedFrom : findKey(keys, size, key);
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
        index = ~findKey(keys, size, key);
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
  public void set(int key, E value) { put(key, value); }
  public void append(int key, E value) {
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
  public int keyAt(int index) { checkLiveIndex(index); return keys[index]; }
  @SuppressWarnings("unchecked") public E valueAt(int index) { checkLiveIndex(index); return (E) values[index]; }
  public void setValueAt(int index, E value) { checkLiveIndex(index); values[index] = value; }
  // Ordered puts, edge replacements and out-of-range queries can skip the search.
  static int findKey(int[] keys, int size, int key) {
    if (size == 0) return -1;
    int last = keys[size - 1], first = keys[0];
    if (key >= last) return key == last ? size - 1 : ~size;
    if (key <= first) return key == first ? 0 : -1;
    // Distinct sorted keys with this span must be consecutive. A wider span
    // that overflows int is negative and cannot equal size - 1.
    if (last - first == size - 1) return key - first;
    return Arrays.binarySearch(keys, 0, size, key);
  }
  public int indexOfKey(int key) {
    if (removedFrom != CLEAN) compact();
    return findKey(keys, size, key);
  }
  public int indexOfValue(E value) {
    if (removedFrom != CLEAN) compact();
    for (int i = 0; i < size; i++) if (values[i] == value) return i;
    return -1;
  }
  public void clear() { Arrays.fill(values, 0, size, null); size = 0; removedFrom = CLEAN; }
  // API 30. AOSP: indexOfKey(key) >= 0.
  public boolean contains(int key) { return indexOfKey(key) >= 0; }
  // API 31. Media3 Util.contentEquals calls this from AudioCapabilities.equals
  // (Photon: Immersive Media's ExoPlayer audio device callback). AOSP compares
  // sizes, then keys and values pairwise with Objects.equals.
  public boolean contentEquals(SparseArray<?> other) {
    if (other == null) return false;
    if (size() != other.size()) return false;
    for (int i = 0; i < size; i++)
      if (keys[i] != other.keys[i] || !java.util.Objects.equals(values[i], other.values[i])) return false;
    return true;
  }
  // API 31. AOSP: hash = 31 * hash + key, then 31 * hash + value hash.
  public int contentHashCode() {
    if (removedFrom != CLEAN) compact();
    int hash = 0;
    for (int i = 0; i < size; i++) {
      hash = 31 * hash + keys[i];
      hash = 31 * hash + java.util.Objects.hashCode(values[i]);
    }
    return hash;
  }
  private void checkIndex(int index) { if (index < 0 || index >= size) throw new ArrayIndexOutOfBoundsException(index); }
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
