package android.app;

import android.view.SurfaceHolder;
import android.view.SurfaceView;

/**
 * Venture's NativeActivity in a process with AOSP's views (an immersive app
 * whose own code draws Android views, android::uses_android_views). As the
 * classic framework's, it starts the app's native code through the runtime and
 * forwards the lifecycle. AOSP's takes the window's surface; a 2D process's
 * windows have none (VentureWindow), so a SurfaceView filling the content gives
 * the native code its window.
 */
public class NativeActivity extends Activity implements SurfaceHolder.Callback2 {
  public static final String META_DATA_LIB_NAME = "android.app.lib_name";
  public static final String META_DATA_FUNC_NAME = "android.app.func_name";
  private long nativeActivity;

  @Override
  protected void onCreate(android.os.Bundle state) {
    SurfaceView content = new SurfaceView(this);
    content.getHolder().addCallback(this);
    setContentView(content);
    try {
      var info = getPackageManager().getActivityInfo(getComponentName(), 128);
      String lib = "main", entry = "ANativeActivity_onCreate";
      if (info.metaData != null) {
        lib = info.metaData.getString(META_DATA_LIB_NAME, lib);
        entry = info.metaData.getString(META_DATA_FUNC_NAME, entry);
      }
      nativeActivity = com.venture.runtime.RuntimeEnvironment.host().createNativeActivity(this, lib, entry);
      if (nativeActivity == 0) throw new UnsatisfiedLinkError("NativeActivity creation failed");
    } catch (android.content.pm.PackageManager.NameNotFoundException e) {
      throw new IllegalStateException(e);
    }
    super.onCreate(state);
  }

  @Override
  protected void onStart() {
    super.onStart();
    event(1, 0);
  }

  @Override
  protected void onResume() {
    super.onResume();
    event(2, 0);
  }

  @Override
  protected void onPause() {
    event(3, 0);
    super.onPause();
  }

  @Override
  protected void onStop() {
    event(4, 0);
    super.onStop();
  }

  @Override
  protected void onDestroy() {
    event(5, 0);
    nativeActivity = 0;
    super.onDestroy();
  }

  @Override
  public void onWindowFocusChanged(boolean focus) {
    super.onWindowFocusChanged(focus);
    event(focus ? 6 : 7, 0);
  }

  @Override
  public void onLowMemory() {
    super.onLowMemory();
    event(8, 0);
  }

  private void event(int event, long surface) {
    if (nativeActivity != 0)
      com.venture.runtime.RuntimeEnvironment.host().nativeActivityEvent(nativeActivity, event, surface);
  }

  @Override
  public void surfaceCreated(SurfaceHolder h) {
    event(9, h.getSurface().ventureNativeWindow());
  }

  @Override
  public void surfaceChanged(SurfaceHolder h, int format, int width, int height) {
    event(10, h.getSurface().ventureNativeWindow());
  }

  @Override
  public void surfaceDestroyed(SurfaceHolder h) {
    event(11, h.getSurface().ventureNativeWindow());
  }

  @Override
  public void surfaceRedrawNeeded(SurfaceHolder h) {
    event(12, h.getSurface().ventureNativeWindow());
  }
}
