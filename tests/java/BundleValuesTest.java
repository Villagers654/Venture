import android.content.Intent;
import android.os.BadParcelableException;
import android.os.Binder;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;
import android.util.SparseArray;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;

/** Local state, including non-public app values. Also compiled against android.jar. */
public final class BundleValuesTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }

  private static final class Item implements Parcelable {
    final int id;
    int flags;
    Item(int id) { this.id = id; }
    public int describeContents() { return id == -1 ? CONTENTS_FILE_DESCRIPTOR : 0; }
    public void writeToParcel(Parcel out, int flags) {
      this.flags = flags;
      out.writeInt(id);
    }
    public static final Parcelable.Creator<Item> CREATOR = new Parcelable.Creator<>() {
      public Item createFromParcel(Parcel source) { return new Item(source.readInt()); }
      public Item[] newArray(int n) { return new Item[n]; }
    };
  }

  private static void ownership() {
    Bundle a = new Bundle();
    a.putInt("n", 1);
    Bundle b = new Bundle(a);
    Bundle c = a.deepCopy();
    var keys = a.keySet();
    a.putInt("n", 2);
    b.putString("extra", "x");
    a.putAll(b);
    check(keys.contains("extra") && keys.size() == 2 && c.getInt("n") == 1 && c.size() == 1,
        "key set stays live across copying");
    Bundle d = new Bundle(a);
    a.remove("extra");
    check(!keys.contains("extra") && d.getString("extra").equals("x"), "remove after publishing keys");
    b.clear();
    check(!d.isEmpty() && !c.isEmpty(), "clearing one copy");
    Bundle empty = new Bundle(Bundle.EMPTY);
    empty.putInt("x", 12);
    check(Bundle.EMPTY.isEmpty() && empty.size() == 1, "copy of EMPTY is writable");

    Parcel p = Parcel.obtain();
    p.writeBundle(c);
    c.putInt("n", -1);
    p.setDataPosition(0);
    Bundle read = p.readBundle();
    check(read.getInt("n") == 1, "writer detached");
    read.putInt("n", 3);
    p.setDataPosition(0);
    check(p.readBundle().getInt("n") == 1, "reader detached");
    p.recycle();
    Bundle holder = new Bundle();
    holder.putByteArray("bytes", new byte[]{4});
    Bundle outer = new Bundle();
    outer.putAll(holder);
    p = Parcel.obtain();
    p.writeValue(outer);
    outer.getByteArray("bytes")[0] = 5;
    p.setDataPosition(0);
    check(((Bundle) p.readValue(null)).getByteArray("bytes")[0] == 4, "putAll propagates container ownership");
    p.recycle();
  }

  private static void emptyAndShared() {
    Bundle source = new Bundle();
    Bundle copy = new Bundle(source);
    var view = source.keySet();
    source.clear();
    source.remove("missing");
    source.putString(null, "first");
    check(view.contains(null) && copy.isEmpty() && Bundle.EMPTY.isEmpty(), "first write after an empty view");
    try {
      view.remove(null);
      throw new AssertionError("mutable bundle keys");
    } catch (UnsupportedOperationException expected) {}

    Bundle cleared = new Bundle();
    cleared.putByteArray("old", new byte[]{3});
    var loader = BundleValuesTest.class.getClassLoader();
    cleared.setClassLoader(loader);
    Parcel p = Parcel.obtain();
    p.writeBundle(cleared);
    cleared.clear();
    check(cleared.isEmpty() && cleared.getClassLoader() == loader, "clear retains loader");
    Bundle empty = new Bundle(cleared);
    empty.setClassLoader(null);
    cleared.putAll(source);
    check(empty.isEmpty() && empty.getClassLoader() == null && cleared.getClassLoader() == loader
        && "first".equals(cleared.getString(null)), "explicit null loader on an empty copy");

    p.setDataPosition(0);
    Bundle read = p.readBundle();
    Bundle shallow = new Bundle(read);
    Bundle deep = read.deepCopy();
    var keys = shallow.keySet();
    read.remove("old");
    shallow.putInt("new", 4);
    shallow.getByteArray("old")[0] = 9;
    p.setDataPosition(0);
    Bundle again = p.readBundle();
    check(read.isEmpty() && keys.size() == 2 && again.size() == 1 && again.getByteArray("old")[0] == 9
        && deep.getByteArray("old")[0] == 3, "independent mappings and shallow parcel contents");
    shallow.clear();
    shallow.putInt("later", 5);
    check(keys.size() == 1 && keys.contains("later") && again.containsKey("old"), "view survives reuse");
    p.recycle();
  }

  private static void growingKeys() {
    // Each two-letter pair has the same String hash. The distinct keys
    // must survive growth, replacement, copying and removal by value.
    var extras = new Bundle(1);
    var keys = extras.keySet();
    var expected = new HashMap<String, Integer>();
    String[] names = new String[64];
    for (int i = 0; i < names.length; ++i) {
      var name = new StringBuilder();
      for (int bit = 1; bit < names.length; bit <<= 1) name.append((i & bit) == 0 ? "Aa" : "BB");
      names[i] = name.toString();
      extras.putInt(names[i], i);
      expected.put(names[i], i);
      check(keys.size() == i + 1 && keys.contains(new String(names[i])), "live keys during growth");
    }
    var all = new Bundle(extras);
    var merged = new Bundle();
    merged.putAll(extras);
    for (int i = 0; i < names.length; ++i) {
      String key = new String(names[i]);
      if ((i & 1) == 0) {
        extras.remove(key);
        expected.remove(key);
      } else {
        extras.putInt(key, -i);
        expected.put(key, -i);
      }
      check(all.getInt(key, -1) == i && merged.getInt(key, -1) == i, "independent copied entries");
    }
    check(keys.equals(expected.keySet()) && expected.keySet().equals(keys), "keys after repeated edits");
    for (String key : keys) check(extras.getInt(key) == expected.get(key), "replacement by key");
    extras.clear();
    extras.putAll(all);
    check(keys.equals(all.keySet()) && keys.size() == names.length, "repopulate with equal hashes");

    // All four keys share a bucket at capacity four. On doubling, the
    // keys split alternately between two buckets.
    Bundle split = new Bundle(4);
    for (String name : new String[]{"a", "e", "i", "m"}) split.putInt(name, name.charAt(0));
    split.remove("a");
    split.remove("m");
    check(split.size() == 2 && split.getInt("e") == 'e' && split.getInt("i") == 'i',
        "both halves of a split chain remain accessible");
    split.putInt(null, 3);
    split.putInt("", 4);
    split.remove(null);
    check(!split.containsKey(null) && split.getInt("") == 4, "null and empty keys with equal hashes");

    // Exercise bucket splits with distinct hashes, retaining the original view.
    Bundle many = new Bundle(1);
    var live = many.keySet();
    for (int i = 1; i <= 1536; ++i) {
      many.putInt(String.valueOf((char) (i * 37)), i);
      if (i == 768 || i == 769) {
        check(live.size() == i && new Bundle(many).keySet().equals(live), "copy during growth");
      }
    }
    Bundle copy = new Bundle(many);
    many.clear();
    check(live.isEmpty() && copy.size() == 1536, "clear after growth");
    many.putAll(copy);
    copy.remove(String.valueOf((char) 37));
    check(live.size() == 1536 && copy.size() == 1535, "merge after growth");
    for (int i = 1; i <= 1536; ++i) {
      String key = String.valueOf((char) (i * 37));
      check(live.contains(key) && many.getInt(key) == i, "large bundle entry");
    }
  }

  private static void localSlots() {
    // Venture's established in-process writes copy the outer mappings
    // and retain their nested objects. A new typed write owns a snapshot.
    Parcel p = Parcel.obtain();
    var loader = BundleValuesTest.class.getClassLoader();
    byte[] data = {1};
    Bundle inner = new Bundle();
    inner.putByteArray("data", data);
    Bundle outer = new Bundle();
    outer.putInt("id", 7);
    outer.putBundle("inner", inner);
    var map = new HashMap<String, Bundle>();
    map.put("inner", inner);
    var sparse = new SparseArray<Object>();
    sparse.put(3, data);
    sparse.put(5, outer);
    p.writeBundle(outer);
    p.writeParcelable(outer, 0);
    p.writeMap(map);
    p.writeSparseArray(sparse);
    p.writeValue(outer);
    p.writeTypedObject(outer, 0);
    outer.putInt("id", 8);
    map.clear();
    sparse.clear();
    data[0] = 2;
    for (int i = 0; i < 2; i++) {
      p.setDataPosition(0);
      Bundle local = p.readBundle(loader);
      check(local != outer && local.getInt("id") == 7 && local.getClassLoader() == loader
          && local.getBundle("inner") == inner, "local bundle mappings and loader");
      local.clear();
      check(p.readParcelable(null, Bundle.class) == outer, "local parcelable identity");
      var copied = p.readHashMap(null, String.class, Bundle.class);
      check(copied.get("inner") == inner, "local map retains its values");
      copied.clear();
      var entries = p.readSparseArray(null);
      check(((byte[]) entries.get(3))[0] == 1 && ((Bundle) entries.get(5)).getInt("id") == 7
          && ((Bundle) entries.get(5)).getBundle("inner") == inner, "local sparse values");
      ((byte[]) entries.get(3))[0] = 5;
      ((Bundle) entries.get(5)).clear();
      for (Bundle owned : new Bundle[]{(Bundle) p.readValue(null), p.readTypedObject(Bundle.CREATOR)}) {
        check(owned.getInt("id") == 7 && owned.getBundle("inner").getByteArray("data")[0] == 1,
            "typed and value slots are independent");
        owned.getBundle("inner").getByteArray("data")[0] = 9;
      }
      p.enforceNoDataAvail();
    }
    p.recycle();
  }

  private static void typedScope() {
    Parcel p = Parcel.obtain();
    Bundle b = new Bundle();
    byte[] data = {6};
    b.putByteArray("data", data);
    class Failing implements Parcelable {
      public int describeContents() { return 0; }
      public void writeToParcel(Parcel out, int flags) {
        out.writeTypedObject(b, flags);
        out.writeBundle(b);
        throw new IllegalStateException("expected");
      }
    }
    try {
      p.writeTypedObject(new Failing(), 0);
      throw new AssertionError("missing writer exception");
    } catch (IllegalStateException expected) {}
    p.writeBundle(b);
    p.writeByteArray(data);
    data[0] = 7;
    p.setDataPosition(0);
    check(p.readInt() == 1 && p.readTypedObject(Bundle.CREATOR).getByteArray("data")[0] == 6
        && p.readBundle().getByteArray("data")[0] == 6, "nested writes keep typed ownership");
    check(p.readBundle().getByteArray("data") == data, "writer exception restores local semantics");
    int position = p.dataPosition();
    try {
      p.readParcelable(null, Object.class);
      throw new AssertionError("exposed a stored array as Parcelable");
    } catch (BadParcelableException expected) {}
    p.setDataPosition(position);
    check(p.createByteArray()[0] == 6, "array remains owned after a mismatched read");
    p.recycle();
  }

  private static void payloads() {
    Bundle mixed = new Bundle();
    mixed.putInt("id", 1);
    byte[] array = {1, 2};
    mixed.putByteArray(null, array);
    mixed.putString("note", "label");
    Bundle shared = new Bundle(mixed);
    Bundle deep = mixed.deepCopy();
    check(shared.getByteArray(null) == array && deep.getByteArray(null) != array,
        "shallow and deep copies of a null-key array");
    var keys = mixed.keySet();
    mixed.putByteArray(null, new byte[]{3});
    check(mixed.getByteArray(null)[0] == 3 && shared.getByteArray(null)[0] == 1, "replace array");
    mixed.putInt(null, 9);
    check(mixed.getInt(null) == 9 && mixed.getByteArray(null) == null && keys.size() == 3,
        "replace mutable value with scalar");
    mixed.remove(null);
    check(keys.size() == 2 && !mixed.containsKey(null), "remove replaced value");

    Bundle child = new Bundle();
    child.putString("name", "first");
    mixed.putBundle("data", child);
    Bundle combined = new Bundle();
    combined.putByteArray("other", array);
    combined.putAll(mixed);
    combined.putAll(combined);
    check(combined.getByteArray("other") == array && combined.getBundle("data") == child,
        "putAll keeps each value");
    Parcel p = Parcel.obtain();
    p.writeValue(combined);
    array[0] = 7;
    child.putString("name", "second");
    p.setDataPosition(0);
    Bundle saved = (Bundle) p.readValue(null);
    check(saved.getByteArray("other")[0] == 1 && saved.getBundle("data").getString("name").equals("first"),
        "separate parcel contents");
    check(deep.getByteArray(null)[0] == 1 && shared.getByteArray(null)[0] == 7, "independent copies");
    combined.clear();
    combined.putAll(mixed);
    mixed.clear();
    check(keys.isEmpty() && combined.getBundle("data") == child, "clear and repopulate");
    p.recycle();
  }

  private static void parcelSlots() {
    Parcel source = Parcel.obtain(), saved = Parcel.obtain();
    Bundle b = new Bundle();
    source.writeBundle(b);
    source.setDataPosition(0);
    source.readBundle().putInt("id", 1);
    source.setDataPosition(0);
    check(source.readBundle().isEmpty(), "an empty slot stays empty");
    Parcel appended = Parcel.obtain();
    appended.appendFrom(source, 0, 1);
    appended.setDataPosition(0);
    Bundle byValue = (Bundle) appended.readValue(null);
    var view = byValue.keySet();
    byValue.setClassLoader(null);
    byValue.putInt("extra", 2);
    appended.setDataPosition(0);
    ClassLoader loader = Item.class.getClassLoader();
    Bundle withLoader = appended.readBundle(loader);
    check(withLoader.isEmpty() && withLoader.getClassLoader() == loader && view.contains("extra"),
        "empty snapshots keep appended readers and their key views independent");
    withLoader.putInt("other", 3);
    source.setDataPosition(0);
    Bundle original = source.readBundle();
    check(original.isEmpty() && original.getClassLoader() == b.getClassLoader(),
        "edits and loader changes do not reach the original slot");
    appended.recycle();
    b.setClassLoader(null);
    source.setDataPosition(0);
    source.writeBundle(b);
    source.setDataPosition(0);
    check(source.readBundle().getClassLoader() == null, "empty explicit loader");

    byte[] data = {1, 2, 3};
    b.putByteArray("bytes", data);
    for (int i = 0; i < 3; i++) {
      if (i == 2) data[2] = 4;
      b.putInt("id", i);
      source.setDataPosition(0);
      source.writeValue(b);
      saved.appendFrom(source, 0, 1);
    }
    source.recycle();
    data[0] = 9;
    for (int i = 2; i >= 0; i--) {
      saved.setDataPosition(i);
      Bundle result = (Bundle) saved.readValue(null);
      byte[] bytes = result.getByteArray("bytes");
      check(result.getInt("id") == i && bytes[0] == 1 && bytes[2] == (i == 2 ? 4 : 3),
          "overwrites respect metadata, input changes and earlier appends");
      bytes[0] = 8;
    }
    saved.setDataPosition(0);
    Bundle pending = (Bundle) saved.readValue(null);
    saved.setDataPosition(0);
    Bundle other = (Bundle) saved.readValue(null);
    Bundle deep = pending.deepCopy();
    Bundle shallow = new Bundle(pending);
    Bundle merged = new Bundle();
    merged.putString("already", "set");
    merged.putAll(other);
    saved.recycle();
    check(shallow.getByteArray("bytes") == pending.getByteArray("bytes")
        && merged.getByteArray("bytes") == other.getByteArray("bytes"), "shallow ownership");
    pending.getByteArray("bytes")[0] = 7;
    check(deep.getByteArray("bytes")[0] == 1 && merged.getByteArray("bytes")[0] == 1,
        "delayed reads are independent after recycle");
  }

  private static Bundle roundTrip(Parcel p, Bundle source) {
    p.setDataPosition(0);
    p.writeValue(source);
    p.setDataPosition(0);
    return (Bundle) p.readValue(null);
  }

  private static void repeatedSlots() {
    Parcel p = Parcel.obtain(), forwarded = Parcel.obtain();
    Bundle b = new Bundle(Item.class.getClassLoader());
    byte[] bytes = new byte[2048];
    b.putInt("id", 10);
    b.putByteArray("payload", bytes);
    for (int i = 0; i < 8; ++i) {
      bytes[i * 257] = (byte) (i + 1);
      Bundle read = roundTrip(p, b);
      byte[] copy = read.getByteArray("payload");
      check(Arrays.equals(bytes, copy) && copy != bytes, "changed byte snapshot");
      copy[i * 257] = 0;
    }

    Bundle pending = roundTrip(p, b);
    check(!pending.hasFileDescriptors() && !p.hasFileDescriptors(), "descriptor query on a stored array");
    b.setClassLoader(null);
    Bundle next = roundTrip(p, b);
    check(pending.getClassLoader() == Item.class.getClassLoader() && next.getClassLoader() == null,
        "loader changes on a shared map");
    Bundle deep = pending.deepCopy();
    forwarded.writeValue(next);
    pending.getByteArray("payload")[0] = 11;
    next.getByteArray("payload")[0] = 12;
    bytes[0] = 13;
    b.putInt("id", 20);
    Bundle changed = roundTrip(p, b);
    check(changed.getInt("id") == 20 && changed.getByteArray("payload")[0] == 13,
        "metadata and bytes updated together");
    forwarded.setDataPosition(0);
    Bundle old = (Bundle) forwarded.readValue(null);
    check(old.getInt("id") == 10 && old.getByteArray("payload")[0] == 1 && deep.getByteArray("payload")[0] == 1,
        "forwarded and deep copies retain the first write");

    Bundle first = roundTrip(p, b);
    p.setDataPosition(0);
    Bundle second = (Bundle) p.readValue(null);
    first.getByteArray("payload")[0] = 14;
    bytes[2047] = 15;
    check(roundTrip(p, b).getByteArray("payload")[2047] == 15 && second.getByteArray("payload")[2047] == 0,
        "an outstanding reader keeps the old final byte");
    p.recycle();
    forwarded.recycle();

    p = Parcel.obtain();
    double[] values = {Double.longBitsToDouble(0x7ff8000000000001L)};
    b.putDoubleArray("payload", values);
    Bundle left = roundTrip(p, b);
    values[0] = Double.longBitsToDouble(0x7ff8000000000002L);
    Bundle right = roundTrip(p, b);
    check(Double.doubleToRawLongBits(left.getDoubleArray("payload")[0]) == 0x7ff8000000000001L
        && Double.doubleToRawLongBits(right.getDoubleArray("payload")[0]) == 0x7ff8000000000002L,
        "distinct NaN payloads survive writes");
    p.recycle();
  }

  private static void arraySlots() {
    Parcel p = Parcel.obtain(), saved = Parcel.obtain();
    byte[] bytes = {0, 1, 2, 3};
    int[] numbers = {4, 5};
    p.writeByteArray(bytes, 1, 2);
    p.writeValue(numbers);
    for (int i = 0; i < 3; ++i) {
      bytes[1]++;
      numbers[1]++;
      p.setDataPosition(0);
      p.writeByteArray(bytes, 1, 2);
      p.writeIntArray(numbers);
      p.setDataPosition(0);
      byte[] copy = p.createByteArray();
      int[] copied = (int[]) p.readValue(null);
      check(copy[0] == bytes[1] && copy[1] == 2 && Arrays.equals(copied, numbers), "reused typed slots");
      copy[0] = 0;
      copied[1] = 0;
    }
    saved.appendFrom(p, 0, p.dataSize());
    p.appendFrom(p, 0, p.dataSize());
    p.setDataPosition(0);
    p.writeValue(new byte[]{6, 7});
    p.writeIntArray(new int[]{9, 10});
    check(Arrays.equals(p.createByteArray(), new byte[]{4, 2}) && Arrays.equals(p.createIntArray(), numbers),
        "self append detaches both slots");
    p.recycle();
    saved.setDataPosition(0);
    check(Arrays.equals(saved.createByteArray(), new byte[]{4, 2}) && Arrays.equals(saved.createIntArray(), numbers),
        "cross parcel append survives overwrite and recycle");
    saved.recycle();
  }

  private static void copies() {
    ClassLoader loader = Item.class.getClassLoader();
    Bundle root = new Bundle(loader);
    Bundle inner = new Bundle();
    Item custom = new Item(12);
    int[] numbers = {10, 20};
    boolean[] flags = {true, false};
    inner.putIntArray("n", numbers);
    inner.putBooleanArray("flags", flags);
    root.putBundle("inner", inner);
    root.putParcelable("item", custom);
    root.putString("absent", null);
    root.putParcelableArray("array", new Parcelable[]{inner, custom, null});
    root.putParcelableArrayList("list", new ArrayList<>(Arrays.asList(inner, custom, null)));
    var sparse = new SparseArray<Parcelable>();
    sparse.put(-8, inner);
    sparse.put(90, custom);
    root.putSparseParcelableArray("sparse", sparse);
    Bundle shallow = new Bundle(root);
    Bundle deep = root.deepCopy();
    check(shallow.getBundle("inner") == inner && ((Bundle) root.clone()).getBundle("inner") == inner,
        "copy constructor and clone are shallow");
    check(deep.getClassLoader() == loader && shallow.getClassLoader() == loader, "loader metadata");
    check(deep.getParcelable("item", Item.class) == custom && deep.getParcelable("item", Bundle.class) == null,
        "arbitrary parcelables stay live in deepCopy");
    check(deep.containsKey("absent") && deep.getString("absent") == null, "null mapping");
    check(deep.getParcelableArray("array") != root.getParcelableArray("array")
        && deep.getParcelableArray("array")[0] == inner, "object array elements stay live");
    check(deep.getParcelableArrayList("list").get(0) != inner
        && deep.getParcelableArrayList("list").get(1) == custom, "recursive list contents");
    check(deep.getSparseParcelableArray("sparse", Item.class) == null
        && deep.getSparseParcelableArray("sparse", Parcelable.class).get(90) == custom, "sparse types");
    check(root.getBundle("item") == null && root.getParcelable("array") == null
        && root.getByteArray("inner") == null && root.getSerializable("inner") == null, "type mismatches");
    numbers[0] = 999;
    flags[1] = true;
    inner.clear();
    root.clear();
    check(deep.getBundle("inner").getIntArray("n")[0] == 10
        && !deep.getBundle("inner").getBooleanArray("flags")[1], "primitive arrays owned by deep copy");
    check(!deep.hasFileDescriptors(), "no descriptor");
    Bundle child = new Bundle();
    child.putParcelable("ref", new Item(-1));
    deep.putBundle("child", child);
    check(deep.hasFileDescriptors() && deep.describeContents() == Parcelable.CONTENTS_FILE_DESCRIPTOR,
        "nested descriptor flag");
    child.clear();
    check(!deep.hasFileDescriptors(), "descriptor removal");
  }

  private static void snapshots() {
    Parcel p = Parcel.obtain();
    Bundle b = new Bundle(), nested = new Bundle();
    Item value = new Item(52);
    b.putParcelable("item", value);
    nested.putByteArray("buf", new byte[]{3, 6});
    b.putBundle("inner", nested);
    b.putParcelableArray("array", new Parcelable[]{nested, value});
    b.putIntegerArrayList("ints", new ArrayList<>(List.of(3, 5)));
    p.writeValue(b);
    p.writeParcelableArray(new Bundle[]{b}, 0);
    p.writeTypedObject(b, 0);
    p.writeTypedObject(null, 0);
    p.writeBundle(null);
    p.writeInt(123);
    nested.getByteArray("buf")[1] = 9;
    b.getIntegerArrayList("ints").clear();
    b.clear();
    for (int pass = 0; pass < 2; ++pass) {
      p.setDataPosition(0);
      ClassLoader loader = BundleValuesTest.class.getClassLoader();
      for (Bundle copy : new Bundle[]{(Bundle) p.readValue(loader), p.readParcelableArray(null, Bundle.class)[0],
          p.readTypedObject(Bundle.CREATOR)}) {
        check(copy.getParcelable("item", Item.class).id == 52 && copy.getIntegerArrayList("ints").size() == 2,
            "app parcelable and lists");
        check(copy.getBundle("inner").getByteArray("buf")[1] == 6
            && ((Bundle) copy.getParcelableArray("array")[0]).getByteArray("buf")[1] == 6, "owned array content");
        copy.getBundle("inner").getByteArray("buf")[1] = 20;
        copy.getIntegerArrayList("ints").clear();
      }
      check(p.readTypedObject(Bundle.CREATOR) == null && p.readBundle() == null && p.readInt() == 123,
          "null slots preserve following data");
      p.enforceNoDataAvail();
    }
    p.setDataPosition(0);
    Bundle replace = new Bundle();
    replace.putInt("old", 1);
    replace.readFromParcel(p);
    check(!replace.containsKey("old") && replace.containsKey("item"), "replace existing contents");
    p.recycle();
  }

  private static void extras() {
    Item item = new Item(4);
    Item[] array = {item, null};
    var list = new ArrayList<>(Arrays.asList(array));
    Intent intent = new Intent();
    check(intent.getParcelableExtra("a", Item.class) == null && intent.getExtras() == null, "absent extras");
    intent.putExtra("one", item).putExtra("items", array).putParcelableArrayListExtra("list", list)
        .putExtra("label", "saved");
    check(intent.getParcelableExtra("one", Item.class) == item
        && intent.getParcelableExtra("one", Bundle.class) == null, "typed intent");
    check(intent.getParcelableArrayExtra("items", Item.class) == array
        && intent.getParcelableArrayExtra("items", Bundle.class) == null, "typed intent array");
    check(intent.getParcelableArrayListExtra("list", Item.class) == list
        && intent.getParcelableArrayListExtra("list", Bundle.class) == null, "typed intent list");
    check(intent.getSerializableExtra("label", String.class).equals("saved")
        && intent.getSerializableExtra("label", Integer.class) == null, "serializable type");
    Bundle b = new Bundle();
    Parcelable[] base = {item, null};
    b.putParcelableArray("x", base);
    check(b.getParcelableArray("x", Item.class).getClass() == Item[].class, "narrowed array");
    base[0] = new Bundle();
    check(b.getParcelableArray("x", Item.class) == null && b.getParcelableArray("x") == base,
        "typed access preserves original ownership");
  }

  private record Local(IBinder binder) implements IInterface {
    public IBinder asBinder() { return binder; }
    static Local wrap(IBinder binder) { return binder == null ? null : new Local(binder); }
  }
  private static void handles() {
    Parcel p = Parcel.obtain();
    IBinder first = new Binder(), last = new Binder();
    IBinder[] handles = {first, null, last};
    Local[] locals = {new Local(first), null, new Local(last)};
    p.writeStrongInterface(locals[0]);
    p.writeStrongInterface(null);
    p.writeBinderArray(handles);
    p.writeBinderArray(null);
    p.writeBinderList(Arrays.asList(handles));
    p.writeBinderList(List.of(last));
    p.writeInterfaceArray(locals);
    p.writeInterfaceList(Arrays.asList(locals));
    p.writeInterfaceList(List.of(locals[0]));
    p.writeSize(new android.util.Size(720, 480));
    p.writeSizeF(new android.util.SizeF(1.25f, -8.5f));
    p.writeBlob(new byte[]{1, 2, 3, 4}, 1, 2);
    p.writeSerializable("text");
    p.setDataPosition(0);
    check(p.readStrongBinder() == first && p.readStrongBinder() == null, "local handles");
    check(Arrays.equals(p.createBinderArray(), handles) && p.createBinderArray() == null, "binder array");
    var binders = p.createBinderArrayList();
    check(binders.equals(Arrays.asList(handles)), "binder list");
    p.readBinderList(binders);
    check(binders.equals(List.of(last)), "replace binder list");
    check(Arrays.equals(p.createInterfaceArray(Local[]::new, Local::wrap), locals), "interface array");
    var interfaces = p.createInterfaceArrayList(Local::wrap);
    check(interfaces.equals(Arrays.asList(locals)), "interface list");
    p.readInterfaceList(interfaces, Local::wrap);
    check(interfaces.equals(List.of(locals[0])), "replace interface list");
    check(p.readSize().equals(new android.util.Size(720, 480))
        && p.readSizeF().equals(new android.util.SizeF(1.25f, -8.5f)), "sizes");
    check(Arrays.equals(p.readBlob(), new byte[]{2, 3}), "blob range");
    check("text".equals(p.readSerializable(null, String.class)), "serializable");
    p.enforceNoDataAvail();
    p.recycle();
  }

  private static void parcelableCollections() {
    class Bag extends ArrayList<Integer> implements Parcelable {
      public int describeContents() { return CONTENTS_FILE_DESCRIPTOR; }
      public void writeToParcel(Parcel out, int flags) { out.writeList(this); }
    }
    Bag bag = new Bag();
    bag.add(4);
    Bundle b = new Bundle();
    b.putParcelable("item", bag);
    Parcel p = Parcel.obtain();
    p.writeParcelableArray(new Bag[]{bag}, 0);
    p.writeParcelableList(List.of(bag), 0);
    p.writeValue(b);
    p.writeList(bag);
    check(p.hasFileDescriptors() && b.hasFileDescriptors(), "collection descriptor");
    bag.clear();
    p.setDataPosition(0);
    check(p.readParcelableArray(null, Bag.class)[0] == bag, "app-defined collection array");
    var target = new ArrayList<Bag>();
    check(p.readParcelableList(target, null, Bag.class).get(0) == bag, "app-defined collection list");
    check(((Bundle) p.readValue(null)).getParcelable("item", Bag.class) == bag, "app-defined collection value");
    check(p.readArrayList(null, Integer.class).equals(List.of(4)), "explicit list owns elements");
    p.recycle();
  }

  private static void nestedCollections() {
    Parcel p = Parcel.obtain();
    var key = new java.util.LinkedList<>(List.of(8, 13));
    var data = new byte[]{9};
    var map = new java.util.TreeMap<String, byte[]>();
    map.put("data", data);
    p.writeArray(new java.util.TreeMap[][]{{map}});
    var mixed = new HashMap<List<Integer>, Object>();
    mixed.put(key, key);
    p.writeValue(mixed);
    key.clear();
    map.clear();
    data[0] = 0;
    for (int repeat = 0; repeat < 2; ++repeat) {
      p.setDataPosition(0);
      var outer = (Object[]) p.readArray(null)[0];
      var bytes = (byte[]) ((java.util.Map<?, ?>) outer[0]).get("data");
      check(bytes[0] == 9, "nested arrays own converted maps");
      bytes[0] = 7;
      var saved = p.readHashMap(null, List.class, List.class);
      check(saved.get(List.of(8, 13)) == saved.keySet().iterator().next(), "hash after key copy");
    }
    p.recycle();
  }

  private static void nestedMapKeys() {
    Parcel p = Parcel.obtain();
    var inner = new HashMap<List<Integer>, String>();
    inner.put(List.of(2, 3), "child");
    var outer = new HashMap<Object, String>();
    outer.put(inner, "direct");
    outer.put(List.of(inner), "indirect");
    var parent = new HashMap<Object, String>();
    parent.put(outer, "root");
    // The inner map appears first in the graph and also serves as a key.
    p.writeList(List.of(inner, outer, parent));
    inner.clear();
    outer.clear();
    parent.clear();
    for (int pass = 0; pass < 2; ++pass) {
      p.setDataPosition(0);
      var saved = p.readArrayList(null, HashMap.class);
      check("child".equals(saved.get(0).get(List.of(2, 3))), "nested list key");
      check("direct".equals(saved.get(1).get(saved.get(0)))
          && "indirect".equals(saved.get(1).get(List.of(saved.get(0)))), "shared nested keys");
      check("root".equals(saved.get(2).get(saved.get(1))), "full map contents participate in hashing");
      saved.get(0).clear();
    }
    p.recycle();
  }

  private static void fixed() {
    Parcel p = Parcel.obtain();
    int[][] grid = {{1, 2}, {3, 4}};
    p.writeFixedArray(grid, 0, 2, 2);
    p.writeFixedArray(new long[2][0], 0, 2, 0);
    p.writeFixedArray((int[]) null, 0, 3);
    Item item = new Item(7);
    p.writeFixedArray(new Item[][]{{item, null}}, 11, 1, 2);
    Local local = new Local(new Binder());
    p.writeFixedArray(new Local[]{local, null}, 0, 2);
    p.writeFixedArray(new IBinder[]{local.asBinder()}, 0, 1);
    p.writeFixedArray(new float[]{2, 3}, 0, 2);
    grid[0][0] = 8;
    p.setDataPosition(0);
    check(p.createFixedArray(int[][].class, 2, 2)[0][0] == 1, "primitive rows");
    check(p.createFixedArray(long[][].class, 2, 0)[1].length == 0, "empty row");
    check(p.createFixedArray(int[].class, 3) == null, "null fixed array");
    Item[][] read = p.createFixedArray(Item[][].class, Item.CREATOR, 1, 2);
    check(item.flags == 11 && read[0][0] != item && read[0][0].id == 7 && read[0][1] == null,
        "creator and flags in nested rows");
    check(p.createFixedArray(Local[].class, Local::wrap, 2)[0].equals(local), "interface elements");
    check(p.createFixedArray(IBinder[].class, 1)[0] == local.asBinder(), "local binder elements");
    float[] out = new float[2];
    p.readFixedArray(out);
    check(out[0] == 2 && out[1] == 3, "read into array");
    p.enforceNoDataAvail();
    p.setDataPosition(0);
    p.readFixedArray(grid);
    check(grid[0][0] == 1 && grid[1][1] == 4, "refill nested rows");
    p.setDataPosition(0);
    try {
      p.createFixedArray(int[][].class, 2, 999999);
      throw new AssertionError("accepted wrong inner length");
    } catch (BadParcelableException expected) {}
    try {
      p.writeFixedArray(new int[][]{{1}, {}}, 0, 2, 1);
      throw new AssertionError("accepted ragged array");
    } catch (BadParcelableException expected) {}
    p.recycle();
  }

  private static void typed() {
    Parcel p = Parcel.obtain();
    Item item = new Item(14);
    Item[] array = {item, null, new Item(4)};
    var sparse = new SparseArray<Item>();
    sparse.put(91, item);
    sparse.put(-4, null);
    p.writeTypedObject(item, 7);
    check(item.flags == 7, "parcel flags");
    p.writeTypedArray(array, 0);
    p.writeTypedArray(null, 0);
    p.writeTypedList(Arrays.asList(array));
    p.writeTypedList(List.of(item));
    p.writeTypedList(null);
    p.writeTypedSparseArray(sparse, 0);
    p.writeParcelableArray(array, 0);
    p.writeParcelableList(Arrays.asList(array), 0);
    p.writeStringList(Arrays.asList("alpha", null, "omega"));
    p.writeStringList(List.of("tail"));
    p.setDataPosition(0);
    Item copy = p.readTypedObject(Item.CREATOR);
    check(copy != item && copy.id == item.id, "explicit creator");
    Item[] out = p.createTypedArray(Item.CREATOR);
    check(out.length == 3 && out[0] != item && out[1] == null && out[2].id == 4, "typed array");
    check(p.createTypedArray(Item.CREATOR) == null, "null array");
    ArrayList<Item> list = p.createTypedArrayList(Item.CREATOR);
    check(list.size() == 3 && list.get(1) == null, "typed list");
    p.readTypedList(list, Item.CREATOR);
    check(list.size() == 1 && list.get(0).id == 14, "shrink list");
    p.readTypedList(list, Item.CREATOR);
    check(list.isEmpty(), "null clears list");
    var ordered = p.createTypedSparseArray(Item.CREATOR);
    check(ordered.size() == 2 && ordered.keyAt(0) == -4 && ordered.get(91).id == 14, "typed sparse");
    check(p.readParcelableArray(null, Item.class)[2].id == 4, "typed parcelable array");
    check(p.readParcelableList(list, null, Item.class) == list && list.size() == 3, "parcelable list");
    var strings = p.createStringArrayList();
    check(strings.size() == 3 && strings.get(1) == null, "nullable strings");
    p.readStringList(strings);
    check(strings.equals(List.of("tail")), "overwrite strings");
    p.enforceNoDataAvail();
    p.recycle();
  }

  private static void persistent() {
    PersistableBundle nested = new PersistableBundle();
    nested.putLong("n", Long.MAX_VALUE);
    PersistableBundle source = new PersistableBundle();
    source.putPersistableBundle("child", nested);
    source.putStringArray("names", new String[]{"one", "two"});
    PersistableBundle saved = new PersistableBundle(source);
    PersistableBundle copy = saved.deepCopy();
    saved.getPersistableBundle("child").clear();
    saved.getStringArray("names")[0] = "changed";
    check(copy.getPersistableBundle("child").getLong("n") == Long.MAX_VALUE
        && "one".equals(copy.getStringArray("names")[0]), "nested persistent values");
    check(new Bundle(copy).getStringArray("names")[0].equals("one"), "from persistable bundle");
    Parcel p = Parcel.obtain();
    p.writePersistableBundle(copy);
    p.writeTypedObject(copy, 0);
    copy.clear();
    p.setDataPosition(0);
    check(p.readPersistableBundle().getPersistableBundle("child").getLong("n") == Long.MAX_VALUE
        && p.readTypedObject(PersistableBundle.CREATOR).getStringArray("names")[1].equals("two"),
        "persistable parcel");
    p.recycle();
  }

  private static void collections() {
    Parcel p = Parcel.obtain();
    Bundle b = new Bundle();
    b.putInt("id", 44);
    var map = new HashMap<String, Bundle>();
    map.put("nested", b);
    p.writeValue(map);
    p.writeArray(new Object[]{b, null});
    p.writeList(List.of(b, b));
    p.writeParcelable(b, 0);
    p.writeInt(101);
    b.clear();
    map.clear();
    Parcel copy = Parcel.obtain();
    copy.appendFrom(p, 0, p.dataSize());
    p.recycle();
    copy.setDataPosition(0);
    check(copy.readHashMap(null, String.class, Bundle.class).get("nested").getInt("id") == 44,
        "map values");
    check(copy.readArray(null, Bundle.class)[0].getInt("id") == 44, "object arrays");
    check(copy.readArrayList(null, Bundle.class).get(1).getInt("id") == 44, "list values");
    try {
      copy.readParcelable(null, Item.class);
      throw new AssertionError("accepted mismatched class");
    } catch (BadParcelableException expected) {}
    check(copy.readInt() == 101, "next slot");
    copy.recycle();
  }

  private static PersistableBundle xml(String input) throws IOException {
    return PersistableBundle.readFromStream(new ByteArrayInputStream(input.getBytes(StandardCharsets.UTF_8)));
  }

  private static void streams() throws IOException {
    PersistableBundle fixture = xml("<bundle><boolean name='yes' value='true'/>"
        + "<pbundle_as_map name='child'><string name='name'>A &amp; B</string>"
        + "<long-array name='numbers' num='2'><item value='-1'/><item value='9223372036854775807'/>"
        + "</long-array></pbundle_as_map><null name='missing'/></bundle>");
    PersistableBundle child = fixture.getPersistableBundle("child");
    check(fixture.getBoolean("yes") && fixture.containsKey("missing") && child.getString("name").equals("A & B")
        && Arrays.equals(child.getLongArray("numbers"), new long[]{-1, Long.MAX_VALUE}), "Android XML tags");
    child.putString("title", "Hello <x> & '雪' 🎮");
    child.putInt("min", Integer.MIN_VALUE);
    child.putLong("max", Long.MAX_VALUE);
    child.putDouble("zero", -0.0);
    child.putStringArray("items", new String[]{"", "a&b", "a\"b", "a<b"});
    child.putDoubleArray("doubles", new double[]{-1.5, Double.MAX_VALUE, Double.NaN});
    child.putBooleanArray("flags", new boolean[]{true, true, false});
    child.putString("empty", "");
    child.putIntArray("zeroItems", new int[0]);
    int[] ids = new int[16385];
    for (int i = 0; i < ids.length; ++i) ids[i] = i - 9000;
    child.putIntArray("ids", ids);
    var out = new ByteArrayOutputStream();
    fixture.writeToStream(out);
    String text = out.toString(StandardCharsets.UTF_8);
    check(text.contains("<pbundle_as_map") && text.contains("<int-array") && text.contains("&amp;"),
        "Android stream structure");
    PersistableBundle restored = xml(text).getPersistableBundle("child");
    check(restored.getInt("min") == Integer.MIN_VALUE && restored.getLong("max") == Long.MAX_VALUE
        && Double.compare(restored.getDouble("zero"), -0.0) == 0
        && child.getString("title").equals(restored.getString("title")) && "".equals(restored.getString("empty"))
        && restored.getIntArray("zeroItems").length == 0 && Arrays.equals(ids, restored.getIntArray("ids"))
        && Arrays.equals(child.getBooleanArray("flags"), restored.getBooleanArray("flags"))
        && Arrays.equals(child.getDoubleArray("doubles"), restored.getDoubleArray("doubles"))
        && Arrays.equals(child.getStringArray("items"), restored.getStringArray("items")), "stream values");
    for (String body : new String[]{"<int-array num='4'/>", "<int-array num='0'><item value='2'/></int-array>",
        "<int name='bad' value='x'/>", "<boolean value='maybe'/>", "<unknown/>"}) {
      try {
        xml("<bundle>" + body + "</bundle>");
        throw new AssertionError("Invalid XML value accepted");
      } catch (IOException expected) {}
    }
  }

  public static void main(String[] args) throws Exception {
    emptyAndShared();
    growingKeys();
    ownership();
    localSlots();
    typedScope();
    payloads();
    parcelSlots();
    repeatedSlots();
    arraySlots();
    copies();
    snapshots();
    extras();
    handles();
    parcelableCollections();
    nestedCollections();
    nestedMapKeys();
    fixed();
    typed();
    persistent();
    collections();
    streams();
  }
}
