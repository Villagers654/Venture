package android.graphics;

public class PorterDuffXfermode extends Xfermode {
  final BlendMode mode;
  public PorterDuffXfermode(PorterDuff.Mode mode) { this(BlendMode.from(mode)); }
  PorterDuffXfermode(BlendMode mode) { this.mode = mode; }
}
