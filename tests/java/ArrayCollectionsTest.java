import android.util.*;
import java.util.AbstractMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.ConcurrentModificationException;
import java.util.HashMap;
import java.util.List;
import java.util.Objects;
import java.util.Random;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

public final class ArrayCollectionsTest {
  private record Key(int id) {
    @Override public int hashCode() { return id % 5; }
  }
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static void expect(Class<? extends RuntimeException> error, Runnable action) {
    try {
      action.run();
      throw new AssertionError("Expected " + error);
    } catch (RuntimeException e) {
      if (!error.isInstance(e)) throw e;
    }
  }

  private static void views() {
    var map = new ArrayMap<Key, String>();
    var keys = map.keySet();
    var values = map.values();
    var entries = map.entrySet();
    expect(UnsupportedOperationException.class, () -> keys.addAll(List.of()));
    expect(UnsupportedOperationException.class, () -> values.addAll(List.of()));
    expect(UnsupportedOperationException.class, () -> entries.toArray());
    map.put(new Key(5), "first");
    map.put(null, null);
    map.put(new Key(-1), "negative");
    map.put(new Key(10), "last");
    map.put(new Key(5), "updated");
    check(Arrays.equals(values.toArray(), new Object[]{"negative", "updated", null, "last"}),
        "hash order, collisions and in-place update");
    check(map.indexOfKey(new Key(15)) == ~4 && map.indexOfValue(null) == 2, "insertion point and null");
    check(entries.contains(new AbstractMap.SimpleEntry<>(null, null)), "null entry");
    check(keys.remove(null) && !keys.remove(null), "remove a key mapped to null");
    var it = entries.iterator();
    expect(IllegalStateException.class, it::remove);
    var first = it.next();
    check("negative".equals(first.setValue("changed")) && "changed".equals(map.valueAt(0)), "entry writes through");
    it.remove();
    expect(IllegalStateException.class, first::getValue);
    check("updated".equals(it.next().getValue()), "next item after compacting");
    check(values.remove("last") && !keys.contains(new Key(10)), "live values view");
    map.put(null, "empty");
    map.replaceAll((k, v) -> v + "!");
    check(map.containsAll(Arrays.asList(null, new Key(5))) && map.get(null).equals("empty!"), "replaceAll");
    var copy = new ArrayMap<>(map);
    check(copy.equals(map) && copy.hashCode() == map.hashCode(), "map copy");
    check(copy.retainAll(Arrays.asList(new Key(5))) && copy.removeAll(List.of(new Key(5))) && map.size() == 2,
        "bulk operations do not change the source");
    copy.putAll(map);
    entries.clear();
    check(keys.isEmpty() && values.isEmpty() && copy.size() == 2, "views observe clear");
    expect(ArrayIndexOutOfBoundsException.class, () -> copy.keyAt(-1));
    expect(ArrayIndexOutOfBoundsException.class, () -> copy.removeAt(2));
    expect(ConcurrentModificationException.class, () -> copy.forEach((k, v) -> copy.clear()));

    var set = new ArraySet<>(new Key[]{new Key(15), null, new Key(10), new Key(15)});
    var target = new Key[]{null, null, null, new Key(1), new Key(2)};
    check(set.toArray(target) == target && Arrays.equals(target,
        new Key[]{new Key(15), null, new Key(10), null, new Key(2)}), "typed array and sentinel");
    var saved = new ArraySet<>(set);
    check(set.removeIf(Objects::isNull) && set.removeAt(0).id() == 15, "set removals");
    set.addAll(saved);
    check(set.equals(saved) && set.removeAll(saved) && set.isEmpty(), "bulk set operations");
    check(saved.size() == 3, "independent set copy");
    var extremes = new ArraySet<>(new Integer[]{Integer.MAX_VALUE, 0, Integer.MIN_VALUE, -1});
    check(Arrays.equals(extremes.toArray(), new Integer[]{Integer.MIN_VALUE, -1, 0, Integer.MAX_VALUE}),
        "signed hash range");
  }

