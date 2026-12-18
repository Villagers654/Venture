package android.opengl;

public final class EGL14 {
  public static final int EGL_DEFAULT_DISPLAY = 0, EGL_FALSE = 0, EGL_TRUE = 1,
      EGL_NONE = 0x3038, EGL_SUCCESS = 0x3000, EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056,
      EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 1, EGL_RENDERABLE_TYPE = 0x3040,
      EGL_OPENGL_ES2_BIT = 4, EGL_CONTEXT_CLIENT_VERSION = 0x3098, EGL_DRAW = 0x3059, EGL_READ = 0x305a,
      EGL_VENDOR = 0x3053, EGL_VERSION = 0x3054, EGL_EXTENSIONS = 0x3055, EGL_CLIENT_APIS = 0x308d,
      EGL_BAD_NATIVE_WINDOW = 0x300b, EGL_WINDOW_BIT = 4, EGL_OPENGL_ES_API = 0x30a0,
      EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022, EGL_ALPHA_SIZE = 0x3021,
      EGL_DEPTH_SIZE = 0x3025, EGL_STENCIL_SIZE = 0x3026, EGL_SAMPLES = 0x3031, EGL_SAMPLE_BUFFERS = 0x3032,
      EGL_RENDER_BUFFER = 0x3086, EGL_BACK_BUFFER = 0x3084, EGL_SINGLE_BUFFER = 0x3085,
      EGL_SWAP_BEHAVIOR = 0x3093, EGL_BUFFER_PRESERVED = 0x3094, EGL_BUFFER_DESTROYED = 0x3095,
      EGL_CONFIG_ID = 0x3028, EGL_CONFIG_CAVEAT = 0x3027, EGL_NATIVE_VISUAL_ID = 0x302e;
  public static final EGLDisplay EGL_NO_DISPLAY = new EGLDisplay(0);
  public static final EGLContext EGL_NO_CONTEXT = new EGLContext(0);
  public static final EGLSurface EGL_NO_SURFACE = new EGLSurface(0);
  // javax.microedition.khronos.egl (EGL10) wraps the same native handles.
  public static EGLDisplay ventureDisplay(long h) { return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h); }
  public static EGLConfig ventureConfig(long h) { return new EGLConfig(h); }
  public static EGLSurface ventureSurface(long h) { return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h); }
  public static EGLContext ventureContext(long h) { return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h); }
  static long handle(EGLObjectHandle object) {
    if (object == null) throw new IllegalArgumentException("null EGL handle");
    return object.getNativeHandle();
  }
  private static void output(int[] array, int offset) {
    if (array == null || offset < 0 || offset >= array.length)
      throw new IllegalArgumentException("EGL output array/offset");
  }
  private static int[] attributes(int[] array, int offset) {
    if (array == null) return null;
    if (offset < 0 || offset >= array.length) throw new IllegalArgumentException("EGL attribute offset");
    for (int i = offset; i < array.length; i += 2)
      if (array[i] == EGL_NONE) return java.util.Arrays.copyOfRange(array, offset, i + 1);
    throw new IllegalArgumentException("EGL attribute list lacks EGL_NONE");
  }
  public static EGLDisplay eglGetDisplay(int displayId) {
    long h = getDisplay(displayId);
    return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h);
  }
  public static boolean eglInitialize(EGLDisplay display, int[] major, int majorOffset,
      int[] minor, int minorOffset) {
    if (major != null) output(major, majorOffset);
    if (minor != null) output(minor, minorOffset);
    int[] version = new int[2];
    boolean result = initialize(handle(display), version);
    if (result) {
      if (major != null) major[majorOffset] = version[0];
      if (minor != null) minor[minorOffset] = version[1];
    }
    return result;
  }
  public static boolean eglChooseConfig(EGLDisplay display, int[] attrs, int attrsOffset,
      EGLConfig[] configs, int configsOffset, int configSize, int[] count, int countOffset) {
    output(count, countOffset);
    if (configSize < 0 || (configs != null && (configsOffset < 0
        || configsOffset > configs.length - configSize)))
      throw new IllegalArgumentException("EGL config array/size");
    long[] handles = configs == null ? null : new long[configSize];
    int[] n = new int[1];
    boolean result = chooseConfig(handle(display), attributes(attrs, attrsOffset), handles, n);
    if (result) {
      count[countOffset] = n[0];
      if (configs != null) for (int i = 0; i < Math.min(n[0], configSize); ++i)
        configs[configsOffset + i] = new EGLConfig(handles[i]);
    }
    return result;
  }
  public static EGLSurface eglCreatePbufferSurface(EGLDisplay display, EGLConfig config,
      int[] attrs, int offset) {
    long h = createPbuffer(handle(display), handle(config), attributes(attrs, offset));
    return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
  }
  public static EGLContext eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share,
      int[] attrs, int offset) {
    long h = createContext(handle(display), handle(config), handle(share), attributes(attrs, offset));
    return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h);
  }
  public static boolean eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read,
      EGLContext context) { return makeCurrent(handle(display), handle(draw), handle(read), handle(context)); }
  public static boolean eglDestroySurface(EGLDisplay display, EGLSurface surface) {
    return destroySurface(handle(display), handle(surface));
  }
  public static boolean eglDestroyContext(EGLDisplay display, EGLContext context) {
    return destroyContext(handle(display), handle(context));
  }
  public static boolean eglTerminate(EGLDisplay display) { return terminate(handle(display)); }
  public static native int eglGetError();
  // The calling thread's current objects, as the game's own EGL made them current.
  public static EGLDisplay eglGetCurrentDisplay() {
    long h = currentDisplay();
    return h == 0 ? EGL_NO_DISPLAY : new EGLDisplay(h);
  }
  public static EGLContext eglGetCurrentContext() {
    long h = currentContext();
    return h == 0 ? EGL_NO_CONTEXT : new EGLContext(h);
  }
  public static EGLSurface eglGetCurrentSurface(int readdraw) {
    long h = currentSurface(readdraw);
    return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
  }
  public static boolean eglQueryContext(EGLDisplay display, EGLContext context, int attribute, int[] value, int offset) {
    output(value, offset);
    int[] result = new int[1];
    boolean ok = queryContext(handle(display), handle(context), attribute, result);
    if (ok) value[offset] = result[0];
    return ok;
  }
  public static String eglQueryString(EGLDisplay display, int name) { return queryString(handle(display), name); }
  public static boolean eglGetConfigs(EGLDisplay display, EGLConfig[] configs, int configsOffset, int configSize,
      int[] count, int countOffset) {
    output(count, countOffset);
    if (configSize < 0 || (configs != null && (configsOffset < 0 || configsOffset > configs.length - configSize)))
      throw new IllegalArgumentException("EGL config array/size");
    long[] handles = configs == null ? null : new long[configSize];
    int[] n = new int[1];
    boolean result = getConfigs(handle(display), handles, n);
    if (result) {
      count[countOffset] = n[0];
      if (configs != null) for (int i = 0; i < Math.min(n[0], configSize); ++i)
        configs[configsOffset + i] = new EGLConfig(handles[i]);
    }
    return result;
  }
  public static boolean eglGetConfigAttrib(EGLDisplay display, EGLConfig config, int attribute, int[] value, int offset) {
    output(value, offset);
    int[] result = new int[1];
    boolean ok = getConfigAttrib(handle(display), handle(config), attribute, result);
    if (ok) value[offset] = result[0];
    return ok;
  }
  // AOSP accepts a Surface, SurfaceView, SurfaceHolder or SurfaceTexture; the
  // surface draws into the Surface's native window, as ANativeWindow_fromSurface.
  public static EGLSurface eglCreateWindowSurface(EGLDisplay display, EGLConfig config, Object win,
      int[] attrs, int offset) {
    long h = createWindow(handle(display), handle(config), nativeWindow(win), attributes(attrs, offset));
    return h == 0 ? EGL_NO_SURFACE : new EGLSurface(h);
  }
  static long nativeWindow(Object win) {
    android.view.Surface surface;
    if (win instanceof android.view.Surface) surface = (android.view.Surface) win;
    else if (win instanceof android.view.SurfaceView) surface = ((android.view.SurfaceView) win).getHolder().getSurface();
    else if (win instanceof android.view.SurfaceHolder) surface = ((android.view.SurfaceHolder) win).getSurface();
    else if (win instanceof android.graphics.SurfaceTexture) surface = new android.view.Surface((android.graphics.SurfaceTexture) win);
    else throw new UnsupportedOperationException(
        "eglCreateWindowSurface() can only be called with an instance of Surface, SurfaceView, SurfaceTexture or SurfaceHolder at the moment");
    return surface == null ? 0 : surface.ventureNativeWindow();
  }
  public static boolean eglSwapBuffers(EGLDisplay display, EGLSurface surface) {
    return swapBuffers(handle(display), handle(surface));
  }
  public static boolean eglSwapInterval(EGLDisplay display, int interval) { return swapInterval(handle(display), interval); }
  public static boolean eglQuerySurface(EGLDisplay display, EGLSurface surface, int attribute, int[] value, int offset) {
    output(value, offset);
    int[] result = new int[1];
    boolean ok = querySurface(handle(display), handle(surface), attribute, result);
    if (ok) value[offset] = result[0];
    return ok;
  }
  public static boolean eglSurfaceAttrib(EGLDisplay display, EGLSurface surface, int attribute, int value) {
    return surfaceAttrib(handle(display), handle(surface), attribute, value);
  }
  public static native boolean eglReleaseThread();
  public static native boolean eglBindAPI(int api);
  public static native boolean eglWaitGL();
  public static native boolean eglWaitNative(int engine);
  public static boolean eglWaitClient() { return eglWaitGL(); }
  public static int eglQueryAPI() { return EGL_OPENGL_ES_API; }
  private static native boolean getConfigs(long display, long[] configs, int[] count);
  private static native boolean getConfigAttrib(long display, long config, int attribute, int[] value);
  private static native long createWindow(long display, long config, long window, int[] attrs);
  private static native boolean swapBuffers(long display, long surface);
  static native boolean presentationTime(long display, long surface, long timeNs);
  private static native boolean swapInterval(long display, int interval);
  private static native boolean querySurface(long display, long surface, int attribute, int[] value);
  private static native boolean surfaceAttrib(long display, long surface, int attribute, int value);
  private static native long currentDisplay();
  private static native long currentContext();
  private static native long currentSurface(int readdraw);
  private static native boolean queryContext(long display, long context, int attribute, int[] value);
  private static native String queryString(long display, int name);
  private static native long getDisplay(int id);
  private static native boolean initialize(long display, int[] version);
  private static native boolean chooseConfig(long display, int[] attrs, long[] configs, int[] count);
  private static native long createPbuffer(long display, long config, int[] attrs);
  private static native long createContext(long display, long config, long share, int[] attrs);
  private static native boolean makeCurrent(long display, long draw, long read, long context);
  private static native boolean destroySurface(long display, long surface);
  private static native boolean destroyContext(long display, long context);
  private static native boolean terminate(long display);
}
