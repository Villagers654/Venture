package android.graphics;

import android.text.TextUtils;
import java.awt.Font;
import java.text.Bidi;
import java.text.BreakIterator;
import java.util.Arrays;
import java.util.Locale;

/** Android advances are indexed by UTF-16 offset. A joined glyph's
 * advance belongs to the first code unit of its text cluster. */
final class TextAdvances {
  private TextAdvances() {}

  // Paint passes a CharSequence or the caller's char[] directly. Keep the
  // array out of a CharBuffer and copy only the context needed for shaping.
  private static int length(Object text) {
    return text instanceof char[] chars ? chars.length : ((CharSequence) text).length();
  }
  private static char at(Object text, int index) {
    return text instanceof char[] chars ? chars[index] : ((CharSequence) text).charAt(index);
  }
  private static String slice(Object text, int start, int end) {
    return text instanceof char[] chars ? new String(chars, start, end - start)
        : TextUtils.substring((CharSequence) text, start, end);
  }

  static void check(Object text, int start, int end, int first, int limit, int offset) {
    if (first < 0 || first > start || start > offset || offset > end || end > limit || limit > length(text))
      throw new IndexOutOfBoundsException();
  }
  static int getWidths(Paint paint, Object text, int start, int end, float[] out) {
    check(text, start, end, start, end, end);
    java.util.Objects.checkFromIndexSize(0, end - start, out.length);
    widths(paint, text, start, end, start, end, null, out, 0);
    return end - start;
  }
  static float run(Paint paint, Object text, int start, int end, int first, int limit,
                   boolean rtl, int offset, float[] out, int base) {
    check(text, start, end, first, limit, offset);
    if (out == null) return offset == start ? 0 : advance(paint, text, start, end, first, limit, rtl, offset);
    java.util.Objects.checkFromIndexSize(base, end - start, out.length);
    widths(paint, text, start, end, first, limit, rtl, out, base);
    return sum(out, base, base + offset - start);
  }
  private static float sum(float[] advances, int first, int limit) {
    float total = 0;
    for (int i = first; i < limit; ++i) total += advances[i];
    return total;
  }

  private static boolean simple(char c) { return c >= ' ' && c <= '~'; }

  // A null direction requests the normal paragraph direction for getTextWidths.
  // A caller specifying a run gives us its exact direction and shaping context.
  private static void widths(Paint paint, Object text, int start, int end, int first, int limit,
                             Boolean rtl, float[] out, int base) {
    if (start == end) return;
    var scaled = paint.scaled();
    TextWidths ascii = TextWidths.forFont(scaled, paint.textFlags());
    float[] cells = ascii.snapshot();
    int i = start;
    while (i < end) {
      char c = at(text, i);
      if (!simple(c)) break;
      out[base + i - start] = ascii.width(cells, scaled.host, c);
      i++;
    }
    if (i == end) return;

    String context = slice(text, first, limit);
    int from = start - first, to = end - first;
    if (!TextWidths.HOST_FONTS) {
      Arrays.fill(out, base, base + to - from, 0.55f * paint.font().getSize2D());
    } else {
      Arrays.fill(out, base, base + to - from, 0);
      Typeface.Scaled.prepareGlyphs(scaled.host, context);
      // Java2D can look outside the run when shaping. Only borrow an
      // array when the requested context covers its full extent.
      char[] chars = text instanceof char[] array && first == 0 && limit == array.length
          ? array : context.toCharArray();
      if (rtl != null || !Bidi.requiresBidi(chars, from, to)) {
        shape(paint, chars, from, to, Boolean.TRUE.equals(rtl), out, base);
      } else {
        var bidi = new Bidi(chars, from, null, 0, to - from, Bidi.DIRECTION_DEFAULT_LEFT_TO_RIGHT);
        for (int run = 0; run < bidi.getRunCount(); ++run) {
          int lo = bidi.getRunStart(run);
          shape(paint, chars, from + lo, from + bidi.getRunLimit(run), (bidi.getRunLevel(run) & 1) != 0,
              out, base + lo);
        }
      }
    }
    // A font can return multiple glyphs for a single grapheme, e.g. when
    // the system has no joined emoji glyph. Keep those offsets inseparable.
    BreakIterator breaks = boundaries(context);
    for (int a = from; a < to;) {
      int b = Math.min(to, breaks.following(a));
      if (b <= a) break;
      int pos = base + a - from;
      for (int j = 1; j < b - a; ++j) {
        out[pos] += out[pos + j];
        out[pos + j] = 0;
      }
      a = b;
    }
  }

  private static void shape(Paint paint, char[] text, int start, int end, boolean rtl, float[] out, int base) {
    int flags = rtl ? Font.LAYOUT_RIGHT_TO_LEFT : Font.LAYOUT_LEFT_TO_RIGHT;
    var glyphs = paint.font().layoutGlyphVector(paint.renderContext(), text, start, end, flags);
    int count = glyphs.getNumGlyphs();
    int[] source = glyphs.getGlyphCharIndices(0, count, null);
    float[] xy = glyphs.getGlyphPositions(0, count + 1, null);
    for (int i = 0; i < count; ++i) out[base + source[i]] += xy[i * 2 + 2] - xy[i * 2];
  }

