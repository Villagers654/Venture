package javax.microedition.khronos.egl;

/** A JSR-239 EGL surface handle; equal when they name the same native object. */
public class EGLSurface {
  final long handle;
  EGLSurface(long handle) { this.handle = handle; }
  /** For subclasses, as AOSP's abstract EGLSurface; names no native object. */
  public EGLSurface() { this(0); }

  @Override public boolean equals(Object other) {
    return other instanceof EGLSurface && ((EGLSurface) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }
}
