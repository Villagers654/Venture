package android.media;

/** Demuxer over the host extractor that also backs AMediaExtractor. */
public final class MediaExtractor {
  public static final int SEEK_TO_PREVIOUS_SYNC = 0, SEEK_TO_NEXT_SYNC = 1, SEEK_TO_CLOSEST_SYNC = 2;
  public static final int SAMPLE_FLAG_SYNC = 1, SAMPLE_FLAG_ENCRYPTED = 2, SAMPLE_FLAG_PARTIAL_FRAME = 4;
  private static native long nativeOpen(String path, java.io.FileDescriptor fd, long offset, long length);
  private static native long nativeOpenSource(MediaDataSource source, long size);
  private static native String nativeTrack(long peer, int index, long[] values);
  private static native byte[] nativeConfig(long peer, int index);
  private static native long nativeControl(long peer, int operation, long value, int mode);
  private static native int nativeRead(long peer, byte[] out, int offset);
  private static native int nativeReadDirect(long peer, java.nio.ByteBuffer out, int offset);
  private static native android.graphics.Bitmap nativeFrame(long peer, int index, long us, int option, int w, int h);
  private static native void nativeRelease(long peer);
  private long peer;
  private int tracks;

  /** Track fields from the host. MediaPlayer requests just the first five. */
  static MediaFormat format(String mime, long[] values) {
    MediaFormat format = new MediaFormat();
    format.setString(MediaFormat.KEY_MIME, mime);
    if (values[0] > 0) format.setInteger(MediaFormat.KEY_WIDTH, (int)values[0]);
    if (values[1] > 0) format.setInteger(MediaFormat.KEY_HEIGHT, (int)values[1]);
    if (values[2] > 0) format.setInteger(MediaFormat.KEY_SAMPLE_RATE, (int)values[2]);
    if (values[3] > 0) format.setInteger(MediaFormat.KEY_CHANNEL_COUNT, (int)values[3]);
    if (values[4] > 0) format.setLong(MediaFormat.KEY_DURATION, values[4]);
    if (values.length >= 12) {
      if (values[5] > 0) format.setInteger(MediaFormat.KEY_BIT_RATE, (int) values[5]);
      if (values[6] != 0) format.setInteger(MediaFormat.KEY_ROTATION, (int) values[6]);
      if (values[7] != 0) format.setInteger(MediaFormat.KEY_COLOR_STANDARD, (int) values[7]);
      if (values[8] != 0) format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, (int) values[8]);
      if (values[9] != 0) format.setInteger(MediaFormat.KEY_COLOR_RANGE, (int) values[9]);
      if (values[10] > 0 && values[10] <= Integer.MAX_VALUE) format.setInteger("frame-count", (int) values[10]);
      if (values[11] > 0) format.setInteger(MediaFormat.KEY_FRAME_RATE, Math.round(values[11] / 1000f));
    }
    if (values.length > 12 && values[12] != 0) format.setInteger("vendor.venture.packet-clock", 1);
    if (values.length > 16 && values[16] != 0) format.setInteger("vendor.venture.extended-yuv", 1);
    if (values.length >= 16) {
      if (values[13] != 0) format.setInteger("vendor.venture.block-align", (int) values[13]);
      if (values[14] != 0) format.setInteger("vendor.venture.coded-bits", (int) values[14]);
      if (values[15] != 0) format.setInteger("vendor.venture.speaker-mask", (int) values[15]);
    }
    if ("audio/raw".equals(mime)) format.setInteger("pcm-encoding", AudioFormat.ENCODING_PCM_16BIT);
    return format;
  }
  private synchronized void open(String path, java.io.FileDescriptor fd, long offset, long length) throws java.io.IOException {
    if (peer != 0) { nativeRelease(peer); peer = 0; tracks = 0; }
    long value;
    try { value = nativeOpen(path, fd, offset, length); }
    catch (UnsatisfiedLinkError missing) { throw new java.io.IOException("Host media backend unavailable", missing); }
    if (value == 0) throw new java.io.IOException("Failed to instantiate extractor.");
    peer = value;
    while (nativeTrack(peer, tracks, new long[5]) != null) tracks++;
  }
  private long live() {
    if (peer == 0) throw new IllegalStateException("MediaExtractor has no data source");
    return peer;
  }
  public void setDataSource(String path) throws java.io.IOException {
    java.util.Objects.requireNonNull(path); open(path, null, 0, Long.MAX_VALUE);
  }
  public void setDataSource(String path, java.util.Map<String,String> headers) throws java.io.IOException {
    if (path.contains("://") && !path.startsWith("file://")) throw new java.io.IOException("Media network protocols unavailable");
    setDataSource(path.startsWith("file://") ? path.substring(7) : path);
  }
  public void setDataSource(android.content.Context context, android.net.Uri uri, java.util.Map<String,String> headers) throws java.io.IOException {
    java.util.Objects.requireNonNull(uri);
    if (uri.getScheme() == null || "file".equals(uri.getScheme())) setDataSource(uri.getPath());
    else try (var asset = context.getContentResolver().openAssetFileDescriptor(uri, "r")) {
      if (asset == null) throw new java.io.FileNotFoundException("Media URI has no descriptor");
      long length = asset.getLength();
      setDataSource(asset.getFileDescriptor(), asset.getStartOffset(), length < 0 ? Long.MAX_VALUE : length);
    }
  }
  public void setDataSource(java.io.FileDescriptor fd) throws java.io.IOException { setDataSource(fd, 0, Long.MAX_VALUE); }
  public void setDataSource(java.io.FileDescriptor fd, long offset, long length) throws java.io.IOException {
    java.util.Objects.requireNonNull(fd);
    if (!fd.valid()) throw new java.io.IOException("Invalid media file descriptor");
    if (offset < 0 || length < 0) throw new IllegalArgumentException("Invalid media region");
    open(null, fd, offset, length);
  }
  public void setDataSource(android.content.res.AssetFileDescriptor afd) throws java.io.IOException {
    long length = afd.getDeclaredLength();
    setDataSource(afd.getFileDescriptor(), afd.getStartOffset(), length < 0 ? Long.MAX_VALUE : length);
  }
  public synchronized int getTrackCount() { return peer == 0 ? 0 : tracks; }
  public synchronized MediaFormat getTrackFormat(int index) {
    long[] values = new long[17];
    String mime = nativeTrack(live(), index, values);
    if (mime == null) throw new IllegalArgumentException("Invalid track index " + index);
    MediaFormat format = format(mime, values);
    byte[] config = nativeConfig(peer, index);
    if (config != null) format.setByteBuffer("csd-0", java.nio.ByteBuffer.wrap(config));
    return format;
  }
  synchronized android.graphics.Bitmap frame(int index, long us, int option, int w, int h) {
    return nativeFrame(live(), index, us, option, w, h);
  }
  // Called only by nativeFrame. The supplied direct buffer borrows the
  // decoded RGBA pixels for this call, so the Bitmap must own a copy.
  private static android.graphics.Bitmap bitmap(java.nio.ByteBuffer pixels, int w, int h) {
    var image = android.graphics.Bitmap.createBitmap(w, h, android.graphics.Bitmap.Config.ARGB_8888);
    // Raw ARGB_8888 storage differs between Layoutlib (BGRA) and the
    // classic framework (RGBA). setPixels accepts logical ARGB on both.
    // Read RRGGBBAA words in bounded batches even for full-size previews.
    var rgba = pixels.slice().order(java.nio.ByteOrder.BIG_ENDIAN).asIntBuffer();
    int rows = Math.min(h, Math.max(1, 16384 / w));
    int[] colors = new int[rows * w];
    for (int y = 0; y < h; y += rows) {
      int count = Math.min(rows, h - y);
      rgba.get(colors, 0, count * w);
      for (int i = 0; i < count * w; ++i) colors[i] = Integer.rotateRight(colors[i], 8);
      image.setPixels(colors, 0, w, 0, y, w, count);
    }
    return image;
  }
  private void select(int index, int operation) {
    if (index < 0 || index >= getTrackCount()) throw new IllegalArgumentException("Invalid track index " + index);
    if (nativeControl(live(), operation, index, 0) != 0) throw new IllegalStateException("Track selection failed");
  }
  public synchronized void selectTrack(int index) { select(index, 0); }
  public synchronized void unselectTrack(int index) { select(index, 1); }
  public synchronized boolean advance() { return peer != 0 && nativeControl(peer, 2, 0, 0) != 0; }
  public synchronized void seekTo(long timeUs, int mode) {
    if (mode < SEEK_TO_PREVIOUS_SYNC || mode > SEEK_TO_CLOSEST_SYNC) throw new IllegalArgumentException("Invalid seek mode");
    nativeControl(live(), 3, timeUs, mode);
  }
  public synchronized long getSampleTime() { return peer == 0 ? -1 : nativeControl(peer, 4, 0, 0); }
  public synchronized int getSampleTrackIndex() { return peer == 0 ? -1 : (int)nativeControl(peer, 5, 0, 0); }
  public synchronized int getSampleFlags() { return peer == 0 ? -1 : (int)nativeControl(peer, 6, 0, 0); }
  public synchronized long getSampleSize() { return peer == 0 ? -1 : nativeControl(peer, 7, 0, 0); }
  public synchronized long getCachedDuration() { return -1; }
  public synchronized boolean hasCacheReachedEndOfStream() { return true; }
  public synchronized int readSampleData(java.nio.ByteBuffer buffer, int offset) {
    int size;
    if (buffer.isDirect() && !buffer.isReadOnly()) {
      // MediaCodec input buffers can receive the packet directly.
      size = nativeReadDirect(live(), buffer, offset);
      if (size == -2) throw new IllegalArgumentException("Sample buffer too small");
    } else {
      long required = nativeControl(live(), 7, 0, 0);
      if (required < 0) return -1;
      if (offset < 0 || offset + required > buffer.capacity()) throw new IllegalArgumentException("Sample buffer too small");
      if (buffer.isReadOnly()) throw new java.nio.ReadOnlyBufferException();
      size = nativeRead(peer, buffer.array(), buffer.arrayOffset() + offset);
    }
    if (size < 0) return -1;
    // AOSP leaves the sample between position and limit.
    buffer.limit(offset + size); buffer.position(offset);
    return size;
  }
  public synchronized void release() { if (peer != 0) nativeRelease(peer); peer = 0; tracks = 0; }
  public synchronized void setDataSource(MediaDataSource source) throws java.io.IOException {
    long size = java.util.Objects.requireNonNull(source).getSize();
    if (peer != 0) { nativeRelease(peer); peer = 0; tracks = 0; }
    try { peer = nativeOpenSource(source, size); }
    catch (UnsatisfiedLinkError missing) { throw new java.io.IOException("Host media backend unavailable", missing); }
    if (peer == 0) throw new java.io.IOException("Failed to instantiate extractor.");
    while (nativeTrack(peer, tracks, new long[5]) != null) tracks++;
  }
}
