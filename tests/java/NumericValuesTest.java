import android.util.Half;
import android.util.LogPrinter;
import android.util.PrintStreamPrinter;
import android.util.PrintWriterPrinter;
import android.util.Printer;
import android.util.Range;
import android.util.Rational;
import android.util.Size;
import android.util.SizeF;
import android.util.StringBuilderPrinter;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;

public final class NumericValuesTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static void invalid(Runnable parse) {
    try { parse.run(); } catch (NumberFormatException expected) { return; }
    throw new AssertionError("expected NumberFormatException");
  }
  private static void halves() {
    for (int i = 0; i <= 65535; i++) {
      short bits = Half.intBitsToHalf(i | 0x12340000);
      check(Half.halfToRawIntBits(bits) == i, "raw encoding");
      int sign = i >>> 15, exponent = (i >>> 10) & 31, fraction = i & 1023;
      float expected = exponent == 31 ? (fraction == 0 ? Float.POSITIVE_INFINITY : Float.NaN)
          : Math.scalb(exponent == 0 ? fraction : 1024 + fraction, Math.max(1, exponent) - 25);
      if (sign == 1) expected = -expected;
      check(Float.compare(expected, Half.toFloat(bits)) == 0, "exact binary16 value");
      check(Half.getExponent(bits) == exponent - 15 && Half.getSignificand(bits) == fraction
          && Half.getSign(bits) == (sign == 0 ? 1 : -1), "parts");
      if (Half.isNaN(bits)) {
        check(!Half.equals(bits, bits) && Half.halfToIntBits(bits) == 0x7e00, "canonical NaN");
        check(Half.valueOf(bits).equals(Half.valueOf(Half.NaN)), "boxed NaN");
        check(Half.round(bits) == (short) (bits | 0x0200) && Half.trunc(bits) == bits, "NaN payload");
      } else {
        check(Half.toHalf(expected) == bits, "round trip");
        check(Half.toFloat(Half.round(bits)) == Math.rint(expected), "nearest even");
        check(Half.toFloat(Half.floor(bits)) == Math.floor(expected)
            && Half.toFloat(Half.ceil(bits)) == Math.ceil(expected), "directed rounding");
      }
    }
    check(Half.equals(Half.POSITIVE_ZERO, Half.NEGATIVE_ZERO)
        && Half.compare(Half.POSITIVE_ZERO, Half.NEGATIVE_ZERO) > 0
        && !Half.valueOf(Half.NEGATIVE_ZERO).equals(Half.valueOf(Half.POSITIVE_ZERO)), "zero order");
    check(Half.min(Half.POSITIVE_ZERO, Half.NEGATIVE_ZERO) == Half.NEGATIVE_ZERO
        && Half.max(Half.NEGATIVE_ZERO, Half.POSITIVE_ZERO) == Half.POSITIVE_ZERO, "zero extrema");
    check(Half.toHalf(0x1.002p0f) == 0x3c00 && Half.toHalf(0x1.006p0f) == 0x3c02, "halfway ties");
    check(Half.toHalf(65520f) == Half.POSITIVE_INFINITY && Half.toHalf(-0x1p-25f) == Half.NEGATIVE_ZERO,
        "overflow and underflow");
    check(Half.toHexString(Half.MIN_VALUE).equals("0x0.1p-14")
        && Half.toHexString(Half.NEGATIVE_ZERO).equals("-0x0.0p0"), "hex strings");
    check(Half.valueOf("-2.5").halfValue() == Half.toHalf(-2.5f)
        && new Half(1.5).intValue() == 1 && new Half((short) 0x3c00).floatValue() == 1, "constructors");
  }

  private static void ratios() {
    check(new Rational(-12, -18).equals(Rational.parseRational("2:3")), "sign and reduction");
    check(Rational.parseRational("1/-2").toString().equals("-1/2"), "denominator");
    check(Rational.parseRational("0:-47").isZero() && Rational.ZERO.getDenominator() == 1, "zero");
    check(new Rational(7, 0).equals(Rational.POSITIVE_INFINITY)
        && Rational.NEGATIVE_INFINITY.longValue() == Long.MIN_VALUE
        && Rational.POSITIVE_INFINITY.intValue() == Integer.MAX_VALUE, "infinities");
    check(Rational.parseRational("NaN").isNaN() && Rational.NaN.longValue() == 0
        && Rational.NaN.compareTo(Rational.POSITIVE_INFINITY) > 0, "NaN order");
    var a = new Rational(2147483646, 2147483647);
    var b = new Rational(2147483645, 2147483646);
    check(a.doubleValue() == b.doubleValue() && a.compareTo(b) > 0, "exact comparison");
    invalid(() -> Rational.parseRational("3:"));
    invalid(() -> Rational.parseRational("2147483648/1"));
    invalid(() -> Rational.parseRational("1/2/3"));
  }

  private record Counted(int value) implements Comparable<Counted> {
    static int calls;
    @Override public int compareTo(Counted other) { calls++; return Integer.compare(value, other.value); }
  }
  private static void ranges() {
    var a = Range.create(1, 10);
    var same = new Range<>(1, 10);
    check(a.intersect(same) == a && a.extend(same) == same, "Android identity on equal intervals");
    check(a.contains(new Range<>(2, 9)) && !a.contains(new Range<>(0, 9)), "nested");
    check(a.extend(10, 11).equals(Range.create(1, 11)) && a.intersect(10, 11).equals(Range.create(10, 10)),
        "inclusive boundary");
    boolean disjoint = false;
    try { a.intersect(12, 13); } catch (IllegalArgumentException expected) { disjoint = true; }
    check(disjoint, "disjoint");
    var outer = Range.create(new Counted(1), new Counted(10));
    var inner = Range.create(new Counted(2), new Counted(5));
    Counted.calls = 0;
    check(outer.intersect(inner) == inner && Counted.calls == 2, "compare each endpoint once");
    check(Size.parseSize("-2147483648*9").equals(new Size(Integer.MIN_VALUE, 9)), "size bounds");
    invalid(() -> Size.parseSize("3x"));
    invalid(() -> SizeF.parseSizeF("NaNx4"));
  }

  private static void printers() {
    var builder = new StringBuilder();
    Printer lines = new StringBuilderPrinter(builder);
    lines.println("a"); lines.println("b\n"); lines.println("");
    check(builder.toString().equals("a\nb\n\n"), "builder line endings");
    var bytes = new ByteArrayOutputStream();
    var chars = new StringWriter();
    new PrintStreamPrinter(new PrintStream(bytes, true, StandardCharsets.UTF_8)).println("雪");
    new PrintWriterPrinter(new PrintWriter(chars)).println("雪");
    String expected = "雪" + System.lineSeparator();
    check(bytes.toString(StandardCharsets.UTF_8).equals(expected) && chars.toString().equals(expected),
        "stream and writer");
    check(new LogPrinter(4, "Values") instanceof Printer, "log printer type");
  }
  public static void main(String[] args) {
    halves();
    ratios();
    ranges();
    printers();
  }
}
