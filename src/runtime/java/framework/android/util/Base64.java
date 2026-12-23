package android.util;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Objects;

/** Android 12L Base64 flags and line termination, with a JDK codec fallback. */
public final class Base64 {
  public static final int DEFAULT = 0, NO_PADDING = 1, NO_WRAP = 2, CRLF = 4, URL_SAFE = 8, NO_CLOSE = 16;
  private static final String ALPHANUMERIC = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
  private static final byte[] STANDARD = alphabet("+/"), WEB_SAFE = alphabet("-_");
  private static final byte[] SEXTET = sextets();
  private Base64() {}
  private static byte[] sextets() {
    byte[] values = new byte[256];
    Arrays.fill(values, (byte) -1);
    String chars = ALPHANUMERIC + "+/";
    for (int i = 0; i < chars.length(); ++i) values[chars.charAt(i)] = (byte) i;
    return values;
  }
  // AOSP marks everything outside the selected alphabet SKIP. Keep '='
  // for the JDK decoder to validate, even when surrounded by skipped bytes.
  private static byte[] alphabet(String extra) {
    byte[] keep = new byte[256];
    String accepted = ALPHANUMERIC + "=" + extra;
    for (int i = 0; i < accepted.length(); i++) keep[accepted.charAt(i)] = 1;
    return keep;
  }
  public static byte[] decode(String text, int flags) {
    return decode(text.getBytes(StandardCharsets.UTF_8), flags);
  }
  public static byte[] decode(byte[] input, int flags) { return decode(input, 0, input.length, flags); }
  public static byte[] decode(byte[] input, int offset, int length, int flags) {
    Objects.checkFromIndexSize(offset, length, input.length);
    boolean url = (flags & URL_SAFE) != 0;
    if (!url && length > 77 && input[offset + length - 1] == '\n') {
      byte[] wrapped = decodeLines(input, offset, length);
      if (wrapped != null) return wrapped;
    }
    var decoder = url ? java.util.Base64.getUrlDecoder() : java.util.Base64.getDecoder();
    byte[] keep = url ? WEB_SAFE : STANDARD;
    int count = 0;
    int end = offset + length;
    // A single terminated line only needs a slice, with no filtering copy.
    while (end > offset && keep[input[end - 1] & 255] == 0) end--;
    for (int i = offset; i < end; i++) count += keep[input[i] & 255];
    if (count == end - offset)
      return decoder.decode(count == input.length ? input : Arrays.copyOfRange(input, offset, end));
    // MIME can skip line breaks directly, but it accepts surplus padding
    // and rejects separated padding. Restrict it to complete quartets
    // with all '=' bytes (at most two) contiguous at the end.
    if (!url && length == input.length && (count & 3) == 0) {
      int dataEnd = end;
      if (dataEnd > 0 && input[dataEnd - 1] == '=') dataEnd--;
      if (dataEnd > 0 && input[dataEnd - 1] == '=') dataEnd--;
      int i = 0;
      while (i < dataEnd && input[i] != '=') i++;
      if (i == dataEnd) return java.util.Base64.getMimeDecoder().decode(input);
    }
    byte[] filtered = new byte[count];
    int out = 0;
    for (int i = offset; i < end; i++)
      if (keep[input[i] & 255] != 0) filtered[out++] = input[i];
    return decoder.decode(filtered);
  }
  // Android writes 76 base64 characters per line. Handle only complete
  // quartets and consistent LF or CRLF separators. Anything else goes
  // through the general Android skip and padding rules above.
  private static byte[] decodeLines(byte[] input, int offset, int length) {
    int newline = input[offset + 76] == '\r' ? 2 : 1;
    int width = 76 + newline;
    // Count lines before the last, even when the last is full.
    int full = (length - 1) / width;
    int tail = length - full * width - newline;
    if (tail <= 0 || (tail & 3) != 0) return null;
    int last = offset + length - newline - 4;
    int pad = input[last + 3] == '=' ? (input[last + 2] == '=' ? 2 : 1) : 0;
    // Only the last quartet allows padding. An invalid sextet is -1,
    // so its sign bit survives the shifts and ORs in both checks.
    int finalBits = SEXTET[input[last] & 255] << 18 | SEXTET[input[last + 1] & 255] << 12;
    if (pad < 2) finalBits |= SEXTET[input[last + 2] & 255] << 6;
    if (pad == 0) finalBits |= SEXTET[input[last + 3] & 255];
    if (finalBits < 0) return null;
    // Validate every separator and symbol before allocating the result.
    for (int line = 0; line <= full; ++line) {
      int end = line == full ? offset + length : offset + (line + 1) * width;
      if (input[end - 1] != '\n' || newline == 2 && input[end - 2] != '\r') return null;
      int stop = line == full ? last : end - newline;
      int invalid = 0;
      for (int i = offset + line * width; i < stop; i++) invalid |= SEXTET[input[i] & 255];
      if (invalid < 0) return null;
    }
    byte[] output = new byte[(76 * full + tail) / 4 * 3 - pad];
    int out = 0;
    for (int line = 0; line <= full; ++line) {
      int in = offset + line * width;
      int stop = line == full ? last : in + 76;
      while (in < stop) {
        int bits = SEXTET[input[in++] & 255] << 18 | SEXTET[input[in++] & 255] << 12
            | SEXTET[input[in++] & 255] << 6 | SEXTET[input[in++] & 255];
        output[out++] = (byte) (bits >> 16);
        output[out++] = (byte) (bits >> 8);
        output[out++] = (byte) bits;
      }
    }
    output[out++] = (byte) (finalBits >> 16);
    if (pad < 2) output[out++] = (byte) (finalBits >> 8);
    if (pad == 0) output[out] = (byte) finalBits;
    return output;
  }
  public static byte[] encode(byte[] input, int flags) { return encode(input, 0, input.length, flags); }
  public static byte[] encode(byte[] input, int offset, int length, int flags) {
    Objects.checkFromIndexSize(offset, length, input.length);
    var encoder = (flags & URL_SAFE) != 0 ? java.util.Base64.getUrlEncoder() : java.util.Base64.getEncoder();
    if ((flags & NO_PADDING) != 0) encoder = encoder.withoutPadding();
    byte[] source = length == input.length ? input : Arrays.copyOfRange(input, offset, offset + length);
    if ((flags & NO_WRAP) != 0 || length == 0) return encoder.encode(source);
    // Android terminates every line, including the last. Encode into the
    // final array and move lines backwards to avoid overwriting unread data.
    long chars = (flags & NO_PADDING) != 0 ? (4L * length + 2) / 3 : (length + 2L) / 3 * 4;
    int lines = (int) ((chars + 75) / 76);
    int newline = (flags & CRLF) != 0 ? 2 : 1;
    byte[] wrapped = new byte[Math.toIntExact(chars + lines * newline)];
    int end = encoder.encode(source, wrapped);
    for (int line = lines - 1; line >= 0; line--) {
      int start = line * 76;
      int out = end + line * newline;
      if (line != 0) System.arraycopy(wrapped, start, wrapped, start + line * newline, end - start);
      if (newline == 2) wrapped[out++] = '\r';
      wrapped[out] = '\n';
      end = start;
    }
    return wrapped;
  }
  public static String encodeToString(byte[] input, int flags) {
    return new String(encode(input, flags), StandardCharsets.US_ASCII);
  }
  public static String encodeToString(byte[] input, int offset, int length, int flags) {
    return new String(encode(input, offset, length, flags), StandardCharsets.US_ASCII);
  }
}
