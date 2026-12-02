package javax.microedition.khronos.egl;

/** A JSR-239 EGL context handle; equal when they name the same native object. */
public class EGLContext {
  final long handle;
  EGLContext(long handle) { this.handle = handle; }
  private static final EGL10 EGL = new Current();
  public static EGL getEGL() { return EGL; }
  @Override public boolean equals(Object other) {
    return other instanceof EGLContext && ((EGLContext) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }

  // EGL10 over android.opengl.EGL14. Nested here so a 2D process, where layoutlib supplies the
  // whole package, drops it with this file.
  private static final class Current implements EGL10 {
    @Override public EGLContext eglGetCurrentContext() {
      long h = android.opengl.EGL14.eglGetCurrentContext().getNativeHandle();
      return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h);
    }
    @Override public EGLDisplay eglGetCurrentDisplay() {
      long h = android.opengl.EGL14.eglGetCurrentDisplay().getNativeHandle();
      return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h);
    }
    @Override public EGLSurface eglGetCurrentSurface(int readdraw) {
      long h = android.opengl.EGL14.eglGetCurrentSurface(readdraw).getNativeHandle();
      return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
    }
    @Override public int eglGetError() { return android.opengl.EGL14.eglGetError(); }
  }
}
