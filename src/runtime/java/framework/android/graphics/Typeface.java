package android.graphics;

import java.lang.ref.WeakReference;

// AOSP graphics/java/android/graphics/Typeface.java: a font family and style.
// A typeface loaded from a font file carries that font, so a Canvas draws its text
// with the app's own glyphs; system families map to the host's logical fonts.
public class Typeface {
  public static final int NORMAL = 0, BOLD = 1, ITALIC = 2, BOLD_ITALIC = 3;
  private static final Family SANS = new Family(java.awt.Font.SANS_SERIF, null);
  private static final Family ROMAN = new Family(java.awt.Font.SERIF, null);
  private static final Family FIXED = new Family(java.awt.Font.MONOSPACED, null);
  public static final Typeface DEFAULT = new Typeface("sans-serif", NORMAL, null);
  public static final Typeface DEFAULT_BOLD = new Typeface("sans-serif", BOLD, null);
  public static final Typeface SANS_SERIF = new Typeface("sans-serif", NORMAL, null);
  public static final Typeface SERIF = new Typeface("serif", NORMAL, null);
  public static final Typeface MONOSPACE = new Typeface("monospace", NORMAL, null);
  private final String family;
  private final int style, weight;
  private final Family fonts;
  private Typeface(String family, int style, Family fonts) {
    this(family, style, (style & BOLD) != 0 ? 700 : 400, fonts);
  }
  private Typeface(String family, int style, int weight, Family fonts) {
    this.weight = weight;
    this.family = family;
    this.style = style;
    this.fonts = fonts != null ? fonts : switch (family) {
      case "serif" -> ROMAN;
      case "monospace" -> FIXED;
      default -> SANS;
    };
  }
  public int getStyle() { return style; }
  public final boolean isBold() { return (style & BOLD) != 0; }
  public final boolean isItalic() { return (style & ITALIC) != 0; }
  public int getWeight() { return weight; }
  public static Typeface create(String familyName, int style) {
    return new Typeface(familyName == null ? "sans-serif" : familyName, style & BOLD_ITALIC, null);
  }
  public static Typeface create(Typeface family, int style) {
    return family == null ? create((String) null, style)
                          : new Typeface(family.family, style & BOLD_ITALIC, family.fonts);
  }
  public static Typeface create(Typeface family, int weight, boolean italic) {
    if (weight < 0 || weight > 1000) throw new IllegalArgumentException("Invalid font weight " + weight);
    Typeface source = family == null ? DEFAULT : family;
    return new Typeface(source.family, style(weight, italic), weight, source.fonts);
  }
  private static int style(int weight, boolean italic) {
    return (weight >= 600 ? BOLD : NORMAL) | (italic ? ITALIC : NORMAL);
  }
  // Packaged resources may select an individual face in a TTC.
  public static Typeface ventureFont(java.io.InputStream in, String path, int index, int weight, boolean italic)
      throws java.io.IOException {
    try {
      var fonts = java.awt.Font.createFonts(in);
      if (index < 0 || index >= fonts.length) throw new java.io.IOException("Invalid font index " + index);
      return new Typeface(path + "#" + index, style(weight, italic), weight, new Family(null, fonts[index]));
    } catch (java.awt.FontFormatException e) {
      throw new java.io.IOException("Cannot decode " + path, e);
    }
  }
  public static Typeface defaultFromStyle(int style) { return create(DEFAULT, style); }
  // AOSP throws for a font it cannot read ("Font asset not found").
  public static Typeface createFromAsset(android.content.res.AssetManager assets, String path) {
    try (var in = assets.open(path)) {
      return new Typeface(path, NORMAL, read(in, path));
    } catch (java.io.IOException e) {
      throw new RuntimeException("Font asset not found " + path, e);
    }
  }
  // Android paths (/system/fonts/..., app storage) name host files here.
  public static Typeface createFromFile(String path) {
    try (var in = new java.io.FileInputStream(com.venture.runtime.RuntimeEnvironment.toHostPath(path))) {
      return new Typeface(path, NORMAL, read(in, path));
    } catch (java.io.IOException e) {
      throw new RuntimeException("Font not found " + path, e);
    }
  }
  public static Typeface createFromFile(java.io.File file) { return createFromFile(file.getPath()); }
  private static Family read(java.io.InputStream in, String path) throws java.io.IOException {
    try {
      return new Family(null, java.awt.Font.createFont(java.awt.Font.TRUETYPE_FONT, in));
    } catch (java.awt.FontFormatException e) {
      // Android reads faces Java2D cannot (such as CFF outlines); draw those with
      // the default family rather than fail a font Android accepts.
      android.util.Log.w("Typeface", "Drawing " + path + " with the default family: " + e.getMessage());
      return null;
    }
  }

