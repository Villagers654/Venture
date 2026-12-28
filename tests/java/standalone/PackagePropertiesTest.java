import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.PackageManager.*;
import android.content.pm.VersionedPackage;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.UserHandle;
import com.venture.runtime.BinaryResources;
import com.venture.runtime.BinaryResources.Value;
import com.venture.runtime.PackageModel;
import java.util.List;

public final class PackagePropertiesTest {
  private static final String PKG = "example.test";
  private static final ComponentName SHARED = new ComponentName(PKG, PKG + ".Shared");
  private static final ComponentName ALIAS = new ComponentName(PKG, PKG + ".Alias");
  private static int checks;

  private static void check(boolean ok) {
    checks++;
    if (!ok) throw new AssertionError("package check " + checks);
  }
  private interface Query { void run() throws NameNotFoundException; }
  private static void absent(Query query) {
    try {
      query.run();
      throw new AssertionError("missing declaration returned normally");
    } catch (NameNotFoundException expected) { ++checks; }
  }
  private static <T extends Parcelable> void parcel(T item, Parcelable.Creator<T> creator) {
    Parcel p = Parcel.obtain();
    try {
      item.writeToParcel(p, 0);
      p.writeInt(971);
      p.setDataPosition(0);
      T copy = creator.createFromParcel(p);
      check(copy.equals(item) && copy.hashCode() == item.hashCode());
      check(copy.describeContents() == 0 && p.readInt() == 971);
      check(creator.newArray(2).length == 2);
    } finally { p.recycle(); }
  }
  private static void properties(PackageManager pm) throws Exception {
    Property label = pm.getProperty("label", PKG);
    check(label.isString() && label.getString().equals("second"));
    check(label.getName().equals("label") && label.getPackageName().equals(PKG) && label.getClassName() == null);
    check(!label.isInteger() && !label.isFloat() && !label.isResourceId() && !label.isBoolean());
    check(label.getInteger() == 0 && label.getResourceId() == 0 && label.getFloat() == 0 && !label.getBoolean());
    Property image = pm.getProperty("image", PKG);
    check(image.isResourceId() && image.getResourceId() == 12 && !image.isInteger() && image.getInteger() == 0);
    Property count = pm.getProperty("count", PKG);
    check(count.isInteger() && count.getInteger() == 42 && count.getResourceId() == 0 && count.getString() == null);
    Property enabled = pm.getProperty("enabled", PKG);
    check(enabled.isBoolean() && enabled.getBoolean() && enabled.getInteger() == 0);
    Property scale = pm.getProperty("scale", PKG);
    check(scale.isFloat() && Float.floatToIntBits(scale.getFloat()) == Integer.MIN_VALUE);
    check(pm.getProperty("color", PKG).getInteger() == 0xffaabbcc);
    check(pm.getProperty("text", PKG).getString().equals("resolved"));
    check(pm.queryApplicationProperty("label").equals(List.of(label)));
    for (String name : List.of("unset", "cycle", "missing", "unknown")) {
      absent(() -> pm.getProperty(name, PKG));
      check(pm.queryApplicationProperty(name).isEmpty());
    }
    absent(() -> pm.getProperty("label", "example.other"));
    absent(() -> pm.getProperty("label", new ComponentName("example.other", SHARED.getClassName())));
    absent(() -> pm.getProperty("label", new ComponentName(PKG, PKG + ".Absent")));
    absent(() -> pm.getProperty("count", SHARED));
    var activities = pm.queryActivityProperty("label");
    check(activities.size() == 2 && activities.get(1).getString().equals("alias"));
    check(activities.get(0).getClassName().equals(SHARED.getClassName()));
    check(pm.getProperty("label", SHARED).getString().equals("activity"));
    check(pm.getProperty("label", ALIAS).equals(activities.get(1)));
    activities.clear();
    check(pm.queryActivityProperty("label").size() == 2);
    check(pm.queryProviderProperty("label").get(0).getString().equals("provider"));
    check(pm.queryReceiverProperty("label").get(0).getString().equals("receiver"));
    check(pm.queryServiceProperty("label").get(0).getString().equals("service"));
    for (var item : List.of(label, count, enabled, scale, image, pm.getProperty("label", SHARED)))
      parcel(item, Property.CREATOR);
    var metadata = pm.getApplicationInfo(PKG, PackageManager.GET_META_DATA).metaData;
    check(metadata.getString("label").equals("metadata") && !metadata.containsKey("image"));
    check(metadata.getString("alias").equals("resolved") && metadata.getInt("missing") == 4);
  }
  private static void queries(PackageManager pm) throws Exception {
    long high = 1L << 42;
    var components = ComponentInfoFlags.of(high);
    var packages = PackageInfoFlags.of(high);
    var options = ResolveInfoFlags.of(high);
    check(components.getValue() == high && packages.getValue() == high && options.getValue() == high);
    var version = new VersionedPackage(PKG, 17L);
    check(pm.getPackageInfo(version, packages).versionCode == 17);
    check(pm.getPackageUid(PKG, packages) == pm.getPackageUid(PKG, 0));
    absent(() -> pm.getPackageInfo(new VersionedPackage(PKG, 18), packages));
    absent(() -> pm.getPackageUid("missing", packages));
    absent(() -> pm.getReceiverInfo(ALIAS, components));
    check(pm.getActivityInfo(ALIAS, components).targetActivity.equals(SHARED.getClassName()));
    check(pm.getServiceInfo(SHARED, components).name.equals(SHARED.getClassName()));
    check(pm.getReceiverInfo(SHARED, components).name.equals(SHARED.getClassName()));
    var provider = pm.getProviderInfo(SHARED, components);
    for (var name : List.of("one", "two", "three"))
      check(pm.resolveContentProvider(name, components).name.equals(provider.name));
    for (var name : List.of("on", "one;two", "", "four", "hidden"))
      check(pm.resolveContentProvider(name, components) == null);
    var all = ComponentInfoFlags.of(high | PackageManager.MATCH_DISABLED_COMPONENTS);
    check(pm.resolveContentProvider("hidden", all) != null);
    check(pm.queryContentProviders(null, 0, components).size() == 1);
    check(pm.queryContentProviders(null, 0, all).get(0).authority.equals("hidden"));
    check(pm.queryContentProviders(PKG + ":worker", provider.applicationInfo.uid, all).size() == 1);
    check(pm.queryContentProviders(PKG + ":worker", provider.applicationInfo.uid + 1, all).isEmpty());
    var intent = new Intent("example.OPEN");
    var receivers = pm.queryBroadcastReceivers(intent, options);
    check(receivers.size() == 2 && receivers.get(0).priority == 3 && receivers.get(0).isDefault);
    var defaults = ResolveInfoFlags.of(PackageManager.MATCH_DEFAULT_ONLY);
    check(pm.queryBroadcastReceivers(intent, defaults).size() == 1);
    check(pm.queryIntentServices(intent, defaults).get(0).priority == 3);
    check(pm.queryIntentContentProviders(intent, defaults).size() == 1);
    check(pm.queryIntentContentProviders(intent, options).get(0).providerInfo.name.equals(provider.name));
    check(pm.queryIntentContentProviders(intent, PackageManager.MATCH_DISABLED_COMPONENTS).size() == 2);
    var explicit = new Intent().setComponent(SHARED);
    check(pm.queryIntentContentProviders(explicit, options).size() == 1);
    check(pm.queryBroadcastReceivers(explicit, options).size() == 1);
    check(pm.queryBroadcastReceivers(new Intent("example.OPEN").setPackage("other"), options).isEmpty());
    check(pm.queryIntentContentProviders(new Intent("missing"), options).isEmpty());
    var choices = pm.queryIntentActivityOptions(SHARED, List.of(new Intent().setComponent(ALIAS)), intent, options);
    check(choices.size() == 1 && choices.get(0).specificIndex == 0);
    check(pm.queryIntentActivityOptions(null, null, intent, options).size() == 2);
    check(pm.queryIntentActivities(intent, defaults).get(0).priority == 0);
    parcel(version, VersionedPackage.CREATOR);
    parcel(new VersionedPackage(PKG, high | 17), VersionedPackage.CREATOR);
    var user = UserHandle.getUserHandleForUid(3210001);
    check(!user.equals(UserHandle.getUserHandleForUid(10001)));
    parcel(user, UserHandle.CREATOR);
    Parcel p = Parcel.obtain();
    try {
      UserHandle.writeToParcel(null, p);
      UserHandle.writeToParcel(user, p);
      p.setDataPosition(0);
      check(UserHandle.readFromParcel(p) == null && user.equals(UserHandle.readFromParcel(p)));
    } finally { p.recycle(); }
  }

