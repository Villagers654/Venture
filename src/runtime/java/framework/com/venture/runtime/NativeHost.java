package com.venture.runtime;

public final class NativeHost implements Host {
  public native byte[] readVirtualFile(byte[] path);
  public native boolean virtualFileExists(byte[] path);
  public native String systemFont(String path);
  public native int setEnvironment(byte[] name, byte[] value, boolean overwrite);
  public native String guestErrorString(int error);
  public native void restartProcess();
  public native void restartProcess(byte[] launchIntent);
  public native byte[] coldLaunchIntent();
  public native int vulkanHardwareVersion();
  public native String convertDex(String archive, String[] classPath);
  public native void setupShadersDiskCache(String cacheFile);
  public native int activeNetworkType();
  public native boolean hasInternetConnectivity();
  public native long[] processMemory();
  public native int openDocumentFd(String hostPath, int flags);
  public native int closeGuestFd(int fd);
  public native boolean mountDocumentRoot(String id, String hostPath);
  public native boolean debuggerConnected();
  public native byte[] systemProperty(String key);
  public native android.media.AudioDeviceInfo[] audioDevices();
  public native boolean isMusicActive();
  public native int[] audioOutputProperties();
  private static boolean nativeLoopersAvailable;
  public static boolean hasNativeLoopers() { return nativeLoopersAvailable; }
  // Runs an app native library's NativeAllocationRegistry free function; false for host code.
  public static native boolean freeGuestAllocation(long function, long pointer);
  public static native long prepareLooper();
  public static native void pollLooper(long handle, int timeoutMillis);
  public static native void wakeLooper(long handle);
  // Guest address of the Avatar SDK 1 driver's function lookup (com.oculus.avatar.loader.EntryPoint).
  public static native long avatarDriver();
  // Guest address of an export of Venture's OpenXR runtime library (com.oculus.systemdriver.DriverLoader).
  public static native long openxrRuntimeProcAddr(String name);
  public native int guestTid();
  public native void beginProcessExit();
  public native void endProcessExit();
  public native void exitProcess(int status);
  public native void setThreadPriority(int tid, int priority);
  public void bindClass(Class<?> cls) {
    NativeLoader.bindClass(cls);
  }
  public native void log(int priority, String tag, String message);
  public native void loadLibrary(String name, ClassLoader loader);
  public native long createSurface(int width, int height, int format);
  public native void releaseSurface(long handle);
  public static native int copySurfacePixels(long handle, int left, int top, int right, int bottom,
      int width, int height, int[] argb);
  // A software frame posted to a Surface's window (unpremultiplied ARGB, top row first); 0 or -errno.
  public static native int publishSurfacePixels(long handle, int width, int height, int[] argb);
  // Desktop Layoutlib panel storage (premultiplied BGRA bytes, row stride in bytes).
  public static native int publishSurfaceBuffer(long handle, int width, int height, int stride, java.nio.ByteBuffer pixels);
  // A window whose producers publish finished frames for the 2D panel to composite (SurfaceView).
  public static native long createPanelSurface(int width, int height);
  public static native void resizeSurface(long handle, int width, int height);
  // {width, height, serial low, serial high, ARGB...} of the newest frame after a serial, or null.
  public static native int[] surfaceFrame(long handle, long afterSerial);
  // {width, height} of the window's next buffers, or null.
  public static native int[] surfaceSize(long handle);
  public native long createNativeActivity(
      android.app.NativeActivity activity, String library, String entry);
  public native void nativeActivityEvent(long handle, int event, long surface);
  public native boolean nativeActivityInput(long handle, int[] fields, float[] axes, long downNanos, long eventNanos);
  public native byte[] readAsset(String path);
  private static native long openAssetStream(String path) throws java.io.IOException;
  private static native long assetStreamLength(long handle);
  private static native int readAssetStream(long handle, byte[] data, int offset, int count, int capacity)
      throws java.io.IOException;
  private static native long seekAssetStream(long handle, long offset) throws java.io.IOException;
  private static native void closeAssetStream(long handle);
  public java.io.InputStream openAsset(String path, int mode) throws java.io.IOException {
    long handle = openAssetStream(path);
    PackageInputStream.State state;
    try { state = new PackageInputStream.State(handle); }
    catch (RuntimeException | Error failure) { closeAssetStream(handle); throw failure; }
    try {
      return new PackageInputStream(state, assetStreamLength(handle));
    } catch (RuntimeException | Error failure) {
      state.run();
      throw failure;
    }
  }

