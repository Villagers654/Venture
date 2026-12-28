package com.venture.runtime;

import android.content.res.Configuration;
import android.util.DisplayMetrics;
import java.util.*;

/**
 * ResTable_type / entry / map from AOSP ResourceTypes.h, android-16.0.0_r1.
 * Supports ordinary, offset16 and sparse tables, compact scalars, references and bags.
 */
public final class ResourceTable {
  private static final int COMPLEX = 1, COMPACT = 8;
  private static final int SPARSE = 1, OFFSET16 = 2;
  public record Entry(String packageName, String type, String name, BinaryResources.Value value,
      int parent, Map<Integer, BinaryResources.Value> bag, byte[] config) {}
  private final Map<Integer, Variants> entries = new HashMap<>();
  // A type spec already gives the exact number of slots in a resource
  // type. Index common app types directly. Keep sparse, secondary and
  // remapped IDs in the existing map instead of allocating large ranges.
  private static final class TypeIndex {
    final int[] masks;
    final Variants[] entries;
    final Entry[] fixed;
    TypeIndex(int count, int[] masks) {
      this.masks = masks;
      entries = new Variants[count];
      fixed = new Entry[count];
    }
  }
  private int primaryPackage = -1;
  private TypeIndex[] primary;
  private final Map<Integer, int[]> otherMasks = new HashMap<>();
  // Fixed entries have no locale qualifiers. Collect the remaining
  // variant lists once for locale enumeration.
  private final List<List<Entry>> all = new ArrayList<>();
  private TypeIndex type(int id) {
    int type = (id >>> 16) & 255;
    return (id >>> 24) == primaryPackage && type < primary.length ? primary[type] : null;
  }
  private List<Entry> local(int id) {
    TypeIndex type = type(id);
    int index = id & 0xffff;
    if (type != null && index < type.entries.length) {
      if (type.fixed[index] != null) return List.of(type.fixed[index]);
      var values = type.entries[index];
      if (values != null) return values;
    }
    return entries.get(id);
  }
  // A third variant disables the day/night fast path. For other sets,
  // the most general qualifier determines which selector to use.
  @SuppressWarnings("serial")
  private static final class Variants extends ArrayList<Entry> {
    final boolean dayNight;
    static final byte DISPLAY = 0, SCREEN = 1, GENERAL = 2;
    byte qualifiers = DISPLAY;
    Variants(Entry first, byte[] config) {
      super(2);
      dayNight = first != null && onlyNight(config);
      if (first != null) add(first);
    }
    static boolean onlyNight(byte[] config) {
      if (config.length <= 29 || config[29] != Configuration.UI_MODE_NIGHT_YES) return false;
      for (int i = 4; i < config.length; ++i)
        if (i != 29 && config[i] != 0) return false;
      return true;
    }
    // All entries in a type chunk share this configuration. Separate
    // screen size and shape from device and language qualifiers so a
    // table of dimensions never needs a temporary list of translations.
    static byte classify(byte[] c) {
      if (c.length == 0) return DISPLAY;
      if (c.length > ZEROS.length || !Arrays.equals(c, 4, 12, ZEROS, 4, 12) || c[13] != 0
          || !Arrays.equals(c, 16, 24, ZEROS, 16, 24) || u16(c, 26) != 0 || u8(c, 28) != 0)
        return GENERAL;
      return c.length <= 30 || Arrays.equals(c, 30, c.length, ZEROS, 30, c.length) ? DISPLAY : SCREEN;
    }
    Entry byDisplay(int id, Configuration config, int dpi) {
      Entry best = null;
      long highest = Long.MIN_VALUE;
      for (int i = 0, n = size(); i < n; ++i) {
        Entry e = get(i);
        long score = displayScore(e.config, config, dpi);
        if (score > highest) {
          highest = score;
          best = e;
        }
      }
      if (best == null) throw noMatch(id);
      return best;
    }
  }
  // Store a sole default entry directly. Promote it to the normal list
  // on the first additional variant, preserving table order for ties.
  // The previous name tells the caller whether to update the name index.
  private String add(int id, Entry entry, byte qualifiers) {
    TypeIndex type = type(id);
    int index = id & 0xffff;
    boolean indexed = type != null && index < type.entries.length;
    var values = indexed ? type.entries[index] : entries.get(id);
    if (values == null) {
      Entry first = indexed ? type.fixed[index] : null;
      if (indexed && first == null && entry.config.length == 0) {
        type.fixed[index] = entry;
        return null;
      }
      values = new Variants(first, entry.config);
      if (indexed) {
        type.fixed[index] = null;
        type.entries[index] = values;
      } else {
        entries.put(id, values);
      }
      all.add(values);
    }
    if (qualifiers > values.qualifiers) values.qualifiers = qualifiers;
    String previous = values.isEmpty() ? null : values.getLast().name;
    values.add(entry);
    // Only large sets use the recent-result cache. Allocate it once, while
    // reading the table, so small packages and the palette need no slots.
    if (recent == null && values.size() == CACHE_THRESHOLD)
      recent = new java.util.concurrent.atomic.AtomicReferenceArray<>(2 * CACHE_SIZE);
    return previous;
  }
  private final Map<String, Integer> names = new HashMap<>();
  // Keep bare key-pool strings too. A call with a separate package and type
  // is common and should not build three temporary strings per lookup.
  private static final class PackageNames {
    final Map<String, Integer> typed = new HashMap<>();
    final Map<String, Map<String, Integer>> types = new HashMap<>();
  }
  private final Map<String, PackageNames> packages = new HashMap<>();
  private static final byte[] UNQUALIFIED = new byte[0];
  private final boolean palette;