  public static void main(String[] args) throws Exception {
    PackageManager pm = PackageFixture.create();
    properties(pm);
    queries(pm);
    System.out.println("PackagePropertiesTest passed " + checks + " checks");
  }
}

final class PackageFixture {
  static PackageManager create() {
    var xml = new TestManifest();
    xml.open("manifest", "package", "example.test", "versionCode", 17);
    xml.open("application");
    xml.property("label", "first");
    xml.property("label", "second");
    xml.property("scale", -0f);
    xml.property("enabled", true);
    xml.property("count", 42);
    xml.property("color", new Value(28, 0xffaabbcc, null));
    xml.property("text", new Value(1, 1, null));
    xml.property("cycle", new Value(1, 3, null));
    xml.property("missing", new Value(1, 4, null));
    xml.single("property", "name", "image", "resource", new Value(1, 12, null), "value", true);
    xml.single("property", "name", "unset");
    xml.single("meta-data", "name", "label", "value", "metadata");
    xml.single("meta-data", "name", "alias", "value", new Value(1, 1, null));
    xml.single("meta-data", "name", "missing", "value", new Value(1, 4, null));
    for (String tag : List.of("service", "receiver", "provider", "activity")) {
      xml.open(tag, "name", ".Shared", "authorities", "one;two;three", "process", ":worker");
      xml.property("label", tag);
      xml.filter("example.OPEN", 1, false);
      xml.filter("example.OPEN", 3, true);
      xml.close();
    }
    xml.open("activity-alias", "name", "Alias", "targetActivity", ".Shared");
    xml.property("label", "alias");
    xml.filter("example.OPEN", -1, true);
    xml.close();
    xml.open("receiver", "name", ".Secondary");
    xml.filter("example.OPEN", 2, false);
    xml.close();
    xml.open("provider", "name", ".Hidden", "enabled", false, "authorities", "hidden", "initOrder", 2);
    xml.filter("example.OPEN", 5, true);
    xml.close();
    xml.close();
    xml.close();
    var model = new PackageModel(BinaryResources.xml(xml.bytes()), id -> switch (id) {
      case 1 -> new Value(1, 2, null);
      case 2 -> new Value(3, 0, "resolved");
      case 3 -> new Value(1, 3, null);
      default -> throw new IllegalArgumentException("unavailable");
    });
    return new PackageManager(model);
  }
}