  // PackageAssets already owns ZIP streaming and CRC validation. Java only owns
  // its lifetime and InputStream cursor; the Cleaner is the abandoned-stream fallback.
  private static final class PackageInputStream extends java.io.InputStream {
    private static final java.lang.ref.Cleaner CLEANER = java.lang.ref.Cleaner.create();
    private static final class State implements Runnable {
      long handle;
      State(long handle) { this.handle = handle; }
      void ensureOpen() { if (handle == 0) throw new IllegalStateException("Asset is closed"); }
      public synchronized void run() {
        if (handle != 0) { closeAssetStream(handle); handle = 0; }
      }
    }
    private final State state;
    private final java.lang.ref.Cleaner.Cleanable cleanup;
    private final long length;
    private long position, mark;
    private byte[] window;
    private int next, limit;
    PackageInputStream(State state, long length) {
      this.state = state;
      this.length = length;
      cleanup = CLEANER.register(this, state);
    }
    // The native cursor is ahead by limit - next bytes. Keep small reads
    // and nearby mark/reset pairs in Java, and pass bulk reads through.
    private boolean refill(int requested) throws java.io.IOException {
      long left = length - position;
      // Leave the final byte to the read that reaches EOF. That is where
      // the stream validates its CRC, including for a one-byte entry.
      // A first short read after a skip can be a header probe too.
      int capacity = window == null ? Math.max(64, requested) : 4096;
      int size = (int)Math.min(capacity, Math.max(1, left - 1));
      if (window == null || window.length < size) window = new byte[size];
      next = limit = 0;
      int n = readAssetStream(state.handle, window, 0, requested, size);
      if (n <= 0) return false;
      limit = n;
      return true;
    }
    public int read() throws java.io.IOException {
      synchronized (state) {
        state.ensureOpen();
        if (position == length) return -1;
        if (next == limit && !refill(1)) return -1;
        ++position;
        return window[next++] & 255;
      }
    }
    public int read(byte[] data, int offset, int count) throws java.io.IOException {
      synchronized (state) {
        state.ensureOpen();
        java.util.Objects.checkFromIndexSize(offset, count, data.length);
        if (count == 0) return 0;
        if (position == length) return -1;
        // The first header probe should only read what it asks for.
        if (next == limit && position != 0 && count < 256 && count < length - position)
          refill(count);
        int copied = Math.min(count, limit - next);
        if (copied > 0) {
          System.arraycopy(window, next, data, offset, copied);
          next += copied;
          position += copied;
          if (copied == count || position == length) return copied;
        }
        next = limit = 0;
        int result = readAssetStream(state.handle, data, offset + copied, count - copied, count - copied);
        if (result < 0) return copied == 0 ? -1 : copied;
        position += result;
        return copied + result;
      }
    }
    private void seek(long target) throws java.io.IOException {
      long inWindow = target - (position - next);
      if (inWindow >= 0 && inWindow <= limit) {
        next = (int)inWindow;
        position = target;
      } else {
        position = seekAssetStream(state.handle, target);
        next = limit = 0;
      }
    }
    public long skip(long count) throws java.io.IOException {
      synchronized (state) {
        state.ensureOpen();
        if (count <= 0) return 0;
        long previous = position;
        seek(position + Math.min(count, length - position));
        return position - previous;
      }
    }
    public int available() {
      synchronized (state) {
        state.ensureOpen();
        return (int)Math.min(Integer.MAX_VALUE, length - position);
      }
    }
    public boolean markSupported() { return true; }
    public void mark(int ignoredReadLimit) {
      synchronized (state) { state.ensureOpen(); mark = position; }
    }
    public void reset() throws java.io.IOException {
      synchronized (state) { state.ensureOpen(); seek(mark); }
    }
    public void close() { cleanup.clean(); }
  }
  public native android.content.res.AssetFileDescriptor openAssetFd(String path) throws java.io.IOException;
  private static android.content.res.AssetFileDescriptor openAssetRegion(String path, long offset, long length)
      throws java.io.IOException {
    var descriptor = android.os.ParcelFileDescriptor.open(new java.io.File(path),
        android.os.ParcelFileDescriptor.MODE_READ_ONLY);
    try {
      return new android.content.res.AssetFileDescriptor(descriptor, offset, length);
    } catch (RuntimeException | Error failure) {
      try { descriptor.close(); } catch (java.io.IOException cleanup) { failure.addSuppressed(cleanup); }
      throw failure;
    }
  }
  public native String[] listAssets(String path);
}
