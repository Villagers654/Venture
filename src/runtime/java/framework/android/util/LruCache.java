package android.util;

import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Objects;

/** Access-ordered cache. Creation and removal notifications run outside the cache monitor. */
public class LruCache<K, V> {
  private final LinkedHashMap<K, V> entries = new LinkedHashMap<>(0, 0.75f, true);
  private int limit, weight, hits, misses, creates, puts, evictions;

  public LruCache(int maxSize) {
    if (maxSize <= 0) throw new IllegalArgumentException("maxSize <= 0");
    limit = maxSize;
  }

  public void resize(int maxSize) {
    if (maxSize <= 0) throw new IllegalArgumentException("maxSize <= 0");
    synchronized (this) { limit = maxSize; }
    trimToSize(maxSize);
  }

  protected V create(K key) { return null; }
  protected int sizeOf(K key, V value) { return 1; }
  protected void entryRemoved(boolean evicted, K key, V oldValue, V newValue) {}

  private int cost(K key, V value) {
    int result = sizeOf(key, value);
    if (result < 0) throw new IllegalStateException("Negative size: " + key + "=" + value);
    return result;
  }

  public final V get(K key) {
    Objects.requireNonNull(key, "key == null");
    synchronized (this) {
      V cached = entries.get(key);
      if (cached != null) {
        ++hits;
        return cached;
      }
      ++misses;
    }
    V created = create(key);
    if (created == null) return null;
    V winner;
    synchronized (this) {
      ++creates;
      winner = entries.get(key);
      if (winner == null) {
        weight += cost(key, created);
        entries.put(key, created);
      }
    }
    if (winner != null) {
      entryRemoved(false, key, created, winner);
      return winner;
    }
    trimToSize(maxSize());
    return created;
  }

  public final V put(K key, V value) {
    Objects.requireNonNull(key, "key == null");
    Objects.requireNonNull(value, "value == null");
    V previous;
    synchronized (this) {
      ++puts;
      weight += cost(key, value);
      previous = entries.put(key, value);
      if (previous != null) weight -= cost(key, previous);
    }
    if (previous != null) entryRemoved(false, key, previous, value);
    trimToSize(maxSize());
    return previous;
  }

  public final V remove(K key) {
    Objects.requireNonNull(key, "key == null");
    V previous;
    synchronized (this) {
      previous = entries.remove(key);
      if (previous != null) weight -= cost(key, previous);
    }
    if (previous != null) entryRemoved(false, key, previous, null);
    return previous;
  }

  public void trimToSize(int maxSize) {
    for (;;) {
      K key;
      V value;
      synchronized (this) {
        if (weight < 0 || (entries.isEmpty() && weight != 0))
          throw new IllegalStateException(getClass().getName() + ".sizeOf() is reporting inconsistent results!");
        if (weight <= maxSize || entries.isEmpty()) return;
        var first = entries.entrySet().iterator();
        var entry = first.next();
        key = entry.getKey();
        value = entry.getValue();
        first.remove();
        weight -= cost(key, value);
        ++evictions;
      }
      entryRemoved(true, key, value, null);
    }
  }

  public final void evictAll() { trimToSize(-1); }
  public final synchronized int size() { return weight; }
  public final synchronized int maxSize() { return limit; }
  public final synchronized int hitCount() { return hits; }
  public final synchronized int missCount() { return misses; }
  public final synchronized int createCount() { return creates; }
  public final synchronized int putCount() { return puts; }
  public final synchronized int evictionCount() { return evictions; }
  public final synchronized Map<K, V> snapshot() { return new LinkedHashMap<>(entries); }
  @Override public final synchronized String toString() {
    int requests = hits + misses;
    int rate = requests == 0 ? 0 : hits * 100 / requests;
    return "LruCache[maxSize=" + limit + ",hits=" + hits + ",misses=" + misses + ",hitRate=" + rate + "%]";
  }
}
