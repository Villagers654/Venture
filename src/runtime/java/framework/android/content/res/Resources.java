package android.content.res;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.DrawableInflater;
import android.util.*;
import com.venture.runtime.*;
import com.venture.runtime.BinaryResources.Value;
import com.venture.runtime.ResourceXmlParser.AnimationTags;
import java.io.*;
import java.util.*;
import java.util.concurrent.atomic.AtomicReferenceArray;

public class Resources {
  public static class NotFoundException extends RuntimeException {
    public NotFoundException() {}
    public NotFoundException(String m) {
      super(m);
    }
  }
  private final AssetManager assets;
  private final DisplayMetrics metrics;
  private final Configuration configuration;
  private final ResourceTable table;
  public Resources(AssetManager a, DisplayMetrics m, Configuration c) {
    c = chooseLocales(a, m, c);
    assets = a;
    metrics = new DisplayMetrics();
    if (m != null) metrics.setTo(m);
    configuration = c != null ? new Configuration(c) : DeviceConfiguration.create(metrics);
    if (configuration.fontScale <= 0) configuration.fontScale = 1;
    if (configuration.getLocales().isEmpty()) configuration.setLocales(android.os.LocaleList.getDefault());
    if (configuration.densityDpi <= 0) configuration.densityDpi = metrics.densityDpi;
    metrics.densityDpi = configuration.densityDpi;
    metrics.density = metrics.densityDpi / (float) DisplayMetrics.DENSITY_DEFAULT;
    metrics.scaledDensity = metrics.density * configuration.fontScale;
    table = a != null && a.table != null ? a.table : getSystem().table;
  }
  private static final class Defaults {
    static final Resources INSTANCE = new Resources(new AssetManager(new ResourceTable(null)), null, null);
  }
  public static Resources getSystem() {
    // A framework color can be requested before application startup.
    var runtime = RuntimeEnvironment.current();
    return runtime == null ? Defaults.INSTANCE : runtime.resources;
  }
  public AssetManager getAssets() {
    return assets;
  }
  public DisplayMetrics getDisplayMetrics() {
    return metrics;
  }
  public Configuration getConfiguration() {
    return configuration;
  }
  private static Configuration chooseLocales(AssetManager a, DisplayMetrics m, Configuration c) {
    if (a == null) return c;
    var requested = c == null || c.getLocales().isEmpty()
        ? android.os.LocaleList.getDefault() : c.getLocales();
    var adjusted = a.adjustLocales(requested);
    if (adjusted == requested) return c;
    Configuration copy = c == null ? DeviceConfiguration.create(m != null ? m : new DisplayMetrics())
        : new Configuration(c);
    copy.setLocales(adjusted);
    return copy;
  }

