package android.graphics;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.nio.ShortBuffer;

// Layoutlib stores ARGB_8888 in BGRA order. Android's public buffer copies
// expose RGBA bytes, including when the caller supplies a typed buffer.
public final class VentureBitmapBuffers {
  private VentureBitmapBuffers() {}

  private static boolean convert(Bitmap image, Buffer buffer) {
    return !image.isRecycled() && image.getConfig() == Bitmap.Config.ARGB_8888 &&
        (buffer instanceof ByteBuffer || buffer instanceof IntBuffer || buffer instanceof ShortBuffer);
  }

  private static void swap(Bitmap image, ByteBuffer bytes) {
    swap(bytes, image.getRowBytes(), image.getWidth(), image.getHeight());
  }

  // HWUI renders in Skia order even for a reader requesting Android RGBA.
  public static ByteBuffer planePixels(ByteBuffer raw, ByteBuffer cached, android.media.Image image,
                                       android.media.Image.Plane plane) {
    if (cached != null) return cached;
    int format = image.getFormat();
    if ((format != PixelFormat.RGBA_8888 && format != PixelFormat.RGBX_8888) || plane.getPixelStride() != 4)
      return raw;
    int width = image.getWidth(), height = image.getHeight(), stride = plane.getRowStride();
    if (width <= 0 || height <= 0 || stride < width * 4L ||
        (height - 1L) * stride + width * 4L > raw.remaining()) return raw;
    ByteBuffer rgba = ByteBuffer.allocateDirect(raw.remaining()).order(raw.order());
    rgba.put(raw.duplicate()).flip();
    swap(rgba, stride, width, height);
    return rgba;
  }

  private static void swap(ByteBuffer bytes, int stride, int width, int height) {
    for (int y = 0; y < height; ++y) {
      int start = bytes.position() + y * stride;
      for (int i = start; i < start + width * 4; i += 4) {
        byte first = bytes.get(i);
        bytes.put(i, bytes.get(i + 2));
        bytes.put(i + 2, first);
      }
    }
  }

  private static ByteBuffer staging(Bitmap image, Buffer buffer) {
    int size = image.getByteCount();
    int unit = buffer instanceof IntBuffer ? 4 : buffer instanceof ShortBuffer ? 2 : 1;
    if (buffer.remaining() < size / unit) throw new RuntimeException("Buffer not large enough for pixels");
    return ByteBuffer.allocateDirect(size);
  }

  static void copyPixelsToBuffer(Bitmap image, Buffer dst) {
    if (!convert(image, dst)) {
      image.ventureRawPixelsToBuffer(dst);
      return;
    }
    if (dst.isReadOnly()) throw new java.nio.ReadOnlyBufferException();
    if (dst instanceof ByteBuffer bytes) {
      ByteBuffer region = bytes.slice();
      image.ventureRawPixelsToBuffer(bytes);
      swap(image, region);
      return;
    }
    ByteBuffer raw = staging(image, dst);
    image.ventureRawPixelsToBuffer(raw);
    swap(image, raw.flip());
    if (dst instanceof IntBuffer ints) ints.put(raw.order(ints.order()).asIntBuffer());
    else if (dst instanceof ShortBuffer shorts) shorts.put(raw.order(shorts.order()).asShortBuffer());
  }

  static void copyPixelsFromBuffer(Bitmap image, Buffer src) {
    if (!convert(image, src)) {
      image.ventureRawPixelsFromBuffer(src);
      return;
    }
    // The source may be shared or read-only. Advance it only after success.
    ByteBuffer raw = staging(image, src);
    int count = raw.capacity();
    if (src instanceof ByteBuffer bytes) {
      raw.put(0, bytes, bytes.position(), count);
    } else if (src instanceof IntBuffer ints) {
      count /= 4;
      raw.order(ints.order()).asIntBuffer().put(0, ints, ints.position(), count);
    } else if (src instanceof ShortBuffer shorts) {
      count /= 2;
      raw.order(shorts.order()).asShortBuffer().put(0, shorts, shorts.position(), count);
    }
    swap(image, raw);
    image.ventureRawPixelsFromBuffer(raw);
    src.position(src.position() + count);
  }
}
