package android.content.res;

import android.os.*;
import java.io.*;
import java.nio.channels.FileChannel;
import java.util.Arrays;
import java.util.Objects;

/** A bounded region of an owned file, following AOSP AssetFileDescriptor stream semantics. */
public class AssetFileDescriptor implements Closeable, Parcelable {
  public static final long UNKNOWN_LENGTH = -1;
  private final ParcelFileDescriptor descriptor;
  private final long start, length;
  private final Bundle extras;
  private boolean packaged;
  // Only AssetManager knows the bytes come from a fixed package entry.
  AssetFileDescriptor packageAsset() {
    packaged = true;
    return this;
  }
  public AssetFileDescriptor(ParcelFileDescriptor descriptor, long startOffset, long length) {
    this(descriptor, startOffset, length, null);
  }
  public AssetFileDescriptor(ParcelFileDescriptor descriptor, long startOffset, long length, Bundle extras) {
    this.descriptor = Objects.requireNonNull(descriptor);
    if (startOffset < 0 || length < -1 || (length == UNKNOWN_LENGTH && startOffset != 0))
      throw new IllegalArgumentException("Invalid asset region");
    this.start = startOffset; this.length = length;
    this.extras = extras == null ? null : new Bundle(extras);
  }
  public ParcelFileDescriptor getParcelFileDescriptor() { return descriptor; }
  public FileDescriptor getFileDescriptor() { return descriptor.getFileDescriptor(); }
  public long getStartOffset() { return start; }
  public long getDeclaredLength() { return length; }
  public long getLength() { return length == UNKNOWN_LENGTH ? descriptor.getStatSize() : length; }
  public Bundle getExtras() { return extras; }
  public void close() throws IOException { descriptor.close(); }
  public FileInputStream createInputStream() throws IOException {
    return length < 0 ? new ParcelFileDescriptor.AutoCloseInputStream(descriptor) : new AutoCloseInputStream(this);
  }
  public FileOutputStream createOutputStream() throws IOException {
    return length < 0 ? new ParcelFileDescriptor.AutoCloseOutputStream(descriptor) : new AutoCloseOutputStream(this);
  }
  @Override public String toString() {
    return "{AssetFileDescriptor: " + descriptor + " start=" + start + " len=" + length + "}";
  }

  public int describeContents() { return CONTENTS_FILE_DESCRIPTOR; }
  public void writeToParcel(Parcel dest, int flags) {
    descriptor.writeToParcel(dest, flags);
    dest.writeLong(start);
    dest.writeLong(length);
    dest.writeInt(extras == null ? 0 : 1);
    if (extras != null) dest.writeBundle(extras);
  }
  public static final Parcelable.Creator<AssetFileDescriptor> CREATOR = new Parcelable.Creator<>() {
    @Override public AssetFileDescriptor createFromParcel(Parcel in) {
      ParcelFileDescriptor pfd = ParcelFileDescriptor.CREATOR.createFromParcel(in);
      return new AssetFileDescriptor(pfd, in.readLong(), in.readLong(), in.readInt() == 0 ? null : in.readBundle());
    }
    @Override public AssetFileDescriptor[] newArray(int size) { return new AssetFileDescriptor[size]; }
  };

  public static class AutoCloseInputStream extends ParcelFileDescriptor.AutoCloseInputStream {
    private final AssetFileChannel region;
    private long remaining;