  // Resource entries are immutable once parsed. The lookup cache includes
  // both configuration and density, so a context needs only its own settings.
  private Resources(Resources parent, Configuration override) {
    assets = parent.assets;
    table = parent.table;
    metrics = new DisplayMetrics();
    metrics.setTo(parent.metrics);
    configuration = new Configuration(parent.configuration);
    updateConfiguration(override, null);
  }
  public Resources ventureOverride(Configuration override) {
    return new Resources(this, Objects.requireNonNull(override));
  }
  public void updateConfiguration(Configuration c, DisplayMetrics d) {
    if (d != null) metrics.setTo(d);
    if (c != null) {
      configuration.updateFrom(c);
      if (assets != null && !c.getLocales().isEmpty()) {
        var locales = configuration.getLocales();
        var adjusted = assets.adjustLocales(locales);
        if (locales != adjusted) configuration.setLocales(adjusted);
      }
    }
    if (c != null && c.densityDpi > 0) {
      metrics.densityDpi = c.densityDpi;
      metrics.density = c.densityDpi / (float) DisplayMetrics.DENSITY_DEFAULT;
    } else if (d != null && d.densityDpi > 0) {
      configuration.densityDpi = d.densityDpi;
    }
    if (d != null || c != null && (c.densityDpi > 0 || c.fontScale > 0))
      metrics.scaledDensity = metrics.density * (configuration.fontScale > 0 ? configuration.fontScale : 1f);
  }
  private ResourceTable tableFor(int id) {
    return (id >>> 24) == 1 ? SystemAssets.table() : table;
  }
  // Keep the selected entry's density through alias resolution. Looking
  // up the file a second time could pick a different configuration.
  private record Resolved(int requested, int id, BinaryResources.Value value, int density) {
    Resolved(int requested, int id, ResourceTable.Entry entry) {
      this(requested, id, entry.value(), Resources.density(entry.config()));
    }
  }
  private static int density(byte[] config) {
    // Compact tables share an empty configuration for unqualified entries.
    return config.length < 16 ? 0 : (config[14] & 255) | (config[15] & 255) << 8;
  }
  private Resolved scalar(int id) {
    return scalar(id, tableFor(id).entry(id, configuration, metrics));
  }
  private Resolved scalar(int id, ResourceTable.Entry entry) {
    int requested = id;
    Set<Integer> seen = null;
    for (;;) {
      BinaryResources.Value value = entry.value();
      if (value == null)
        throw new NotFoundException("Bag requested as scalar");
      if (value.type() != TypedValue.TYPE_REFERENCE)
        return new Resolved(requested, id, entry);
      if (value.data() == 0)
        return new Resolved(requested, id, new BinaryResources.Value(0, 0, null), 0);
      if (value.data() == requested || value.data() == id)
        throw new NotFoundException("Cyclic resource reference");
      // The requested ID itself covers a one-hop alias.
      if (id != requested) {
        if (seen == null) seen = new HashSet<>();
        if (!seen.add(id)) throw new NotFoundException("Cyclic resource reference");
      }
      id = value.data(); // References may cross application / Android package tables.
      entry = tableFor(id).entry(id, configuration, metrics);
    }
  }
  BinaryResources.Value value(int id) {
    return scalar(id).value;
  }
  public String getString(int id) {
    return getText(id).toString();
  }
  public String getString(int id, Object... args) {
    return String.format(configuration.locale, getString(id), args);
  }
  public CharSequence getText(int id) {
    BinaryResources.Value v = value(id);
    if (v.type() != 3)
      throw new NotFoundException("Not a string");
    return v.text();
  }
  public CharSequence getText(int id, CharSequence fallback) {
    try {
      return getText(id);
    } catch (NotFoundException e) {
      return fallback;
    }
  }
  public boolean getBoolean(int id) {
    return value(id).data() != 0;
  }
  public int getInteger(int id) {
    return value(id).data();
  }
  public int getColor(int id) { return getColor(id, null); }
  public int getColor(int id, Theme theme) {
    Resolved result = scalar(id);
    if (result.value.type() == TypedValue.TYPE_STRING)
      return colorList(result, theme, null).getDefaultColor();
    return colorInt(result, theme);
  }
  public ColorStateList getColorStateList(int id) { return getColorStateList(id, null); }
  public ColorStateList getColorStateList(int id, Theme theme) {
    return colorList(scalar(id), theme, null);
  }
  private int colorInt(Resolved result, Theme theme) {
    int type = result.value.type();
    if (type < TypedValue.TYPE_INT_DEC || type > TypedValue.TYPE_LAST_COLOR_INT)
      throw new NotFoundException("Not a color");
    return themedColor(result.id, result.value.data(), theme);
  }
  int themedColor(int id, int color, Theme theme) {
    if (theme != null && id >= android.R.color.system_surface_disabled
        && id <= android.R.color.system_outline_disabled) {
      TypedValue alpha = new TypedValue();
      if (theme.resolveAttribute(android.R.attr.disabledAlpha, alpha, true)
          && alpha.type == TypedValue.TYPE_FLOAT) return ColorStateList.modulate(color, alpha.getFloat());
    }
    return color;
  }
  private ColorStateList colorList(Resolved result, Theme theme, Set<Integer> active) {
    if (result.value.type() != TypedValue.TYPE_STRING)
      return ColorStateList.valueOf(colorInt(result, theme));
    if (!result.value.text().endsWith(".xml")) throw new NotFoundException("Not a color list");
    if (active == null) active = new HashSet<>();
    if (!active.add(result.id)) throw new NotFoundException("Cyclic color list");
    try {
      // Selectors share parsed XML with drawable loads. Resolve colors
      // and state specifications afresh for this theme.
      return ColorStateList.inflate(this, drawing(result).root, theme, active);
    } catch (IOException | IllegalArgumentException e) {
      throw new NotFoundException("Invalid color list " + result.value.text());
    } finally {
      active.remove(result.id);
    }
  }
  int itemColor(int id, Theme theme, Set<Integer> active) {
    return colorList(scalar(id), theme, active).getDefaultColor();
  }
  public float getDimension(int id) {
    return TypedValue.complexToDimension(value(id).data(), metrics);
  }
  public int getDimensionPixelSize(int id) {
    return TypedValue.complexToDimensionPixelSize(value(id).data(), metrics);
  }
  public int getDimensionPixelOffset(int id) {
    return (int) getDimension(id);
  }
  public float getFraction(int id, int base, int parent) {
    TypedValue v = new TypedValue();
    getValue(id, v, true);
    return v.getFraction(base, parent);
  }
  public int getIdentifier(String name, String type, String pkg) {
    // Android accepts decimal IDs even when the table does not define them.
    int numeric = decimalId(name);
    if (numeric >= 0) return numeric;
    boolean system = name.startsWith("android:") || "android".equals(pkg) && name.indexOf(':') < 0;
    return (system ? SystemAssets.table() : table).identifier(name, type, pkg);
  }
  private static int decimalId(String name) {
    if (name.isEmpty() || name.length() > 10) return -1;
    long value = 0;
    for (int i = 0; i < name.length(); i++) {
      int digit = name.charAt(i) - '0';
      if (digit < 0 || digit > 9) return -1;
      value = 10 * value + digit;
    }
    return value <= Integer.MAX_VALUE ? (int) value : -1;
  }
  public String getResourcePackageName(int id) {
    return tableFor(id).entry(id, configuration, metrics).packageName();
  }
  public String getResourceTypeName(int id) {
    return tableFor(id).entry(id, configuration, metrics).type();
  }
  public String getResourceEntryName(int id) {
    return tableFor(id).entry(id, configuration, metrics).name();
  }
  public String getResourceName(int id) {
    var e = tableFor(id).entry(id, configuration, metrics);
    return e.packageName() + ":" + e.type() + "/" + e.name();
  }
  // A density override uses the same asset table and leaves the caller's
  // configuration and all other outstanding resource loads untouched.
  private Resources forDensity(int density) {
    if (density <= 0 || density == metrics.densityDpi) return this;
    var override = new Configuration();
    override.densityDpi = density;
    return new Resources(this, override);
  }
  public void getValueForDensity(int id, int density, TypedValue out, boolean resolve) {
    forDensity(density).getValue(id, out, resolve);
  }
  public void getValue(int id, TypedValue out, boolean resolve) {
    var entry = tableFor(id).entry(id, configuration, metrics);
    var v = entry.value();
    if (resolve && v != null && v.type() == TypedValue.TYPE_REFERENCE) {
      fillValue(scalar(id, entry), out);
    } else {
      fillValue(id, id, v, density(entry.config()), out);
    }
  }
  private void fillValue(Resolved result, TypedValue out) {
    fillValue(result.requested, result.id, result.value, result.density, out);
  }
  private void fillValue(int requested, int id, BinaryResources.Value v, int dpi, TypedValue out) {
    if (v == null)
      throw new NotFoundException("Bag requested as scalar 0x" + Integer.toHexString(requested));
    out.type = v.type();
    out.data = v.data();
    out.sourceResourceId = 0;
    out.changingConfigurations = requested == id ? tableFor(id).changingConfigurations(id)
        : configurations(requested, id);
    out.string = v.text();
    out.resourceId = id;
    out.assetCookie = (id >>> 24) == 1 ? 0 : 1;
    out.density = dpi;
  }
  public InputStream openRawResource(int id) {
    return openRawResource(id, null);
  }
  public InputStream openRawResource(int id, TypedValue out) {
    Resolved result = scalar(id);
    if (out != null) fillValue(result, out);
    return openResourceFile(result);
  }
  private InputStream openResourceFile(Resolved result) {
    String path = fileName(result);
    try {
      return (result.id >>> 24) == 1
          ? new ByteArrayInputStream(SystemAssets.read(path)) : assets.openNonAsset(path);
    } catch (IOException e) {
      throw missingFile(result.requested, path, e);
    }
  }
  public AssetFileDescriptor openRawResourceFd(int id) throws NotFoundException {
    Resolved result = scalar(id);
    String path = fileName(result);
    // SystemAssets has only the unpacked bytes, with no stored file range.
    if ((result.id >>> 24) == 1) throw new NotFoundException("No file descriptor for " + path);
    try {
      return assets.openNonAssetFd(path);
    } catch (IOException e) {
      throw missingFile(id, path, e);
    }
  }
  private static String fileName(Resolved result) {
    if (result.value.type() != TypedValue.TYPE_STRING || result.value.text() == null)
      throw new NotFoundException("Not a resource file 0x" + Integer.toHexString(result.requested));
    return result.value.text();
  }
  private static NotFoundException missingFile(int id, String path, IOException cause) {
    var error = new NotFoundException("File " + path + " from resource ID #0x" + Integer.toHexString(id));
    error.initCause(cause);
    return error;
  }
  public String[] getStringArray(int id) {
    return bag(id, new HashSet<>())
        .values()
        .stream()
        .map(v -> v.type() == 1 ? getString(v.data()) : v.text())
        .toArray(String[] ::new);
  }
  public CharSequence[] getTextArray(int id) {
    return getStringArray(id);
  }
  public int[] getIntArray(int id) {
    return bag(id, new HashSet<>())
        .values()
        .stream()
        .mapToInt(v -> v.type() == 1 ? getInteger(v.data()) : v.data())
        .toArray();
  }
  Map<Integer, BinaryResources.Value> bag(int id, Set<Integer> seen) {
    if (!seen.add(id))
      throw new NotFoundException("Cyclic style parent");
    ResourceTable.Entry e = tableFor(id).entry(id, configuration, metrics);
    Map<Integer, BinaryResources.Value> out = new TreeMap<>();
    if (e.parent() != 0)
      out.putAll(bag(e.parent(), seen));
    out.putAll(e.bag());
    return out;
  }
  // A slot owns at most one XML tree and two resolved variants. Overwriting
  // the slot drops both, including any theme data used by that artwork.
  private record Drawing(Value source, BinaryResources.Node root, Artwork art) {}
  private static final class Artwork {
    volatile Template last, previous;

