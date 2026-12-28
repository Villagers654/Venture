import android.graphics.*;
import android.text.SpannableStringBuilder;
import android.text.TextPaint;

/** The range overloads should match an isolated string in every alignment. */
public final class TextDrawingTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("draw text " + checks);
    ++checks;
  }
  private static final Bitmap pixels = Bitmap.createBitmap(162, 52, Bitmap.Config.ARGB_8888);
  private static final Bitmap other = Bitmap.createBitmap(162, 52, Bitmap.Config.ARGB_8888);
  private static final Canvas base = new Canvas(pixels), candidate = new Canvas(other);

  private static void strings(Paint p, String word, int prefix) {
    var source = "*".repeat(prefix) + word + " !";
    char[] chars = source.toCharArray();
    CharSequence styled = new SpannableStringBuilder(source);
    int end = prefix + word.length();
    check(p.measureText(word) == p.measureText(source, prefix, end));
    check(p.measureText(word) == p.measureText(styled, prefix, end));
    check(p.measureText(word) == p.measureText(chars, prefix, word.length()));
    var expected = new Rect();
    var bounds = new Rect();
    p.getTextBounds(word, 0, word.length(), expected);
    p.getTextBounds(source, prefix, end, bounds);
    check(expected.equals(bounds));
    p.getTextBounds(chars, prefix, word.length(), bounds);
    check(expected.equals(bounds));
    p.getTextBounds(styled, prefix, end, bounds);
    check(expected.equals(bounds));
    for (Paint.Align align : Paint.Align.values()) {
      p.setTextAlign(align);
      float x = align == Paint.Align.LEFT ? 8.5f : align == Paint.Align.RIGHT ? 156.5f : 80.5f;
      float y = 33.25f;
      pixels.eraseColor(0);
      base.drawText(word, x, y, p);
      for (int path = 0; path < 3; ++path) {
        other.eraseColor(0);
        if (path == 0) candidate.drawText(source, prefix, end, x, y, p);
        if (path == 1) candidate.drawText(styled, prefix, end, x, y, p);
        if (path == 2) candidate.drawText(chars, prefix, word.length(), x, y, p);
        check(pixels.sameAs(other));
      }
    }
  }
  private static void fills(Paint p) {
    p.setStyle(Paint.Style.FILL);
    p.setTextAlign(Paint.Align.LEFT);
    Paint reference = new Paint(p) {};
    for (int transform = 0; transform < 5; ++transform) {
      pixels.eraseColor(0);
      other.eraseColor(0);
      for (Canvas c : new Canvas[]{base, candidate}) {
        int save = c.save();
        switch (transform) {
          case 1 -> c.translate(4, 3);
          case 2 -> c.rotate(8, 52, 32);
          case 3 -> c.scale(.83f, 1.42f, 32, 25);
          case 4 -> c.skew(.25f, .1f);
        }
        c.drawText("fi AV fi 72", 2.25f, 28.5f, c == base ? reference : p);
        c.restoreToCount(save);
      }
      check(pixels.sameAs(other));
    }
  }
  private static void customTextPaint() {
    class Custom extends TextPaint {
      int measures;
      @Override public float measureText(String text) {
        measures++;
        return super.measureText(text) + 2;
      }
      @Override public FontMetrics getFontMetrics() {
        var metrics = super.getFontMetrics();
        metrics.ascent = -17.5f;
        metrics.descent = 4.25f;
        metrics.leading = 1;
        return metrics;
      }
    }
    Custom p = new Custom();
    base.drawText("Title", 3, 30, p);
    check(p.measures == 1);
    check(p.measureText(new StringBuilder("[]"), 1, 1) == 2);
    check(p.measureText("[Title]".toCharArray(), 1, 5) == p.measureText("Title"));
    check(p.measures == 4);
    Paint.FontMetricsInt out = new Paint.FontMetricsInt();
    check(p.getFontMetricsInt(out) == 23 && out.ascent == -17 && out.descent == 4);
    check(p.getFontMetricsInt(null) == 23);
  }
  private static void copyConstructor() {
    class Copy extends Paint {
      boolean observed;
      Copy(Paint source) { super(source); }
      @Override public void set(Paint source) {
        observed = getColor() == Color.BLACK && getStyle() == Style.FILL && getTextAlign() == Align.LEFT
            && getStrokeCap() == Cap.BUTT && getStrokeJoin() == Join.MITER && getStrokeMiter() == 4;
        super.set(source);
      }
    }
    Paint p = new Paint();
    p.setStyle(Paint.Style.STROKE);
    p.setColor(Color.WHITE);
    Copy c = new Copy(p);
    check(c.observed && c.getStyle() == Paint.Style.STROKE && c.getColor() == Color.WHITE);
  }
  private static void copiedOptions() {
    Paint source = new Paint();
    Paint target = new Paint();
    for (Paint.Style style : Paint.Style.values()) for (Paint.Align align : Paint.Align.values())
      for (Paint.Cap cap : Paint.Cap.values()) for (Paint.Join join : Paint.Join.values()) {
        source.setStyle(style);
        source.setTextAlign(align);
        source.setStrokeCap(cap);
        source.setStrokeJoin(join);
        target.set(source);
        Paint copy = new Paint(source);
        source.reset();
        for (Paint p : new Paint[]{target, copy}) {
          check(p.getStyle() == style && p.getTextAlign() == align);
          check(p.getStrokeCap() == cap && p.getStrokeJoin() == join);
        }
        check(source.getStyle() == Paint.Style.FILL && source.getTextAlign() == Paint.Align.LEFT);
        check(source.getStrokeCap() == Paint.Cap.BUTT && source.getStrokeJoin() == Paint.Join.MITER);
      }
  }

  public static void main(String[] args) {
    copiedOptions();
    copyConstructor();
    customTextPaint();
    Paint p = new Paint();
    p.setStrokeWidth(1.3f);
    for (int flags : new int[]{0, Paint.ANTI_ALIAS_FLAG, Paint.SUBPIXEL_TEXT_FLAG,
            Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG}) {
      p.setFlags(flags);
      for (Typeface font : new Typeface[]{Typeface.DEFAULT, Typeface.SERIF, Typeface.MONOSPACE}) {
        p.setTypeface(font);
        for (float size : new float[]{12, 22.75f}) {
          p.setTextSize(size);
          Paint.FontMetrics m = p.getFontMetrics();
          check(m.ascent == p.ascent() && m.descent == p.descent());
          check(m.ascent < 0 && m.descent >= 0 && p.getFontSpacing() > 0);
          check(p.getFontMetricsInt(null) == p.getFontMetricsInt(new Paint.FontMetricsInt()));
          float height = p.getFontSpacing();
          m.ascent = 0;
          check(p.ascent() < 0);
          Paint copy = new Paint(p);
          copy.setTextSize(2 * size);
          check(copy.getFontSpacing() > height && p.getFontSpacing() == height);
          copy.set(p);
          check(copy.getFontSpacing() == height);
          fills(p);
          TextPaint styled = new TextPaint();
          styled.set(p);
          fills(styled);
          for (Paint.Style style : Paint.Style.values()) {
            p.setStyle(style);
            p.setColor(0xb527ac6d);
            int offset = 0;
            for (String word : new String[]{"", "A 7", "Ge\u0301nie", "\u0645\u0631\u062d\u0628\u0627", "a\u05d1\u05d2 3", "A\ud83d\ude03C", "\u96ea"})
              strings(p, word, offset++);
          }
        }
      }
    }
    for (int operation = 0; operation < 4; ++operation) {
      boolean threw = false;
      try {
        if (operation == 0) p.measureText("ABC", -1, 2);
        if (operation == 1) p.getTextBounds(new char[2], 1, 2, new Rect());
        if (operation == 2) p.getTextBounds((CharSequence) "OK", 0, 3, new Rect());
        if (operation == 3) candidate.drawText("ABC", 3, 1, 0, 1, p);
      } catch (IndexOutOfBoundsException e) { threw = true; }
      check(threw);
    }
    System.out.println("CASES text drawing " + checks);
  }
}
