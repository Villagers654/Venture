import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.SpannableStringBuilder;
import android.text.TextPaint;
import java.util.Arrays;

public final class TextAdvancesTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("text advance " + checks);
    ++checks;
  }
  private static void near(float a, float b) {
    if (!(Math.abs(a - b) <= 0.003f * Math.max(1, Math.abs(b))))
      throw new AssertionError("advance " + checks + " expected " + b + ", got " + a);
    ++checks;
  }
  private static void invalid(Runnable r) {
    try {
      r.run();
      throw new AssertionError("accepted invalid argument " + checks);
    } catch (IndexOutOfBoundsException ok) { ++checks; }
  }

  private static void widths(Paint paint) {
    String name = "A wide VIEW";
    String text = "<" + name + ">";
    char[] chars = text.toCharArray();
    var copy = new SpannableStringBuilder(text);
    int n = name.length();
    float[] expected = new float[n], out = new float[n + 2];
    check(paint.getTextWidths(name, expected) == n);
    float total = 0;
    for (int i = 0; i < n; ++i) {
      near(expected[i], paint.measureText(name.substring(i, i + 1)));
      total += expected[i];
    }
    near(total, paint.measureText(name));
    for (int mode = 0; mode < 3; ++mode) {
      Arrays.fill(out, -9);
      int length = switch (mode) {
        case 0 -> paint.getTextWidths(chars, 1, n, out);
        case 1 -> paint.getTextWidths(text, 1, n + 1, out);
        default -> paint.getTextWidths(copy, 1, n + 1, out);
      };
      check(length == n && out[n] == -9);
      for (int i = 0; i < n; ++i) near(out[i], expected[i]);
    }
    Arrays.fill(out, -2);
    near(paint.getTextRunAdvances(chars, 1, n, 0, chars.length, false, out, 1), total);
    check(out[0] == -2 && out[n + 1] == -2);
    for (int i = 0; i < n; ++i) near(out[i + 1], expected[i]);

    float[] width = {-1, 99};
    float front = 0, back = 0;
    for (int i = 0; i <= n; ++i) {
      check(paint.breakText(name, true, front, width) == i);
      near(width[0], front);
      check(paint.breakText(chars, 1, -n, back, width) == i);
      near(width[0], back);
      check(paint.breakText(copy, 1, n + 1, false, back, null) == i);
      check(width[1] == 99);
      near(paint.getRunAdvance(chars, 1, n + 1, 0, n + 2, false, i + 1), front);
      near(paint.getRunCharacterAdvance(copy, 1, n + 1, 0, n + 2, false, i + 1, out, 1), front);
      check(paint.getOffsetForAdvance(chars, 1, n + 1, 0, n + 2, false, front) == i + 1);
      check(paint.getOffsetForAdvance(copy, 1, n + 1, 0, n + 2, false, front) == i + 1);
      if (i < n) {
        front += expected[i];
        back += expected[n - i - 1];
      }
    }
    check(paint.breakText("", true, 10, width) == 0 && width[0] == 0);
    check(paint.getTextWidths(name, 0, 0, new float[0]) == 0);
    check(paint.breakText(chars, 1, n, -1, null) == 0);
    invalid(() -> paint.breakText(chars, 1, Integer.MIN_VALUE, 1, null));
    invalid(() -> paint.getTextWidths(text, 1, n + 1, new float[n - 1]));
    invalid(() -> paint.getTextWidths(text, -1, 1, out));
    invalid(() -> paint.getRunAdvance(text, 1, n, 2, n + 1, false, 2));
    invalid(() -> paint.getTextRunAdvances(chars, 1, n, 1, n, true, out, 3));
    invalid(() -> paint.getTextRunCursor(text, 0, n, true, n + 1, Paint.CURSOR_AT));
    invalid(() -> paint.getTextRunCursor(text, 0, n, false, 0, -1));
  }

  private static void clusters(Paint p, String cluster) {
    String text = "Q" + cluster + "M";
    int n = text.length(), limit = n - 1;
    float[] widths = new float[n], got = {0};
    check(p.getTextWidths(text, widths) == n);
    // A host font may give an unsupported emoji zero advance.
    near(widths[1], p.measureText(cluster));
    near(widths[0] + widths[1] + widths[limit], p.measureText(text));
    char[] chars = text.toCharArray();
    check(p.getTextRunCursor(text, 0, n, false, 1, Paint.CURSOR_AFTER) == limit);
    check(p.getTextRunCursor(chars, 1, limit - 1, true, limit, Paint.CURSOR_BEFORE) == 1);
    check(p.getTextRunCursor(chars, 1, limit - 1, true, limit, Paint.CURSOR_AFTER) == limit);
    for (int i = 2; i < limit; ++i) {
      check(widths[i] == 0);
      check(p.getTextRunCursor(text, 0, n, true, i, Paint.CURSOR_AT) == -1);
      check(p.getTextRunCursor(chars, 0, n, true, i, Paint.CURSOR_AT_OR_AFTER) == limit);
      check(p.getTextRunCursor(text, 0, n, false, i, Paint.CURSOR_AT_OR_BEFORE) == 1);
    }
    float front = widths[0] + widths[1], back = widths[limit] + widths[1];
    if (widths[1] > 0) {
      check(p.breakText(text, true, front - 0.01f, got) == 1);
      near(got[0], widths[0]);
      check(p.breakText(text, false, back - 0.01f, got) == 1);
      near(got[0], widths[limit]);
    }
    check(p.breakText(text, true, front, null) == limit);
    check(p.breakText(text, false, back, null) == limit);
    check(p.getOffsetForAdvance(text, 0, n, 0, n, false, front) == limit);
  }

  private static void rtl(Paint p) {
    String s = "שלום";
    int n = s.length();
    float[] widths = new float[n];
    float total = p.getTextRunAdvances(s.toCharArray(), 0, n, 0, n, true, widths, 0);
    near(total, p.measureText(s));
    float sum = 0;
    for (int i = 0; i < n; ++i) {
      near(p.getRunAdvance(s, 0, n, 0, n, true, i), sum);
      check(p.getOffsetForAdvance(s, 0, n, 0, n, true, sum) == i);
      sum += widths[i];
    }
    near(total, sum);
  }
  private static void contextualWidths(Paint p) {
    // The middle beh in a joined word can differ from the same letter
    // measured alone. A slice uses its supplied context, including on
    // a char array whose adjacent letters are outside that context.
    String word = "\u0628\u0628\u0628";
    String padded = "!" + word + "!";
    char[] chars = padded.toCharArray();
    float[] whole = new float[3], middle = {-1, -1, -1};
    p.getTextRunAdvances(chars, 1, 3, 1, 3, true, whole, 0);
    near(p.getTextRunAdvances(chars, 2, 1, 1, 3, true, middle, 1), whole[1]);
    near(middle[1], whole[1]);
    check(middle[0] == -1 && middle[2] == -1);
    near(p.getRunAdvance(padded, 2, 3, 1, 4, true, 3), whole[1]);
    near(p.getRunCharacterAdvance(new SpannableStringBuilder(padded), 2, 3, 1, 4, true, 3, middle, 0), whole[1]);
    near(middle[0], whole[1]);
    near(p.getRunAdvance(chars, 2, 3, 2, 3, true, 3), p.getRunAdvance("\u0628", 0, 1, 0, 1, true, 1));
  }
  private static void ranges() {
    class Custom extends Paint {
      int calls;
      @Override public float measureText(String text) { ++calls; return text.length() + .5f; }
    }
    Custom custom = new Custom();
    check(custom.measureText("A range", 2, 5) == 3.5f);
    check(custom.measureText((CharSequence) "A range", 4, 4) == .5f && custom.calls == 2);
    check(custom.measureText("A range".toCharArray(), 1, 3) == 3.5f);
    check(custom.measureText(new StringBuilder("A range"), 1, 4) == 3.5f && custom.calls == 4);
    var editable = new android.text.SpannableStringBuilder("xy");
    var buffer = new StringBuilder("xy");
    char[] data = new char[32];
    for (String s : new String[]{"A label", "Caf\u00e9", "a\u0302", "a\u00adb", "\ud83c\udf37", "\u0633\u0644\u0627\u0645"}) {
      String full = "x" + s + "y";
      editable.replace(1, editable.length() - 1, s);
      buffer.replace(1, buffer.length() - 1, s);
      full.getChars(0, full.length(), data, 0);
      for (Paint plain : new Paint[]{new Paint(), new TextPaint()}) for (int i = 0; i < 3; ++i) {
        near(plain.measureText(editable, 1, editable.length() - 1), plain.measureText(s));
        near(plain.measureText(buffer, 1, buffer.length() - 1), plain.measureText(s));
        near(plain.measureText(data, 1, s.length()), plain.measureText(s));
        near(plain.measureText(full, 1, full.length() - 1), plain.measureText(s));
        near(plain.measureText((CharSequence) full, 1, full.length() - 1), plain.measureText(s));
      }
    }
  }
  private static void copiedSizes() {
    String text = "Heading 27";
    for (Typeface family : new Typeface[]{Typeface.DEFAULT, Typeface.SERIF, Typeface.MONOSPACE}) {
      for (int style = Typeface.NORMAL; style <= Typeface.BOLD_ITALIC; ++style) {
        Paint body = new Paint(Paint.SUBPIXEL_TEXT_FLAG);
        body.setTypeface(Typeface.create(family, style));
        body.setTextSize(13.5f);
        float width = body.measureText(text), height = body.getFontSpacing();
        Paint title = new Paint(body);
        title.setTextSize(22.25f);
        float large = title.measureText(text), tall = title.getFontSpacing();
        check(large > width && tall > height);
        // Reuse both sizes, including a repeated assignment between changes.
        for (float size : new float[]{13.5f, 22.25f, 22.25f, 13.5f}) {
          title.setTextSize(size);
          near(title.measureText(text), size == 13.5f ? width : large);
          near(title.getFontSpacing(), size == 13.5f ? height : tall);
          near(body.measureText(text), width);
          near(body.getFontSpacing(), height);
        }
      }
    }
  }
  private static void editedSnapshots() {
    Paint p = new Paint(Paint.SUBPIXEL_TEXT_FLAG);
    // The suffixes have equal hashes. Repeated measurements can share a
    // result, but changing the same buffer must still change its width.
    String a = "\u0628\u0628 Aa", b = "\u0628\u0628 BB";
    check(a.hashCode() == b.hashCode());
    var buffer = new StringBuilder("[]");
    var editable = new SpannableStringBuilder("[]");
    float[] widths = new float[a.length()];
    for (String s : new String[]{a, b, a, b}) {
      p.getTextWidths(s, widths);
      float total = 0;
      for (float width : widths) total += width;
      buffer.replace(1, buffer.length() - 1, s);
      editable.replace(1, editable.length() - 1, s);
      for (int i = 0; i < 4; ++i) {
        near(p.measureText(buffer, 1, buffer.length() - 1), total);
        near(p.measureText(editable, 1, editable.length() - 1), total);
      }
    }
  }
  private static void combiningWidths(Paint p) {
    // An accented letter can be narrower than the base character.
    // The whole grapheme fits when its measured width is the budget.
    p.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.ITALIC));
    p.setTextSize(27);
    p.setSubpixelText(true);
    float[] widths = new float[2], measured = new float[1];
    for (String s : new String[]{"O\u031b", "o\u031b", "a\u0302", "i\u0301", "n\u0303"}) {
      check(p.getTextWidths(s, widths) == 2 && widths[1] == 0);
      for (boolean forward : new boolean[]{true, false}) {
        check(p.breakText(s, forward, widths[0], measured) == 2);
        near(measured[0], widths[0]);
      }
    }
  }
  private static void emptyRanges() {
    for (Paint paint : new Paint[]{new Paint(), new TextPaint()}) {
      float[] measured = {-1, 7};
      char[] chars = {'a', 'b'};
      paint.setTextSize(paint.getTextSize());
      for (CharSequence text : new CharSequence[]{
          "ab", new StringBuilder("ab"), new SpannableStringBuilder("ab")}) {
        check(paint.measureText(text, 1, 1) == 0);
        check(paint.getRunAdvance(text, 1, 2, 0, 2, true, 1) == 0);
        check(paint.getRunAdvance(text, 2, 2, 0, 2, false, 2) == 0);
        measured[0] = -1;
        check(paint.breakText(text, 1, 1, false, 80, measured) == 0);
        check(measured[0] == 0 && measured[1] == 7);
        invalid(() -> paint.measureText(text, 3, 3));
        invalid(() -> paint.getRunAdvance(text, 1, 2, 0, 1, false, 1));
        invalid(() -> paint.breakText(text, -1, -1, true, 80, measured));
      }
      check(paint.measureText(chars, 2, 0) == 0);
      check(paint.getRunAdvance(chars, 1, 2, 0, 2, false, 1) == 0);
      measured[0] = -1;
      check(paint.breakText(chars, 2, 0, 80, measured) == 0 && measured[0] == 0 && measured[1] == 7);
      check(paint.breakText(chars, 2, 0, 80, new float[0]) == 0);
      invalid(() -> paint.breakText(chars, 3, 0, 80, measured));
      // A zero prefix still has to fill the requested advances.
      measured[0] = -1;
      check(paint.getRunCharacterAdvance(chars, 1, 2, 0, 2, false, 1, measured, 0) == 0);
      check(measured[0] == paint.measureText("b") && measured[1] == 7);
    }
  }
  private static void firstMeasurements() {
    Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    p.setTextSize(19.25f);
    String[] labels = {
        "Row 12", "Cr\u00e8me br\u00fbl\u00e9e", "a\u0301", "\u4f4d\u7f6e 7", "A\u00adB",
        "\u0628\u0628 Aa", "A\u200bB", "\ud83d\udc69\u200d\ud83d\udcbb", "Line ".repeat(29)
    };
    float[] first = new float[labels.length];
    for (int i = 0; i < labels.length; ++i) first[i] = p.measureText(labels[i]);

    // A newly measured label must agree with the same text after many
    // measurements. Reuse the caller's array, including its unused suffix.
    char[] scratch = new char[192];
    for (int pass = 0; pass < 32; ++pass) {
      for (int i = labels.length - 1; i >= 0; --i) {
        String s = labels[i];
        s.getChars(0, s.length(), scratch, 3);
        check(p.measureText(scratch, 3, s.length()) == first[i]);
        check(p.measureText("[" + s + "]", 1, s.length() + 1) == first[i]);
        check(p.measureText(s) == first[i]);
      }
    }
    Paint copy = new Paint(p);
    copy.setTypeface(Typeface.MONOSPACE);
    copy.setTextSize(11.5f);
    copy.setSubpixelText(false);
    for (int i = 0; i < labels.length; ++i) {
      copy.measureText(labels[i]);
      check(p.measureText(labels[i]) == first[i]);
    }
  }

  private static void arrayRuns() {
    // Reuse one array across different scripts. Keep both the shaping
    // context and the output position independent of the array boundaries.
    char[] chars = new char[64];
    float[] expected = new float[64], actual = new float[64];
    for (Paint p : new Paint[]{new Paint(), new TextPaint()}) {
      for (String word : new String[]{"Platform 12", "\u0628\u0628\u0628", "a\u0301\ud83c\udf37", "Wi", ""}) {
        String label = "!" + word + "?";
        label.getChars(0, label.length(), chars, 2);
        int start = 3, end = start + word.length();
        String snapshot = new String(chars);
        for (boolean rtl : new boolean[]{false, true}) {
          for (int i = start; i <= end; ++i) {
            java.util.Arrays.fill(expected, -1);
            java.util.Arrays.fill(actual, -1);
            float width = p.getRunCharacterAdvance(snapshot, start, end, 2, end + 1, rtl, i, expected, 5);
            check(p.getRunCharacterAdvance(chars, start, end, 2, end + 1, rtl, i, actual, 5) == width);
            check(java.util.Arrays.equals(expected, actual));
            check(p.getRunAdvance(chars, start, end, 2, end + 1, rtl, i) == width);
            check(p.getOffsetForAdvance(chars, start, end, 2, end + 1, rtl, width)
                == p.getOffsetForAdvance(snapshot, start, end, 2, end + 1, rtl, width));
            for (int option : new int[]{Paint.CURSOR_AT, Paint.CURSOR_BEFORE, Paint.CURSOR_AFTER,
                Paint.CURSOR_AT_OR_BEFORE, Paint.CURSOR_AT_OR_AFTER}) {
              check(p.getTextRunCursor(chars, start, word.length(), rtl, i, option)
                  == p.getTextRunCursor(snapshot, start, end, rtl, i, option));
            }
          }
        }
        check(snapshot.equals(new String(chars)));
      }
      invalid(() -> p.getTextWidths(chars, 1, chars.length, actual));
      invalid(() -> p.getRunCharacterAdvance(chars, 1, 5, 0, 6, false, 4, actual, actual.length - 3));
      invalid(() -> p.getOffsetForAdvance(chars, 1, 6, 2, 7, true, 0));
      invalid(() -> p.getTextRunCursor(chars, 1, chars.length, true, 2, Paint.CURSOR_AFTER));
      invalid(() -> p.getTextRunCursor(chars, 1, 5, false, 0, Paint.CURSOR_AT));
      invalid(() -> p.getTextRunCursor(chars, 1, 5, false, 3, -1));
      invalid(() -> p.breakText(chars, 0, Integer.MIN_VALUE, 12, null));
    }
    // An application can override the CharSequence overloads on Paint.
    Paint custom = new TextPaint() {
      @Override public int getTextWidths(CharSequence text, int start, int end, float[] out) {
        return text.charAt(start);
      }
      @Override public float getRunAdvance(CharSequence text, int start, int end,
                                            int first, int limit, boolean rtl, int offset) {
        return 100 + offset;
      }
      @Override public int getOffsetForAdvance(CharSequence text, int start, int end,
                                               int first, int limit, boolean rtl, float pos) {
        return 200 + start;
      }
      @Override public int getTextRunCursor(CharSequence text, int first, int limit, boolean rtl,
                                            int offset, int option) {
        return 300 + limit;
      }
      @Override public int breakText(CharSequence text, int start, int end,
                                     boolean forward, float max, float[] out) {
        return forward ? end : start;
      }
    };
    chars[2] = 'y';
    check(custom.getTextWidths(chars, 2, 3, actual) == 'y');
    check(custom.getRunAdvance(chars, 2, 5, 0, 6, false, 4) == 104);
    check(custom.getOffsetForAdvance(chars, 2, 5, 0, 6, false, 8) == 202);
    check(custom.getTextRunCursor(chars, 2, 5, false, 4, Paint.CURSOR_AFTER) == 307);
    check(custom.breakText(chars, 2, -3, 100, null) == 2);
  }

  private static void revisitSizes() {
    String label = "Wi-Fi 12\u00a0\u2014 \u4f4d\u7f6e";
    int[] flags = {0, Paint.ANTI_ALIAS_FLAG, Paint.SUBPIXEL_TEXT_FLAG,
        Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG};
    Typeface[] faces = {Typeface.SERIF, Typeface.DEFAULT_BOLD, Typeface.MONOSPACE};
    Paint p = new Paint();
    float[] widths = new float[faces.length * flags.length * 24];
    float[] spacing = new float[widths.length], cells = new float[label.length()];
    // Populate different sizes in one order and revisit them in another.
    for (int pass = 0; pass < 2; ++pass) {
      for (int i = 0; i < widths.length; ++i) {
        int index = pass == 0 ? i : widths.length - 1 - i;
        int style = index / flags.length;
        float size = 10.125f + (style / faces.length) * 0.375f;
        p.setFlags(flags[index % flags.length]);
        p.setTypeface(faces[style % faces.length]);
        p.setTextSize(size);
        check(p.getTextSize() == size);
        if (pass == 0) {
          widths[index] = p.measureText(label);
          spacing[index] = p.getFontSpacing();
          p.getTextWidths(label, cells);
        }
        check(p.measureText(label) == widths[index]);
        check(p.getFontSpacing() == spacing[index]);
      }
    }
  }

  // Start on one shared paint, then enter the same new CJK blocks at
  // different sizes. The host shares its character map across sizes.
  private static void sharedMixedWidths() throws Exception {
    Paint[] paints = new Paint[32];
    String[] labels = new String[paints.length];
    float[] cell = new float[1];
    for (int i = 0; i < paints.length; ++i) {
      Paint p = paints[i] = new Paint();
      p.setTextSize(16 + 1.25f * i);
      p.getTextWidths("A", cell);
      labels[i] = i == 0 ? "\u03c0\u0416\u00f1\u610f\u56f3"
          : "\u03c0\u0416\u00f1" + (char) (0x4e00 + 256 * i) + (char) (0x7000 + 256 * i);
    }
    float[][] widths = new float[6][paints.length];
    var start = new java.util.concurrent.CyclicBarrier(widths.length);
    var pool = java.util.concurrent.Executors.newFixedThreadPool(widths.length);
    try {
      var tasks = new java.util.ArrayList<java.util.concurrent.Future<?>>();
      for (int id = 0; id < widths.length; ++id) {
        int reader = id;
        tasks.add(pool.submit(() -> {
          for (int i = 0; i < paints.length; ++i) {
            Paint p = paints[i == 0 ? 0 : (i + reader) % paints.length];
            start.await(10, java.util.concurrent.TimeUnit.SECONDS);
            widths[reader][i] = p.measureText(labels[i]);
          }
          return null;
        }));
      }
      for (var task : tasks) task.get();
    } finally {
      pool.shutdownNow();
    }

    // The runtime can select approximate widths even on a host with fonts.
    // Identify that mode using two unrelated ASCII cells at the same size.
    float[] probe = new float[2];
    paints[0].getTextWidths("iW", probe);
    boolean approximate = probe[0] == 0.55f * paints[0].getTextSize() && probe[1] == probe[0];
    // Consult Java2D only after the readers finish, without reusing Paint's cache.
    var context = new java.awt.font.FontRenderContext(null, false, false);
    var font = approximate ? null : new java.awt.Font(java.awt.Font.SANS_SERIF, java.awt.Font.PLAIN, 16);
    for (int reader = 0; reader < widths.length; ++reader) {
      for (int i = 0; i < paints.length; ++i) {
        float size = paints[i == 0 ? 0 : (i + reader) % paints.length].getTextSize();
        float expected = font == null ? 0.55f * size * labels[i].length()
            : (float) font.deriveFont(size).getStringBounds(labels[i], context).getWidth();
        check(widths[reader][i] == expected);
      }
    }
  }

  // Several views can first touch the same large font at the same time.
  // Every reader should see the complete advances on both the first and
  // subsequent measurements, even when another reader asks for cells.
  private static void sharedLargeFonts() throws Exception {
    String label = "AZ wiI #845";
    int readers = 6;
    var pool = java.util.concurrent.Executors.newFixedThreadPool(readers);
    var start = new java.util.concurrent.CyclicBarrier(readers);
    try {
      var tasks = new java.util.ArrayList<java.util.concurrent.Future<float[]>>();
      for (int id = 0; id < readers; ++id) {
        boolean cellsFirst = (id & 1) != 0;
        tasks.add(pool.submit(() -> {
          float[] cells = new float[label.length()];
          float[] results = new float[3 * 96];
          Paint p = new Paint();
          for (int i = 0; i < results.length / 3; ++i) {
            p.setTypeface((i & 1) == 0 ? Typeface.DEFAULT : Typeface.SERIF);
            p.setTextSize(48.125f + i * 0.25f);
            p.setAntiAlias((i & 2) != 0);
            p.setSubpixelText((i & 4) != 0);
            start.await(10, java.util.concurrent.TimeUnit.SECONDS);
            if (cellsFirst) p.getTextWidths(label, cells);
            results[3 * i] = p.measureText(label);
            if (!cellsFirst) p.getTextWidths(label, cells);
            for (float cell : cells) results[3 * i + 1] += cell;
            results[3 * i + 2] = p.measureText(label);
          }
          return results;
        }));
      }
      float[] first = tasks.get(0).get();
      for (int i = 0; i < first.length; i += 3) {
        check(first[i] > 0 && first[i] == first[i + 2]);
        // Without configured fonts the whole label uses one multiply.
        // Summing its per-character estimates rounds after each addition.
        float cell = 0.55f * (48.125f + (i / 3) * 0.25f);
        float sum = 0;
        for (int j = 0; j < label.length(); ++j) sum += cell;
        check(first[i] == first[i + 1] || (first[i] == cell * label.length() && first[i + 1] == sum));
      }
      for (var task : tasks) check(Arrays.equals(first, task.get()));
    } finally {
      pool.shutdownNow();
    }
  }

  public static void main(String[] args) throws Exception {
    sharedMixedWidths();
    firstMeasurements();
    emptyRanges();
    revisitSizes();
    sharedLargeFonts();
    arrayRuns();
    Paint p = new Paint();
    for (Typeface font : new Typeface[]{Typeface.DEFAULT, Typeface.SERIF, Typeface.MONOSPACE})
      for (float size : new float[]{11.5f, 24, 51}) for (boolean subpixel : new boolean[]{false, true}) {
        p.setTypeface(font);
        p.setTextSize(size);
        p.setSubpixelText(subpixel);
        check(p.isSubpixelText() == subpixel);
        widths(p);
        for (String s : new String[]{"a\u200bb", "soft\u00adhyphen", "a\ufeffb", "a\u2060b", "1\ufe0f\u20e3"}) {
          float[] advances = new float[s.length()];
          check(p.getTextWidths(s, advances) == s.length());
          float sum = 0;
          for (float value : advances) sum += value;
          near(sum, p.measureText(s));
        }
        clusters(p, "a\u0301");
        clusters(p, "\ud83c\udf37");
        clusters(p, "\ud83d\udc69\u200d\ud83d\udcbb");
        clusters(p, "\ud83c\udde6\ud83c\uddfa");
        rtl(p);
        contextualWidths(p);
      }
    copiedSizes();
    editedSnapshots();
    combiningWidths(p);
    ranges();
    System.out.println("CASES text widths and grapheme cursors " + checks);
  }
}
