package javax.microedition.khronos.egl;

/** A JSR-239 EGL display handle; equal when they name the same native object. */
public final class EGLDisplay {
  final long handle;
  EGLDisplay(long handle) { this.handle = handle; }

  @Override public boolean equals(Object other) {
    return other instanceof EGLDisplay && ((EGLDisplay) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }
}
