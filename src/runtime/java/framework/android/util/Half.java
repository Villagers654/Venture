package android.util;

/** IEEE 754 binary16. Short arguments carry raw bits. */
public final class Half extends Number implements Comparable<Half> {
  public static final int SIZE = 16, MIN_EXPONENT = -14, MAX_EXPONENT = 15;
  public static final short MIN_VALUE = 1, MIN_NORMAL = 0x0400, EPSILON = 0x1400,
      MAX_VALUE = 0x7bff, LOWEST_VALUE = (short) 0xfbff, NaN = 0x7e00,
      POSITIVE_ZERO = 0, NEGATIVE_ZERO = (short) 0x8000,
      POSITIVE_INFINITY = 0x7c00, NEGATIVE_INFINITY = (short) 0xfc00;

  private final short mValue;
  public Half(short bits) { mValue = bits; }
  public Half(float value) { this(toHalf(value)); }
  public Half(double value) { this((float) value); }
  public Half(String value) throws NumberFormatException { this(parseHalf(value)); }
  public static Half valueOf(short bits) { return new Half(bits); }
  public static Half valueOf(float value) { return new Half(value); }
  public static Half valueOf(String value) { return new Half(value); }
  public static short parseHalf(String value) throws NumberFormatException {
    return toHalf(Float.parseFloat(value));
  }

  // Android canonicalizes the payload on narrowing while preserving sign,
  // and quiets signaling NaNs on widening. Use the JDK 21 conversions for
  // all ordinary numbers, including halfway cases and subnormals.
  public static short toHalf(float value) {
    if (Float.isNaN(value)) return (short) (NaN | ((Float.floatToRawIntBits(value) >>> 16) & 0x8000));
    return Float.floatToFloat16(value);
  }
  public static float toFloat(short bits) {
    if (isNaN(bits)) return Float.intBitsToFloat(0x7fc00000 | (bits & 0x8000) << 16 | getSignificand(bits) << 13);
    return Float.float16ToFloat(bits);
  }
  public short halfValue() { return mValue; }
  @Override public float floatValue() { return toFloat(mValue); }
  @Override public double doubleValue() { return floatValue(); }
  @Override public long longValue() { return (long) floatValue(); }
  @Override public int intValue() { return (int) floatValue(); }
  @Override public short shortValue() { return (short) floatValue(); }
  @Override public byte byteValue() { return (byte) floatValue(); }

  public static short intBitsToHalf(int bits) { return (short) bits; }
  public static int halfToRawIntBits(short bits) { return bits & 0xffff; }
  public static short halfToShortBits(short bits) { return isNaN(bits) ? NaN : bits; }
  public static int halfToIntBits(short bits) { return halfToShortBits(bits) & 0xffff; }

  public static short abs(short h) { return (short) (h & 0x7fff); }
  public static short copySign(short magnitude, short sign) { return (short) (abs(magnitude) | (sign & 0x8000)); }
  public static int getSign(short h) { return h < 0 ? -1 : 1; }
  public static int getExponent(short h) { return (abs(h) >> 10) - 15; }
  public static int getSignificand(short h) { return h & 0x03ff; }
  public boolean isNaN() { return isNaN(mValue); }
  public static boolean isNaN(short h) { return abs(h) > POSITIVE_INFINITY; }
  public static boolean isInfinite(short h) { return abs(h) == POSITIVE_INFINITY; }
  public static boolean isNormalized(short h) { return abs(h) >= MIN_NORMAL && abs(h) < POSITIVE_INFINITY; }

  // Magnitudes are ordered within each sign. Map both zero encodings to
  // zero for IEEE comparisons. Boxed values order negative zero first.
  private static int numeric(short h) { return h < 0 ? -abs(h) : h; }
  public static boolean less(short a, short b) { return !isNaN(a) && !isNaN(b) && numeric(a) < numeric(b); }
  public static boolean lessEquals(short a, short b) { return !isNaN(a) && !isNaN(b) && numeric(a) <= numeric(b); }
  public static boolean greater(short a, short b) { return less(b, a); }
  public static boolean greaterEquals(short a, short b) { return lessEquals(b, a); }
  public static boolean equals(short a, short b) { return !isNaN(a) && numeric(a) == numeric(b); }
  private static int ordered(short h) { return h ^ ((h >> 15) & 0x7fff); }
  public static int compare(short a, short b) {
    return Integer.compare(ordered(halfToShortBits(a)), ordered(halfToShortBits(b)));
  }
  public static short min(short a, short b) {
    if (isNaN(a) || isNaN(b)) return NaN;
    return ordered(a) < ordered(b) ? a : b;
  }
  public static short max(short a, short b) {
    if (isNaN(a) || isNaN(b)) return NaN;
    return ordered(a) > ordered(b) ? a : b;
  }
  @Override public int compareTo(Half other) { return compare(mValue, other.mValue); }
  @Override public boolean equals(Object other) {
    return other instanceof Half h && halfToShortBits(mValue) == halfToShortBits(h.mValue);
  }
  public static int hashCode(short h) { return halfToIntBits(h); }
  @Override public int hashCode() { return hashCode(mValue); }

  public static short trunc(short h) {
    int exponent = getExponent(h);
    if (exponent < 0) return copySign(POSITIVE_ZERO, h);
    if (exponent >= 10) return h;
    return (short) (h & (-1 << (10 - exponent)));
  }
  private static short quiet(short h) { return (short) (h | 0x0200); }
  public static short round(short h) {
    if (isNaN(h)) return quiet(h);
    return Float.floatToFloat16((float) Math.rint(Float.float16ToFloat(h)));
  }
  public static short ceil(short h) {
    if (isNaN(h)) return quiet(h);
    return Float.floatToFloat16((float) Math.ceil(Float.float16ToFloat(h)));
  }
  public static short floor(short h) {
    if (isNaN(h)) return quiet(h);
    return Float.floatToFloat16((float) Math.floor(Float.float16ToFloat(h)));
  }

  public static String toHexString(short h) {
    if (abs(h) >= POSITIVE_INFINITY) return toString(h);
    String sign = h < 0 ? "-" : "";
    if (abs(h) == 0) return sign + "0x0.0p0";
    boolean normal = isNormalized(h);
    int fraction = getSignificand(h);
    // Android prints the ten stored bits in hex and removes runs of at
    // least two trailing zeros. With three hex digits there is only one case.
    if ((fraction & 255) == 0) fraction >>>= 8;
    return sign + (normal ? "0x1." : "0x0.") + Integer.toHexString(fraction)
        + "p" + (normal ? getExponent(h) : MIN_EXPONENT);
  }
  public static String toString(short h) { return Float.toString(toFloat(h)); }
  @Override public String toString() { return toString(mValue); }
}
