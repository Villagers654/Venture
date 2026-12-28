package android.widget;

import android.graphics.Paint;
import android.text.SpannableStringBuilder;
import java.util.Arrays;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Venture has no Layout producer. Measure only the paragraphs reached by this
 * key and use grapheme boundaries for both wrapping and cursor placement.
 */
final class EditTextLines {
  private static final Pattern CHARACTER = Pattern.compile("\\X");
  private final CharSequence text;
  private final Matcher characters;
  private final Paint paint;
  private final int width;
  private final float[] ascii = new float[128];
  private final long revision;
  private int caret;
  private int fontHeight;
  private int[] starts = new int[8], ends = new int[8];
  private int limit, last, line;
  private boolean rtl;
  // Keep the desired horizontal position across short lines on successive pages.
  float column = Float.NaN;
  int columnAt;

  private EditTextLines(EditText view, long revision, int width, int offset) {
    text = view.getText();
    this.revision = revision;
    this.width = width;
    characters = CHARACTER.matcher(text);
    paint = view.linePaint();
    paragraph(first(offset));
  }

  static EditTextLines at(EditText view, int offset) {
    long revision = SpannableStringBuilder.ventureTextRevision(view.getText());
    int width = view.isHorizontallyScrollable() || view.getWidth() <= 0 ? 0
        : Math.max(1, view.getWidth() - view.getPaddingLeft() - view.getPaddingRight());
    var lines = view.keyLines;
    if (lines == null || lines.text != view.getText() || lines.revision != revision || lines.width != width
        || !lines.sameFont(view)) {
      lines = new EditTextLines(view, revision, width, offset);
      view.keyLines = revision < 0 ? null : lines;
    } else if (offset < lines.starts[0] || offset > lines.limit) {
      lines.paragraph(lines.first(offset));
    }
    lines.caret = offset;
    int found = Arrays.binarySearch(lines.starts, 0, lines.last + 1, offset);
    lines.line = found >= 0 ? found : -found - 2;
    return lines;
  }

  boolean sameFont(TextView view) {
    return paint.getTextSize() == view.getTextSize() && paint.getTypeface() == view.getTypeface();
  }

  int fontHeight() {
    if (fontHeight == 0) fontHeight = paint.getFontMetricsInt(null);
    return fontHeight;
  }

  private int first(int pos) {
    while (pos > 0 && text.charAt(pos - 1) != '\n') --pos;
    return pos;
  }

  private float advance(int start, int end, float x) {
    char c = text.charAt(start);
    if (c == '\t') return 20 - x % 20;  // Default tab increment in Android Layout.
    if (c >= ascii.length || end != start + 1) return paint.measureText(text, start, end);
    if (ascii[c] == 0) ascii[c] = paint.measureText(text, start, end);
    return ascii[c];
  }

  private boolean rightToLeft(int start, int end) {
    for (int i = start; i < end;) {
      int cp = Character.codePointAt(text, i);
      switch (Character.getDirectionality(cp)) {
        case Character.DIRECTIONALITY_LEFT_TO_RIGHT: return false;
        case Character.DIRECTIONALITY_RIGHT_TO_LEFT, Character.DIRECTIONALITY_RIGHT_TO_LEFT_ARABIC: return true;
      }
      i += Character.charCount(cp);
    }
    return false;
  }

  private void paragraph(int start) {
    starts[0] = start;
    last = 0;
    limit = start;
    while (limit < text.length() && text.charAt(limit) != '\n') ++limit;
    int end = limit;
    if (end < text.length() && end > start && text.charAt(end - 1) == '\r') --end;
    rtl = rightToLeft(start, end);
    if (width > 0 && start < end) {
      int previous = start, space = -1, afterSpace = -1;
      float x = 0;
      characters.region(start, end);
      while (characters.find()) {
        int at = characters.start(), next = characters.end();
        char c = text.charAt(at);
        x += advance(at, next, x);
        if (c == ' ' || c == '\t') {
          space = at;
          afterSpace = next;
        } else if (at > starts[last] && x > width) {
          // The offset at a soft break belongs to the next line. As in
          // Selection.findEdge, stop one character before it on this line.
          boolean word = afterSpace > starts[last];
          ends[last] = word ? space : previous;
          if (++last == starts.length) {
            starts = Arrays.copyOf(starts, last * 2);
            ends = Arrays.copyOf(ends, last * 2);
          }
          starts[last] = word ? afterSpace : at;
          characters.region(starts[last], end);
          afterSpace = -1;
          x = 0;
          continue;
        }
        previous = at;
      }
    }
    ends[last] = end;
  }

  int edge(boolean right) { return right == rtl ? starts[line] : ends[line]; }

  int page(EditText view, boolean down) {
    int height = Math.max(1, view.getLineHeight());
    int steps = 1 + Math.max(0, view.getHeight() - 1) / height;
    if (Float.isNaN(column) || caret != columnAt) {
      column = 0;
      characters.region(starts[line], ends[line]);
      while (characters.find() && characters.end() <= caret)
        column += advance(characters.start(), characters.end(), column);
    }
    while (steps-- > 0) {
      if (down && line < last) ++line;
      else if (!down && line > 0) --line;
      else {
        boolean wasRtl = rtl;
        if (down) {
          if (limit == text.length()) {
            column = Float.NaN;
            return limit;
          }
          paragraph(limit + 1);
          line = 0;
        } else {
          if (starts[0] == 0) {
            column = Float.NaN;
            return 0;
          }
          paragraph(first(starts[0] - 1));
          line = last;
        }
        if (wasRtl != rtl) column = 0;
      }
    }
    float x = 0;
    characters.region(starts[line], ends[line]);
    while (characters.find()) {
      float distance = advance(characters.start(), characters.end(), x);
      if (x + distance * 0.5f >= column) return characters.start();
      x += distance;
    }
    return ends[line];
  }
}
