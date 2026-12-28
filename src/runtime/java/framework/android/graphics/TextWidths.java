package android.graphics;

import java.awt.Font;
import java.awt.font.FontRenderContext;
import java.lang.ref.WeakReference;
import java.util.Arrays;

/** Cached advances for one scaled font and rendering context. */
final class TextWidths {
  // In addition to the scripts identified by the host, these characters
  // need layout even if a font offers a visible standalone glyph.
  static boolean special(char c) {
    return c == 0xad || c == 0x200b || c == 0x2060 || c == 0xfeff
        || c >= 0xfe00 && c <= 0xfe0f || Character.isSurrogate(c);
  }

  // Mutable text and glyph probes share a per-thread scratch buffer.
  // Callers clear the region they used, including on exceptional exits.
  static final int MAX_BUFFER = 2048;
  private static final ThreadLocal<char[]> BUFFER = new ThreadLocal<>();
  static char[] scratch(int length) {
    if (length > MAX_BUFFER) return new char[length];
    char[] chars = BUFFER.get();
    if (chars == null || chars.length < length) {
      chars = new char[Math.max(64, Integer.highestOneBit(length - 1) << 1)];
      BUFFER.set(chars);
    }
    return chars;
  }

  // Measurement never uses a canvas transform. The two rendering flags
  // select one of four immutable contexts for every size and typeface.
  static final FontRenderContext[] CONTEXTS = {
      new FontRenderContext(null, false, false), new FontRenderContext(null, true, false),
      new FontRenderContext(null, false, true), new FontRenderContext(null, true, true)
  };
  static final Typeface DEFAULT_FACE = Typeface.DEFAULT;
  static final Typeface.Scaled DEFAULT_FONT = DEFAULT_FACE.font(Paint.DEFAULT_SIZE);
  static Typeface.Scaled font(Typeface face, float size) {
    if (face == null && size == Paint.DEFAULT_SIZE) return DEFAULT_FONT;
    return (face == null ? DEFAULT_FACE : face).font(size);
  }

  static final boolean HOST_FONTS;
  // Java2D needs the host's font configuration. Without it, use
  // approximate advances and skip drawing glyphs on the canvas.
  static {
    boolean configured;
    try {
      DEFAULT_FONT.host.getMaxCharBounds(CONTEXTS[0]);
      configured = true;
    } catch (Throwable unavailable) {
      configured = false;
    }
    HOST_FONTS = configured;
  }

  static final float SHAPED = Float.NEGATIVE_INFINITY;
  private static final int SHORT_RUN = 64;

  // A scaled font holds a weak hint for each render context. Only the
  // most recent tables stay live independently of garbage collection.
  // A table holds no strong reference to a font, typeface or input.
  private final int pageOffset;

  // A short label may use only one or two glyphs outside Latin-1.
  // Keep the character and the exact float bits together so a concurrent
  // reader always gets a matching pair. Larger sets share the page pool.
  private volatile long firstWide, secondWide;
  private volatile float[] widths = new float[128];
  private volatile Run lastParagraph, previousParagraph;
  private int previousIdentity;
  private final WeakReference<TextWidths> key;
  // A racing miss can cost another layout. A hit always checks an
  // immutable result against the full key before it can affect a width.
  private Run recent;
  private int misses;
  private final FontRenderContext context;

  private TextWidths(FontRenderContext context, int pageOffset) {
    this.context = context;
    this.pageOffset = pageOffset;
    key = new WeakReference<>(this);
    Arrays.fill(widths, Float.NaN);
  }
  private float[] grow(float[] old) {
    float[] full = Arrays.copyOf(old, 256);
    Arrays.fill(full, old.length, full.length, Float.NaN);
    widths = full;
    return full;
  }
  // The ASCII loop can keep a local snapshot even if a concurrent
  // Latin-1 measurement expands the table. Slots keep their meaning.
  float[] snapshot() { return widths; }
  float width(float[] cells, Font font, char c) {
    float w = cells[c];
    return Float.isNaN(w) ? populate(cells, font, c) : w;
  }
  // Every slot transitions once from the missing marker to a value
  // determined by its key. Concurrent misses compute the same float.
  private float populate(float[] cells, Font font, char c) {
    return cells[c] = HOST_FONTS ? Typeface.Scaled.cell(font, c, context) : 0.55f * font.getSize2D();
  }

  private static TextWidths[] recentTables;
  private static int next;
  private static synchronized TextWidths create(int flags) {
    // Offset adjacent tables so changing size or style need not evict
    // the same block of characters measured with a different font.
    TextWidths table = new TextWidths(CONTEXTS[flags], next);
    if (recentTables == null) recentTables = new TextWidths[512];
    recentTables[next] = table;
    if (++next == recentTables.length) next = 0;
    return table;
  }
  static TextWidths forFont(Typeface.Scaled scaled, int flags) {
    WeakReference<TextWidths>[] hints = scaled.widths;
    if (hints != null) {
      WeakReference<TextWidths> hint = hints[flags];
      if (hint != null) {
        TextWidths table = hint.get();
        if (table != null) return table;
      }
    }
    TextWidths table = create(flags);
    // Publish a complete snapshot. Concurrent writers may duplicate
    // work but cannot change the meaning of an existing hint.
    hints = (hints == null ? Typeface.Scaled.READY : hints).clone();
    hints[flags] = table.key;
    scaled.widths = hints;
    return table;
  }

