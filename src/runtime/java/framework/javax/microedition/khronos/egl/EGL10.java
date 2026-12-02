package javax.microedition.khronos.egl;

/** The part of JSR-239 EGL 1.0 that Java video renderers use: the current context, display and
 *  surface (AVPro Video checks it renders on the game's context). Answered by android.opengl.EGL14. */
public interface EGL10 extends EGL {
  int EGL_DRAW = 0x3059, EGL_READ = 0x305A;
  EGLContext EGL_NO_CONTEXT = new EGLContext(0);
  EGLDisplay EGL_NO_DISPLAY = new EGLDisplay(0);
  EGLSurface EGL_NO_SURFACE = new EGLSurface(0);

  EGLContext eglGetCurrentContext();
  EGLDisplay eglGetCurrentDisplay();
  EGLSurface eglGetCurrentSurface(int readdraw);
  int eglGetError();
}
