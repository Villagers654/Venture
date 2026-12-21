package android.opengl;

/** GLES 3.0 on the calling thread's current context, as android.opengl.GLES30: GLES20's
 *  calls plus the 3.0 ones Java renderers use (AVPro Video's vertex arrays). */
public class GLES30 extends GLES20 {
  public static final int GL_NUM_EXTENSIONS = 0x821d;
  GLES30() {}

  public static native String glGetStringi(int name, int index);
  public static native void glBindVertexArray(int array);
  public static native void glReadBuffer(int mode);
  public static void glDrawBuffers(int n, int[] bufs, int offset) { vectors(0, 0, n, bufs, offset); }
  public static void glGenVertexArrays(int n, int[] arrays, int offset) { names(8, n, arrays, offset, "arrays"); }
  public static void glGenVertexArrays(int n, java.nio.IntBuffer arrays) { names(8, n, arrays, "arrays"); }
  public static void glDeleteVertexArrays(int n, int[] arrays, int offset) { names(12, n, arrays, offset, "arrays"); }
  public static void glDeleteVertexArrays(int n, java.nio.IntBuffer arrays) { names(12, n, arrays, "arrays"); }

  // Sync objects, buffer mapping, pixel-pack readback and blits, as Photon: Immersive
  // Media's FlatFeatherRenderer uses for its fenced PBO readback.
  public static final int GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
      GL_PIXEL_PACK_BUFFER = 0x88EB, GL_PIXEL_UNPACK_BUFFER = 0x88EC,
      GL_MAP_READ_BIT = 0x0001, GL_MAP_WRITE_BIT = 0x0002,
      GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117, GL_SYNC_FLUSH_COMMANDS_BIT = 0x00000001,
      GL_ALREADY_SIGNALED = 0x911A, GL_TIMEOUT_EXPIRED = 0x911B, GL_CONDITION_SATISFIED = 0x911C,
      GL_WAIT_FAILED = 0x911D;
  public static final long GL_TIMEOUT_IGNORED = -1L;
  public static native long glFenceSync(int condition, int flags);
  public static native int glClientWaitSync(long sync, int flags, long timeout);
  public static native void glWaitSync(long sync, int flags, long timeout);
  public static native void glDeleteSync(long sync);
  public static native java.nio.Buffer glMapBufferRange(int target, int offset, int length, int access);
  public static native boolean glUnmapBuffer(int target);
  public static native void glReadPixels(int x, int y, int width, int height, int format, int type, int offset);
  public static native void glBlitFramebuffer(int srcX0, int srcY0, int srcX1, int srcY1, int dstX0, int dstY0,
      int dstX1, int dstY1, int mask, int filter);
}
