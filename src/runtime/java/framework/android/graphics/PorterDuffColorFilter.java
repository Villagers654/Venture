package android.graphics;

public class PorterDuffColorFilter extends ColorFilter {
  public final int color;
  public final PorterDuff.Mode mode;
  private final BlendMode blend;

  public PorterDuffColorFilter(int color, PorterDuff.Mode mode) {
    this.color = color;
    this.mode = mode;
    blend = BlendMode.from(mode);
  }
  @Override int filter(int argb) { return PixelBlend.apply(blend, color, argb); }
  @Override public int hashCode() { return 31 * mode.hashCode() + color; }
  @Override public boolean equals(Object other) {
    return other instanceof PorterDuffColorFilter f && getClass() == f.getClass()
        && color == f.color && mode == f.mode;
  }
}