    Drawable copy(Resources res, Theme theme) {
      Template a = last;
      if (a != null && a.matches(res, theme)) return a.state.newDrawable(res);
      Template b = previous;
      return b != null && b.matches(res, theme) ? b.state.newDrawable(res) : null;
    }

    static Artwork forRoot(BinaryResources.Node node) {
      // Only keep properties that the corresponding ConstantState restores.
      // Containers, editable XML placeholders and live bitmaps are not templates.
      var attrs = node.attributes;
      return switch (node.name) {
        case "vector" -> attrs.containsKey("visible") || attrs.containsKey("level")
            || attrs.containsKey("dither") ? null : new Artwork();
        case "animated-vector" -> attrs.size() == 1 && attrs.containsKey("drawable") ? new Artwork() : null;
        default -> null;
      };
    }
  }
  private record Template(Theme.State theme, Configuration config, DisplayMetrics display,
                          int sdk, Drawable.ConstantState state) {
    boolean matches(Resources res, Theme t) {
      DisplayMetrics d = res.metrics;
      return theme == (t == null ? null : t.state) && sdk == android.os.Build.VERSION.SDK_INT
          && display.densityDpi == d.densityDpi && display.density == d.density
          && display.scaledDensity == d.scaledDensity && display.xdpi == d.xdpi && display.ydpi == d.ydpi
          && display.widthPixels == d.widthPixels && display.heightPixels == d.heightPixels
          && config.equals(res.configuration);
    }
  }
  private static final int DRAWING_SLOTS = 32;
  private volatile AtomicReferenceArray<Drawing> drawings;

