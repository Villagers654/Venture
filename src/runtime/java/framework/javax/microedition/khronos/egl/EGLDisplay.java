package javax.microedition.khronos.egl;

/** A JSR-239 EGL display handle; equal when they name the same native object. */
public class EGLDisplay {
  final long handle;
  EGLDisplay(long handle) { this.handle = handle; }
  /** For subclasses, as AOSP's abstract EGLDisplay; names no native object. */
  public EGLDisplay() { this(0); }

  @Override public boolean equals(Object other) {
    return other instanceof EGLDisplay && ((EGLDisplay) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }
}
