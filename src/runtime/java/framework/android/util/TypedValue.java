package android.util;
public class TypedValue {
  public static final int TYPE_NULL = 0, TYPE_REFERENCE = 1, TYPE_ATTRIBUTE = 2, TYPE_STRING = 3,
                          TYPE_FLOAT = 4, TYPE_DIMENSION = 5, TYPE_FRACTION = 6, TYPE_INT_DEC = 16,
                          TYPE_INT_HEX = 17, TYPE_INT_BOOLEAN = 18, TYPE_FIRST_COLOR_INT = 28,
                          TYPE_LAST_COLOR_INT = 31;
  public static final int COMPLEX_UNIT_PX = 0, COMPLEX_UNIT_DIP = 1, COMPLEX_UNIT_SP = 2, COMPLEX_UNIT_PT = 3,
                          COMPLEX_UNIT_IN = 4, COMPLEX_UNIT_MM = 5;
  public static final int TYPE_FIRST_INT = TYPE_INT_DEC, TYPE_LAST_INT = TYPE_LAST_COLOR_INT,
      TYPE_INT_COLOR_ARGB8 = 28, TYPE_INT_COLOR_RGB8 = 29, TYPE_INT_COLOR_ARGB4 = 30, TYPE_INT_COLOR_RGB4 = 31;
  public static final int DATA_NULL_UNDEFINED = 0, DATA_NULL_EMPTY = 1, DENSITY_DEFAULT = 0, DENSITY_NONE = 0xffff;
  public static final int COMPLEX_UNIT_SHIFT = 0, COMPLEX_UNIT_MASK = 15, COMPLEX_RADIX_SHIFT = 4,
      COMPLEX_RADIX_MASK = 3, COMPLEX_MANTISSA_SHIFT = 8, COMPLEX_MANTISSA_MASK = 0xffffff,
      COMPLEX_RADIX_23p0 = 0, COMPLEX_RADIX_16p7 = 1, COMPLEX_RADIX_8p15 = 2, COMPLEX_RADIX_0p23 = 3;
  private static final float PT = 1f / 72, MM = 1f / 25.4f;
  private static final float[] RADIX = {0x1p-8f, 0x1p-15f, 0x1p-23f, 0x1p-31f};
  private static final String[] DISTANCE = {"px", "dip", "sp", "pt", "in", "mm"};
  private static final String[] FRACTION = {"%", "%p"};
  public int type, data, resourceId, sourceResourceId, assetCookie, density, changingConfigurations;
  public CharSequence string;
  // Android's setTo copies the value and its owning resource. It leaves
  // the caller's source and configuration metadata alone.
  public void setTo(TypedValue source) {
    type = source.type;
    data = source.data;
    string = source.string;
    assetCookie = source.assetCookie;
    density = source.density;
    resourceId = source.resourceId;
  }
  public boolean isColorType() { return type >= TYPE_FIRST_COLOR_INT && type <= TYPE_LAST_COLOR_INT; }
  public final float getFloat() {
    return Float.intBitsToFloat(data);
  }
  public static float complexToFloat(int complex) {
    return (complex & 0xffffff00) * RADIX[(complex >> 4) & 3];
  }
  public static float applyDimension(int unit, float value, DisplayMetrics m) {
    return switch (unit) {
      case 0 -> value;
      case 1 -> value * m.density;
      case 2 -> value * m.scaledDensity;
      case 3 -> value * m.xdpi * PT;
      case 4 -> value * m.xdpi;
      case 5 -> value * m.xdpi * MM;
      default -> 0;
    };
  }
  public static float deriveDimension(int unit, float pixels, DisplayMetrics m) {
    return switch (unit) {
      case COMPLEX_UNIT_PX -> pixels;
      case COMPLEX_UNIT_DIP -> m.density == 0 ? 0 : pixels / m.density;
      case COMPLEX_UNIT_SP -> m.scaledDensity == 0 ? 0 : pixels / m.scaledDensity;
      case COMPLEX_UNIT_PT -> m.xdpi == 0 ? 0 : pixels / m.xdpi / PT;
      case COMPLEX_UNIT_IN -> m.xdpi == 0 ? 0 : pixels / m.xdpi;
      case COMPLEX_UNIT_MM -> m.xdpi == 0 ? 0 : pixels / m.xdpi / MM;
      default -> throw new IllegalArgumentException("Unknown unit " + unit);
    };
  }
  public static float convertDimensionToPixels(int unit, float value, DisplayMetrics metrics) {
    return applyDimension(unit, value, metrics);
  }
  public static float convertPixelsToDimension(int unit, float value, DisplayMetrics metrics) {
    return deriveDimension(unit, value, metrics);
  }
  public static float complexToDimension(int v, DisplayMetrics m) {
    return applyDimension(v & 15, complexToFloat(v), m);
  }
  // AOSP: rounds half up, and a nonzero size is at least one pixel.
  public static int complexToDimensionPixelSize(int data, DisplayMetrics metrics) {
    float value = complexToFloat(data);
    float f = applyDimension(data & 15, value, metrics);
    int res = (int) (f >= 0 ? f + 0.5f : f - 0.5f);
    if (res != 0) return res;
    if (value == 0) return 0;
    return value > 0 ? 1 : -1;
  }
  public static final int COMPLEX_UNIT_FRACTION = 0, COMPLEX_UNIT_FRACTION_PARENT = 1;
  /** AOSP: a TYPE_FRACTION value of base (unit fraction) or of pbase (unit fraction-parent). */
  public static float complexToFraction(int data, float base, float pbase) {
    return switch (data & 15) {
      case COMPLEX_UNIT_FRACTION -> complexToFloat(data) * base;
      case COMPLEX_UNIT_FRACTION_PARENT -> complexToFloat(data) * pbase;
      default -> 0;
    };
  }
  public static int complexToDimensionPixelOffset(int data, DisplayMetrics metrics) {
    return (int) applyDimension(data & 15, complexToFloat(data), metrics);
  }
  public int getComplexUnit() { return data & 15; }
  public float getDimension(DisplayMetrics m) {
    return complexToDimension(data, m);
  }
  public float getFraction(float base, float parent) {
    return complexToFraction(data, base, parent);
  }
  public final CharSequence coerceToString() {
    return type == TYPE_STRING ? string : coerceToString(type, data);
  }
  public static final String coerceToString(int type, int data) {
    return switch (type) {
      case TYPE_REFERENCE -> "@" + data;
      case TYPE_ATTRIBUTE -> "?" + data;
      case TYPE_FLOAT -> Float.toString(Float.intBitsToFloat(data));
      case TYPE_DIMENSION -> complexToFloat(data) + DISTANCE[data & COMPLEX_UNIT_MASK];
      case TYPE_FRACTION -> (complexToFloat(data) * 100) + FRACTION[data & COMPLEX_UNIT_MASK];
      case TYPE_INT_BOOLEAN -> data == 0 ? "false" : "true";
      case TYPE_INT_HEX -> "0x" + Integer.toHexString(data);
      default -> {
        if (type < TYPE_FIRST_INT || type > TYPE_LAST_INT) yield null;
        yield type >= TYPE_FIRST_COLOR_INT ? "#" + Integer.toHexString(data) : Integer.toString(data);
      }
    };
  }
  @Override public String toString() {
    String text = "TypedValue{t=0x" + Integer.toHexString(type) + "/d=0x" + Integer.toHexString(data);
    if (type == TYPE_STRING) text += " \"" + (string == null ? "<null>" : string) + "\"";
    if (assetCookie != 0) text += " a=" + assetCookie;
    if (resourceId != 0) text += " r=0x" + Integer.toHexString(resourceId);
    return text + "}";
  }
}
