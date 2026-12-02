package javax.microedition.khronos.egl;

/** A JSR-239 EGL surface handle; equal when they name the same native object. */
public final class EGLSurface {
  final long handle;
  EGLSurface(long handle) { this.handle = handle; }

  @Override public boolean equals(Object other) {
    return other instanceof EGLSurface && ((EGLSurface) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }
}