  private Drawing drawing(Resolved result) throws IOException {
    boolean cacheable = getClass() == Resources.class && (assets == null || assets.getClass() == AssetManager.class);
    // Fold the next five bits into the slot. Neighbouring icons still spread
    // out and common ID strides no longer all evict the same entry.
    int index = (result.id ^ (result.id >>> 5)) & (DRAWING_SLOTS - 1);
    var cache = drawings;
    if (cacheable && cache != null) {
      Drawing saved = cache.get(index);
      // The immutable table value identifies a particular configuration.
      if (saved != null && saved.source == result.value) return saved;
    }
    byte[] data;
    try (var input = openRawResource(result.id)) {
      data = input.readAllBytes();
    }
    var root = BinaryResources.xml(data);
    if (cacheable && data.length <= 8192) {
      if (cache == null) {
        synchronized (this) {
          if (drawings == null) drawings = new AtomicReferenceArray<>(DRAWING_SLOTS);
          cache = drawings;
        }
      }
      var parsed = new Drawing(result.value, root, Artwork.forRoot(root));
      cache.set(index, parsed);
      return parsed;
    }
    return new Drawing(result.value, root, null);
  }
  public Drawable getDrawableForDensity(int id, int density) {
    return getDrawableForDensity(id, density, null);
  }
  public Drawable getDrawableForDensity(int id, int density, Theme theme) {
    return forDensity(density).getDrawable(id, theme);
  }
  public android.graphics.drawable.Drawable getDrawable(int id) {
    return getDrawable(id, null);
  }
  public android.graphics.drawable.Drawable getDrawable(int id, Theme theme) {
    return drawable(id, theme, null);
  }
  private android.graphics.drawable.Drawable drawable(int id, Theme theme, Set<Integer> active) {
    Resolved result = scalar(id);
    BinaryResources.Value v = result.value;
    if (v.type() >= 28 && v.type() <= 31)
      return new android.graphics.drawable.ColorDrawable(colorInt(result, theme));
    if (v.type() != 3)
      throw new NotFoundException("Not a drawable");
    try {
      if (v.text().endsWith(".xml")) {
        if (active != null && !active.add(result.id)) throw new NotFoundException("Cyclic drawable " + v.text());
        try {
          return inflate(drawing(result), result.id, theme, active);
        } catch (IllegalArgumentException e) {
          NotFoundException failure = new NotFoundException("Invalid drawable " + v.text());
          failure.initCause(e);
          throw failure;
        } finally {
          if (active != null) active.remove(result.id);
        }
      }
      android.graphics.Bitmap bitmap;
      if (getClass() == Resources.class && (result.id >>> 24) == 1) {
        bitmap = android.graphics.BitmapFactory.ventureSystemImage(v.text());
      } else {
        try (var in = openRawResource(id)) {
          bitmap = android.graphics.BitmapFactory.decodeStream(in);
        }
      }
      if (bitmap == null) throw new NotFoundException("Unsupported image " + v.text());
      int dpi = result.density;
      bitmap.setDensity(dpi == TypedValue.DENSITY_NONE ? 0 : dpi == 0 ? DisplayMetrics.DENSITY_DEFAULT : dpi);
      byte[] grid = bitmap.getNinePatchChunk();
      if (grid != null) {
        return new android.graphics.drawable.NinePatchDrawable(this, bitmap, grid, null, v.text());
      }
      return new android.graphics.drawable.BitmapDrawable(this, bitmap);
    } catch (IOException e) {
      throw new NotFoundException(e.toString());
    }
  }
  private Drawable inflate(Drawing xml, int id, Theme theme, Set<Integer> active) {
    Artwork art = theme == null || theme.getResources() == this ? xml.art : null;
    if (art != null) {
      Drawable cached = art.copy(this, theme);
      if (cached != null) return cached;
    }
    // A top-level cache hit needs no set of active XML references.
    Set<Integer> path = active == null ? new HashSet<>() : active;
    if (active == null) path.add(id);
    if (art == null)
      return DrawableInflater.inflateCompiled(this, theme, xml.root, child -> drawable(child, theme, path));

    // Theme styles are immutable snapshots. Capture the selection inputs
    // before resolving nested color, vector and animator references.
    Theme.State styles = theme == null ? null : theme.state;
    int sdk = android.os.Build.VERSION.SDK_INT;
    var config = new Configuration(configuration);
    var display = new DisplayMetrics();
    display.setTo(metrics);
    Drawable d = DrawableInflater.inflateCompiled(this, theme, xml.root, child -> drawable(child, theme, path));
    var next = new Template(styles, config, display, sdk, DrawableInflater.snapshotCompiled(d, xml.root));
    if (next.state != null && next.matches(this, theme)) {
      art.previous = art.last;
      art.last = next;
    }
    return d;
  }
  private record Face(String path, int index, int weight, boolean italic) {}
  private record LoadedFace(Face key, Typeface typeface) {}
  private volatile AtomicReferenceArray<LoadedFace> fonts;

  public Typeface getFont(int id) {
    var value = new TypedValue();
    getValue(id, value, true);
    if (!fontFile(value)) throw new NotFoundException("Not a font " + id);
    int index = 0, weight = 400;
    boolean italic = false;
    if (value.string.toString().endsWith(".xml")) {
      // Prefer a regular upright face. Only packaged font entries name
      // files in this resource table.
      int best = Integer.MAX_VALUE, chosen = 0;
      try (var xml = getXml(value.resourceId)) {
        if (xml.nextTag() != xml.START_TAG || !"font-family".equals(xml.getName()))
          throw new NotFoundException("Invalid font family " + id);
        while (xml.next() != xml.END_DOCUMENT) {
          if (xml.getEventType() != xml.START_TAG || xml.getDepth() != 2 || !"font".equals(xml.getName()))
            continue;
          String ns = "http://schemas.android.com/apk/res/android";
          int file = xml.getAttributeResourceValue(ns, "font", 0);
          int w = xml.getAttributeIntValue(ns, "fontWeight", 400);
          boolean slanted = xml.getAttributeIntValue(ns, "fontStyle", 0) == 1;
          if (file == 0 || w < 1 || w > 1000) continue;
          int score = Math.abs(w - 400) / 100 + (slanted ? 2 : 0);
          if (score < best) {
            best = score;
            chosen = file;
            weight = w;
            italic = slanted;
            index = xml.getAttributeIntValue(ns, "ttcIndex", 0);
          }
        }
      } catch (IOException | org.xmlpull.v1.XmlPullParserException | IllegalArgumentException e) {
        throw new NotFoundException("Invalid font family " + id + " " + e.getMessage());
      }
      if (chosen == 0) throw new NotFoundException("No packaged font in " + id);
      getValue(chosen, value, true);
      if (!fontFile(value)) throw new NotFoundException("Not a font " + chosen);
    }
    Face key = new Face(value.string.toString(), index, weight, italic);
    int slot = value.resourceId & 7;
    boolean cacheable = getClass() == Resources.class && assets != null && assets.getClass() == AssetManager.class;
    if (cacheable && fonts != null) {
      LoadedFace face = fonts.get(slot);
      if (face != null && face.key.equals(key)) return face.typeface;
    }
    try (InputStream in = openRawResource(value.resourceId)) {
      Typeface face = Typeface.ventureFont(in, key.path, index, weight, italic);
      if (cacheable) {
        synchronized (this) {
          if (fonts == null) fonts = new AtomicReferenceArray<>(8);
          fonts.set(slot, new LoadedFace(key, face));
        }
      }
      return face;
    } catch (IOException e) {
      NotFoundException failure = new NotFoundException("Invalid font " + key.path);
      failure.initCause(e);
      throw failure;
    }
  }
  private static boolean fontFile(TypedValue value) {
    return value.type == TypedValue.TYPE_STRING && value.string != null && value.string.toString().startsWith("res/");
  }
  public XmlResourceParser getXml(int id) {
    return parser(id, null);
  }
  public XmlResourceParser getLayout(int id) {
    return getXml(id);
  }
  public XmlResourceParser getAnimation(int id) {
    return parser(id, this);
  }