/** Small binary manifest writer for typed attributes used in these tests. */
final class TestManifest {
  private final java.util.List<String> strings = new java.util.ArrayList<>();
  private final java.util.ArrayDeque<Integer> elements = new java.util.ArrayDeque<>();
  private final java.nio.ByteBuffer body;
  TestManifest() { this(16384); }
  TestManifest(int capacity) { body = buffer(capacity); }
  private static java.nio.ByteBuffer buffer(int capacity) {
    return java.nio.ByteBuffer.allocate(capacity).order(java.nio.ByteOrder.LITTLE_ENDIAN);
  }
  private int string(String text) {
    int index = strings.indexOf(text);
    if (index >= 0) return index;
    strings.add(text);
    return strings.size() - 1;
  }

  void open(String tag, Object... attributes) {
    int count = attributes.length / 2;
    int name = string(tag);
    elements.push(name);
    body.putInt(0x00100102).putInt(36 + count * 20).putInt(1).putInt(-1);
    body.putInt(-1).putInt(name).putInt(0x00140014).putInt(count).putInt(0);
    for (int i = 0; i < attributes.length; i += 2) {
      Object value = attributes[i + 1];
      int type, data;
      if (value instanceof Integer n) { type = 16; data = n; }
      else if (value instanceof Boolean b) { type = 18; data = b ? -1 : 0; }
      else if (value instanceof Float f) { type = 4; data = Float.floatToRawIntBits(f); }
      else if (value instanceof Value v) { type = v.type(); data = v.data(); }
      else { type = 3; data = string((String) value); }
      body.putInt(-1).putInt(string((String) attributes[i])).putInt(-1);
      body.putInt(8 | type << 24).putInt(data);
    }
  }
  void close() {
    body.putInt(0x00100103).putInt(24).putInt(1).putInt(-1).putInt(-1).putInt(elements.pop());
  }
  void single(String tag, Object... attributes) { open(tag, attributes); close(); }
  void property(String name, Object value) { single("property", "name", name, "value", value); }
  void filter(String action, int priority, boolean isDefault) {
    open("intent-filter", "priority", priority);
    single("action", "name", action);
    if (isDefault) single("category", "name", "android.intent.category.DEFAULT");
    close();
  }
  byte[] bytes() {
    if (!elements.isEmpty()) throw new AssertionError("open manifest tags");
    var output = buffer(2 * body.capacity());
    int start = 28 + 4 * strings.size();
    output.putInt(0x00080003).putInt(0);
    output.putInt(0x001c0001).putInt(0).putInt(strings.size()).putInt(0).putInt(0).putInt(start).putInt(0);
    output.position(8 + start);
    int index = 36;
    for (String value : strings) {
      output.putInt(index, output.position() - 8 - start);
      index += 4;
      output.putShort((short) value.length());
      for (int i = 0; i < value.length(); ++i) output.putChar(value.charAt(i));
      output.putShort((short) 0);
    }
    while (output.position() % 4 != 0) output.put((byte) 0);
    output.putInt(12, output.position() - 8);
    output.put(body.flip());
    output.putInt(4, output.position());
    return java.util.Arrays.copyOf(output.array(), output.position());
  }
}