  private static BreakIterator boundaries(String text) {
    var it = BreakIterator.getCharacterInstance(Locale.ROOT);
    it.setText(text);
    return it;
  }

  private static boolean plainBoundary(CharSequence text, int first, int limit, int offset) {
    return offset == first || offset == limit || simple(text.charAt(offset - 1)) && simple(text.charAt(offset));
  }

  static int cursor(CharSequence text, int first, int limit, int offset, int option) {
    if (plainBoundary(text, first, limit, offset)) {
      if (option == Paint.CURSOR_AT || option == Paint.CURSOR_AT_OR_BEFORE || option == Paint.CURSOR_AT_OR_AFTER)
        return offset;
      if (option == Paint.CURSOR_BEFORE && (offset == first || plainBoundary(text, first, limit, offset - 1)))
        return offset == first ? first : offset - 1;
      if (option == Paint.CURSOR_AFTER && (offset == limit || plainBoundary(text, first, limit, offset + 1)))
        return offset == limit ? limit : offset + 1;
    }
    var breaks = boundaries(TextUtils.substring(text, first, limit));
    int i = offset - first;
    return switch (option) {
      case Paint.CURSOR_AFTER -> offset == limit ? limit : first + breaks.following(i);
      case Paint.CURSOR_BEFORE -> offset == first ? first : first + breaks.preceding(i);
      case Paint.CURSOR_AT_OR_AFTER -> breaks.isBoundary(i) ? offset : first + breaks.following(i);
      case Paint.CURSOR_AT_OR_BEFORE -> breaks.isBoundary(i) ? offset : first + breaks.preceding(i);
      case Paint.CURSOR_AT -> breaks.isBoundary(i) ? offset : -1;
      default -> throw new IndexOutOfBoundsException();
    };
  }

  private static float advance(Paint paint, Object text, int start, int end, int first, int limit,
                               boolean rtl, int offset) {
    var scaled = paint.scaled();
    TextWidths ascii = TextWidths.forFont(scaled, paint.textFlags());
    float[] cells = ascii.snapshot();
    float used = 0;
    for (int i = start; i < offset; ++i) {
      char c = at(text, i);
      if (!simple(c) || i + 1 == offset && offset < end && !simple(at(text, offset))) {
        float[] values = new float[end - start];
        widths(paint, text, start, end, first, limit, rtl, values, 0);
        return sum(values, 0, offset - start);
      }
      used += ascii.width(cells, scaled.host, c);
    }
    return used;
  }

  static int offset(Paint paint, Object text, int start, int end, int first, int limit,
                    boolean rtl, float advance) {
    check(text, start, end, first, limit, end);
    if (start == end || advance <= 0) return start;
    var scaled = paint.scaled();
    TextWidths ascii = TextWidths.forFont(scaled, paint.textFlags());
    float[] cells = ascii.snapshot();
    float used = 0;
    for (int i = start; i < end; ++i) {
      char c = at(text, i);
      if (!simple(c) || i + 1 < end && !simple(at(text, i + 1))) break;
      float next = used + ascii.width(cells, scaled.host, c);
      if (advance < (used + next) * 0.5f) return i;
      if (i + 1 == end) return end;
      used = next;
    }
    float[] widths = new float[end - start];
    widths(paint, text, start, end, first, limit, rtl, widths, 0);
    var it = boundaries(slice(text, start, end));
    float pos = 0;
    int best = 0;
    for (int i = it.first(), j; (j = it.next()) != BreakIterator.DONE; i = j) {
      float next = pos + widths[i];
      if (advance < (pos + next) * 0.5f) break;
      best = j;
      pos = next;
    }
    return start + best;
  }

  // Fitting a short label in a long Latin buffer needs only the cells
  // that fit, the first overflow and its neighbor. Shape the complete run
  // when a character at the break could belong to a larger cluster.
  static int fit(Paint paint, Object text, int start, int end, boolean forward, float budget, float[] measured) {
    check(text, start, end, start, end, end);
    float used = 0;
    int n = end - start, count = 0;
    if (n == 0) {
      if (measured != null && measured.length > 0) measured[0] = 0;
      return 0;
    }
    var scaled = paint.scaled();
    TextWidths ascii = TextWidths.forFont(scaled, paint.textFlags());
    float[] cells = ascii.snapshot();
    while (count < n) {
      int index = forward ? start + count : end - count - 1;
      char c = at(text, index);
      if (simple(c)) {
        float next = used + ascii.width(cells, scaled.host, c);
        if (next <= budget) {
          used = next;
          ++count;
          continue;
        }
        // A following mark can make a letter narrower. Before rejecting
        // the first overflowing cell, check that it ends at a boundary.
        if (count + 1 == n || simple(at(text, forward ? index + 1 : index - 1))) break;
      }
      float[] widths = new float[n];
      widths(paint, text, start, end, start, end, null, widths, 0);
      var it = boundaries(slice(text, start, end));
      int edge = forward ? it.first() : it.last();
      used = 0;
      for (int next; (next = forward ? it.next() : it.previous()) != BreakIterator.DONE; edge = next) {
        float advance = widths[forward ? edge : next];
        if (used + advance > budget) break;
        used += advance;
      }
      count = forward ? edge : n - edge;
      break;
    }
    if (measured != null && measured.length > 0) measured[0] = used;
    return count;
  }
}