  // Keep private compiled trees separate from the drawable cache. Every
  // reader gets its own cursor and resolves values in the current configuration.
  private static final int XML_SLOTS = 32;
  private record XmlFile(Value source, ResourceXmlParser.Document document) {}
  // System files always come from the same framework archive. Documents
  // contain only compiled values and never retain a theme or application.
  private static final AtomicReferenceArray<XmlFile> SYSTEM_XML = new AtomicReferenceArray<>(XML_SLOTS);
  private volatile AtomicReferenceArray<XmlFile> documents;

  private boolean customResources() {
    return getClass() != Resources.class || assets != null && assets.getClass() != AssetManager.class;
  }
  private XmlResourceParser parser(int id, Resources animationResources) {
    try {
      if (!customResources()) return document(id, false).parser(animationResources, id);
      try (var input = openRawResource(id)) {
        return new ResourceXmlParser(input.readAllBytes(), animationResources, id);
      }
    } catch (IOException e) {
      throw new NotFoundException(e.toString());
    }
  }
  /** @hide A tag reader for framework animation and interpolator inflation. */
  public AnimationTags ventureAnimation(int id) throws IOException {
    if (customResources()) return new AnimationTags(getAnimation(id));
    return document(id, true).animation(this, id);
  }
  private ResourceXmlParser.Document document(int id, boolean animation) throws IOException {
    Resolved result = scalar(id);
    int slot = (result.id ^ (result.id >>> 5)) & (XML_SLOTS - 1);
    boolean system = (result.id >>> 24) == 1;
    var cache = system ? SYSTEM_XML : documents;
    XmlFile saved = cache == null ? null : cache.get(slot);
    if (saved != null && saved.source == result.value) {
      var doc = saved.document.parsed();
      if (doc != saved.document) cache.compareAndSet(slot, saved, new XmlFile(result.value, doc));
      return doc;
    }

    byte[] data;
    if (system) {
      data = SystemAssets.read(fileName(result));
    } else {
      try (var input = openResourceFile(result)) {
        data = input.readAllBytes();
      }
    }
    // A public parser often consumes its only copy as mutable nodes. Let
    // that parser own the first tree and retain just the bytes until a
    // second reader needs it. Animation tags can share the tree immediately.
    var doc = new ResourceXmlParser.Document(data, animation);
    if (data.length <= 8192 && doc.binary()) {
      if (cache == null) {
        synchronized (this) {
          if (documents == null) documents = new AtomicReferenceArray<>(XML_SLOTS);
          cache = documents;
        }
      }
      cache.set(slot, new XmlFile(result.value, doc));
    }
    return doc;
  }
  public Theme newTheme() {
    return new Theme();
  }
  private static LayoutAttributes attributes(AttributeSet set) {
    if (set instanceof LayoutAttributes layout) return layout;
    if (set instanceof ResourceXmlParser parser && set.getAttributeCount() >= 0) {
      var node = parser.currentElement();
      if (node != null) return new LayoutAttributes(node, parser.sourceId());
    }
    return null;
  }
  // Compiled attributes keep the ID of their XML document even after
  // the parser moves on. A raw stream has no resource ID.
  public static int getAttributeSetSourceResId(AttributeSet set) {
    if (set instanceof LayoutAttributes layout) return layout.sourceId;
    return set instanceof ResourceXmlParser parser ? parser.sourceId() : 0;
  }
  private int configurations(int id, int selected) {
    int mask = changingConfigurations(selected);
    for (int depth = 0; id != selected && depth <= 20; ++depth) {
      mask |= changingConfigurations(id);
      var value = tableFor(id).entry(id, configuration, metrics).value();
      if (value == null || value.type() != TypedValue.TYPE_REFERENCE || value.data() == 0) break;
      id = value.data();
    }
    return mask;
  }
  int changingConfigurations(int id) {
    return id == 0 ? 0 : tableFor(id).changingConfigurations(id);
  }
  // Snapshot a selected resource, including its qualifiers. A style or
  // array is still a reference. A scalar alias exposes its final ID.
  private TypedArray.Cell cell(Value value, int owner, int flags, boolean xml) {
    if (value == null) return null;
    int id = 0, dpi = 0, cookie = xml ? -1 : 0;
    // Android stops following references at a self-reference or after
    // 20 hops, retaining the last available ID for bag and missing values.
    for (int depth = 0; value.type() == TypedValue.TYPE_REFERENCE; ++depth) {
      if (value.data() == 0) {
        value = new Value(TypedValue.TYPE_NULL, TypedValue.DATA_NULL_UNDEFINED, null);
        id = 0;
        break;
      }
      if (id == value.data() || depth > 20) break;
      id = value.data();
      ResourceTable.Entry entry;
      try {
        entry = tableFor(id).entry(id, configuration, metrics);
      } catch (NotFoundException missing) {
        break;
      }
      cookie = (id >>> 24) == 1 ? 0 : 1;
      flags |= changingConfigurations(id);
      dpi = density(entry.config());
      if (entry.value() == null) break;
      value = entry.value();
    }
    return new TypedArray.Cell(value, id, owner, flags, dpi, cookie);
  }
  public TypedArray obtainAttributes(AttributeSet set, int[] ids) {
    LayoutAttributes source = attributes(set);
    var slots = new TypedArray.Slots(ids.length);
    if (source != null) {
      for (int i = 0; i < ids.length; ++i) {
        Value v = source.byId(ids[i]);
        if (v != null && v.type() == TypedValue.TYPE_REFERENCE) slots.set(i, cell(v, 0, 0, true));
        else slots.values[i] = v;
      }
    }
    return new TypedArray(this, slots, null, source);
  }
  // Last-use caches are private to these Resources. Include every input
  // to resource selection, even when callers edit a configuration in place.
  private final class Selection<T> {
    final int id;
    final T value;
    final Configuration config = new Configuration(configuration);
    final int dpi = metrics.densityDpi, sdk = android.os.Build.VERSION.SDK_INT;
    Selection(int id, java.util.function.IntFunction<T> load) {
      this.id = id;
      value = load.apply(id);
    }
    boolean matches(int key) {
      return key == id && dpi == metrics.densityDpi && sdk == android.os.Build.VERSION.SDK_INT
          && config.equals(configuration);
    }
  }
  private volatile Selection<TypedArray.Slots> lastArray;
  public TypedArray obtainTypedArray(int id) {
    var hit = lastArray;
    if (hit == null || !hit.matches(id)) {
      hit = new Selection<>(id, this::array);
      if (hit.value.values.length <= 512) lastArray = hit;
    }
    return new TypedArray(this, hit.value, null, null);
  }
  private TypedArray.Slots array(int id) {
    var values = bag(id, new HashSet<>()).values();
    var slots = new TypedArray.Slots(values.size());
    int i = 0;
    int mask = changingConfigurations(id);
    for (var value : values) slots.set(i++, cell(value, 0, mask, false));
    return slots;
  }

