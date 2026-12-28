package android.opengl;

import android.graphics.Bitmap;
import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicReference;

// AOSP core/jni/android/opengl/util.cpp pairs bitmap storage with a GL
// internal format, a base pixel format and a transfer type.
public final class GLUtils {
  private static final int GL_ALPHA = 0x1906, GL_RGB = 0x1907, GL_RGBA = 0x1908;
  private static final int GL_RGBA16F = 0x881a, GL_RGB10_A2 = 0x8059, GL_SRGB8_ALPHA8 = 0x8c43;
  private static final int GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_SHORT_5_6_5 = 0x8363;
  private static final int GL_HALF_FLOAT = 0x140b, GL_UNSIGNED_INT_2_10_10_10_REV = 0x8368;
  private static final int GL_UNPACK_ALIGNMENT = 0x0cf5;
  // Uploads consume client pixels during the call. Borrow the buffer
  // exclusively until it returns, even on nested or concurrent uploads.
  private static final int MAX_RETAINED = 16 << 20;
  private static final AtomicReference<ByteBuffer> spare = new AtomicReference<>();
  private GLUtils() {}

  private static Bitmap.Config config(Bitmap bitmap) {
    if (bitmap == null) throw new NullPointerException("null Bitmap");
    if (bitmap.isRecycled()) throw new IllegalArgumentException("bitmap is recycled");
    return bitmap.getConfig();
  }
  public static int getInternalFormat(Bitmap bitmap) {
    return switch (config(bitmap)) {
      case ALPHA_8 -> GL_ALPHA;
      case RGB_565 -> GL_RGB;
      case ARGB_8888 -> GL_RGBA;
      case RGBA_F16 -> GL_RGBA16F;
      case RGBA_1010102 -> GL_RGB10_A2;
      default -> throw new IllegalArgumentException("Unknown internalformat");
    };
  }
  public static int getType(Bitmap bitmap) {
    return switch (config(bitmap)) {
      case ALPHA_8, ARGB_8888 -> GL_UNSIGNED_BYTE;
      case RGB_565 -> GL_UNSIGNED_SHORT_5_6_5;
      case RGBA_F16 -> GL_HALF_FLOAT;
      case RGBA_1010102 -> GL_UNSIGNED_INT_2_10_10_10_REV;
      default -> throw new IllegalArgumentException("Unknown type");
    };
  }

  private static int unpack(Bitmap bitmap) {
    // A tightly packed 8-bit or 16-bit row may not meet the caller's
    // alignment. Avoid touching GL state when every alignment fits.
    int bytes = bitmap.getRowBytes();
    if ((bytes & 7) == 0 || bitmap.getHeight() == 1) return 0;
    int[] alignment = new int[1];
    GLES20.glGetIntegerv(GL_UNPACK_ALIGNMENT, alignment, 0);
    int prior = alignment[0];
    if (prior <= 1 || bytes % prior == 0) return 0;
    GLES20.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    return prior;
  }

  private static void upload(int target, int level, int format, int type, Bitmap bitmap,
                             int border, boolean sub, int x, int y) {
    int internal = getInternalFormat(bitmap);
    int base = internal == GL_RGBA16F || internal == GL_RGB10_A2 ? GL_RGBA : internal;
    int expectedType = getType(bitmap);
    if (type >= 0 && type != expectedType) throw new IllegalArgumentException("invalid bitmap type");
    if (!sub && internal == GL_RGBA && format == GL_SRGB8_ALPHA8) internal = format;
    if (format >= 0 && format != (sub ? base : internal))
      throw new IllegalArgumentException("invalid bitmap format");

    int size = bitmap.getByteCount();
    var data = size <= MAX_RETAINED ? spare.getAndSet(null) : null;
    if (data == null || data.capacity() < size) data = ByteBuffer.allocateDirect(size);
    int prior = 0;
    try {
      bitmap.copyPixelsToBuffer(data.clear().limit(size));
      data.flip();
      prior = unpack(bitmap);
      if (sub)
        GLES20.glTexSubImage2D(target, level, x, y, bitmap.getWidth(), bitmap.getHeight(), base, expectedType, data);
      else
        GLES20.glTexImage2D(target, level, internal, bitmap.getWidth(), bitmap.getHeight(), border, base, expectedType, data);
    } finally {
      if (data.capacity() <= MAX_RETAINED) spare.compareAndSet(null, data);
      if (prior != 0) GLES20.glPixelStorei(GL_UNPACK_ALIGNMENT, prior);
    }
  }

  public static void texImage2D(int target, int level, int internalformat, Bitmap bitmap, int type, int border) {
    upload(target, level, internalformat, type, bitmap, border, false, 0, 0);
  }
  public static void texImage2D(int target, int level, int internalformat, Bitmap bitmap, int border) {
    texImage2D(target, level, internalformat, bitmap, -1, border);
  }
  public static void texImage2D(int target, int level, Bitmap bitmap, int border) {
    texImage2D(target, level, -1, bitmap, -1, border);
  }
  public static void texSubImage2D(int target, int level, int xoffset, int yoffset, Bitmap bitmap) {
    texSubImage2D(target, level, xoffset, yoffset, bitmap, -1, -1);
  }
  public static void texSubImage2D(int target, int level, int xoffset, int yoffset, Bitmap bitmap, int format,
      int type) {
    upload(target, level, format, type, bitmap, 0, true, xoffset, yoffset);
  }
}