  // A thread can look up every BMP block without collisions within a
  // single font. Recycle the oldest page when more than 80 are in use.
  // Each page checks its table and block before reading an advance.
  private static final class Pages {
    private static final ThreadLocal<Pages> LOCAL = new ThreadLocal<>();
    private final Page[] slots = new Page[256];
    private final Page[] history = new Page[80];
    private int next;
    static Pages get() {
      Pages pages = LOCAL.get();
      if (pages == null) {
        pages = new Pages();
        LOCAL.set(pages);
      }
      return pages;
    }
    private Page add(int slot) {
      Page page = history[next];
      if (page == null) history[next] = page = new Page();
      else slots[(page.owner.pageOffset + page.block) & 255] = null;
      if (++next == history.length) next = 0;
      slots[slot] = page;
      return page;
    }
    float wide(TextWidths table, Font font, char c) {
      int slot = (table.pageOffset + (c >>> 8)) & 255;
      Page page = slots[slot];
      if (page != null && page.owner == table && page.block == (c >>> 8)) {
        float width = page.widths[c & 255];
        if (!Float.isNaN(width)) return width;
      }
      if (special(c)) return SHAPED;
      if (page == null) page = add(slot);
      return page.populate(table, font, c);
    }
  }

  private static final class Page {
    TextWidths owner;
    int block;
    final float[] widths = new float[256];
    private float populate(TextWidths table, Font font, char c) {
      if (owner != table || block != (c >>> 8)) {
        Arrays.fill(widths, Float.NaN);
        owner = table;
        block = c >>> 8;
      }
      return widths[c & 255] = Typeface.Scaled.cell(font, c, table.context);
    }
  }

  static float measure(Typeface.Scaled scaled, int flags, String text) {
    if (!HOST_FONTS) return 0.55f * scaled.host.getSize2D() * text.length();
    if (scaled.widths == null) return scaled.initial(flags, text, 0, text.length());
    TextWidths table = forFont(scaled, flags);
    if (text.length() > SHORT_RUN) return table.paragraph(scaled.host, text);
    return table.cells(scaled.host, text, 0, text.length());
  }
  static float range(Typeface.Scaled scaled, int flags, String text, int start, int end) {
    if (scaled.widths == null) return scaled.initial(flags, text, start, end);
    return forFont(scaled, flags).cells(scaled.host, text, start, end);
  }
  // NaN propagates a missing cell to the final sum. The usual label
  // then needs just one addition per character in the original order.
  private float cells(Font font, String text, int start, int end) {
    float[] widths = this.widths;
    float used = 0;
    for (int i = start; i < end; ++i) {
      char c = text.charAt(i);
      if (c < widths.length) used += widths[c];
      else return shortLabel(font, text, start, end, i, used);
    }
    return Float.isNaN(used) ? extended(font, text, null, start, end) : used;
  }
  // After the first non-Latin character, try the two inline widths
  // before looking up character pages or performing layout.
  private float shortLabel(Font font, String text, int start, int end, int next, float used) {
    float[] cells = widths;
    long a = firstWide, b = secondWide;
    for (int i = next; i < end; i++) {
      char c = text.charAt(i);
      if (c < cells.length) used += cells[c];
      else if ((a >>> 32) == c) used += Float.intBitsToFloat((int) a);
      else if ((b >>> 32) == c) used += Float.intBitsToFloat((int) b);
      else return extended(font, text, null, start, end);
    }
    return Float.isNaN(used) ? extended(font, text, null, start, end) : used;
  }
  // Strings and arrays share a slow path. Only shaping needs a String.
  static float array(Typeface.Scaled scaled, int flags, char[] text, int start, int count) {
    if (scaled.widths == null) return scaled.initial(flags, text, start, count);
    TextWidths table = forFont(scaled, flags);
    float[] widths = table.widths;
    float used = 0;
    for (int i = start, limit = start + count; i < limit; ++i) {
      char c = text[i];
      if (c < widths.length) used += widths[c];
      else {
        float w = table.cachedWide(c);
        if (Float.isNaN(w)) return table.extended(scaled.host, null, text, start, start + count);
        used += w;
      }
    }
    return Float.isNaN(used) ? table.extended(scaled.host, null, text, start, start + count) : used;
  }
  private float cachedWide(char c) {
    long entry = firstWide;
    if ((entry >>> 32) != c) entry = secondWide;
    return (entry >>> 32) == c ? Float.intBitsToFloat((int) entry) : Float.NaN;
  }
  private float rememberWide(Font font, char c, boolean first) {
    float value = special(c) ? SHAPED : Typeface.Scaled.cell(font, c, context);
    // Reserve both slots for characters that can be added independently.
    if (value == SHAPED) return value;
    long entry = ((long) c << 32) | (Float.floatToRawIntBits(value) & 0xffffffffL);
    if (first) firstWide = entry;
    else secondWide = entry;
    return value;
  }
  private float extended(Font font, String source, char[] chars, int first, int limit) {
    float used = 0;
    float[] latin = widths;
    long a = firstWide, b = secondWide;
    Pages pages = null;
    for (int i = first; i < limit; ++i) {
      char c = source != null ? source.charAt(i) : chars[i];
      if (c < 256 && c != 0xad) {
        if (c >= latin.length) latin = grow(latin);
        used += width(latin, font, c);
      } else {
        float w;
        if ((a >>> 32) == c) {
          w = Float.intBitsToFloat((int) a);
        } else if ((b >>> 32) == c) {
          w = Float.intBitsToFloat((int) b);
        } else if (b == 0) {
          w = rememberWide(font, c, a == 0);
          a = firstWide;
          b = secondWide;
        } else {
          if (pages == null) pages = Pages.get();
          w = pages.wide(this, font, c);
        }
        if (w == SHAPED) return Labels.measure(this, font, source, chars, first, limit);
        used += w;
      }
    }
    return used;
  }

