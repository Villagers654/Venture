package android.content;
import android.net.Uri;
import android.os.*;
import java.util.*;
public class Intent implements Parcelable {
  public static final String ACTION_MAIN = "android.intent.action.MAIN",
                             ACTION_VIEW = "android.intent.action.VIEW",
                             CATEGORY_LAUNCHER = "android.intent.category.LAUNCHER",
                             ACTION_BATTERY_CHANGED = "android.intent.action.BATTERY_CHANGED",
                             ACTION_HEADSET_PLUG = "android.intent.action.HEADSET_PLUG";
  public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
  public static final int FLAG_ACTIVITY_CLEAR_TASK = 0x00008000;
  public static final int FLAG_ACTIVITY_CLEAR_TOP = 0x04000000;
  public static final int FLAG_ACTIVITY_FORWARD_RESULT = 0x02000000;
  public static final int URI_INTENT_SCHEME = 1, URI_ANDROID_APP_SCHEME = 2,
                          URI_ALLOW_UNSAFE = 4;
  private String action, pkg, type;
  private ComponentName component;
  private Uri data;
  private int flags;
  // getExtras() distinguishes an absent bundle from an explicitly empty one.
  private Bundle extras;
  private Set<String> categories = Collections.emptySet();
  private Bundle readableExtras() {
    return extras == null ? Bundle.EMPTY : extras;
  }
  private Bundle writableExtras() {
    if (extras == null) extras = new Bundle();
    return extras;
  }
  public static final String ACTION_CHOOSER = "android.intent.action.CHOOSER",
      EXTRA_INTENT = "android.intent.extra.INTENT", EXTRA_TITLE = "android.intent.extra.TITLE";
  public Intent() {}
  public static Intent createChooser(Intent target, CharSequence title) {
    var chooser = new Intent(ACTION_CHOOSER);
    chooser.writableExtras().putParcelable(EXTRA_INTENT, target);
    if (title != null) chooser.writableExtras().putCharSequence(EXTRA_TITLE, title);
    return chooser;
  }
  public Intent(String a) {
    action = a;
  }
  public Intent(String a, Uri u) {
    action = a;
    data = u;
  }
  public Intent(Context c, Class<?> cls) {
    component = new ComponentName(c, cls);
  }
  public Intent(String a, Uri u, Context c, Class<?> cls) {
    this(c, cls);
    action = a;
    data = u;
  }
  public Intent(Intent i) {
    action = i.action;
    pkg = i.pkg;
    type = i.type;
    component = i.component;
    data = i.data;
    flags = i.flags;
    if (i.extras != null) extras = new Bundle(i.extras);
    if (!i.categories.isEmpty()) categories = new HashSet<>(i.categories);
  }
  public String getAction() {
    return action;
  }
  public Intent setAction(String a) {
    action = a;
    return this;
  }
  public String getPackage() {
    return pkg;
  }
  public Intent setPackage(String p) {
    pkg = p;
    return this;
  }
  public ComponentName getComponent() {
    return component;
  }
  public Intent setComponent(ComponentName c) {
    component = c;
    return this;
  }
  public Intent setClassName(String p, String c) {
    return setComponent(new ComponentName(p, c));
  }
  public Intent setClassName(Context packageContext, String c) {
    return setComponent(new ComponentName(packageContext, c));
  }
  public Intent setClass(Context c, Class<?> t) {
    return setComponent(new ComponentName(c, t));
  }
  public Intent setData(Uri u) {
    data = u;
    type = null;
    return this;
  }
  public Uri getData() {
    return data;
  }
  public String getDataString() {
    return data == null ? null : data.toString();
  }
  public Intent setType(String t) {
    type = t;
    data = null;
    return this;
  }
  public String getType() {
    return type;
  }
  public Intent setDataAndType(Uri uri, String mimeType) { data = uri; type = mimeType; return this; }
  public String getScheme() { return data == null ? null : data.getScheme(); }
  public String resolveType(ContentResolver resolver) {
    return type != null ? type : data != null && "content".equals(data.getScheme()) ? resolver.getType(data) : null;
  }
  // AOSP: an explicit intent's type is never resolved (LocalBroadcastManager.sendBroadcast).
  public String resolveTypeIfNeeded(ContentResolver resolver) {
    return component != null ? type : resolveType(resolver);
  }
  public boolean hasCategory(String category) {
    return categories.contains(category);
  }
  public ComponentName resolveActivity(android.content.pm.PackageManager manager) {
    if (component != null) return component;
    var resolved = manager.resolveActivity(this, android.content.pm.PackageManager.MATCH_DEFAULT_ONLY);
    return resolved == null ? null : new ComponentName(resolved.activityInfo.packageName, resolved.activityInfo.name);
  }
  public Intent addCategory(String c) {
    if (categories.isEmpty()) categories = new HashSet<>();
    categories.add(c);
    return this;
  }
  public Set<String> getCategories() {
    return Set.copyOf(categories);
  }
  public Intent setFlags(int f) {
    flags = f;
    return this;
  }
  public Intent addFlags(int f) {
    flags |= f;
    return this;
  }
  public int getFlags() {
    return flags;
  }
  public static final int FILL_IN_ACTION = 1, FILL_IN_DATA = 2, FILL_IN_CATEGORIES = 4, FILL_IN_COMPONENT = 8,
      FILL_IN_PACKAGE = 16;
  /** AOSP's merge for a mutable PendingIntent: unset fields come from other (or
   * every field the flags name), flags are OR'd, and this Intent's extras win. */
  public int fillIn(Intent other, int fillFlags) {
    int changes = 0;
    if (other.action != null && (action == null || (fillFlags & FILL_IN_ACTION) != 0)) {
      action = other.action;
      changes |= FILL_IN_ACTION;
    }
    if ((other.data != null || other.type != null)
        && ((data == null && type == null) || (fillFlags & FILL_IN_DATA) != 0)) {
      data = other.data;
      type = other.type;
      changes |= FILL_IN_DATA;
    }
    if (!other.categories.isEmpty() && (categories.isEmpty() || (fillFlags & FILL_IN_CATEGORIES) != 0)) {
      categories = new HashSet<>(other.categories);
      changes |= FILL_IN_CATEGORIES;
    }
    if (other.pkg != null && (pkg == null || (fillFlags & FILL_IN_PACKAGE) != 0)) {
      pkg = other.pkg;
      changes |= FILL_IN_PACKAGE;
    }
    if (other.component != null && (fillFlags & FILL_IN_COMPONENT) != 0) {
      component = other.component;
      changes |= FILL_IN_COMPONENT;
    }
    flags |= other.flags;
    if (other.extras != null) {
      var merged = new Bundle(other.extras);
      if (extras != null) merged.putAll(extras);
      extras = merged;
    }
    return changes;
  }
  public Intent putExtra(String k, String v) {
    writableExtras().putString(k, v);
    return this;
  }
  public Intent putExtra(String k, int v) {
    writableExtras().putInt(k, v);
    return this;
  }
  public Intent putExtra(String k, boolean v) {
    writableExtras().putBoolean(k, v);
    return this;
  }
  public Intent putExtra(String k, long v) {
    writableExtras().putLong(k, v);
    return this;
  }
  public Intent putExtra(String k, Parcelable v) {
    writableExtras().putParcelable(k, v);
    return this;
  }
  public Intent putExtra(String k, String[] v) { writableExtras().putStringArray(k, v); return this; }
  public Intent putExtra(String k, int[] v) { writableExtras().putIntArray(k, v); return this; }
  public Intent putExtra(String k, byte[] v) { writableExtras().putByteArray(k, v); return this; }
  public Intent putExtra(String k, boolean[] v) { writableExtras().putBooleanArray(k, v); return this; }
  public Intent putExtra(String k, short[] v) { writableExtras().putShortArray(k, v); return this; }
  public Intent putExtra(String k, char[] v) { writableExtras().putCharArray(k, v); return this; }
  public Intent putExtra(String k, long[] v) { writableExtras().putLongArray(k, v); return this; }
  public Intent putExtra(String k, float[] v) { writableExtras().putFloatArray(k, v); return this; }
  public Intent putExtra(String k, double[] v) { writableExtras().putDoubleArray(k, v); return this; }
  public Intent putExtra(String k, CharSequence[] v) { writableExtras().putCharSequenceArray(k, v); return this; }
  public Intent putExtra(String k, Parcelable[] v) { writableExtras().putParcelableArray(k, v); return this; }
  public String[] getStringArrayExtra(String k) { return readableExtras().getStringArray(k); }
  public int[] getIntArrayExtra(String k) { return readableExtras().getIntArray(k); }
  public byte[] getByteArrayExtra(String k) { return readableExtras().getByteArray(k); }
  public boolean[] getBooleanArrayExtra(String k) { return readableExtras().getBooleanArray(k); }
  public short[] getShortArrayExtra(String k) { return readableExtras().getShortArray(k); }
  public char[] getCharArrayExtra(String k) { return readableExtras().getCharArray(k); }
  public long[] getLongArrayExtra(String k) { return readableExtras().getLongArray(k); }
  public float[] getFloatArrayExtra(String k) { return readableExtras().getFloatArray(k); }
  public double[] getDoubleArrayExtra(String k) { return readableExtras().getDoubleArray(k); }
  public CharSequence[] getCharSequenceArrayExtra(String k) { return readableExtras().getCharSequenceArray(k); }
  public Parcelable[] getParcelableArrayExtra(String k) { return readableExtras().getParcelableArray(k); }
  public <T> T[] getParcelableArrayExtra(String k, Class<T> type) {
    return readableExtras().getParcelableArray(k, type);
  }
  public Intent putExtra(String k, Bundle v) { writableExtras().putBundle(k, v); return this; }
  public Intent putIntegerArrayListExtra(String k, ArrayList<Integer> v) {
    writableExtras().putIntegerArrayList(k, v);
    return this;
  }
  public ArrayList<Integer> getIntegerArrayListExtra(String k) { return readableExtras().getIntegerArrayList(k); }
  public Intent putStringArrayListExtra(String k, ArrayList<String> v) {
    writableExtras().putStringArrayList(k, v);
    return this;
  }
  public ArrayList<String> getStringArrayListExtra(String k) { return readableExtras().getStringArrayList(k); }
  public Intent putCharSequenceArrayListExtra(String k, ArrayList<CharSequence> v) {
    writableExtras().putCharSequenceArrayList(k, v);
    return this;
  }
  public ArrayList<CharSequence> getCharSequenceArrayListExtra(String k) { return readableExtras().getCharSequenceArrayList(k); }
  public Intent putParcelableArrayListExtra(String k, java.util.ArrayList<? extends Parcelable> v) {
    writableExtras().putParcelableArrayList(k, v);
    return this;
  }
  public <T extends Parcelable> java.util.ArrayList<T> getParcelableArrayListExtra(String k) {
    return readableExtras().getParcelableArrayList(k);
  }
  public <T> ArrayList<T> getParcelableArrayListExtra(String k, Class<? extends T> type) {
    return readableExtras().getParcelableArrayList(k, type);
  }
  public Intent putExtra(String k, java.io.Serializable v) { writableExtras().putSerializable(k, v); return this; }
  public Intent putExtra(String k, byte v) { writableExtras().putByte(k, v); return this; }
  public Intent putExtra(String k, short v) { writableExtras().putShort(k, v); return this; }
  public Intent putExtra(String k, char v) { writableExtras().putChar(k, v); return this; }
  public Intent putExtra(String k, float v) { writableExtras().putFloat(k, v); return this; }
  public Intent putExtra(String k, double v) { writableExtras().putDouble(k, v); return this; }
  public Intent putExtra(String k, CharSequence v) { writableExtras().putCharSequence(k, v); return this; }
  public Bundle getBundleExtra(String k) { return readableExtras().getBundle(k); }
  public java.io.Serializable getSerializableExtra(String k) { return readableExtras().getSerializable(k); }
  public <T extends java.io.Serializable> T getSerializableExtra(String k, Class<T> type) {
    return readableExtras().getSerializable(k, type);
  }
  public byte getByteExtra(String k, byte d) { return readableExtras().getByte(k, d); }
  public short getShortExtra(String k, short d) { return readableExtras().getShort(k, d); }
  public char getCharExtra(String k, char d) { return readableExtras().getChar(k, d); }
  public float getFloatExtra(String k, float d) { return readableExtras().getFloat(k, d); }
  public double getDoubleExtra(String k, double d) { return readableExtras().getDouble(k, d); }
  public CharSequence getCharSequenceExtra(String k) { return readableExtras().getCharSequence(k); }
  public void setExtrasClassLoader(ClassLoader loader) {}
  public static Intent makeMainActivity(ComponentName mainActivity) {
    return new Intent(ACTION_MAIN).setComponent(mainActivity).addCategory(CATEGORY_LAUNCHER);
  }
  public Intent putExtras(Bundle b) {
    Objects.requireNonNull(b);
    writableExtras().putAll(b);
    return this;
  }
  public Intent putExtras(Intent src) {
    if (src.extras != null) writableExtras().putAll(src.extras);
    return this;
  }
  public Intent replaceExtras(Intent src) {
    return replaceExtras(src.extras);
  }
  public Intent replaceExtras(Bundle replacement) {
    extras = replacement == null ? null : new Bundle(replacement);
    return this;
  }
  public Bundle getExtras() {
    return extras == null ? null : new Bundle(extras);
  }
  public boolean hasExtra(String k) {
    return extras != null && extras.containsKey(k);
  }
  public String getStringExtra(String k) {
    return readableExtras().getString(k);
  }
  public int getIntExtra(String k, int d) {
    return readableExtras().getInt(k, d);
  }
  public long getLongExtra(String k, long d) {
    return readableExtras().getLong(k, d);
  }
  public boolean getBooleanExtra(String k, boolean d) {
    return readableExtras().getBoolean(k, d);
  }
  public <T extends Parcelable> T getParcelableExtra(String k) {
    return readableExtras().getParcelable(k);
  }
  public <T> T getParcelableExtra(String k, Class<T> type) {
    return readableExtras().getParcelable(k, type);
  }
  public void removeExtra(String k) {
    if (extras == null) return;
    extras.remove(k);
    if (extras.isEmpty()) extras = null;
  }
  // Android 12L core/java/android/content/Intent.java, toUri/toUriInner.
  // Launch details use this serialization through Unity's AndroidJavaObject.
  public String toUri(int uriFlags) {
    StringBuilder base = new StringBuilder();
    String scheme = null, defaultAction = ACTION_VIEW, defaultPackage = null;
    String text = data == null ? "" : data.toString();
    if ((uriFlags & URI_ANDROID_APP_SCHEME) != 0) {
      if (pkg == null) throw new IllegalArgumentException("android-app URI requires a package");
      base.append("android-app://").append(pkg);
      defaultPackage = pkg;
      scheme = data == null ? null : data.getScheme();
      defaultAction = scheme == null ? ACTION_MAIN : ACTION_VIEW;
      if (scheme != null) {
        base.append('/').append(scheme);
        if (data.getEncodedAuthority() != null) {
          base.append('/').append(data.getEncodedAuthority());
          if (data.getEncodedPath() != null) base.append(data.getEncodedPath());
          if (data.getEncodedQuery() != null) base.append('?').append(data.getEncodedQuery());
          if (data.getEncodedFragment() != null) base.append('#').append(data.getEncodedFragment());
        }
      }
      scheme = null; // The android-app base already encodes the data scheme.
    } else {
      if ((uriFlags & URI_INTENT_SCHEME) != 0) {
        int colon = text.indexOf(':');
        if (colon > 0 && text.substring(0, colon).matches("[a-zA-Z0-9.+-]+")) {
          scheme = text.substring(0, colon);
          text = text.substring(colon + 1);
          base.append("intent:");
        } else if (data == null) base.append("intent:");
      }
      base.append(text);
    }
    StringBuilder fragment = new StringBuilder();
    if (scheme != null) fragment.append("scheme=").append(scheme).append(';');
    if (action != null && !action.equals(defaultAction)) uriField(fragment, "action", action, null);
    for (String category : categories) uriField(fragment, "category", category, null);
    if (type != null) uriField(fragment, "type", type, "/");
    if (flags != 0) fragment.append("launchFlags=0x").append(Integer.toHexString(flags)).append(';');
    if (pkg != null && !pkg.equals(defaultPackage)) uriField(fragment, "package", pkg, null);
    if (component != null) uriField(fragment, "component", component.flattenToShortString(), "/");
    if (extras != null) for (String key : extras.keySet()) {
      Object v = extras.get(key);
      char kind = v instanceof String ? 'S' : v instanceof Boolean ? 'B' :
          v instanceof Byte ? 'b' : v instanceof Character ? 'c' :
          v instanceof Double ? 'd' : v instanceof Float ? 'f' :
          v instanceof Integer ? 'i' : v instanceof Long ? 'l' : v instanceof Short ? 's' : 0;
      // Android's URI format deliberately omits arrays and Parcelable extras.
      if (kind != 0) uriField(fragment, kind + "." + Uri.encode(key), v.toString(), null);
    }
    if (!fragment.isEmpty()) base.append("#Intent;").append(fragment).append("end");
    return base.toString();
  }
  private static void uriField(StringBuilder out, String key, String value, String allow) {
    out.append(key).append('=').append(Uri.encode(value, allow)).append(';');
  }
  public int describeContents() {
    return 0;
  }
  public void writeToParcel(Parcel p, int f) {
    p.writeString(action);
    p.writeBundle(extras);
  }
}
