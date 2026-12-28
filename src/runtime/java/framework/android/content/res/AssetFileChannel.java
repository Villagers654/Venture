package android.content.res;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.MappedByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.NonWritableChannelException;
import java.nio.channels.ReadableByteChannel;
import java.nio.channels.WritableByteChannel;
import java.util.Objects;

// A stored package entry is read-only. As in AOSP, use absolute file
// positions and reports the asset length. Positional I/O lets two asset
// readers share the underlying file without moving one another's cursor.
final class AssetFileChannel extends FileChannel {
  private final FileChannel file;
  private final long start, size, end;
  private byte[] window;
  private long windowStart;
  private int buffered;
  private long previousEnd = -1;
  private long position;
  // Reuse bounded staging space across streams. The file channel otherwise
  // creates a heap buffer view and copies through a temporary buffer per call.
  private static final ThreadLocal<Buffers> SCRATCH = ThreadLocal.withInitial(Buffers::new);
  private static final class Buffers {
    private ByteBuffer current, spare;

    ByteBuffer staging() {
      if (current == null) current = ByteBuffer.allocateDirect(64 * 1024);
      return current;
    }

    // A destination can call back into another asset on this thread.
    // Lend the block exclusively and keep one spare only after reentry.
    ByteBuffer borrow() {
      ByteBuffer block = staging();
      current = spare;
      spare = null;
      return block;
    }

    void release(ByteBuffer block) {
      spare = current;
      current = block;
    }
  }

  // Reading only the first byte should not allocate a bulk buffer.
  private static final ThreadLocal<ByteBuffer> SINGLE =
      ThreadLocal.withInitial(() -> ByteBuffer.allocateDirect(1));

  AssetFileChannel(FileChannel file, long start, long size) {
    this.file = file;
    this.start = start;
    position = start;
    this.size = size;
    end = start + Math.min(size, Long.MAX_VALUE - start);
  }
  private void checkOpen() throws IOException {
    if (!isOpen() || !file.isOpen()) throw new ClosedChannelException();
  }
  private long availableAt(long at) throws IOException {
    checkOpen();
    if (at < 0) throw new IllegalArgumentException("Negative position");
    return at < start ? 0 : Math.max(0, end - at);
  }
  // A sequential position can never fall below start. Compute the saturated
  // endpoint once so reads and skips cannot wrap near Long.MAX_VALUE.
  private long remaining() throws IOException {
    checkOpen();
    return Math.max(0, end - position);
  }
  synchronized int available() throws IOException {
    return (int) Math.min(Integer.MAX_VALUE, remaining());
  }
  synchronized long skip(long n) throws IOException {
    long count = Math.min(Math.max(0, n), remaining());
    position += count;
    return count;
  }
  @Override public synchronized long position() throws IOException {
    checkOpen();
    return position;
  }
  @Override public synchronized FileChannel position(long at) throws IOException {
    checkOpen();
    if (at < start) throw new IllegalArgumentException("Position precedes asset");
    position = at;
    return this;
  }
  @Override public long size() throws IOException {
    checkOpen();
    return size;
  }

  private int access(ByteBuffer buffer, long at) throws IOException {
    if (buffer.isReadOnly()) throw new IllegalArgumentException("Read-only destination");
    int count = (int) Math.min(buffer.remaining(), availableAt(at));
    if (count == 0) return buffer.hasRemaining() ? -1 : 0;
    int limit = buffer.limit();
    try {
      buffer.limit(buffer.position() + count);
      return file.read(buffer, at);
    } finally {
      buffer.limit(limit);
    }
  }
  private int next(ByteBuffer buffer) throws IOException {
    int n = access(buffer, position);
    if (n > 0) position += n;
    return n;
  }
  // Read ahead only on a second sequential request. An app inspecting a
  // header pays for the header alone.
  private int cached(int wanted) throws IOException {
    int result = -1;
    if (position >= windowStart && position - windowStart <= buffered - wanted) {
      result = (int) (position - windowStart);
    } else if (position == previousEnd) {
      if (window == null) window = new byte[(int) Math.min(32768, size)];
      int count = (int) Math.min(window.length, remaining());
      ByteBuffer buf = SCRATCH.get().staging();
      int n = file.read(buf.rewind().limit(count), position);
      if (n > 0) {
        windowStart = position;
        buffered = n;
        buf.get(0, window, 0, n);
        if (n >= wanted) result = 0;
      }
    }
    previousEnd = position + wanted;
    return result;
  }
  synchronized int readByte() throws IOException {
    checkOpen();
    if (position >= end) return -1;
    int i = cached(1);
    if (i >= 0) {
      ++position;
      return window[i] & 255;
    }
    ByteBuffer buf = SINGLE.get().rewind();
    if (file.read(buf, position) <= 0) return -1;
    ++position;
    return buf.get(0) & 255;
  }
  synchronized int read(byte[] b, int off, int len) throws IOException {
    int wanted = (int) Math.min(len, remaining());
    if (wanted == 0) return len == 0 ? 0 : -1;
    if (wanted <= 8192) {
      int i = cached(wanted);
      if (i >= 0) {
        System.arraycopy(window, i, b, off, wanted);
        position += wanted;
        return wanted;
      }
    }
    ByteBuffer buf = SCRATCH.get().staging();
    int count = 0;
    while (count < wanted) {
      int chunk = Math.min(wanted - count, buf.capacity());
      int n = file.read(buf.rewind().limit(chunk), position);
      if (n <= 0) return count == 0 ? n : count;
      buf.get(0, b, off + count, n);
      position += n;
      count += n;
      if (n < chunk) break;
    }
    return count;
  }
  // FileChannel can copy directly to a file. Positional transfer leaves
  // its own cursor unchanged, so advance the asset by the bytes delivered.
  synchronized long copyTo(FileChannel target) throws IOException {
    long total = 0;
    while (position < end) {
      long n = file.transferTo(position, end - position, target);
      if (n == 0) break;
      position += n;
      total += n;
    }
    return total;
  }