  private static void mutations() {
    var map = new ArrayMap<Object, Integer>();
    map.put(0, 1);
    map.put(1, 2);
    var stale = map.keySet().iterator();
    var entry = map.entrySet().iterator().next();
    map.put(0, 3);
    check(entry.getValue() == 3, "nonstructural change visible through entry");
    map.remove(0);
    map.put(2, 4);
    expect(ConcurrentModificationException.class, stale::next);
    expect(ConcurrentModificationException.class, () -> entry.setValue(5));
    check(map.get(1) == 2, "stale entry cannot overwrite another key");

    var reentrant = new Object() {
      @Override public int hashCode() { return 1; }
      @Override public boolean equals(Object other) {
        map.clear();
        return false;
      }
    };
    expect(ConcurrentModificationException.class, () -> map.put(reentrant, 6));
    check(map.isEmpty(), "a callback cleared the map");
    for (int i = 0; i < 120; ++i) map.put(i, i % 3);
    check(map.values().removeAll(List.of(0)) && map.values().retainAll(List.of(1))
        && map.size() == 40, "bulk value removal");
    for (int i = 0; i < 40; ++i) {
      check(map.keyAt(i).equals(3 * i + 1) && map.valueAt(i) == 1, "compacted key and value");
    }
    var set = new ArraySet<>(new Integer[]{1, 2, 3, 4});
    expect(IllegalArgumentException.class, () -> set.removeIf(value -> {
      if (value == 3) throw new IllegalArgumentException();
      return value == 1;
    }));
    check(Arrays.equals(set.toArray(), new Integer[]{1, 2, 3, 4}), "throwing predicate leaves entries intact");
    check(set.removeAll(set) && set.isEmpty(), "self-removal");
    var constants = new ArrayMap<Integer, Integer>(-1);
    expect(UnsupportedOperationException.class, () -> constants.put(1, 2));
    expect(NegativeArraySizeException.class, () -> new ArraySet<Integer>(-1));
  }

  private static void randomUpdates() {
    var random = new Random(68);
    var map = new ArrayMap<Key, Integer>();
    var set = new ArraySet<Key>();
    var expected = new HashMap<Key, Integer>();
    var order = new ArrayList<Key>();
    for (int step = 0; step < 10000; ++step) {
      Key key = random.nextInt(20) == 0 ? null : new Key(random.nextInt(61) - 30);
      Integer value = random.nextBoolean() ? null : random.nextInt(8);
      switch (random.nextInt(6)) {
        case 0 -> {
          check(set.remove(key) == expected.containsKey(key), "set remove");
          check(Objects.equals(map.remove(key), expected.remove(key)), "map remove");
          order.remove(key);
        }
        case 1 -> {
          if (!order.isEmpty()) {
            int i = random.nextInt(order.size());
            Key removed = order.remove(i);
            check(Objects.equals(removed, set.removeAt(i)), "remove set index");
            check(Objects.equals(expected.remove(removed), map.removeAt(i)), "remove map index");
          }
        }
        case 2 -> {
          map.ensureCapacity(80);
          set.ensureCapacity(80);
          if (!order.isEmpty()) {
            int i = random.nextInt(order.size());
            check(Objects.equals(map.setValueAt(i, value), expected.put(order.get(i), value)), "value replacement");
          }
        }
        default -> {
          boolean added = !expected.containsKey(key);
          if (added) {
            int i = 0;
            while (i < order.size() && Objects.hashCode(order.get(i)) <= Objects.hashCode(key)) ++i;
            order.add(i, key);
          }
          check(set.add(key) == added && Objects.equals(map.put(key, value), expected.put(key, value)), "insert");
        }
      }
      check(expected.equals(map) && map.equals(expected) && map.hashCode() == expected.hashCode(), "map contract");
      check(set.equals(expected.keySet()) && set.hashCode() == expected.keySet().hashCode(), "set contract");
      check(new ArrayList<>(map.keySet()).equals(order) && Arrays.equals(set.toArray(), order.toArray()), "indices");
      check(map.indexOfKey(key) == set.indexOf(key), "map and set agree");
    }
  }

