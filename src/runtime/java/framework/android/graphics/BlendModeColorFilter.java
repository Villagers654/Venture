package android.graphics;

public final class BlendModeColorFilter extends ColorFilter {
  private final int color;
  private final BlendMode mode;

  public BlendModeColorFilter(int color, BlendMode mode) {
    this.color = color;
    this.mode = java.util.Objects.requireNonNull(mode);
  }
  public int getColor() { return color; }
  public BlendMode getMode() { return mode; }
  @Override int filter(int argb) { return PixelBlend.apply(mode, color, argb); }
  @Override public int hashCode() { return 31 * mode.hashCode() + color; }
  @Override public boolean equals(Object other) {
    return other instanceof BlendModeColorFilter f && color == f.color && mode == f.mode;
  }
}