  // Generated color IDs form two short, dense ranges. Value and metadata
  // queries share the same index without boxing IDs or loading the archive.
  private List<List<Entry>> publicColors, privateColors;
  private List<Entry> colorVariants(int id) {
    List<List<Entry>> colors = switch (id >>> 16) {
      case 0x0106 -> publicColors;
      case 0x01ae -> privateColors;
      default -> null;
    };
    int index = id & 0xffff;
    return colors != null && index < colors.size() ? colors.get(index) : null;
  }
  // SystemAssets supplies a small, eager index over a lazily loaded table.
  ResourceTable() {
    palette = true;
    publicColors = new ArrayList<>();
    privateColors = new ArrayList<>();
    var colors = new PackageNames();
    colors.types.put("color", new HashMap<>());
    packages.put("android", colors);
    FrameworkColors.addTo(this);
  }
  void color(int id, String name, int type, int day, int... night) {
    Integer key = id;
    var colors = (id >>> 16) == 0x0106 ? publicColors : privateColors;
    int index = id & 0xffff;
    while (colors.size() <= index) colors.add(null);
    var light = new Entry("android", "color", name, new BinaryResources.Value(type, day, null),
        0, Map.of(), UNQUALIFIED);
    if (night.length == 0) {
      colors.set(index, List.of(light));
    } else {
      byte[] config = new byte[30];
      config[29] = Configuration.UI_MODE_NIGHT_YES;
      var dark = new Entry("android", "color", name, new BinaryResources.Value(type, night[0], null),
          0, Map.of(), config);
      colors.set(index, List.of(light, dark));
    }
    names.put("android:color/" + name, key);
    var group = packages.get("android");
    group.typed.put("color/" + name, key);
    group.types.get("color").put(name, key);
  }
  public ResourceTable(byte[] data) { this(data, false); }
  ResourceTable(byte[] data, boolean packaged) {
    palette = false;
    if (data == null || data.length == 0)
      return;
    BinaryResources r = new BinaryResources(data);
    if (r.u16(0) != 2)
      throw new IllegalArgumentException("Not resources.arsc");
    Values global = new Values(new String[0], packaged);
    for (int p = r.u16(2), end = r.end(0); p < end; p = r.end(p)) {
      if (r.u16(p) == 1)
        global = new Values(r.strings(p), packaged);
      if (r.u16(p) == 0x200)
        readPackage(r, p, global);
    }
    packages.forEach((pkg, group) ->
        group.typed.forEach((name, id) -> names.put(pkg + ":" + name, id)));
  }
  private void readPackage(BinaryResources r, int p, Values global) {
    int header = r.u16(p + 2), id = r.i32(p + 8), end = r.end(p);
    r.check(p + 12, 256);
    // Package names occupy a fixed 128-code-unit field. Decode only
    // the name, leaving the zero padding in the input buffer.
    byte[] bytes = r.bytes.array();
    int start = p + 12, length = 0;
    while (length < 256 && (bytes[start + length] != 0 || bytes[start + length + 1] != 0)) length += 2;
    String pkg = new String(bytes, start, length, java.nio.charset.StandardCharsets.UTF_16LE);
    String[] types = r.strings(p + r.i32(p + 268)), keys = r.strings(p + r.i32(p + 276));
    int typeOffset = header >= 288 ? r.i32(p + 284) : 0;
    var group = packages.computeIfAbsent(pkg, k -> new PackageNames());
    if (primary == null) {
      primaryPackage = id;
      primary = new TypeIndex[Math.clamp((long) types.length + typeOffset + 1, 1, 256)];
    }
    // Index type specs first. If a spec occurs between two type chunks
    // the default and its translations must still share a single slot.
    for (int t = p + header; t < end; t = r.end(t))
      if (r.u16(t) == 0x202) readSpec(r, t, id, typeOffset);
    int lastType = -1;
    String type = null;
    Map<String, Integer> bareNames = null;
    for (int t = p + header, limit; t < end; t = limit) {
      limit = r.end(t);
      if (r.u16(t) == 0x201) {
        int typeId = r.u8(t + 8), flags = r.u8(t + 9), count = r.i32(t + 12),
            entryStart = t + r.i32(t + 16), offsets = t + r.u16(t + 2),
            configSize = r.i32(t + 20);
        if (configSize < 28 || configSize > offsets - t - 20 || count < 0
            || count > (limit - offsets) / ((flags & OFFSET16) != 0 ? 2 : 4))
          throw new IllegalArgumentException("Invalid ARSC type");
        byte[] config = configuration(r, t + 20, configSize);
        byte qualifiers = Variants.classify(config);
        // Translations and density variants usually follow one another.
        if (lastType != typeId) {
          type = BinaryResources.string(types, typeId - 1);
          bareNames = group.types.computeIfAbsent(type, k -> new HashMap<>());
          lastType = typeId;
        }
        for (int n = 0; n < count; n++) {
          int index = n, off;
          if ((flags & SPARSE) != 0) {
            index = r.u16(offsets + 4 * n);
            off = r.u16(offsets + 4 * n + 2) * 4;
          } else if ((flags & OFFSET16) != 0) {
            off = r.u16(offsets + 2 * n);
            if (off == 65535)
              continue;
            off *= 4;
          } else {
            off = r.i32(offsets + 4 * n);
            if (off == -1)
              continue;
          }
          int e = entryStart + off;
          if (e < entryStart || e > limit - 8)
            throw new IllegalArgumentException("Entry outside ARSC type");
          Entry entry = global.entry(r, e, limit, pkg, type, keys, config);
          int number = (id << 24) | ((typeId + typeOffset) << 16) | index;
          int resource = global.packaged ? SystemAssets.packagedId(number) : number;
          if (!entry.name.equals(add(resource, entry, qualifiers))) {
            Integer key = resource;
            group.typed.put(type + "/" + entry.name, key);
            bareNames.put(entry.name, key);
          }
        }
      }
    }
  }
  private void readSpec(BinaryResources r, int t, int id, int typeOffset) {
    int first = t + r.u16(t + 2), limit = r.end(t);
    if (first < t + 16) throw new IllegalArgumentException("Invalid ARSC type spec");
    int count = r.i32(t + 12);
    if (count < 0 || count > 65536 || count > (limit - first) / 4)
      throw new IllegalArgumentException("Invalid ARSC type spec count");
    int[] masks = null;
    for (int i = 0; i < count; ++i) {
      int nativeMask = r.i32(first + i * 4) & 0x3ffff;
      if (nativeMask == 0) continue;
      if (masks == null) masks = new int[count];
      masks[i] = javaMask(nativeMask);
    }
    int type = r.u8(t + 8) + typeOffset;
    if (id == primaryPackage && type >= 0 && type < primary.length && count <= 16384 && primary[type] == null)
      primary[type] = new TypeIndex(count, masks);
    else if (masks != null)
      otherMasks.put((id << 8) | type, masks);
  }
  // Every entry in a type chunk has the same qualifiers. Check once here
  // so a lone default entry skips all locale, density and mode scoring.
  private static final byte[] ZEROS = new byte[64];
  private static byte[] configuration(BinaryResources r, int p, int size) {
    r.check(p, size);
    byte[] raw = r.bytes.array();
    if (size <= ZEROS.length) {
      if (Arrays.equals(raw, p + 4, p + size, ZEROS, 4, size)) return UNQUALIFIED;
    } else {
      int i = 4;
      while (i < size && raw[p + i] == 0) ++i;
      if (i == size) return UNQUALIFIED;
    }
    return Arrays.copyOfRange(raw, p, p + size);
  }
  // Many translations, aliases and style values refer to the same pool
  // index. Share the immutable value too. The temporary index can be
  // collected as soon as the table has been read.
  private static final class Values {
    private final String[] strings;
    private final BinaryResources.Value[] text;
    private final boolean packaged;
    Values(String[] strings, boolean packaged) {
      this.packaged = packaged;
      this.strings = strings;
      text = new BinaryResources.Value[strings.length];
    }
    Entry entry(BinaryResources r, int e, int limit, String pkg, String type, String[] keys, byte[] config) {
      int eflags = r.u16(e + 2);
      int key, parent = 0;
      BinaryResources.Value value = null;
      Map<Integer, BinaryResources.Value> bag = Map.of();
      if ((eflags & COMPACT) != 0) {
        // The low 16 bits of a compact scalar hold the key index.
        // The upper flags byte holds the type. No Res_value follows.
        if ((eflags & COMPLEX) != 0) throw new IllegalArgumentException("Compact ARSC bag");
        key = r.u16(e);
        value = get(eflags >>> 8, r.i32(e + 4));
      } else {
        int size = r.u16(e);
        if (size < 8 || size > limit - e)
          throw new IllegalArgumentException("Invalid ARSC entry");
        key = r.i32(e + 4);
        if ((eflags & COMPLEX) != 0) {
          if (size < 16) throw new IllegalArgumentException("Invalid ARSC bag");
          parent = r.i32(e + 8);
          int maps = r.i32(e + 12);
          if (maps < 0 || maps > (limit - e - size) / 12)
            throw new IllegalArgumentException("Invalid ARSC bag");
          var items = HashMap.<Integer, BinaryResources.Value>newHashMap(maps);
          for (int m = 0; m < maps; m++) {
            int at = e + size + 12 * m;
            items.put(r.i32(at), read(r, at + 4));
          }
          bag = Map.copyOf(items);
        } else {
          if (limit - e - size < 8) throw new IllegalArgumentException("Missing ARSC value");
          value = read(r, e + size);
        }
      }
      return new Entry(pkg, type, BinaryResources.string(keys, key), value, parent, bag, config);
    }
    private BinaryResources.Value read(BinaryResources r, int p) {
      return get(r.u8(p + 3), r.i32(p + 4));
    }
    private BinaryResources.Value get(int type, int data) {
      if (packaged && (type == 1 || type == 7)) data = SystemAssets.packagedId(data);
      if (type != 3) return new BinaryResources.Value(type, data, null);
      String s = BinaryResources.string(strings, data);
      if (data == -1) return new BinaryResources.Value(type, data, s);
      if (text[data] == null) text[data] = new BinaryResources.Value(type, data, s);
      return text[data];
    }
  }
  private static int u16(byte[] c, int n) {
    return n + 1 < c.length ? (c[n] & 255) | ((c[n + 1] & 255) << 8) : 0;
  }
  private volatile List<String> localeTags;
  public List<String> localeTags() {
    List<String> result = localeTags;
    if (result == null) localeTags = result = ResourceLocales.tags(all);
    return result;
  }

