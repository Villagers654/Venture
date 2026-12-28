package android.graphics;

import java.awt.geom.AffineTransform;
import java.util.Objects;

public class ComposeShader extends Shader {
  private final Shader destination, source;
  private final BlendMode mode;

  public ComposeShader(Shader a, Shader b, PorterDuff.Mode mode) {
    this(a, b, BlendMode.from(mode));
  }
  public ComposeShader(Shader a, Shader b, Xfermode mode) {
    this(a, b, mode instanceof PorterDuffXfermode transfer ? transfer.mode : BlendMode.SRC_OVER);
  }
  public ComposeShader(Shader a, Shader b, BlendMode mode) {
    destination = Objects.requireNonNull(a);
    source = Objects.requireNonNull(b);
    this.mode = Objects.requireNonNull(mode);
  }
  @Override Sampler sampler(AffineTransform device, boolean linear, int color) {
    Sampler dst = destination.prepare(device, linear, color, destination.local());
    Sampler src = source.prepare(device, linear, color, source.local());
    return switch (mode) {
      case CLEAR -> (x, y) -> 0;
      case SRC -> src;
      case DST -> dst;
      default -> (x, y) -> PixelBlend.apply(mode, src.color(x, y), dst.color(x, y));
    };
  }
}
