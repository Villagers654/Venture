import android.opengl.*;

/** Exercises UE4's Java GPU probe against the real EGL/GLES provider. */
public final class GraphicsTest {
  private static native boolean framebufferCache(boolean prime);
  private static void check(boolean value, String message) {
    if (!value) throw new AssertionError(message + " EGL error=" + EGL14.eglGetError());
  }
  private static boolean matchesExtensions(String list, int count, java.util.function.IntFunction<String> indexed) {
    check(list != null, "null extension string");
    String trimmed = list.trim();
    String[] names = trimmed.isEmpty() ? new String[0] : trimmed.split(" +");
    if (names.length != count) return false;
    for (int i = 0; i < count; ++i)
      if (!names[i].equals(indexed.apply(i))) return false;
    return true;
  }
  public static void validate() {
    String[] sample = {"GL_A", "GL_B"};
    for (String empty : new String[]{"", "   "}) {
      check(matchesExtensions(empty, 0, i -> sample[i]), "empty extension list");
      check(!matchesExtensions(empty, 1, i -> sample[i]), "incorrect empty extension count");
    }
    check(matchesExtensions(" GL_A  GL_B ", 2, i -> sample[i]), "extension order");
    check(!matchesExtensions("GL_A GL_B", 1, i -> sample[i]), "incorrect extension count");
    check(!matchesExtensions("GL_A GL_B", 2, i -> sample[1 - i]), "incorrect extension order");
    check(EGL14.eglGetError() == EGL14.EGL_SUCCESS, "initial EGL error");
    int[] version = {-99, -99, -99, -99};
    check(!EGL14.eglInitialize(EGL14.EGL_NO_DISPLAY, version, 1, version, 2), "invalid display rejected");
    check(EGL14.eglGetError() == 0x3008 && EGL14.eglGetError() == EGL14.EGL_SUCCESS,
        "EGL error is reported and reset");
    check(version[0] == -99 && version[1] == -99 && version[2] == -99 && version[3] == -99,
        "failed initialize preserves caller outputs");
    boolean rejected = false;
    try { EGL14.eglInitialize(EGL14.EGL_NO_DISPLAY, version, 4, null, 0); }
    catch (IllegalArgumentException expected) { rejected = true; }
    check(rejected, "native output range rejected");
    rejected = false;
    try { EGL14.eglChooseConfig(EGL14.EGL_NO_DISPLAY, new int[]{EGL14.EGL_NONE}, 0, null, 0, 0, null, 0); }
    catch (IllegalArgumentException expected) { rejected = true; }
    check(rejected, "native required output rejected");
  }
  public static void run() {
    validate();
    int vulkan = com.venture.runtime.RuntimeEnvironment.host().vulkanHardwareVersion();
    // Android hardware features exclude CPU Vulkan devices (e.g. SwiftShader).
    check(vulkan == 0 || vulkan == 0x00400003 || vulkan == 0x00401000,
        "real guest Vulkan capability inventory");
    var packages = new android.content.pm.PackageManager(null);
    check(packages.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, vulkan) == (vulkan != 0)
        && packages.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL, 0) == (vulkan != 0)
        && !packages.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL, 1),
        "PackageManager advertises the native guest capabilities");
    int[] version = {-99, -99, -99, -99};
    EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
    check(display != EGL14.EGL_NO_DISPLAY, "real display");
    check(EGL14.eglInitialize(display, version, 1, version, 2), "initialize");
    check(version[0] == -99 && version[1] == 1 && version[2] >= 4 && version[3] == -99, "version array offsets");
    EGLConfig[] configs = new EGLConfig[3];
    int[] count = {-99, -99, -99};
    int[] attrs = {-99, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
        EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_NONE};
    check(EGL14.eglChooseConfig(display, attrs, 1, configs, 1, 1, count, 1), "choose config");
    check(count[0] == -99 && count[1] == 1 && count[2] == -99
        && configs[0] == null && configs[1] != null && configs[2] == null, "config array offsets");
    boolean rejected = false;
    try { EGL14.eglChooseConfig(display, attrs, 1, configs, 3, 1, count, 1); }
    catch (IllegalArgumentException expected) { rejected = true; }
    check(rejected, "config range rejected before native call");
    rejected = false;
    try { EGL14.eglCreatePbufferSurface(display, configs[1], new int[]{EGL14.EGL_WIDTH, 1}, 0); }
    catch (IllegalArgumentException expected) { rejected = true; }
    check(rejected, "unterminated attributes rejected safely");
    EGLSurface surface = EGL14.eglCreatePbufferSurface(display, configs[1],
        new int[]{EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE}, 0);
    check(surface != EGL14.EGL_NO_SURFACE, "pbuffer");
    EGLContext context = EGL14.eglCreateContext(display, configs[1], EGL14.EGL_NO_CONTEXT,
        new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
    check(context != EGL14.EGL_NO_CONTEXT, "context");
    check(EGL14.eglMakeCurrent(display, surface, surface, context), "bind context");
    check(GLES20.glGetString(GLES20.GL_VENDOR) != null && GLES20.glGetString(GLES20.GL_RENDERER) != null
        && GLES20.glGetString(GLES20.GL_VERSION).startsWith("OpenGL ES")
        && GLES20.glGetString(GLES20.GL_EXTENSIONS) != null, "actual GLES capabilities");
    check(GLES20.glGetError() == 0, "driver query error");
    check(GLES20.glGetString(0) == null && GLES20.glGetError() == 0x0500
        && GLES20.glGetError() == 0, "real GL error/reset");
    java.nio.IntBuffer names = java.nio.IntBuffer.allocate(3);
    names.position(1);
    GLES20.glGenTextures(2, names);
    check(names.position() == 1 && names.get(0) == 0 && names.get(1) != 0 && names.get(2) != 0
        && names.get(1) != names.get(2), "IntBuffer texture names");
    GLES20.glBindTexture(0x0de1, names.get(1));
    java.nio.IntBuffer bound = java.nio.IntBuffer.allocate(1);
    GLES20.glGetIntegerv(0x8069, bound);
    check(bound.get(0) == names.get(1), "IntBuffer integer query");
    GLES20.glDeleteTextures(2, names);
    check(GLES20.glGetError() == 0, "IntBuffer texture delete");
    check(EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT), "unbind");
    check(EGL14.eglDestroyContext(display, context), "destroy context");
    EGLContext ue4Context = EGL14.eglCreateContext(display, configs[1], EGL14.EGL_NO_CONTEXT,
        new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, 0x30fb, 0, 0x30fc, 0, EGL14.EGL_NONE}, 0);
    check(ue4Context != EGL14.EGL_NO_CONTEXT && EGL14.eglMakeCurrent(display, surface, surface, ue4Context),
        "UE4 KHR context probe");
    check(GLES20.glGetString(GLES20.GL_VERSION).startsWith("OpenGL ES")
        && GLES20.glGetError() == 0, "UE4 KHR context capabilities");
    check(EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT), "unbind UE4 context");
    check(EGL14.eglDestroyContext(display, ue4Context), "destroy UE4 context");
    EGLContext es3 = EGL14.eglCreateContext(display, configs[1], EGL14.EGL_NO_CONTEXT,
        new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE}, 0);
    check(es3 != EGL14.EGL_NO_CONTEXT && EGL14.eglMakeCurrent(display, surface, surface, es3), "ES 3 context");
    String extensions = GLES20.glGetString(GLES20.GL_EXTENSIONS);
    int[] counts = {-1, -1, -1};
    GLES30.glGetIntegerv(GLES30.GL_NUM_EXTENSIONS, counts, 1);
    check(counts[0] == -1 && counts[2] == -1, "extension count offset");
    check(matchesExtensions(extensions, counts[1], i -> GLES30.glGetStringi(GLES30.GL_EXTENSIONS, i)),
        "guest extension count and order");
    check(GLES30.glGetError() == 0, "extension enumeration");
    // Native calls and the Java GLES bridge share framebuffer state.
    int[] fbo = new int[1];
    GLES20.glGenFramebuffers(1, fbo, 0);
    check(fbo[0] != 0 && framebufferCache(true), "prime native draw state");
    GLES20.glBindFramebuffer(0x8d40, fbo[0]);
    check(framebufferCache(false), "Java bind invalidates draw state");
    check(framebufferCache(true), "prime native attachment state");
    GLES20.glFramebufferTexture2D(0x8d40, 0x8ce0, 0x0de1, 0, 0);
    check(framebufferCache(false), "Java attachment invalidates draw state");
    check(framebufferCache(true), "prime native delete state");
    GLES20.glDeleteFramebuffers(1, fbo, 0);
    check(framebufferCache(false) && GLES20.glGetError() == 0, "Java delete invalidates draw state");
    for (int i : new int[]{-1, counts[1]})
      check(GLES30.glGetStringi(GLES30.GL_EXTENSIONS, i) == null && GLES30.glGetError() == 0x0501
          && GLES30.glGetError() == 0, "invalid extension index");
    java.nio.IntBuffer arrays = java.nio.IntBuffer.allocate(1);
    android.opengl.GLES30.glGenVertexArrays(1, arrays);
    android.opengl.GLES30.glBindVertexArray(arrays.get(0));
    java.nio.IntBuffer vao = java.nio.IntBuffer.allocate(1);
    android.opengl.GLES30.glGetIntegerv(0x85b5, vao);
    boolean[] depthWrites = new boolean[1];
    GLES20.glGetBooleanv(0x0b72, depthWrites, 0);
    check(arrays.get(0) != 0 && vao.get(0) == arrays.get(0) && depthWrites[0], "GLES30 vertex arrays, glGetBooleanv");
    android.opengl.GLES30.glBindVertexArray(0);
    android.opengl.GLES30.glDeleteVertexArrays(1, new int[]{arrays.get(0)}, 0);
    check(android.opengl.GLES30.glGetError() == 0, "GLES30 calls raise no GL error");
    // GLES30.glReadPixels(..., int offset) reads into the bound pixel-pack buffer. With none
    // bound the offset would be taken for an address in client memory: refused, nothing written.
    rejected = false;
    try { GLES30.glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, 4); }
    catch (IllegalStateException expected) { rejected = true; }
    check(rejected && GLES30.glGetError() == 0, "glReadPixels(offset) without a pixel-pack buffer is refused");
    int[] pack = new int[1];
    GLES20.glGenBuffers(1, pack, 0);
    GLES20.glBindBuffer(GLES30.GL_PIXEL_PACK_BUFFER, pack[0]);
    GLES20.glBufferData(GLES30.GL_PIXEL_PACK_BUFFER, 8, java.nio.ByteBuffer.allocateDirect(8), 0x88e1);
    GLES20.glClearColor(1, 0, 1, 1);
    GLES20.glClear(0x4000);
    GLES30.glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, 4);
    check(GLES30.glGetError() == 0, "glReadPixels(offset) into a pixel-pack buffer");
    java.nio.ByteBuffer packed = (java.nio.ByteBuffer) GLES30.glMapBufferRange(GLES30.GL_PIXEL_PACK_BUFFER, 0, 8,
        GLES30.GL_MAP_READ_BIT);
    check(packed != null && packed.getInt(0) == 0 && (packed.get(4) & 0xff) == 255 && packed.get(5) == 0
        && (packed.get(6) & 0xff) == 255 && (packed.get(7) & 0xff) == 255, "the pixel lands at the buffer offset");
    check(GLES30.glUnmapBuffer(GLES30.GL_PIXEL_PACK_BUFFER), "unmap the pixel-pack buffer");
    GLES20.glBindBuffer(GLES30.GL_PIXEL_PACK_BUFFER, 0);
    GLES20.glDeleteBuffers(1, pack, 0);
    check(GLES30.glGetError() == 0, "pixel-pack buffer cleanup");
    javax.microedition.khronos.egl.EGL10 egl10 =
        (javax.microedition.khronos.egl.EGL10) javax.microedition.khronos.egl.EGLContext.getEGL();
    check(!egl10.eglGetCurrentContext().equals(javax.microedition.khronos.egl.EGL10.EGL_NO_CONTEXT)
        && egl10.eglGetCurrentContext().equals(egl10.eglGetCurrentContext()), "EGL10 current context");
    check(EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT), "unbind ES 3 context");
    check(EGL14.eglDestroyContext(display, es3), "destroy ES 3 context");
    check(EGL14.eglDestroySurface(display, surface), "destroy surface");
    check(EGL14.eglTerminate(display), "terminate guest display resources");
    check(EGL14.eglInitialize(display, null, 0, null, 0) && EGL14.eglTerminate(display), "reinitialize after probe cleanup");
    // Two renderers share the process's one display, each with its own eglInitialize and
    // eglTerminate (Photon: Immersive Media ends its old renderer while the next one draws).
    // The first terminate leaves the other renderer's context and surface alive.
    check(EGL14.eglInitialize(display, null, 0, null, 0), "first renderer initializes");
    check(EGL14.eglInitialize(display, null, 0, null, 0), "second renderer initializes");
    EGLConfig[] shared = new EGLConfig[1];
    check(EGL14.eglChooseConfig(display, new int[]{EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
        EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_NONE}, 0, shared, 0, 1, count, 1)
        && count[1] == 1, "second renderer's config");
    EGLSurface drawn = EGL14.eglCreatePbufferSurface(display, shared[0],
        new int[]{EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE}, 0);
    EGLContext second = EGL14.eglCreateContext(display, shared[0], EGL14.EGL_NO_CONTEXT,
        new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
    check(drawn != EGL14.EGL_NO_SURFACE && second != EGL14.EGL_NO_CONTEXT
        && EGL14.eglMakeCurrent(display, drawn, drawn, second), "second renderer draws");
    check(EGL14.eglTerminate(display), "first renderer terminates");
    GLES20.glClear(0x4000);
    check(GLES20.glGetError() == 0 && EGL14.eglSwapBuffers(display, drawn),
        "the second renderer still draws after the first one's terminate");
    check(EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
        && EGL14.eglMakeCurrent(display, drawn, drawn, second), "its context and surface can be bound again");
    check(EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT), "unbind second renderer");
    check(EGL14.eglTerminate(display), "last renderer terminates");
    check(!EGL14.eglMakeCurrent(display, drawn, drawn, second) && EGL14.eglGetError() != EGL14.EGL_SUCCESS,
        "the last terminate ends the display's contexts and surfaces");
    check(EGL14.eglInitialize(display, null, 0, null, 0) && EGL14.eglTerminate(display), "reinitialize after both renderers");
  }
}
