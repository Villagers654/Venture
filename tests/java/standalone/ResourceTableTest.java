import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.util.DisplayMetrics;
import com.venture.runtime.ResourceTable;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.Locale;

public final class ResourceTableTest {
  private static final int BASE = 0x7f030000;
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("check " + checks);
    checks++;
  }
  private static void fails(Class<? extends RuntimeException> type, Runnable action) {
    try {
      action.run();
      throw new AssertionError("expected " + type.getName());
    } catch (RuntimeException e) {
      if (!type.isInstance(e)) throw e;
      ++checks;
    }
  }

  private static int pool(ByteBuffer b, String... labels) {
    int start = b.position(), data = start + 28 + 4 * labels.length;
    b.putInt(0x001c0001).putInt(0).putInt(labels.length).putInt(0).putInt(0).putInt(data - start).putInt(0);
    b.position(data);
    int idx = start + 28;
    for (String label : labels) {
      b.putInt(idx, b.position() - data);
      idx += 4;
      b.putShort((short) label.length());
      for (int j = 0; j < label.length(); j++) b.putChar(label.charAt(j));
      b.putChar((char) 0);
    }
    while ((b.position() & 3) != 0) b.put((byte) 0);
    b.putInt(start + 4, b.position() - start);
    return start;
  }

  private static void spec(ByteBuffer b) {
    // Type spec masks belong to the adjusted type ID. Include a public
    // resource flag, a language-dependent label and a density-varying alias.
    b.putInt(0x00100202).putInt(56).putInt(1).putInt(10);
    b.putInt(0x40000004).putInt(0).putInt(0).putInt(0x100).putInt(0x1000);
    for (int i = 5; i < 10; ++i) b.putInt(0);
  }

  // Mix full values, compact values and a bag in each offset encoding.
  // Resource 1 is a hole. The package has a type ID offset of 2.
  static byte[] table(int mode) { return table(mode, false); }
  private static byte[] table(int mode, boolean lateSpec) {
    return table(mode, lateSpec, 0);
  }
  private record Screen(int uiMode, int smallest, int width, int height, int density, int sdk, int round, String locale) {
    Screen(int mode, int sw, int w, int h) { this(mode, sw, w, h, 0, 0, 0, ""); }
    Screen(int density, int sdk) { this(0, 0, 0, 0, density, sdk, 0, ""); }
    Screen(int round) { this(0, 0, 0, 0, 0, 0, round, ""); }
    Screen(String locale) { this(0, 0, 0, 0, 0, 0, 0, locale); }
    static Screen watch(int shape, int sdk) {
      return new Screen(Configuration.UI_MODE_TYPE_WATCH, 0, 0, 0, 0, sdk, shape, "");
    }
  }
  private static byte[] table(int mode, boolean lateSpec, int nightEntries, Screen... screens) {
    ByteBuffer b = ByteBuffer.allocate(4096).order(ByteOrder.LITTLE_ENDIAN);
    b.putInt(0x000c0002).putInt(0).putInt(1);
    pool(b, "one", "deux", "你好");
    int pkg = b.position();
    b.putInt(0x01200200).putInt(0).putInt(127);
    for (char c : "com.example".toCharArray()) b.putChar(c);
    b.putInt(pkg + 284, 2);
    b.position(pkg + 288);
    b.putInt(pkg + 268, pool(b, "string") - pkg);
    b.putInt(pkg + 276, pool(b, "label", "normal", "link", "paint", "again", "loop", "list", "zero", "other") - pkg);
    if (!lateSpec) spec(b);
    for (int lang = 0; lang < (nightEntries == 2 ? 3 : 2); lang++) {
      if (lateSpec && lang == 1) spec(b);
      int type = b.position(), n = lang == 0 ? 10 : 1;
      int count = mode == 1 && n > 1 ? n - 1 : n;
      int start = (84 + count * (mode == 2 ? 2 : 4) + 3) & ~3;
      b.putInt(0x00540201).putInt(0).putInt((mode << 8) | 1).putInt(count).putInt(start).putInt(64);
      if (screens.length != 0) {
        Screen screen = screens[lang];
        for (int i = 0; i < screen.locale.length(); ++i)
          b.put(type + 28 + i, (byte) screen.locale.charAt(i));
        b.put(type + 68, (byte) (screen.round >>> 8));
        b.putShort(type + 34, (short) screen.density).putShort(type + 44, (short) screen.sdk);
        b.put(type + 49, (byte) screen.uiMode).putShort(type + 50, (short) screen.smallest)
            .putShort(type + 52, (short) screen.width).putShort(type + 54, (short) screen.height);
      } else {
        if (lang > 0 && nightEntries != 0) b.put(type + 49, (byte) Configuration.UI_MODE_NIGHT_YES);
        if (lang == 2 || (lang == 1 && nightEntries == 0))
          b.put(type + 28, (byte) 'f').put(type + 29, (byte) 'r');
      }
      b.position(type + start);
      int slot = type + 84;
      for (int i = 0; i < n; i++) {
        int offset = b.position() - type - start;
        if (mode == 1) {
          if (i == 1) continue;
          b.putInt(slot, (offset / 4 << 16) | i);
          slot += 4;
        } else if (mode == 2) {
          b.putShort(slot, (short) (i == 1 ? -1 : offset / 4));
          slot += 2;
        } else {
          b.putInt(slot, i == 1 ? -1 : offset);
          slot += 4;
        }
        switch (i) {
          case 0 -> b.putInt(0x030a0000).putInt(lang);
          case 2 -> b.putInt(8).putInt(1).putInt(0x03000008).putInt(2);
          case 3 -> b.putInt(0x01080002).putInt(BASE);
          case 4 -> b.putInt(0x1c080003).putInt(0xffddec11);
          case 5 -> b.putInt(0x03080004).putInt(0);
          case 6 -> b.putInt(0x01080005).putInt(BASE + 6);
          case 7 -> b.putInt(0x00010010).putInt(6).putInt(BASE + 6).putInt(2)
              .putInt(3).putInt(0x10000008).putInt(-17)
              .putInt(4).putInt(0x03000008).putInt(2);
          case 8 -> b.putInt(0x01080007).putInt(0);
          case 9 -> b.putInt(0x100c0008).putInt(-9);
        }
      }
      b.putInt(type + 4, b.position() - type);
    }
    b.putInt(4, b.position());
    b.putInt(pkg + 4, b.position() - pkg);
    return Arrays.copyOf(b.array(), b.position());
  }

  private static void verify(int mode, boolean lateSpec) {
    byte[] bytes = lateSpec ? table(mode, true) : table(mode);
    ResourceTable table = new ResourceTable(bytes);
    var config = new Configuration();
    var metrics = new DisplayMetrics();
    config.setLocale(Locale.UK);
    var res = new Resources(new AssetManager(table), metrics, config);
    var v = new android.util.TypedValue();
    int locale = android.content.pm.ActivityInfo.CONFIG_LOCALE;
    int density = android.content.pm.ActivityInfo.CONFIG_DENSITY;
    res.getValue(BASE, v, true);
    check(v.changingConfigurations == locale);
    res.getValue(BASE + 3, v, false);
    check(v.changingConfigurations == density && v.resourceId == BASE + 3);
    res.getValue(BASE + 3, v, true);
    check(v.changingConfigurations == (locale | density) && v.resourceId == BASE);
    res.getValue(BASE + 4, v, true);
    check(v.changingConfigurations == android.content.pm.ActivityInfo.CONFIG_UI_MODE);
    res.getValue(BASE + 2, v, true);
    check(v.changingConfigurations == 0);
    check(res.getIdentifier("com.example:string/label", "color", "android") == BASE);
    check(res.getIdentifier("2147483647", null, null) == Integer.MAX_VALUE);
    check(res.getIdentifier("00000123", "color", "android") == 123);
    for (String bad : new String[] {"2147483648", "00000000001", "-5", "+2", "1a", "0x1", "１２３"})
      check(res.getIdentifier(bad, "string", "com.example") == 0);
    check(table.identifier("com.example:string/label", null, null) == BASE);
    check(table.identifier("string/label", null, "com.example") == BASE);
    check(table.identifier("com.example:label", "string", null) == BASE);
    check(table.identifier("label", "string", "com.example") == BASE);
    check(table.identifier("missing", "string", "com.example") == 0);
    check(table.identifier("label", "array", "com.example") == 0);
    check(table.identifier("label", "string", "other") == 0);
    check(table.identifier("normal", "string", "com.example") == BASE + 2);
    check(table.identifier("other", "string", "com.example") == BASE + 9);
    check(table.entry(BASE, config, metrics).value().text().equals("one"));
    fails(Resources.NotFoundException.class, () -> table.entry(BASE + 1, config, metrics));
    check(table.resolve(BASE + 2, config, metrics).text().equals("你好"));
    check(table.resolve(BASE + 3, config, metrics).text().equals("one"));
    check(table.resolve(BASE + 4, config, metrics).data() == 0xffddec11);
    check(table.resolve(BASE + 4, config, metrics).type() == 28);
    check(table.resolve(BASE + 5, config, metrics).text().equals("one"));
    fails(IllegalArgumentException.class, () -> table.resolve(BASE + 6, config, metrics));
    var bag = table.entry(BASE + 7, config, metrics);
    check(bag.value() == null && bag.parent() == BASE + 6 && bag.bag().size() == 2);
    check(bag.bag().get(3).data() == -17 && bag.bag().get(4).text().equals("你好"));
    fails(Resources.NotFoundException.class, () -> table.resolve(BASE + 7, config, metrics));
    check(table.resolve(BASE + 8, config, metrics).type() == 0);
    check(table.resolve(BASE + 9, config, metrics).data() == -9);
    check(table.nonConfigurationValue(BASE + 2).text().equals("你好"));
    fails(IllegalArgumentException.class, () -> table.nonConfigurationValue(BASE));
    config.setLocale(Locale.FRANCE);
    check(table.resolve(BASE, config, metrics).text().equals("deux"));
    check(table.resolve(BASE + 3, config, metrics).text().equals("deux"));
    check(table.resolve(BASE + 5, config, metrics).text().equals("one"));

    // The last compact entry consumes exactly eight bytes. It cannot
    // double as a bag header or as an ordinary entry without a value.
    int end = bytes.length;
    bytes[end - 6] |= 1;
    fails(IllegalArgumentException.class, () -> new ResourceTable(bytes));
    ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).putInt(end - 8, 8);
    fails(IllegalArgumentException.class, () -> new ResourceTable(bytes));
  }

  private static void night(int mode) {
    var pair = new ResourceTable(table(mode, false, 1));
    var localized = new ResourceTable(table(mode, false, 2));
    var c = new Configuration();
    var metrics = new DisplayMetrics();
    c.setLocale(Locale.FRANCE);
    c.uiMode = Configuration.UI_MODE_NIGHT_YES;
    check(pair.resolve(BASE, c, metrics).text().equals("deux"));
    check(localized.resolve(BASE, c, metrics).text().equals("你好"));
    c.setLocale(Locale.UK);
    check(localized.resolve(BASE, c, metrics).text().equals("deux"));
    c.uiMode = Configuration.UI_MODE_NIGHT_NO;
    check(pair.resolve(BASE, c, metrics).text().equals("one"));
    check(localized.resolve(BASE, c, metrics).text().equals("one"));
  }

  private static void packageNames(int mode) {
    for (String name : new String[]{"x", "com.example.\u0100", "demo.\u4e2d\ud83c\udf37", "p".repeat(128)}) {
      byte[] data = table(mode);
      var b = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
      int pkg = 12 + b.getInt(16); // after the global string pool
      b.position(pkg + 12);
      for (int i = 0; i < 128; ++i)
        b.putChar(i < name.length() ? name.charAt(i) : i == name.length() ? '\0' : 'z');
      var t = new ResourceTable(data);
      check(t.identifier("label", "string", name) == BASE);
      check(t.entry(BASE, new Configuration(), new DisplayMetrics()).packageName().equals(name));
    }
  }

  private static void screens(int mode) {
    var c = new Configuration();
    var metrics = new DisplayMetrics();
    c.uiMode = Configuration.UI_MODE_TYPE_CAR | Configuration.UI_MODE_NIGHT_YES;
    c.smallestScreenWidthDp = 600;
    c.screenWidthDp = 960;
    c.screenHeightDp = 640;
    Screen car = new Screen(c.uiMode, 0, 0, 0);
    Screen wide = new Screen(0, 0, 900, 0);
    Screen large = new Screen(0, 600, 0, 0);
    // Smallest width wins before available size. Both precede device and night.
    var sizes = new ResourceTable(table(mode, false, 2, car, wide, large));
    check(sizes.resolve(BASE, c, metrics).text().equals("你好"));
    c.smallestScreenWidthDp = 599;
    check(sizes.resolve(BASE, c, metrics).text().equals("deux"));
    c.screenWidthDp = 899;
    check(sizes.resolve(BASE, c, metrics).text().equals("one"));
    c.screenWidthDp = 960;
    var tie = new ResourceTable(table(mode, false, 2, wide,
        new Screen(c.uiMode, 0, 900, 0), new Screen(0, 0, 600, 500)));
    check(tie.resolve(BASE, c, metrics).text().equals("你好"));
    c.screenHeightDp = 499;
    check(tie.resolve(BASE, c, metrics).text().equals("deux"));
    c.uiMode = Configuration.UI_MODE_TYPE_TELEVISION | Configuration.UI_MODE_NIGHT_YES;
    check(tie.resolve(BASE, c, metrics).text().equals("one"));
  }

  private static void shapes(int mode) {
    var c = new Configuration();
    var metrics = new DisplayMetrics();
    Screen round = new Screen(Configuration.SCREENLAYOUT_ROUND_YES);
    Screen flat = new Screen(Configuration.SCREENLAYOUT_ROUND_NO);
    Screen watch = new Screen(Configuration.UI_MODE_TYPE_WATCH, 0, 0, 0);
    var choices = new ResourceTable(table(mode, false, 2, watch, round, flat));
    c.uiMode = Configuration.UI_MODE_TYPE_WATCH;
    c.screenLayout = Configuration.SCREENLAYOUT_ROUND_YES | Configuration.SCREENLAYOUT_LAYOUTDIR_LTR;
    check(choices.resolve(BASE, c, metrics).text().equals("deux"));
    c.screenLayout = Configuration.SCREENLAYOUT_ROUND_NO;
    check(choices.resolve(BASE, c, metrics).text().equals("你好"));
    // A newer SDK cannot make a mismatched screen shape eligible.
    var versions = new ResourceTable(table(mode, false, 2, new Screen(0),
        Screen.watch(Configuration.SCREENLAYOUT_ROUND_NO, 11), Screen.watch(Configuration.SCREENLAYOUT_ROUND_YES, 12)));
    check(versions.resolve(BASE, c, metrics).text().equals("deux"));
    c.screenLayout = 0;
    check(choices.resolve(BASE, c, metrics).text().equals("one"));
    c.uiMode = Configuration.UI_MODE_TYPE_NORMAL;
    fails(Resources.NotFoundException.class, () -> choices.resolve(BASE, c, metrics));
    // A matching width qualifier takes priority over the shape.
    var sized = new ResourceTable(table(mode, false, 2, flat, round, new Screen(0, 0, 220, 0)));
    c.screenLayout = Configuration.SCREENLAYOUT_ROUND_YES;
    c.screenWidthDp = 219;
    check(sized.resolve(BASE, c, metrics).text().equals("deux"));
    c.screenWidthDp = 220;
    check(sized.resolve(BASE, c, metrics).text().equals("你好"));
  }
  private static void languageFallback(int mode) {
    var c = new Configuration();
    var metrics = new DisplayMetrics();
    var gb = new Screen("enGB");
    // US English prefers a default to British English. A lower-ranked
    // translation is still usable when no default is present.
    var translated = new ResourceTable(table(mode, false, 0, gb, new Screen("frFR")));
    var fallback = new ResourceTable(table(mode, false, 2, gb, new Screen(0),
        new Screen(Configuration.SCREENLAYOUT_ROUND_YES)));
    c.setLocale(Locale.US);
    check(translated.resolve(BASE, c, metrics).text().equals("one"));
    check(fallback.resolve(BASE, c, metrics).text().equals("deux"));
    c.screenLayout |= Configuration.SCREENLAYOUT_ROUND_YES;
    check(fallback.resolve(BASE, c, metrics).text().equals("你好"));
    c.setLocale(Locale.UK);
    check(fallback.resolve(BASE, c, metrics).text().equals("one"));
    c.setLocale(Locale.FRANCE);
    check(translated.resolve(BASE, c, metrics).text().equals("deux"));
  }
  private static void densities(int mode) {
    var c = new Configuration();
    var metrics = new DisplayMetrics();
    var sizes = new ResourceTable(table(mode, false, 2, new Screen(320, 0),
        new Screen(321, 28), new Screen(320, 21)));
    metrics.densityDpi = 320;
    check(sizes.resolve(BASE, c, metrics).text().equals("你好"));
    metrics.densityDpi = 321;
    check(sizes.resolve(BASE, c, metrics).text().equals("deux"));
    metrics.densityDpi = 320;
    check(sizes.resolve(BASE, c, metrics).text().equals("你好"));
    // An unqualified bitmap has the default density. An unsupported
    // SDK must never displace either available version.
    var fallback = new ResourceTable(table(mode, false, 2, new Screen(0, 0),
        new Screen(161, 28), new Screen(160, 999)));
    metrics.densityDpi = 160;
    check(fallback.resolve(BASE, c, metrics).text().equals("one"));
    metrics.densityDpi = 161;
    check(fallback.resolve(BASE, c, metrics).text().equals("deux"));
    // A device qualifier arriving after two ordinary densities must
    // participate in selection, even if an exact density is present.
    var mixed = new ResourceTable(table(mode, false, 2, new Screen(160, 0),
        new Screen(320, 0), new Screen(Configuration.UI_MODE_TYPE_WATCH, 0, 0, 0)));
    c.uiMode = Configuration.UI_MODE_TYPE_WATCH;
    metrics.densityDpi = 320;
    check(mixed.resolve(BASE, c, metrics).text().equals("你好"));
    c.uiMode = Configuration.UI_MODE_TYPE_NORMAL;
    check(mixed.resolve(BASE, c, metrics).text().equals("deux"));
    metrics.densityDpi = 160;
    check(mixed.resolve(BASE, c, metrics).text().equals("one"));
  }

  public static void main(String[] args) {
    for (int mode = 0; mode <= 2; mode++) {
      verify(mode, false);
      verify(mode, true);
      night(mode);
      packageNames(mode);
      screens(mode);
      densities(mode);
      shapes(mode);
      languageFallback(mode);
    }
    System.out.println("CASES resource table checks " + checks);
  }
}