  // Reuse a measured label while its text is still alive. Neither
  // the input text nor its font is held strongly by the width table.
  private static final class Run extends WeakReference<String> {
    final float advance;
    final WeakReference<TextWidths> key;
    Run(String text, float advance, WeakReference<TextWidths> key) {
      super(text);
      this.advance = advance;
      this.key = key;
    }
    boolean matches(String source, char[] chars, int first, int count) {
      String text = get();
      if (text == null || text.length() != count) return false;
      if (source != null) return source == text || source.regionMatches(first, text, 0, text.length());
      for (int i = 0; i < text.length(); ++i)
        if (chars[first + i] != text.charAt(i)) return false;
      return true;
    }
  }
  private void remember(String text, float advance) {
    previousParagraph = lastParagraph;
    lastParagraph = new Run(text, advance, key);
  }
  private float paragraph(Font font, String text) {
    Run previous = lastParagraph;
    if (previous != null && previous.refersTo(text)) return previous.advance;
    previous = previousParagraph;
    if (previous != null && previous.refersTo(text)) return previous.advance;
    float value = cells(font, text, 0, text.length());
    // Avoid allocating a reference for every newly formatted paragraph.
    int hash = System.identityHashCode(text);
    if (previousIdentity == hash) remember(text, value);
    previousIdentity = hash;
    return value;
  }

  // Bound the history across fonts. A hint identifies exactly one
  // combination of font and rendering flags, without keeping it alive.
  private static final class Labels {
    private static final int BITS = 11;
    private static final int MASK = (1 << BITS) - 1;
    private static final int PROBES = 4;
    private static final Run[] slots = new Run[MASK + 1];

    // Strings, slices and editable buffers use the same hash. Only a
    // match of both the key and the live characters can return a width.
    static int hash(WeakReference<TextWidths> key, String source, char[] chars, int first, int limit) {
      int hash = 0;
      if (source != null && first == 0 && limit == source.length()) hash = source.hashCode();
      else for (int i = first; i < limit; ++i)
        hash = hash * 31 + (source != null ? source.charAt(i) : chars[i]);
      hash ^= System.identityHashCode(key);
      return hash * 0x9e3779b9;
    }
    // Avoid allocating weak references for streams of one-off values.
    // A matching tag only permits an insertion, never a lookup result.
    private static volatile short[] seen;
    static boolean recurring(int hash) {
      short[] history = seen;
      if (history == null) seen = history = new short[MASK + 1];
      int index = hash >>> (32 - BITS);
      int tags = history[index] & 0xffff, tag = hash & 255;
      if ((tags & 255) == tag || (tags >>> 8) == tag) return true;
      history[index] = (short) ((tags << 8) | tag);
      return false;
    }
    static float measure(TextWidths table, Font font, String source, char[] chars, int first, int limit) {
      int count = limit - first, slot = -1, hash = 0;
      if (count <= SHORT_RUN) {
        Run hit = table.recent;
        if (hit != null && hit.matches(source, chars, first, count)) return hit.advance;
        hash = hash(table.key, source, chars, first, limit);
        slot = hash >>> (32 - BITS);
        for (int i = 0; i < PROBES; ++i) {
          int index = (slot + i) & MASK;
          Run candidate = slots[index];
          if (candidate == null || candidate.refersTo(null)) {
            slot = index;
            break;
          }
          if (candidate.key == table.key && candidate.matches(source, chars, first, count)) {
            table.misses = 0;
            table.recent = candidate;
            return candidate.advance;
          }
        }
      }
      String text = source != null ? source.substring(first, limit) : new String(chars, first, count);
      float value = Typeface.Scaled.shapedAdvance(font, text, table.context);
      if (slot >= 0 && table.admit(hash)) slots[slot] = new Run(text, value, table.key);
      return value;
    }
  }
  // After a full history of misses, remember only labels seen more
  // than once. A hit in the shared history reopens normal insertion.
  private boolean admit(int hash) {
    if (misses >= Labels.slots.length) return Labels.recurring(hash);
    ++misses;
    return true;
  }
}