  // Styles use child-first lookups. Arrays still use the sorted bag above.
  // Keep a style's own ID so an inherited value reports its actual owner.
  private record Layer(int id, Map<Integer, Value> fields) {}
  private volatile Selection<List<Layer>> lastStyle;
  private List<Layer> layers(int id) {
    if (id == 0) return List.of();
    var hit = lastStyle;
    if (hit == null || !hit.matches(id)) {
      hit = new Selection<>(id, this::loadLayers);
      lastStyle = hit;
    }
    return hit.value;
  }
  private List<Layer> loadLayers(int id) {
    var layers = new ArrayList<Layer>(4);
    Set<Integer> visited = new HashSet<>();
    while (id != 0) {
      if (!visited.add(id)) throw new NotFoundException("Cyclic style parent");
      var e = tableFor(id).entry(id, configuration, metrics);
      if (e.value() != null && e.value().type() == TypedValue.TYPE_REFERENCE) {
        id = e.value().data();
      } else {
        layers.add(new Layer(id, e.bag()));
        id = e.parent();
      }
    }
    return layers;
  }
  private static boolean defined(Value value) {
    return value != null && (value.type() != TypedValue.TYPE_NULL || value.data() == TypedValue.DATA_NULL_EMPTY);
  }

  // Context wrappers often start with the same base theme. The published
  // snapshot can be shared up to the first overlay.
  private volatile Theme.State baseTheme;

  public final class Theme {
    private record Style(int id, boolean force) {}
    private record Field(int id, Value value, int flags) {}
    // Published tables never change. There are no deletions, so a null
    // slot always ends a search. A style overlay clones the index, sharing
    // all the untouched fields. Reads never box attribute IDs.
    private static final class Fields {
      private Field[] entries;
      private int count;
      Fields() { entries = new Field[16]; }
      Fields(Fields source) {
        entries = source.entries.clone();
        count = source.count;
      }
      private int slot(int id) {
        int mask = entries.length - 1;
        int i = (id * 0x9e3779b9) >>> Integer.numberOfLeadingZeros(mask);
        while (entries[i] != null && entries[i].id != id) i = (i + 1) & mask;
        return i;
      }
      Field get(int id) { return entries[slot(id)]; }
      void put(int id, Value v, int flags, boolean force) {
        int i = slot(id);
        if (entries[i] != null) {
          if (!force && defined(entries[i].value)) return;
        } else {
          if (count >= entries.length * 2 / 3) {
            Field[] old = entries;
            entries = new Field[old.length * 2];
            for (Field field : old)
              if (field != null) entries[slot(field.id)] = field;
            i = slot(id);
          }
          ++count;
        }
        entries[i] = new Field(id, v, flags);
      }
      Field attribute(int id) {
        Field field = get(id);
        if (field == null || field.value.type() != TypedValue.TYPE_ATTRIBUTE) return field;
        int flags = 0;
        for (int left = count; field.value.type() == TypedValue.TYPE_ATTRIBUTE; --left) {
          if (left == 0) throw new NotFoundException("Cyclic attribute");
          flags |= field.flags;
          field = get(field.value.data());
          if (field == null) return null;
        }
        flags |= field.flags;
        return flags == field.flags ? field : new Field(field.id, field.value, flags);
      }
    }
    private record State(Fields values, List<Style> styles, int changing, List<Layer> top) {}
    private static final State EMPTY = new State(new Fields(), List.of(), 0, null);
    private volatile State state = EMPTY;