  private static void cache() throws Exception {
    var events = new ArrayList<String>();
    var entered = new CountDownLatch(1);
    var resume = new CountDownLatch(1);
    var cache = new LruCache<String, String>(3) {
      @Override protected String create(String key) {
        check(!Thread.holdsLock(this), "create outside monitor");
        entered.countDown();
        try {
          check(resume.await(5, TimeUnit.SECONDS), "cache create timeout");
        } catch (InterruptedException e) { throw new AssertionError(e); }
        return "tmp";
      }
      @Override protected int sizeOf(String key, String value) { return value.length(); }
      @Override protected void entryRemoved(boolean evicted, String key, String old, String replacement) {
        check(!Thread.holdsLock(this), "notify outside monitor");
        events.add(key + "/" + old + "/" + replacement + "/" + evicted);
      }
    };
    cache.put("x", "x");
    cache.put("y", "yy");
    check(cache.get("x").equals("x"), "hit");
    cache.put("z", "zz");
    var snapshot = cache.snapshot();
    cache.resize(2);
    check(new ArrayList<>(snapshot.keySet()).equals(List.of("x", "z")) && cache.evictionCount() == 2, "LRU order");
    var pending = new FutureTask<>(() -> cache.get("y"));
    new Thread(pending).start();
    try {
      check(entered.await(5, TimeUnit.SECONDS), "creator started");
      cache.put("y", "ok");
    } finally { resume.countDown(); }
    check(pending.get(5, TimeUnit.SECONDS).equals("ok"), "concurrent put wins");
    check(events.equals(List.of("y/yy/null/true", "x/x/null/true", "z/zz/null/true", "y/tmp/ok/false")),
        "removal callbacks");
    check(cache.hitCount() == 1 && cache.missCount() == 1 && cache.createCount() == 1 && cache.putCount() == 4,
        "counts");
    cache.put("empty", "");
    cache.evictAll();
    check(cache.size() == 0 && cache.snapshot().isEmpty() && cache.evictionCount() == 5, "zero-cost eviction");
    expect(IllegalArgumentException.class, () -> cache.resize(0));
    expect(NullPointerException.class, () -> cache.get(null));
    var invalid = new LruCache<String, String>(1) {
      @Override protected int sizeOf(String k, String v) { return -1; }
    };
    expect(IllegalStateException.class, () -> invalid.put("k", "bad"));
    check(invalid.size() == 0 && invalid.snapshot().isEmpty(), "invalid weight");
  }

  public static void main(String[] args) throws Exception {
    views();
    mutations();
    randomUpdates();
    cache();
    var flags = new SparseBooleanArray();
    flags.put(-4, false);
    flags.put(2, true);
    check(flags.hashCode() == (((2 * 31 - 4) * 31 + 2) | 1), "Android hash formula");
    var same = flags.clone();
    same.put(3, true);
    same.delete(3);
    check(flags.equals(same) && flags.hashCode() == same.hashCode(), "ignore unused capacity");
    same.setValueAt(0, true);
    check(!flags.equals(same), "compare values");
    var counter = new MutableInt(41);
    check(++counter.value == 42 && new MutableByte((byte) -1).value == -1 && new MutableBoolean(true).value
        && new MutableChar('\u00fc').value == '\u00fc' && new MutableShort(Short.MIN_VALUE).value == Short.MIN_VALUE
        && new MutableLong(Long.MAX_VALUE).value == Long.MAX_VALUE && new MutableFloat(0.5f).value == 0.5f
        && Double.isNaN(new MutableDouble(Double.NaN).value), "mutable holders");
  }
}