  // A host font is immutable. Keep its recent measurements with it, so a
  // resize can recover the measurements as well as the derived font.
  static final class Scaled {
    final java.awt.Font host;
    final float size;
    Paint.Metrics[] metrics;
    volatile WeakReference<TextWidths>[] widths;
    Scaled(java.awt.Font host, float size) {
      this.host = host;
      this.size = size;
    }

    // Resizing can produce many one-off sizes. Use the font directly
    // once per size. Later calls can reuse immutable width table hints.
    @SuppressWarnings("unchecked")
    static final WeakReference<TextWidths>[] READY = (WeakReference<TextWidths>[]) new WeakReference<?>[4];

    // Repeated scans may return to a size with the same label only
    // after its width table has left the active set. In that case keep
    // a single weak result, with the flags that determine its advance.
    private static final class Sample extends WeakReference<String> {
      static final Sample REQUEST = new Sample(null, -1, 0);
      final int flags;
      final float width;
      Sample(String text, int flags, float width) {
        super(text);
        this.flags = flags;
        this.width = width;
      }
    }
    // null on the normal path, REQUEST when a returning size can
    // benefit from remembering the next full string measurement.
    private Sample sample;
    private void revisit() {
      if (widths != READY) return;
      if (sample == null) sample = Sample.REQUEST;
      widths = null;
    }
    float initial(int flags, String text, int start, int end) {
      Sample old = sample;
      if (old != null && start == 0 && end == text.length()) {
        if (old.flags == flags && old.refersTo(text)) {
          widths = READY;
          return old.width;
        }
        float w = direct(flags, text, start, end);
        if (old.refersTo(null)) sample = new Sample(text, flags, w);
        return w;
      }
      return direct(flags, text, start, end);
    }
    private float direct(int flags, String text, int start, int end) {
      widths = READY;
      int n = end - start;
      char[] chars = TextWidths.scratch(n);
      text.getChars(start, end, chars, 0);
      try {
        return measure(TextWidths.CONTEXTS[flags], chars, 0, n, text, start);
      } finally {
        if (n <= TextWidths.MAX_BUFFER) java.util.Arrays.fill(chars, 0, n, (char) 0);
      }
    }
    float initial(int flags, char[] text, int offset, int count) {
      widths = READY;
      return measure(TextWidths.CONTEXTS[flags], text, offset, offset + count, null, 0);
    }
    private float measure(java.awt.font.FontRenderContext context, char[] chars,
                          int from, int to, String original, int start) {
      int mapped = -1;
      for (int i = from; i < to; ++i) {
        char c = chars[i];
        if (c >= 0xad && (TextWidths.special(c) || java.awt.Font.textRequiresLayout(chars, i, i + 1))) {
          String run = original == null ? new String(chars, from, to - from)
              : original.substring(start, start + (to - from));
          return shapedAdvance(host, run, context);
        }
        if ((c >>> 8) != mapped && prepare(host, c)) mapped = c >>> 8;
      }
      return advance(host, chars, from, to, context);
    }

    // The bundled CompositeGlyphMapper publishes each 256-character page
    // before filling it. A racing lookup can mistake zero for a real glyph.
    // Logical fonts share these pages across sizes and rendering contexts.
    private static boolean prepare(java.awt.Font font, char c) {
      if (c >= 0xd800) return true; // The host caches only the first 216 pages.
      return switch (font.getName()) {
        case java.awt.Font.SANS_SERIF -> SANS.prepare(font, c);
        case java.awt.Font.SERIF -> ROMAN.prepare(font, c);
        case java.awt.Font.MONOSPACED -> FIXED.prepare(font, c);
        default -> true;
      };
    }