    // Keep at most 7168 requested IDs across three size classes. A caller
    // may edit and reuse an array, so compare contents, never identity.
    private static final int SHORT = 16, MEDIUM = 128, MAX_IDS = 512;
    private static final int SMALL_SLOTS = 64, MEDIUM_SLOTS = 32, LARGE_SLOTS = 4;
    private record Query(int attr, int def, int[] ids, TypedArray.Slots values) {
      boolean matches(int attr, int def, int[] ids) {
        return this.attr == attr && this.def == def && Arrays.equals(this.ids, ids);
      }
    }
    private Query[] cache;
    private Query recent;
    private Configuration snapshot;
    private int density, sdk;

    private void replace(State next) {
      cache = null;
      recent = null;
      snapshot = null;
      state = next;
    }
    private void prepareCache() {
      int currentSdk = android.os.Build.VERSION.SDK_INT;
      if (cache != null && density == metrics.densityDpi && sdk == currentSdk
          && snapshot.equals(configuration)) return;
      recent = null;
      cache = new Query[SMALL_SLOTS + MEDIUM_SLOTS + LARGE_SLOTS];
      snapshot = new Configuration(configuration);
      density = metrics.densityDpi;
      sdk = currentSdk;
    }
    private int changes(List<Layer> layers) {
      int mask = 0;
      for (Layer layer : layers) mask |= changingConfigurations(layer.id);
      return mask;
    }
    private int merge(Fields target, Style style, List<Layer> layers) {
      int flags = changes(layers);
      for (int i = 0, n = layers.size(); i < n; ++i) {
        Layer layer = layers.get(style.force ? n - i - 1 : i);
        for (var entry : layer.fields.entrySet())
          target.put(entry.getKey(), entry.getValue(), flags, style.force);
      }
      return flags;
    }
    public synchronized void rebase() {
      var next = new Fields();
      int changes = 0;
      List<Layer> top = null;
      for (Style style : state.styles) {
        top = layers(style.id);
        changes |= merge(next, style, top);
      }
      replace(new State(next, state.styles, changes, top));
    }
    public synchronized void applyStyle(int id, boolean force) {
      if (id == 0) return;
      Style style = new Style(id, force);
      List<Layer> top = layers(id);
      if (state.top == top && style.equals(state.styles.getLast())) return;
      boolean first = state.styles.isEmpty();
      if (first) {
        State base = baseTheme;
        if (base == null || base.top != top || !style.equals(base.styles.getFirst())) {
          Fields values = new Fields();
          base = new State(values, List.of(style), merge(values, style, top), top);
          baseTheme = base;
        }
        replace(base);
        return;
      }
      Fields next = new Fields(state.values);
      int changes = state.changing | merge(next, style, top);
      // Android moves a repeated (style, force) pair to the end. Rebase
      // must replay that order without growing the key indefinitely.
      var styles = new ArrayList<>(state.styles);
      styles.remove(style);
      styles.add(style);
      replace(new State(next, List.copyOf(styles), changes, top));
    }
    public synchronized void setTo(Theme other) {
      if (other != this) replace(other.state);
    }
    public Resources getResources() { return Resources.this; }
    public int getChangingConfigurations() { return state.changing; }
    public android.graphics.drawable.Drawable getDrawable(int id) {
      return getResources().getDrawable(id, this);
    }
    @Override public boolean equals(Object obj) {
      return this == obj || obj instanceof Theme other && state.styles.equals(other.state.styles);
    }
    @Override public int hashCode() {
      int hash = 0;
      for (Style style : state.styles)
        hash = 31 * (31 * hash + style.id) + (style.force ? 1 : 0);
      return hash;
    }
    private String styleName(int id) {
      try { return getResourceName(id); }
      catch (NotFoundException missing) { return "0x" + Integer.toHexString(id); }
    }
    @Override public String toString() {
      var styles = state.styles;
      var parents = new StringJoiner(", ", "[", "]");
      var applied = new StringJoiner(", ", "[", "]");
      if (!styles.isEmpty()) {
        int id = styles.getLast().id;
        try {
          for (Layer layer : layers(id))
            parents.add("id=0x" + Integer.toHexString(layer.id) + " " + styleName(layer.id));
        } catch (NotFoundException missing) {
          parents.add(styleName(id));
        }
      }
      for (Style style : styles.reversed())
        applied.add(styleName(style.id)).add(style.force ? "forced" : "not forced");
      return "{InheritanceMap=" + parents + ", Themes=" + applied + "}";
    }
    public void dump(int priority, String tag, String prefix) {
      Log.println(priority, tag, prefix + this);
    }
    public boolean resolveAttribute(int id, TypedValue out, boolean refs) {
      Fields values = state.values;
      if (values.count == 0) return false;
      Field field = values.attribute(id);
      if (field == null || !defined(field.value)) return false;
      Value v = field.value;
      int resource = v.type() == TypedValue.TYPE_REFERENCE ? v.data() : 0;
      if (refs && resource != 0) {
        cell(v, 0, field.flags, false).copyTo(out);
        return true;
      }
      out.type = v.type();
      out.data = v.data();
      out.string = v.text();
      out.resourceId = resource;
      out.sourceResourceId = out.density = out.assetCookie = 0;
      out.changingConfigurations = field.flags;
      return true;
    }
    private record StyleRef(int id, int flags) {}
    private static final StyleRef NONE = new StyleRef(0, 0);
    private StyleRef defaultStyle(int attr, int def) {
      Field field = attr == 0 ? null : state.values.attribute(attr);
      if (field == null) return def == 0 ? NONE : new StyleRef(def, 0);
      if (field.value.type() == TypedValue.TYPE_REFERENCE && field.value.data() != 0) {
        var resolved = cell(field.value, 0, field.flags, false);
        if (resolved.value().type() == TypedValue.TYPE_REFERENCE) {
          try {
            if ("style".equals(getResourceTypeName(resolved.id())))
              return new StyleRef(resolved.id(), resolved.flags());
          } catch (NotFoundException missing) {
            // An unavailable theme style still permits the supplied default.
          }
        }
      }
      return new StyleRef(def, field.flags);
    }
    private StyleRef explicitStyle(int id) {
      if (id == 0) return NONE;
      return switch (getResourceTypeName(id)) {
        case "style" -> new StyleRef(id, 0);
        case "attr" -> defaultStyle(id, 0);
        default -> NONE;
      };
    }
    public int getExplicitStyle(AttributeSet set) {
      int id = set == null ? 0 : set.getStyleAttribute();
      synchronized (this) { return explicitStyle(id).id; }
    }
    public synchronized int[] getAttributeResolutionStack(int attr, int def, int explicit) {
      List<Layer> high = layers(explicit), low = layers(defaultStyle(attr, def).id);
      int[] result = new int[high.size() + low.size()];
      int i = 0;
      for (Layer layer : high) result[i++] = layer.id;
      for (Layer layer : low) result[i++] = layer.id;
      return result;
    }
    public TypedArray obtainStyledAttributes(int[] ids) {
      return obtainStyledAttributes(null, ids, 0, 0);
    }
    public TypedArray obtainStyledAttributes(int style, int[] ids) {
      return obtainStyledAttributes(null, ids, 0, style);
    }
    public TypedArray obtainStyledAttributes(AttributeSet set, int[] ids, int attr, int def) {
      if (set == null && def == 0 && state.values.count == 0)
        return new TypedArray(Resources.this, TypedArray.Slots.empty(ids.length), this, null);
      LayoutAttributes source = attributes(set);
      int explicit = set == null ? 0 : set.getStyleAttribute();
      TypedArray.Slots values;
      synchronized (this) {
        values = source == null && explicit == 0 && ids.length <= MAX_IDS
            ? lookup(ids, attr, def) : resolve(source, ids, attr, def, explicit);
      }
      return new TypedArray(Resources.this, values, this, source);
    }
    private TypedArray.Slots lookup(int[] ids, int attr, int def) {
      prepareCache();
      Query last = recent;
      if (last != null && last.matches(attr, def, ids)) return last.values;
      int n = ids.length, hash = attr + 3 * def + 2 * n;
      // Sample both ends, giving consecutive resource
      // IDs an odd stride across the power-of-two table.
      if (n != 0) hash += ids[0] + 2 * ids[n - 1];
      hash ^= hash >>> 16;
      int index = n <= SHORT ? hash & (SMALL_SLOTS - 1)
          : n <= MEDIUM ? SMALL_SLOTS + (hash & (MEDIUM_SLOTS - 1))
          : SMALL_SLOTS + MEDIUM_SLOTS + (hash & (LARGE_SLOTS - 1));
      Query hit = cache[index];
      if (hit != null && hit.matches(attr, def, ids)) {
        recent = hit;
        return hit.values;
      }
      return lookupOther(ids, attr, def, index, hit);
    }
    private TypedArray.Slots lookupOther(int[] ids, int attr, int def, int index, Query hit) {
      // A few offsets keep related view styles from evicting one
      // another without growing the table or searching the whole set.
      if (hit != null) {
        for (int i = 1; i < 4; i++) {
          int alternate = index ^ i;
          Query other = cache[alternate];
          if (other == null) {
            index = alternate;
            break;
          }
          if (other.matches(attr, def, ids)) {
            recent = other;
            return other.values;
          }
        }
      }
      int[] key = ids.clone();
      TypedArray.Slots slots = resolve(null, key, attr, def, 0);
      recent = new Query(attr, def, key, slots);
      cache[index] = recent;
      return slots;
    }
    private TypedArray.Slots resolve(LayoutAttributes source, int[] ids, int attr, int def, int explicit) {
      StyleRef xmlStyle = explicitStyle(explicit), fallback = defaultStyle(attr, def);
      List<Layer> high = layers(xmlStyle.id), low = layers(fallback.id);
      int highFlags = changes(high) | xmlStyle.flags, lowFlags = changes(low) | fallback.flags;
      Fields values = state.values;
      TypedArray.Slots slots = new TypedArray.Slots(ids.length);
      for (int i = 0; i < ids.length; ++i) {
        int key = ids[i], owner = 0;
        Value value = source == null ? null : source.byId(key);
        boolean xml = defined(value);
        int flags = 0;
        if (xml) owner = source.sourceId;
        else {
          // Explicit style, then default style, then theme. An explicit
          // @empty or @null ends the search even when no scalar is returned.
          for (int j = 0; j < high.size() + low.size(); ++j) {
            Layer layer = j < high.size() ? high.get(j) : low.get(j - high.size());
            value = layer.fields.get(key);
            if (defined(value)) {
              owner = layer.id;
              flags = j < high.size() ? highFlags : lowFlags;
              break;
            }
          }
          if (!defined(value)) {
            Field field = values.attribute(key);
            if (field == null) continue;
            value = field.value;
            flags = field.flags;
          }
        }
        if (value != null && value.type() == TypedValue.TYPE_ATTRIBUTE) {
          Field resolved = values.attribute(value.data());
          if (resolved != null) {
            value = resolved.value;
            flags |= resolved.flags;
            xml = false;
          }
        }
        slots.set(i, cell(value, owner, flags, xml));
      }
      return slots;
    }
  }
}