    public AutoCloseInputStream(AssetFileDescriptor asset) throws IOException {
      super(asset.descriptor);
      // Only a stored package entry has an immutable byte range. Ordinary
      // descriptors retain their file position and unbuffered stream behavior.
      remaining = asset.length;
      if (asset.packaged && remaining >= 0) {
        region = new AssetFileChannel(super.getChannel(), asset.start, remaining);
      } else {
        region = null;
        if (remaining >= 0) super.getChannel().position(asset.start);
      }
    }
    @Override public FileChannel getChannel() {
      return region == null ? super.getChannel() : region;
    }
    @Override public void close() throws IOException {
      try {
        if (region != null) region.close();
      } finally {
        super.close();
      }
    }
    @Override public int available() throws IOException {
      if (region != null) return region.available();
      return remaining < 0 ? super.available() : (int) Math.min(super.available(), remaining);
    }
    @Override public int read() throws IOException {
      if (region != null) return region.readByte();
      if (remaining == 0) return -1;
      int value = super.read();
      if (value >= 0 && remaining > 0) --remaining;
      return value;
    }
    @Override public int read(byte[] b) throws IOException { return read(b, 0, b.length); }
    @Override public int read(byte[] b, int off, int len) throws IOException {
      Objects.checkFromIndexSize(off, len, b.length);
      if (len == 0) return 0;
      if (region != null) return region.read(b, off, len);
      if (remaining == 0) return -1;
      int n = super.read(b, off, remaining < 0 ? len : (int) Math.min(len, remaining));
      if (n > 0 && remaining > 0) remaining -= n;
      return n;
    }
    @Override public long skip(long count) throws IOException {
      if (region != null) return region.skip(count);
      count = Math.max(0, count);
      long skipped = super.skip(remaining < 0 ? count : Math.min(remaining, count));
      if (remaining > 0) remaining -= skipped;
      return skipped;
    }
    @Override public boolean markSupported() { return false; }
    @Override public void mark(int readlimit) {}
    @Override public synchronized void reset() throws IOException {
      if (region == null) super.reset();
    }
    // FileInputStream has optimized whole-file operations. Use the asset's
    // remaining bytes to size the result and avoid growing a second copy.
    @Override public byte[] readAllBytes() throws IOException {
      return remaining < 0 ? super.readAllBytes() : readNBytes(Integer.MAX_VALUE);
    }
    @Override public byte[] readNBytes(int count) throws IOException {
      if (count < 0) throw new IllegalArgumentException("Negative byte count");
      if (remaining < 0) return super.readNBytes(count);
      int wanted = (int) Math.min(count, region == null ? remaining : region.available());
      if (wanted == 0) return new byte[0];
      // Size large requests conservatively when a file is short. For a
      // mutable file its size is only a hint, so still check for more data.
      int limit = wanted;
      if (wanted > 65536) {
        FileChannel channel = super.getChannel();
        long physical = channel.size() - (region == null ? channel.position() : region.position());
        wanted = (int) Math.max(0, Math.min(wanted, physical));
      }
      byte[] bytes = new byte[wanted];
      int got = readNBytes(bytes, 0, wanted);
      while (region == null && got == bytes.length && got < limit) {
        int next = read();
        if (next < 0) break;
        int extra = Math.min(limit - got, Math.max(8192, got / 2));
        bytes = Arrays.copyOf(bytes, got + extra);
        bytes[got++] = (byte) next;
        got += readNBytes(bytes, got, extra - 1);
      }
      return got == bytes.length ? bytes : Arrays.copyOf(bytes, got);
    }
    @Override public long transferTo(OutputStream output) throws IOException {
      Objects.requireNonNull(output);
      if (remaining < 0) return super.transferTo(output);
      int length = region == null ? (int) Math.min(Integer.MAX_VALUE, remaining) : region.available();
      if (length == 0) return 0;
      // Preserve overridden reads and writes. Transfer directly between
      // regular channels when possible and fall back on zero progress.
      long total = 0;
      if (region != null && length >= 32768 && getClass() == AutoCloseInputStream.class) {
        if (output.getClass() == FileOutputStream.class) {
          total = region.copyTo(((FileOutputStream) output).getChannel());
          if (region.available() == 0) return total;
        }
        return total + region.copyTo(output, new byte[8192]);
      }
      byte[] bytes = new byte[Math.min(8192, length)];
      for (int got; (got = read(bytes)) > 0;) {
        output.write(bytes, 0, got);
        total += got;
      }
      return total;
    }
  }

  public static class AutoCloseOutputStream extends ParcelFileDescriptor.AutoCloseOutputStream {
    private long remaining;

    public AutoCloseOutputStream(AssetFileDescriptor asset) throws IOException {
      super(asset.length < 0 ? asset.descriptor : forRegion(asset.descriptor));
      remaining = asset.length;
      if (remaining >= 0) super.getChannel().position(asset.start);
    }
    @Override public void write(int value) throws IOException {
      if (remaining == 0) return;
      super.write(value);
      if (remaining > 0) --remaining;
    }
    @Override public void write(byte[] b) throws IOException { write(b, 0, b.length); }
    @Override public void write(byte[] b, int off, int len) throws IOException {
      Objects.checkFromIndexSize(off, len, b.length);
      int count = remaining < 0 ? len : (int) Math.min(len, remaining);
      super.write(b, off, count);
      if (remaining > 0) remaining -= count;
    }
  }
}