    // The bundled JDK uses a separate glyph advance cache above
    // 48 pixels. Two threads can observe a zero while a segment of that
    // cache is being initialized. Serialize only those cold host calls.
    // Reads from Venture's width tables never acquire this lock.
    private static final class Large {
      static final Object[] LOCKS = new Object[64];
      static {
        for (int i = 0; i < LOCKS.length; ++i) LOCKS[i] = new Object();
      }
      static Object lock(float size) {
        return LOCKS[(Float.floatToRawIntBits(size) * 0x9e3779b9) >>> 26];
      }
    }
    // TextLayout can initialize the same host advance cache while it
    // positions combining marks. Use the same lock as unshaped text.
    static float shapedAdvance(java.awt.Font font, String text, java.awt.font.FontRenderContext context) {
      prepareGlyphs(font, text);
      if (Math.abs(font.getSize2D()) > 48) {
        synchronized (Large.lock(font.getSize2D())) {
          return new java.awt.font.TextLayout(text, font, context).getAdvance();
        }
      }
      return new java.awt.font.TextLayout(text, font, context).getAdvance();
    }
    static void prepareGlyphs(java.awt.Font font, String text) {
      int mapped = -1;
      for (int i = 0; i < text.length(); ++i) {
        char c = text.charAt(i);
        if ((c >>> 8) != mapped && prepare(font, c)) mapped = c >>> 8;
      }
    }
    private static float advance(java.awt.Font font, char[] text, int start, int end,
                                 java.awt.font.FontRenderContext context) {
      if (Math.abs(font.getSize2D()) > 48) {
        synchronized (Large.lock(font.getSize2D())) {
          return (float) font.getStringBounds(text, start, end, context).getWidth();
        }
      }
      return (float) font.getStringBounds(text, start, end, context).getWidth();
    }

    // A new face can need dozens of widths at once. Reuse a thread-local
    // one-character buffer instead of allocating a String for every cell.
    static float cell(java.awt.Font font, char c, java.awt.font.FontRenderContext context) {
      char[] glyph = TextWidths.scratch(1);
      glyph[0] = c;
      try {
        if (c >= 256 && java.awt.Font.textRequiresLayout(glyph, 0, 1)) return TextWidths.SHAPED;
        prepare(font, c);
        return advance(font, glyph, 0, 1, context);
      } finally {
        glyph[0] = 0;
      }
    }
    boolean matches(float requested) {
      return Float.floatToRawIntBits(size) == Float.floatToRawIntBits(requested);
    }
  }

  // Each loaded font owns its sizes. A resource name may resolve to
  // different faces, and a system cache must not keep an app font alive.
  private static final class Family {
    private final String logical;
    private final java.awt.Font file;
    // Most families use just one or two sizes per style. Missing or
    // stale entries only cost another lookup. Each result has a final
    // host font and size, and each table belongs to precisely one face.
    private static final int STYLES = 4;
    private static final int PROBES = 8;
    private static final int HISTORY_BITS = 12;
    private final Scaled[] common = new Scaled[2 * STYLES];
    private volatile Scaled[] sizes;
    private volatile Scaled[] recent;
    // The first eight character blocks cover most short labels and need
    // only one bit per block and style. Other blocks are allocated lazily.
    private volatile int initialBlocks;
    private volatile int[] otherBlocks;
    // A per-slot replacement count is advisory. Lost increments under
    // contention never affect validation of the size or font style.
    private byte[] turns;
    Family(String logical, java.awt.Font file) {
      this.logical = logical;
      this.file = file;
    }

    private boolean prepare(java.awt.Font font, char c) {
      int index = (c >>> 8) * STYLES + font.getStyle();
      int bit = 1 << (index & 31);
      if (index < 32) {
        if ((initialBlocks & bit) != 0) return true;
      } else {
        int[] pages = otherBlocks;
        if (pages != null && (pages[index >>> 5] & bit) != 0) return true;
      }
      return mapBlock(font, c, index, bit);
    }

