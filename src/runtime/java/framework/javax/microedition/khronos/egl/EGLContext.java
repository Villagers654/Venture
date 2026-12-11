package javax.microedition.khronos.egl;

import android.opengl.EGL14;

/** A JSR-239 EGL context handle; equal when they name the same native object. */
public class EGLContext {
  final long handle;
  EGLContext(long handle) { this.handle = handle; }
  /** For subclasses, as AOSP's abstract EGLContext; names no native object. */
  public EGLContext() { this(0); }
  private static final EGL10 EGL = new Egl();
  public static EGL getEGL() { return EGL; }
  /** No GL10 wrapper (javax.microedition.khronos.opengles.GL): renderers use GLES20. */
  public javax.microedition.khronos.opengles.GL getGL() { return null; }
  @Override public boolean equals(Object other) {
    return other instanceof EGLContext && ((EGLContext) other).handle == handle;
  }
  @Override public int hashCode() { return Long.hashCode(handle); }

  // EGL10 over android.opengl.EGL14, as AOSP's EGLImpl over the same native EGL.
  private static final class Egl implements EGL11 {
    private static android.opengl.EGLDisplay display(EGLDisplay d) {
      if (d == null) throw new IllegalArgumentException("display == null");
      return EGL14.ventureDisplay(d.handle);
    }
    private static android.opengl.EGLConfig config(EGLConfig c) {
      if (c == null) throw new IllegalArgumentException("config == null");
      return EGL14.ventureConfig(c.handle);
    }
    private static android.opengl.EGLSurface surface(EGLSurface s) {
      return EGL14.ventureSurface(s == null ? 0 : s.handle);
    }
    private static android.opengl.EGLContext context(EGLContext c) {
      return EGL14.ventureContext(c == null ? 0 : c.handle);
    }
    @Override public boolean eglChooseConfig(EGLDisplay d, int[] attribs, EGLConfig[] configs, int size, int[] count) {
      if (count == null || count.length < 1) throw new IllegalArgumentException("num_config");
      android.opengl.EGLConfig[] found = configs == null ? null : new android.opengl.EGLConfig[size];
      boolean ok = EGL14.eglChooseConfig(display(d), attribs == null ? new int[] {EGL_NONE} : attribs, 0,
          found, 0, configs == null ? 0 : size, count, 0);
      if (ok && configs != null) for (int i = 0; i < Math.min(count[0], size); ++i)
        configs[i] = new EGLConfig(found[i].getNativeHandle());
      return ok;
    }
    @Override public boolean eglGetConfigs(EGLDisplay d, EGLConfig[] configs, int size, int[] count) {
      if (count == null || count.length < 1) throw new IllegalArgumentException("num_config");
      android.opengl.EGLConfig[] found = configs == null ? null : new android.opengl.EGLConfig[size];
      boolean ok = EGL14.eglGetConfigs(display(d), found, 0, configs == null ? 0 : size, count, 0);
      if (ok && configs != null) for (int i = 0; i < Math.min(count[0], size); ++i)
        configs[i] = new EGLConfig(found[i].getNativeHandle());
      return ok;
    }
    @Override public boolean eglCopyBuffers(EGLDisplay d, EGLSurface s, Object pixmap) { return false; }
    @Override public EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, int[] attribs) {
      long h = EGL14.eglCreateContext(display(d), config(c), context(share),
          attribs == null ? new int[] {EGL_NONE} : attribs, 0).getNativeHandle();
      return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h);
    }
    @Override public EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, int[] attribs) {
      long h = EGL14.eglCreatePbufferSurface(display(d), config(c), attribs == null ? new int[] {EGL_NONE} : attribs, 0)
          .getNativeHandle();
      return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
    }
    @Override public EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, Object pixmap, int[] attribs) {
      return EGL_NO_SURFACE;
    }
    @Override public EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, Object window, int[] attribs) {
      long h = EGL14.eglCreateWindowSurface(display(d), config(c), window,
          attribs == null ? new int[] {EGL_NONE} : attribs, 0).getNativeHandle();
      return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
    }
    @Override public boolean eglDestroyContext(EGLDisplay d, EGLContext c) { return EGL14.eglDestroyContext(display(d), context(c)); }
    @Override public boolean eglDestroySurface(EGLDisplay d, EGLSurface s) { return EGL14.eglDestroySurface(display(d), surface(s)); }
    @Override public boolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, int attribute, int[] value) {
      return EGL14.eglGetConfigAttrib(display(d), config(c), attribute, value, 0);
    }
    @Override public EGLContext eglGetCurrentContext() {
      long h = EGL14.eglGetCurrentContext().getNativeHandle();
      return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h);
    }
    @Override public EGLDisplay eglGetCurrentDisplay() {
      long h = EGL14.eglGetCurrentDisplay().getNativeHandle();
      return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h);
    }
    @Override public EGLSurface eglGetCurrentSurface(int readdraw) {
      long h = EGL14.eglGetCurrentSurface(readdraw).getNativeHandle();
      return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
    }
    // AOSP takes EGL_DEFAULT_DISPLAY (null) or the Integer form of a display id.
    @Override public EGLDisplay eglGetDisplay(Object nativeDisplay) {
      if (nativeDisplay != null && !(nativeDisplay instanceof Integer))
        throw new IllegalArgumentException("eglGetDisplay: unsupported native display");
      long h = EGL14.eglGetDisplay(nativeDisplay == null ? EGL14.EGL_DEFAULT_DISPLAY : (Integer) nativeDisplay)
          .getNativeHandle();
      return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h);
    }
    @Override public int eglGetError() { return EGL14.eglGetError(); }
    @Override public boolean eglInitialize(EGLDisplay d, int[] majorMinor) {
      if (majorMinor != null && majorMinor.length < 2) throw new IllegalArgumentException("major_minor.length < 2");
      return EGL14.eglInitialize(display(d), majorMinor, 0, majorMinor, 1);
    }
    @Override public boolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c) {
      return EGL14.eglMakeCurrent(display(d), surface(draw), surface(read), context(c));
    }
    @Override public boolean eglQueryContext(EGLDisplay d, EGLContext c, int attribute, int[] value) {
      return EGL14.eglQueryContext(display(d), context(c), attribute, value, 0);
    }
    @Override public String eglQueryString(EGLDisplay d, int name) { return EGL14.eglQueryString(display(d), name); }
    @Override public boolean eglQuerySurface(EGLDisplay d, EGLSurface s, int attribute, int[] value) {
      return EGL14.eglQuerySurface(display(d), surface(s), attribute, value, 0);
    }
    @Override public boolean eglReleaseThread() { return EGL14.eglReleaseThread(); }
    @Override public boolean eglSwapBuffers(EGLDisplay d, EGLSurface s) { return EGL14.eglSwapBuffers(display(d), surface(s)); }
    @Override public boolean eglTerminate(EGLDisplay d) { return EGL14.eglTerminate(display(d)); }
    @Override public boolean eglWaitGL() { return EGL14.eglWaitGL(); }
    @Override public boolean eglWaitNative(int engine, Object bindTarget) { return EGL14.eglWaitNative(engine); }
  }
}
