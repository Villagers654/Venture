package android.graphics;

import java.awt.image.BufferedImage;
import java.awt.image.DataBufferByte;
import java.awt.image.DataBufferInt;
import java.awt.image.DataBufferUShort;
import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.ReadOnlyBufferException;
import java.nio.ShortBuffer;

/** Android pixel copies are byte transfers, even across a typed buffer's last partial element. */
final class BitmapBuffers {
  private BitmapBuffers() {}

  static void copy(Bitmap bitmap, BufferedImage image, Buffer buffer, boolean export) {
    int unit = buffer instanceof ByteBuffer ? 1 : buffer instanceof ShortBuffer ? 2 : buffer instanceof IntBuffer ? 4 : 0;
    if (unit == 0) throw new RuntimeException("unsupported Buffer subclass");
    int stride = bitmap.getRowBytes();
    int size = Math.multiplyExact(stride, bitmap.getHeight());
    if ((long) buffer.remaining() * unit < size) throw new RuntimeException("Buffer not large enough for pixels");
    if (export && buffer.isReadOnly()) throw new ReadOnlyBufferException();
    if (buffer instanceof ByteBuffer bytes) {
      rows(bitmap, image, bytes, 0, bitmap.getHeight(), export);
    } else {
      typed(bitmap, image, buffer, unit, stride, export);
    }
    buffer.position(buffer.position() + size / unit);
  }

  private static void typed(Bitmap bitmap, BufferedImage image, Buffer buffer, int unit, int stride, boolean export) {
    // A matching typed view can transfer the original words in one call.
    // Absolute indexing keeps the caller's position unchanged until success.
    int start = buffer.position();
    var config = bitmap.getConfig();
    if ((config == Bitmap.Config.RGB_565 || config == Bitmap.Config.RGBA_F16)
        && buffer instanceof ShortBuffer shorts && shorts.order() == ByteOrder.nativeOrder()) {
      short[] data = ((DataBufferUShort) image.getRaster().getDataBuffer()).getData();
      if (export) shorts.put(start, data, 0, data.length);
      else shorts.get(start, data, 0, data.length);
      return;
    }
    if (config == Bitmap.Config.RGBA_1010102
        && buffer instanceof IntBuffer ints && ints.order() == ByteOrder.nativeOrder()) {
      int[] data = ((DataBufferInt) image.getRaster().getDataBuffer()).getData();
      if (export) ints.put(start, data, 0, data.length);
      else ints.get(start, data, 0, data.length);
      return;
    }
    // All intermediate tiles end at a whole buffer element, including odd
    // mask widths. Only the final tile may end partway through one.
    int rows = Math.min(bitmap.getHeight(), Math.max(1, (65536 / stride) / unit) * unit);
    int capacity = Math.toIntExact(((long) stride * rows + unit - 1) / unit * unit);
    var tile = ByteBuffer.allocate(capacity);
    int pos = start;
    for (int y = 0; y < bitmap.getHeight(); y += rows) {
      int height = Math.min(rows, bitmap.getHeight() - y);
      int bytes = height * stride;
      int count = (bytes + unit - 1) / unit;
      if (buffer instanceof IntBuffer ints) {
        var words = tile.order(ints.order()).asIntBuffer();
        if (!export) words.put(0, ints, pos, count);
        else if (bytes % unit != 0) words.put(count - 1, ints.get(pos + count - 1));
        rows(bitmap, image, tile, y, height, export);
        if (export) ints.put(pos, words, 0, count);
      } else {
        var shorts = (ShortBuffer) buffer;
        var words = tile.order(shorts.order()).asShortBuffer();
        if (!export) words.put(0, shorts, pos, count);
        else if (bytes % unit != 0) words.put(count - 1, shorts.get(pos + count - 1));
        rows(bitmap, image, tile, y, height, export);
        if (export) shorts.put(pos, words, 0, count);
      }
      pos += count;
    }
  }

  private static void rows(Bitmap bitmap, BufferedImage image, ByteBuffer bytes, int y, int height, boolean export) {
    if (bitmap.getConfig() == Bitmap.Config.ARGB_8888) {
      if (export) bitmap.writeRgba(image, bytes, y, height);
      else bitmap.readRgba(image, bytes, y, height);
      return;
    }
    // Images of these configs are allocated by BitmapStorage with tightly
    // packed rows. The raw storage is already in Android channel order.
    var raw = bytes.slice().order(ByteOrder.nativeOrder());
    int offset = y * bitmap.getRowBytes(), length = height * bitmap.getRowBytes();
    var data = image.getRaster().getDataBuffer();
    switch (bitmap.getConfig()) {
      case ALPHA_8 -> {
        byte[] a = ((DataBufferByte) data).getData();
        if (export) raw.put(a, offset, length);
        else raw.get(a, offset, length);
      }
      case RGB_565, RGBA_F16 -> {
        short[] a = ((DataBufferUShort) data).getData();
        if (export) raw.asShortBuffer().put(a, offset / 2, length / 2);
        else raw.asShortBuffer().get(a, offset / 2, length / 2);
      }
      case RGBA_1010102 -> {
        int[] a = ((DataBufferInt) data).getData();
        if (export) raw.asIntBuffer().put(a, offset / 4, length / 4);
        else raw.asIntBuffer().get(a, offset / 4, length / 4);
      }
      default -> throw new IllegalStateException("No storage for " + bitmap.getConfig());
    }
  }
}