    private synchronized boolean mapBlock(java.awt.Font font, char c, int index, int bit) {
      // An unsupported character need not allocate a mapper page. Only a
      // successful lookup lets us publish the block to subsequent readers.
      if (!font.canDisplay(c)) return false;
      if (index < 32) initialBlocks |= bit;
      else {
        int[] pages = otherBlocks;
        if (pages != null && (pages[index >>> 5] & bit) != 0) return true;
        // Publish an immutable snapshot once per newly encountered block.
        pages = pages == null ? new int[256 * STYLES / 32] : pages.clone();
        pages[index >>> 5] |= bit;
        otherBlocks = pages;
      }
      return true;
    }

    Scaled font(int style, float size) {
      Scaled base = common[style];
      if (base == null) return common[style] = first(style, size);
      if (base.matches(size)) return base;
      Scaled other = common[style + STYLES];
      if (other != null && other.matches(size)) return other;
      return more(style, size, base.host, other == null);
    }
    private Scaled first(int style, float size) {
      if (file != null) return new Scaled(file.deriveFont(style, size), size);
      if (size >= 1 && size <= 0x1000000 && size == (int) size)
        return new Scaled(new java.awt.Font(logical, style, (int) size), size);
      return new Scaled(new java.awt.Font(logical, style, 1).deriveFont(size), size);
    }
    private Scaled more(int style, float size, java.awt.Font base, boolean second) {
      if (second) return common[style + STYLES] = new Scaled(base.deriveFont(size), size);
      // Grow on the third size. Bound the extra slots to 512 per
      // system family and 256 per font loaded by the application.
      int bits = file == null ? 9 : 8;
      Scaled[] fonts = sizes;
      if (fonts == null) sizes = fonts = new Scaled[1 << bits];
      int hash = (Float.floatToRawIntBits(size) ^ style) * 0x9e3779b9;
      int start = (hash >>> (32 - bits)) & -PROBES;
      for (int slot = start; slot < start + PROBES; ++slot) {
        Scaled hit = fonts[slot];
        if (hit == null) return fonts[slot] = new Scaled(base.deriveFont(size), size);
        if (hit.matches(size) && hit.host.getStyle() == style) return hit;
      }
      // Retire the oldest entry in this group. Always overwriting the
      // first would cause alternating sizes to evict one another.
      System.arraycopy(fonts, start, fonts, start + 1, PROBES - 1);
      return fonts[start] = fromHistory(style, size, base);
    }

    // Some layouts sweep through many closely spaced sizes. Keep a
    // second, bounded history only for system fonts under that load.
    private Scaled fromHistory(int style, float size, java.awt.Font base) {
      if (file != null) return new Scaled(base.deriveFont(size), size);
      Scaled[] cache = recent;
      if (cache == null) {
        turns = new byte[1 << HISTORY_BITS];
        recent = cache = new Scaled[1 << HISTORY_BITS];
      }
      int hash = Float.floatToRawIntBits(size) ^ style;
      int slot = ((hash ^ (hash >>> 16)) * 0x9e3779b9) >>> (32 - HISTORY_BITS);
      Scaled found = cache[slot];
      if (found != null && found.matches(size) && found.host.getStyle() == style) {
        // A first use after eviction need not build a table. A size
        // measured twice in the active set still promotes normally.
        found.revisit();
        return found;
      }
      Scaled next = new Scaled(base.deriveFont(size), size);
      // Replacing on every collision would flush the same sizes on
      // each pass through a range larger than the history.
      if (found == null || (++turns[slot] & 63) == 0) cache[slot] = next;
      return next;
    }
  }

  Scaled font(float size) { return fonts.font(style, size); }
  @Override public boolean equals(Object o) {
    return o instanceof Typeface t && t.family.equals(family) && t.style == style && t.weight == weight;
  }
  @Override public int hashCode() { return (family.hashCode() * 31 + style) * 31 + weight; }
}