  long copyTo(OutputStream output, byte[] bytes) throws IOException {
    Buffers buffers = SCRATCH.get();
    ByteBuffer block = buffers.borrow();
    try {
      long total = 0;
      while (read(block.clear()) > 0) {
        block.flip();
        while (block.hasRemaining()) {
          int count = Math.min(block.remaining(), bytes.length);
          block.get(bytes, 0, count);
          output.write(bytes, 0, count);
          total += count;
        }
      }
      return total;
    } finally {
      buffers.release(block);
    }
  }

  @Override public synchronized int read(ByteBuffer dst) throws IOException {
    return next(dst);
  }
  @Override public int read(ByteBuffer dst, long at) throws IOException {
    return access(dst, at);
  }
  @Override public int write(ByteBuffer src) { throw new NonWritableChannelException(); }
  @Override public int write(ByteBuffer src, long at) { throw new NonWritableChannelException(); }
  @Override public synchronized long read(ByteBuffer[] buffers, int offset, int count) throws IOException {
    Objects.checkFromIndexSize(offset, count, buffers.length);
    checkOpen();
    for (int i = offset; i < offset + count; ++i) {
      ByteBuffer buffer = Objects.requireNonNull(buffers[i]);
      if (buffer.isReadOnly()) throw new IllegalArgumentException("Read-only destination");
    }
    long total = 0;
    for (int i = offset; i < offset + count; ++i) {
      ByteBuffer buffer = buffers[i];
      if (!buffer.hasRemaining()) continue;
      int n = next(buffer);
      if (n < 0) return total == 0 ? -1 : total;
      total += n;
      if (buffer.hasRemaining()) break;
    }
    return total;
  }
  @Override public long write(ByteBuffer[] src, int offset, int length) {
    throw new NonWritableChannelException();
  }

  @Override public long transferTo(long at, long count, WritableByteChannel target) throws IOException {
    if (count < 0) throw new IllegalArgumentException("Negative count");
    Objects.requireNonNull(target);
    long n = Math.min(count, availableAt(at));
    return n == 0 ? 0 : file.transferTo(at, n, target);
  }
  @Override public long transferFrom(ReadableByteChannel src, long at, long count) {
    throw new NonWritableChannelException();
  }
  @Override public MappedByteBuffer map(MapMode mode, long at, long count) throws IOException {
    if (Objects.requireNonNull(mode) != MapMode.READ_ONLY) throw new NonWritableChannelException();
    if (at < start || count < 0 || at - start > size) throw new IOException("Outside asset");
    return file.map(mode, at, Math.min(count, availableAt(at)));
  }
  @Override public FileChannel truncate(long size) {
    throw new NonWritableChannelException();
  }
  @Override public void force(boolean metadata) throws IOException {
    checkOpen();
    file.force(metadata);
  }
  @Override public FileLock lock(long position, long size, boolean shared) {
    throw new UnsupportedOperationException("Asset channel does not support locking");
  }
  @Override public FileLock tryLock(long position, long size, boolean shared) {
    throw new UnsupportedOperationException("Asset channel does not support locking");
  }
  @Override protected void implCloseChannel() throws IOException {
    file.close();
  }
}
