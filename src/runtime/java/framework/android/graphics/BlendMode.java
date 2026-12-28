package android.graphics;

/** Android blend modes in Skia order. Legacy MULTIPLY multiplies alpha too. */
public enum BlendMode {
  CLEAR, SRC, DST, SRC_OVER, DST_OVER, SRC_IN, DST_IN, SRC_OUT, DST_OUT,
  SRC_ATOP, DST_ATOP, XOR, PLUS, MODULATE, SCREEN, OVERLAY, DARKEN, LIGHTEN,
  COLOR_DODGE, COLOR_BURN, HARD_LIGHT, SOFT_LIGHT, DIFFERENCE, EXCLUSION,
  MULTIPLY, HUE, SATURATION, COLOR, LUMINOSITY;

  final PorterDuffXfermode xfermode = new PorterDuffXfermode(this);

  // Android's old multiply operation also multiplies alpha.
  public static BlendMode from(PorterDuff.Mode mode) {
    return switch (mode) {
      case ADD -> PLUS;
      case MULTIPLY -> MODULATE;
      case SRC_OVER -> SRC_OVER;
      case SRC -> SRC;
      case CLEAR -> CLEAR;
      default -> valueOf(mode.name());
    };
  }

  public static PorterDuff.Mode blendModeToPorterDuffMode(BlendMode mode) {
    if (mode == null) return null;
    return switch (mode) {
      case MODULATE -> PorterDuff.Mode.MULTIPLY;
      case PLUS -> PorterDuff.Mode.ADD;
      case MULTIPLY, COLOR_DODGE, COLOR_BURN, HARD_LIGHT, SOFT_LIGHT, DIFFERENCE, EXCLUSION,
           HUE, SATURATION, COLOR, LUMINOSITY -> null;
      default -> PorterDuff.Mode.valueOf(mode.name());
    };
  }
}
