package javax.microedition.khronos.egl;

/** A JSR-239 EGL config handle; equal when they name the same native object. */
public class EGLConfig {
  final long handle;
  EGLConfig(long handle) { this.handle = handle; }
  /** For subclasses, as AOSP's abstract EGLConfig; names no native object. */
  public EGLConfig() { this(0); }

  @Override public boolean equals(Object other) {
    return other instanceof EGLConfig && ((EGLConfig) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }
}
