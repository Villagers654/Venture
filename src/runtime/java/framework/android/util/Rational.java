package android.util;

/** Android's reduced integer ratio, including signed infinities and NaN. */
public final class Rational extends Number implements Comparable<Rational> {
  private static final long serialVersionUID = 1L;
  public static final Rational NaN = new Rational(0, 0);
  public static final Rational POSITIVE_INFINITY = new Rational(1, 0);
  public static final Rational NEGATIVE_INFINITY = new Rational(-1, 0);
  public static final Rational ZERO = new Rational(0, 1);

  private final int mNumerator, mDenominator;

  public Rational(int numerator, int denominator) {
    if (denominator == 0) {
      mNumerator = Integer.signum(numerator);
      mDenominator = 0;
    } else if (numerator == 0) {
      mNumerator = 0;
      mDenominator = 1;
    } else {
      if (denominator < 0) {
        numerator = -numerator;
        denominator = -denominator;
      }
      int divisor = gcd(numerator, denominator);
      mNumerator = numerator / divisor;
      mDenominator = denominator / divisor;
    }
  }

  private static int gcd(int a, int b) {
    while (b != 0) {
      int remainder = a % b;
      a = b;
      b = remainder;
    }
    return Math.abs(a);
  }
  public int getNumerator() { return mNumerator; }
  public int getDenominator() { return mDenominator; }
  public boolean isFinite() { return mDenominator != 0; }
  public boolean isInfinite() { return mDenominator == 0 && mNumerator != 0; }
  public boolean isNaN() { return mDenominator == 0 && mNumerator == 0; }
  public boolean isZero() { return mNumerator == 0 && mDenominator != 0; }

  @Override public int intValue() {
    return isFinite() ? mNumerator / mDenominator : (int) doubleValue();
  }
  @Override public short shortValue() { return (short) intValue(); }
  @Override public long longValue() {
    return isFinite() ? mNumerator / mDenominator : (long) doubleValue();
  }
  @Override public float floatValue() { return (float) mNumerator / mDenominator; }
  @Override public double doubleValue() { return (double) mNumerator / mDenominator; }

  @Override public int compareTo(Rational other) {
    if (!isFinite() || !other.isFinite()) return Double.compare(doubleValue(), other.doubleValue());
    // Both products fit in long. Converting to double first can collapse
    // adjacent ratios with large denominators.
    return Long.compare((long) mNumerator * other.mDenominator, (long) other.mNumerator * mDenominator);
  }
  @Override public boolean equals(Object obj) {
    return obj instanceof Rational r && mNumerator == r.mNumerator && mDenominator == r.mDenominator;
  }
  @Override public int hashCode() { return Integer.rotateLeft(mNumerator, 16) ^ mDenominator; }
  @Override public String toString() {
    return isFinite() ? mNumerator + "/" + mDenominator : Double.toString(doubleValue());
  }
  public static Rational parseRational(String value) throws NumberFormatException {
    return switch (value) {
      case "NaN" -> NaN;
      case "Infinity" -> POSITIVE_INFINITY;
      case "-Infinity" -> NEGATIVE_INFINITY;
      default -> {
        int split = value.indexOf(':');
        if (split < 0) split = value.indexOf('/');
        if (split > 0) {
          try {
            yield new Rational(Integer.parseInt(value, 0, split, 10),
                Integer.parseInt(value, split + 1, value.length(), 10));
          } catch (NumberFormatException ignored) {
            // Android reports the entire malformed ratio.
          }
        }
        throw new NumberFormatException("Invalid Rational: \"" + value + "\"");
      }
    };
  }

  private void readObject(java.io.ObjectInputStream in) throws java.io.IOException, ClassNotFoundException {
    in.defaultReadObject();
    boolean valid = mDenominator == 0 ? mNumerator >= -1 && mNumerator <= 1
        : mNumerator == 0 ? mDenominator == 1 : gcd(mNumerator, mDenominator) == 1;
    if (!valid) throw new java.io.InvalidObjectException("Expected a reduced rational");
  }
}
