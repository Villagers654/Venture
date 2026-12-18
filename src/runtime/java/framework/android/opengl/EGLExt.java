package android.opengl;

public final class EGLExt {
  private EGLExt() {}

  public static boolean eglPresentationTimeANDROID(EGLDisplay display, EGLSurface surface, long timeNs) {
    return EGL14.presentationTime(EGL14.handle(display), EGL14.handle(surface), timeNs);
  }
}
