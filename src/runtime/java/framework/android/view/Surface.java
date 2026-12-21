package android.view;
public class Surface implements AutoCloseable {
  public static final int ROTATION_0 = 0, ROTATION_90 = 1, ROTATION_180 = 2, ROTATION_270 = 3;
  private long nativeHandle;
  // JNI ANativeWindow_toSurface adopts an already acquired native reference.
  private Surface(long ownedHandle) {
    if (ownedHandle == 0) throw new IllegalArgumentException("Null native window");
    nativeHandle = ownedHandle;
  }
  // A consumer's own window (ImageReader): the Surface takes the reference it is given.
  public static Surface ventureAdopt(long ownedHandle) { return new Surface(ownedHandle); }
  public Surface(android.graphics.SurfaceTexture texture) {
    this(java.util.Objects.requireNonNull(texture).ventureAcquireWindow());
  }
  public Surface() {
    this(1920, 1080);
  }
  public Surface(int width, int height) {
    this(width, height, 1);
  }
  Surface(int width, int height, int format) {
    nativeHandle =
        com.venture.runtime.RuntimeEnvironment.host().createSurface(width, height, format);
    if (nativeHandle == 0)
      throw new IllegalStateException("Host surface creation failed");
  }
  public static final int FRAME_RATE_COMPATIBILITY_DEFAULT = 0, FRAME_RATE_COMPATIBILITY_FIXED_SOURCE = 1;
  public static final int CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS = 0, CHANGE_FRAME_RATE_ALWAYS = 1;
  public void setFrameRate(float frameRate, int compatibility) {
    setFrameRate(frameRate, compatibility, CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS);
  }
  // AOSP Surface.setFrameRate: a hint to the compositor, validated like
  // Surface::setFrameRate. The XR runtime owns the display rate here.
  public void setFrameRate(float frameRate, int compatibility, int changeFrameRateStrategy) {
    com.venture.runtime.SurfaceHints.checkFrameRate(frameRate, compatibility, changeFrameRateStrategy);
    if (!isValid()) throw new IllegalStateException("Surface has been released.");
  }
  public synchronized long ventureNativeWindow() {
    return nativeHandle;
  }
  public synchronized boolean isValid() {
    return nativeHandle != 0;
  }
  public synchronized void release() {
    if (nativeHandle != 0) {
      com.venture.runtime.RuntimeEnvironment.host().releaseSurface(nativeHandle);
      nativeHandle = 0;
    }
  }
  public void close() {
    release();
  }
  // Software canvases draw into nothing: there is no Android view compositor, as Canvas notes.
  // The one thing drawn through is a WebView's page (com.venture.runtime.web.SurfaceFrames), which
  // web view plugins draw into a Surface of theirs to get it as a texture.
  private android.graphics.Canvas locked;
  private int lastPostError;
  public synchronized android.graphics.Canvas lockCanvas(android.graphics.Rect dirty) {
    if (nativeHandle == 0) throw new IllegalArgumentException("Surface has been released");
    if (locked != null) throw new IllegalArgumentException("Surface was already locked");
    locked = new android.graphics.Canvas();
    com.venture.runtime.web.SurfaceFrames.lock(locked);
    return locked;
  }
  public android.graphics.Canvas lockHardwareCanvas() { return lockCanvas(null); }
  public synchronized void unlockCanvasAndPost(android.graphics.Canvas canvas) {
    if (canvas != locked) throw new IllegalArgumentException("canvas object must be the same instance that was previously returned by lockCanvas");
    locked = null;
    var frame = com.venture.runtime.web.SurfaceFrames.unlock(canvas);
    if (frame == null || nativeHandle == 0) return;
    int result = com.venture.runtime.NativeHost.publishSurfacePixels(nativeHandle, frame.width(), frame.height(),
        frame.argb());
    if (result != 0 && result != lastPostError) {
      lastPostError = result;
      android.util.Log.w("Surface", "A " + frame.width() + "x" + frame.height()
          + " canvas frame was not posted: error " + result);
    }
  }
}