  private static int u8(byte[] c, int n) {
    return n < c.length ? c[n] & 255 : 0;
  }
  private static long deviceScore(byte[] c, Configuration config) {
    // Remaining fields order locale, carrier and layout direction
    // above the size, display and version qualifiers.
    long score = 0;
    if (u16(c, 8) != 0) {
      int rank = ResourceLocales.rank(c, config);
      if (rank == ResourceLocales.NO_MATCH) return Long.MIN_VALUE;
      score += (long) rank << 41;
    }
    int mcc = u16(c, 4), mnc = u16(c, 6);
    if (mcc != 0) {
      if (mcc != config.mcc) return Long.MIN_VALUE;
      score += 1L << 62;
    }
    if (mnc != 0) {
      if (mnc != config.mnc) return Long.MIN_VALUE;
      score += 1L << 61;
    }
    int direction = u8(c, 28) & Configuration.SCREENLAYOUT_LAYOUTDIR_MASK;
    if (direction != 0) {
      if (direction != (config.screenLayout & Configuration.SCREENLAYOUT_LAYOUTDIR_MASK))
        return Long.MIN_VALUE;
      score += 1L << 40;
    }
    return score;
  }
  private List<Entry> variants(int id) {
    if (!palette) return local(id);
    List<Entry> color = colorVariants(id);
    return color != null ? color : SystemAssets.packaged().local(id);
  }
  public Entry entry(int id, Configuration c, DisplayMetrics d) {
    if (palette) return framework(id, c, d);
    TypeIndex type = type(id);
    int index = id & 0xffff;
    if (type != null && index < type.fixed.length) {
      Entry fixed = type.fixed[index];
      if (fixed != null) return fixed;
      var options = type.entries[index];
      if (options != null) return qualified(id, options, c, d);
    }
    return qualified(id, entries.get(id), c, d);
  }
  private Entry framework(int id, Configuration c, DisplayMetrics d) {
    var colors = colorVariants(id);
    if (colors == null) return SystemAssets.packaged().entry(id, c, d);
    // Generated palette entries have just one optional qualifier.
    boolean dark = colors.size() > 1
        && (c.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
    return colors.get(dark ? 1 : 0);
  }

  // A system string can have more than a hundred translations. A small,
  // bounded cache covers the active UI without indexing every resource.
  private Entry qualified(int id, Variants variants, Configuration c, DisplayMetrics d) {
    if (variants == null)
      throw new android.content.res.Resources.NotFoundException(
          "Resource 0x" + Integer.toHexString(id));
    int n = variants.size();
    if (n == 2 && variants.dayNight)
      return variants.get((c.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES ? 1 : 0);
    if (n < CACHE_THRESHOLD) {
      if (variants.qualifiers == Variants.DISPLAY) return variants.byDisplay(id, c, d.densityDpi);
      boolean device = variants.qualifiers == Variants.GENERAL;
      if (n == 1) {
        Entry only = variants.get(0);
        if (screenScore(only.config, c) == Long.MIN_VALUE
            || displayScore(only.config, c, d.densityDpi) == Long.MIN_VALUE
            || device && deviceScore(only.config, c) == Long.MIN_VALUE) throw noMatch(id);
        return only;
      }
      return select(id, variants, c, d, device);
    }
    int slot = id & (CACHE_SIZE - 1);
    int density = d.densityDpi, sdk = android.os.Build.VERSION.SDK_INT;
    Selection first = recent.get(slot);
    if (first != null) {
      if (first.matches(variants, c, density, sdk)) return first.entry;
      // Activity and application themes can alternate on every lookup.
      Selection second = recent.get(slot + CACHE_SIZE);
      if (second != null && second.matches(variants, c, density, sdk)) return second.entry;
    }
    Configuration snapshot = new Configuration(c);
    Entry result = switch (variants.qualifiers) {
      case Variants.DISPLAY -> variants.byDisplay(id, snapshot, density);
      case Variants.SCREEN -> select(id, variants, snapshot, d, false);
      default -> select(id, ResourceLanguage.candidates(variants, snapshot.getLocales()), snapshot, d, true);
    };
    if (density == d.densityDpi && sdk == android.os.Build.VERSION.SDK_INT) {
      if (first != null) recent.set(slot + CACHE_SIZE, first);
      recent.set(slot, new Selection(variants, snapshot, density, sdk, result));
    }
    return result;
  }
  private static final int CACHE_SIZE = 128, CACHE_THRESHOLD = 8;
  private record Selection(List<Entry> variants, Configuration config, int density, int sdk, Entry entry) {
    boolean matches(List<Entry> options, Configuration c, int dpi, int version) {
      // Match every input used by screen, display, device and locale
      // ranking. Keyboard and font changes don't affect these choices.
      return variants == options && density == dpi && sdk == version
          && config.uiMode == c.uiMode && config.orientation == c.orientation
          && config.screenLayout == c.screenLayout && config.screenWidthDp == c.screenWidthDp
          && config.screenHeightDp == c.screenHeightDp
          && config.smallestScreenWidthDp == c.smallestScreenWidthDp
          && config.mcc == c.mcc && config.mnc == c.mnc
          && config.getLocales().equals(c.getLocales());
    }
  }
  private java.util.concurrent.atomic.AtomicReferenceArray<Selection> recent;

  private static Entry select(int id, List<Entry> variants, Configuration config, DisplayMetrics metrics,
                              boolean checkDevice) {
    Entry best = null;
    long bestDevice = Long.MIN_VALUE, bestScreen = -1, bestDisplay = -1;
    for (int i = 0, n = variants.size(); i < n; ++i) {
      Entry e = variants.get(i);
      byte[] c = e.config;
      long display, screen = 0, rank = 0;
      if (c.length == 0) {
        display = densityScore(0, metrics.densityDpi);
      } else {
        display = displayScore(c, config, metrics.densityDpi);
        if (display == Long.MIN_VALUE) continue;
        screen = screenScore(c, config);
        if (screen == Long.MIN_VALUE) continue;
        if (checkDevice) rank = deviceScore(c, config);
        if (rank == Long.MIN_VALUE) continue;
      }
      // A translation may have negative priority yet still be the only match.
      if (rank < bestDevice) continue;
      if (rank == bestDevice && (screen < bestScreen || screen == bestScreen && display <= bestDisplay))
        continue;
      bestDevice = rank;
      bestScreen = screen;
      bestDisplay = display;
      best = e;
    }
    if (best == null) throw noMatch(id);
    return best;
  }
  private static android.content.res.Resources.NotFoundException noMatch(int id) {
    return new android.content.res.Resources.NotFoundException(
        "No matching configuration for 0x" + Integer.toHexString(id));
  }
  private static long screenScore(byte[] c, Configuration config) {
    int sw = u16(c, 30), w = u16(c, 32), h = u16(c, 34);
    if (sw > config.smallestScreenWidthDp || w > config.screenWidthDp || h > config.screenHeightDp)
      return Long.MIN_VALUE;
    // The two round bits in screenLayout2 map to bits 8 and 9 of
    // Configuration.screenLayout. An unspecified shape is a fallback.
    int round = u8(c, 48) & 3;
    if (round != 0 && (round << 8) != (config.screenLayout & Configuration.SCREENLAYOUT_ROUND_MASK))
      return Long.MIN_VALUE;
    // Compare smallest width first. For fitting rectangles, the larger
    // width + height leaves less slack. That sum needs 17 bits. Shape
    // breaks a size tie before orientation, UI mode, density and SDK.
    return ((long) sw << 18) + ((w + h) << 1) + (round == 0 ? 0 : 1);
  }
  private static long displayScore(byte[] c, Configuration config, int dpi) {
    int sdk = u16(c, 24);
    if (sdk > android.os.Build.VERSION.SDK_INT) return Long.MIN_VALUE;
    int orientation = u8(c, 12);
    if (orientation != 0 && orientation != config.orientation) return Long.MIN_VALUE;
    // The device type and night mode share a byte but are independent
    // qualifiers. A watch-only anydpi image must not displace a phone PNG.
    int ui = u8(c, 29);
    int type = ui & Configuration.UI_MODE_TYPE_MASK;
    if (type != 0 && type != (config.uiMode & Configuration.UI_MODE_TYPE_MASK))
      return Long.MIN_VALUE;
    int night = ui & Configuration.UI_MODE_NIGHT_MASK;
    if (night != 0 && night != (config.uiMode & Configuration.UI_MODE_NIGHT_MASK))
      return Long.MIN_VALUE;
    long score = sdk;
    if (orientation != 0)
      score += 1L << 36;
    if (type != 0)
      score += 1L << 35;
    if (night != 0)
      score += 1L << 34;
    return score + densityScore(u16(c, 14), dpi);
  }

  private static long densityScore(int density, int target) {
    if (density == 65534) return 1L << 33;
    if (density == 0) density = DisplayMetrics.DENSITY_DEFAULT;
    // Reserve the low 16 bits for the SDK. A version qualifier may
    // break a density tie, but must not outrank a better match.
    return (long) Math.max(0, 10000 - Math.abs(density - target)) << 16;
  }
  public BinaryResources.Value resolve(int id, Configuration c, DisplayMetrics d) {
    Set<Integer> seen = null;
    for (;;) {
      BinaryResources.Value v = entry(id, c, d).value;
      if (v == null)
        throw new android.content.res.Resources.NotFoundException("Resource is a bag");
      if (v.type() != 1)
        return v;
      if (v.data() == 0)
        return new BinaryResources.Value(0, 0, null);
      if (seen == null) seen = new HashSet<>();
      if (!seen.add(id)) throw new IllegalArgumentException("Cyclic resource reference");
      id = v.data();
    }
  }
  // ActivityInfo's Java mask uses a different ordering from ResTable_config.
  private static final int[] CONFIG_BITS = {2, 1, 4, 8, 0x10, 0x20, 0x40, 0x80,
      0x800, 0x1000, 0x200, 0x2000, 0x100, 0x4000, 0x10000, 0x20000};
  public int changingConfigurations(int id) {
    if (palette) return paletteMask(id);
    TypeIndex type = type(id);
    int[] masks = type == null ? otherMasks.get(id >>> 16) : type.masks;
    int index = id & 0xffff;
    return masks == null || index >= masks.length ? 0 : masks[index];
  }
  private int paletteMask(int id) {
    var colors = colorVariants(id);
    if (colors != null) return colors.size() == 1 ? 0 : android.content.pm.ActivityInfo.CONFIG_UI_MODE;
    int original = id & ~0x8000;
    return SystemAssets.packaged().changingConfigurations(SystemAssets.packagedId(original) == id ? original : id);
  }
  private static int javaMask(int flags) {
    int result = 0;
    for (int i = 0; i < CONFIG_BITS.length; ++i)
      if ((flags & CONFIG_BITS[i]) != 0) result |= 1 << i;
    return result;
  }
  public BinaryResources.Value nonConfigurationValue(int id) {
    var variants = variants(id);
    if (variants == null) throw new android.content.res.Resources.NotFoundException("Manifest resource");
    // Manifest data attributes cannot vary with device configuration (AOSP
    // TypedArray.getNonConfigurationString with allowedChangingConfigs=0).
    // Older and synthesized tables can omit type specs. Check the actual qualifiers.
    for (var entry : variants) for (int i = 4; i < entry.config.length; i++)
      if (entry.config[i] != 0) throw new IllegalArgumentException("Configuration-dependent manifest resource");
    var value = variants.get(0).value;
    if (value == null) throw new IllegalArgumentException("Manifest resource is a bag");
    return value;
  }
  public int identifier(String name, String type, String pkg) {
    int value = find(name, type, pkg);
    if (value == 0 && palette) return SystemAssets.packaged().find(name, type, pkg);
    return value;
  }
  private int find(String name, String type, String pkg) {
    // With neither default the caller must supply the complete name.
    if (pkg == null && type == null) return names.getOrDefault(name, 0);
    int colon = name.indexOf(':');
    if (colon >= 0) {
      Integer exact = names.get(name);
      if (exact != null) return exact;
      if (name.indexOf('/') >= 0) return 0;
      pkg = name.substring(0, colon);
      name = name.substring(colon + 1);
    }
    var group = packages.get(pkg);
    if (group == null) return 0;
    var keys = name.indexOf('/') >= 0 ? group.typed : group.types.get(type);
    return keys == null ? 0 : keys.getOrDefault(name, 0);
  }
}
