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
}
