package android.text;
public final class TextUtils {
  public enum TruncateAt { START, MIDDLE, END, MARQUEE, END_SMALL }
  public static final int CAP_MODE_CHARACTERS = 0x1000, CAP_MODE_WORDS = 0x2000, CAP_MODE_SENTENCES = 0x4000;
  /** AOSP: the length without leading and trailing characters at or below ' '. */
  public static int getTrimmedLength(CharSequence s) {
    int len = s.length(), start = 0;
    while (start < len && s.charAt(start) <= ' ') start++;
    int end = len;
    while (end > start && s.charAt(end - 1) <= ' ') end--;
    return end - start;
  }
  public static void getChars(CharSequence s, int start, int end, char[] dest, int offset) {
    java.util.Objects.requireNonNull(s);
    if (s instanceof String text) text.getChars(start, end, dest, offset);
    else if (s instanceof StringBuilder builder) builder.getChars(start, end, dest, offset);
    else if (s instanceof StringBuffer buffer) buffer.getChars(start, end, dest, offset);
    else if (s instanceof GetChars bulk) bulk.getChars(start, end, dest, offset);
    else for (int i = start; i < end; i++) dest[offset++] = s.charAt(i);
  }
  public static String substring(CharSequence s, int start, int end) {
    if (s instanceof String text) return text.substring(start, end);
    if (s instanceof StringBuilder builder) return builder.substring(start, end);
    if (s instanceof StringBuffer buffer) return buffer.substring(start, end);
    if (s.getClass() == SpannableStringBuilder.class) return ((SpannableStringBuilder) s).substring(start, end);
    if (s instanceof SpannableStringInternal fixed) return fixed.toString().substring(start, end);
    char[] chars = new char[end - start];
    getChars(s, start, end, chars, 0);
    return new String(chars);
  }
  public static int indexOf(CharSequence s, char ch) { return indexOf(s, ch, 0); }
  public static int indexOf(CharSequence s, char ch, int start) {
    if (s instanceof String string) return string.indexOf(ch, start);
    return indexOf(s, ch, start, s.length());
  }
  public static int indexOf(CharSequence s, char ch, int start, int end) {
    if (s instanceof String text && start >= 0 && start <= end && end <= text.length())
      return text.indexOf(ch, start, end);
    for (int i = Math.max(start, 0); i < end; i++)
      if (s.charAt(i) == ch) return i;
    return -1;
  }
  public static int lastIndexOf(CharSequence s, char ch) { return lastIndexOf(s, ch, s.length() - 1); }
  public static int lastIndexOf(CharSequence s, char ch, int last) {
    if (s instanceof String string) return string.lastIndexOf(ch, last);
    return lastIndexOf(s, ch, 0, last);
  }
  public static int lastIndexOf(CharSequence s, char ch, int start, int last) {
    if (last < 0) return -1;
    if (last >= s.length()) last = s.length() - 1;
    for (int i = last; i >= Math.max(start, 0); i--)
      if (s.charAt(i) == ch) return i;
    return -1;
  }
  public static int indexOf(CharSequence s, CharSequence needle) {
    if (s instanceof String text && needle instanceof String match) return text.indexOf(match);
    return indexOf(s, needle, 0, s.length());
  }
  public static int indexOf(CharSequence s, CharSequence needle, int start) { return indexOf(s, needle, start, s.length()); }
  /** AOSP: the first match of needle at or after start that ends by end. */
  public static int indexOf(CharSequence s, CharSequence needle, int start, int end) {
    int length = needle.length();
    if (length == 0) return start;
    if (s instanceof String text && needle instanceof String match) {
      int from = Math.max(start, 0), to = Math.min(end, text.length());
      return from > to ? -1 : text.indexOf(match, from, to);
    }
    char first = needle.charAt(0);
    for (;;) {
      start = indexOf(s, first, start);
      if (start < 0 || start > end - length) return -1;
      if (regionMatches(s, start, needle, 0, length)) return start;
      start++;
    }
  }
  public static boolean regionMatches(CharSequence one, int toffset, CharSequence two, int ooffset, int len) {
    if (toffset < 0 || ooffset < 0 || toffset + len > one.length() || ooffset + len > two.length()) return false;
    for (int i = 0; i < len; i++)
      if (one.charAt(toffset + i) != two.charAt(ooffset + i)) return false;
    return true;
  }
  /** AOSP: the offset one character (a whole surrogate pair) before offset. */
  public static int getOffsetBefore(CharSequence text, int offset) {
    if (offset <= 1) return 0;
    char c = text.charAt(offset - 1);
    if (Character.isLowSurrogate(c) && Character.isHighSurrogate(text.charAt(offset - 2))) return offset - 2;
    return offset - 1;
  }
  /** AOSP: the offset one character (a whole surrogate pair) after offset. */
  public static int getOffsetAfter(CharSequence text, int offset) {
    int len = text.length();
    if (offset >= len - 1) return len;
    char c = text.charAt(offset);
    if (Character.isHighSurrogate(c) && Character.isLowSurrogate(text.charAt(offset + 1))) return offset + 2;
    return offset + 1;
  }
  /** AOSP: which requested CAP_MODE_* apply to text typed at off (start of a paragraph, word or sentence). */
  public static int getCapsMode(CharSequence cs, int off, int reqModes) {
    if (off < 0) return 0;
    int mode = reqModes & CAP_MODE_CHARACTERS;
    if ((reqModes & (CAP_MODE_WORDS | CAP_MODE_SENTENCES)) == 0) return mode;
    // The common query is in the middle of a word. There is no
    // punctuation or whitespace to scan after a letter or number.
    if (off > 0 && Character.isLetterOrDigit(cs.charAt(off - 1))) return mode;
    return scanCapsMode(cs, off, reqModes, mode);
  }
  private static int scanCapsMode(CharSequence cs, int off, int reqModes, int mode) {
    int i = off;
    char c;
    // Back over allowed opening punctuation.
    for (; i > 0; i--) {
      c = cs.charAt(i - 1);
      if (c != '"' && c != '\'' && Character.getType(c) != Character.START_PUNCTUATION) break;
    }
    // Start of paragraph, with optional whitespace.
    int j = i;
    while (j > 0 && ((c = cs.charAt(j - 1)) == ' ' || c == '\t')) j--;
    if (j == 0 || cs.charAt(j - 1) == '\n') return mode | CAP_MODE_WORDS | CAP_MODE_SENTENCES;
    if ((reqModes & CAP_MODE_SENTENCES) == 0) return i != j ? mode | CAP_MODE_WORDS : mode;
    if (i == j) return mode; // a sentence starts only after a space
    // Back over allowed closing punctuation.
    for (; j > 0; j--) {
      c = cs.charAt(j - 1);
      if (c != '"' && c != '\'' && Character.getType(c) != Character.END_PUNCTUATION) break;
    }
    if (j > 0) {
      c = cs.charAt(j - 1);
      if (c == '.' || c == '?' || c == '!') {
        // A period inside the word marks an abbreviation (e.g.), not a sentence end.
        if (c == '.')
          for (int k = j - 2; k >= 0; k--) {
            c = cs.charAt(k);
            if (c == '.') return mode;
            if (!Character.isLetter(c)) break;
          }
        return mode | CAP_MODE_SENTENCES;
      }
    }
    return mode;
  }
  public static boolean isEmpty(CharSequence s) {
    return s == null || s.length() == 0;
  }
  public static boolean isDigitsOnly(CharSequence s) {
    for (int i = 0; i < s.length();) {
      int cp = Character.codePointAt(s, i);
      if (!Character.isDigit(cp)) return false;
      i += Character.charCount(cp);
    }
    return true;
  }
  public static boolean isGraphic(CharSequence s) {
    for (int i = 0; i < s.length();) {
      int cp = Character.codePointAt(s, i);
      if (graphic(cp)) return true;
      i += Character.charCount(cp);
    }
    return false;
  }
  @Deprecated public static boolean isGraphic(char c) { return graphic(c); }
  private static boolean graphic(int codePoint) {
    return switch (Character.getType(codePoint)) {
      case Character.CONTROL, Character.FORMAT, Character.SURROGATE, Character.UNASSIGNED,
          Character.LINE_SEPARATOR, Character.PARAGRAPH_SEPARATOR, Character.SPACE_SEPARATOR -> false;
      default -> true;
    };
  }
  public static String htmlEncode(String s) {
    StringBuilder result = null;
    int start = 0;
    for (int i = 0; i < s.length(); i++) {
      String escape = switch (s.charAt(i)) {
        case '<' -> "&lt;";
        case '>' -> "&gt;";
        case '&' -> "&amp;";
        case '\'' -> "&#39;";
        case '"' -> "&quot;";
        default -> null;
      };
      if (escape == null) continue;
      if (result == null) result = new StringBuilder(s.length());
      result.append(s, start, i).append(escape);
      start = i + 1;
    }
    return result == null ? s : result.append(s, start, s.length()).toString();
  }
  public static boolean equals(CharSequence a, CharSequence b) {
    if (a == b) return true;
    if (a == null || b == null) return false;
    if (a instanceof String && b instanceof String) return a.equals(b);
    if (a instanceof String text) return text.contentEquals(b);
    if (b instanceof String text) return text.contentEquals(a);
    if (a.length() != b.length()) return false;
    if (a instanceof StringBuilder left && b instanceof StringBuilder right) return left.compareTo(right) == 0;
    return regionMatches(a, 0, b, 0, a.length());
  }
  // StringJoiner snapshots its delimiter. Append other CharSequences at
  // each boundary so mutable delimiters retain their existing behavior.
  public static String join(CharSequence delimiter, Iterable<?> tokens) {
    if (delimiter instanceof String text) {
      var joiner = new java.util.StringJoiner(text);
      for (Object token : tokens) joiner.add(String.valueOf(token));
      return joiner.toString();
    }
    var it = tokens.iterator();
    if (!it.hasNext()) return "";
    var b = new StringBuilder().append(it.next());
    while (it.hasNext()) b.append(delimiter).append(it.next());
    return b.toString();
  }
  public static String join(CharSequence delimiter, Object[] tokens) {
    if (tokens.length == 0) return "";
    if (delimiter instanceof String text) {
      var joiner = new java.util.StringJoiner(text);
      for (Object token : tokens) joiner.add(String.valueOf(token));
      return joiner.toString();
    }
    var b = new StringBuilder().append(tokens[0]);
    for (int i = 1; i < tokens.length; i++) b.append(delimiter).append(tokens[i]);
    return b.toString();
  }
  public static String[] split(String text, String regex) {
    return text.isEmpty() ? new String[0] : text.split(regex, -1);
  }
  public static String[] split(String text, java.util.regex.Pattern pattern) {
    return text.isEmpty() ? new String[0] : pattern.split(text, -1);
  }
  public static CharSequence stringOrSpannedString(CharSequence source) {
    if (source == null) return null;
    return source instanceof Spanned ? SpannedString.valueOf(source) : source.toString();
  }
  public static CharSequence concat(CharSequence... parts) {
    if (parts.length == 0) return "";
    if (parts.length == 1) return parts[0];
    for (CharSequence part : parts) {
      if (part instanceof Spanned) {
        var all = new SpannableStringBuilder();
        for (CharSequence text : parts) all.append(text);
        return new SpannedString(all);
      }
    }
    var text = new StringBuilder();
    for (CharSequence part : parts) text.append(part);
    return text.toString();
  }
  /** Copies spans of {@code kind} overlapping [start, end) to {@code dest} at {@code destOffset}. */
  public static void copySpansFrom(Spanned source, int start, int end, Class kind, Spannable dest, int destOffset) {
    if (kind == null) kind = Object.class;
    for (Object span : source.getSpans(start, end, kind)) {
      int st = Math.max(source.getSpanStart(span), start), en = Math.min(source.getSpanEnd(span), end);
      dest.setSpan(span, st - start + destOffset, en - start + destOffset, source.getSpanFlags(span));
    }
  }
  /** View.LAYOUT_DIRECTION_RTL for a right-to-left script, else LTR; null and ROOT are LTR. */
  public static int getLayoutDirectionFromLocale(java.util.Locale locale) {
    if (locale == null || locale.equals(java.util.Locale.ROOT)) return android.util.LayoutDirection.LTR;
    String script = locale.getScript();
    if (script.isEmpty())
      script = com.venture.runtime.LocaleData.script(locale.getLanguage(), locale.getCountry());
    return switch (script) {
      case "Arab", "Hebr", "Thaa", "Syrc", "Nkoo", "Adlm", "Rohg", "Mand", "Samr",
          "Armi", "Avst", "Chrs", "Elym", "Hatr", "Hung", "Khar", "Lydi", "Mani", "Mend",
          "Merc", "Mero", "Narb", "Nbat", "Orkh", "Palm", "Phli", "Phlp", "Phnx", "Prti",
          "Sarb", "Sogd", "Sogo", "Yezi" -> android.util.LayoutDirection.RTL;
      default -> android.util.LayoutDirection.LTR;
    };
  }
}
