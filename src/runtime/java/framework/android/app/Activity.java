package android.app;
import android.content.*;
import android.os.*;
import android.view.*;
import com.venture.runtime.*;
public class Activity extends ContextWrapper implements KeyEvent.Callback, Window.Callback {
  // One hosted task owns one logical display; resizing its desktop mirror does
  // not enter Android split-screen or picture-in-picture mode.
  public boolean isInMultiWindowMode() { return false; }
  public boolean isInPictureInPictureMode() { return false; }
  public static final int RESULT_CANCELED = 0, RESULT_OK = -1, RESULT_FIRST_USER = 1;
  private int resultCode = RESULT_CANCELED;
  private Intent resultData;
  public String getCallingPackage() {
    ComponentName caller = getCallingActivity();
    return caller == null ? null : caller.getPackageName();
  }
  public ComponentName getCallingActivity() { return AppMain.callingActivity(this); }
  @Override public void startActivity(Intent intent) { startActivityForResult(intent, -1); }
  @Override public void startActivity(Intent intent, Bundle options) {
    startActivityForResult(intent, -1, options);
  }
  public void startActivityForResult(Intent intent, int request) {
    AppMain.startActivityForResult(this, intent, request);
  }
  // ActivityOptions (launch animations, bounds, display) change nothing for the
  // one hosted task, as for Context.startActivity(Intent, Bundle).
  public void startActivityForResult(Intent intent, int request, Bundle options) {
    startActivityForResult(intent, request);
  }
  public void finishActivity(int requestCode) {
    AppMain.finishSubActivity(this, null, requestCode);
  }
  public void setResult(int code) { setResult(code, null); }
  public synchronized void setResult(int code, Intent data) { resultCode = code; resultData = data; }
  public final void ventureResult(int request, int code, Intent data) {
    onActivityResult(request, code, data);
  }
  public void overridePendingTransition(int enter, int exit) {
    android.util.Log.w("Activity", "Window transition animations unavailable");
  }
  // AOSP Activity activity-transition API. A null callback is AOSP's
  // NULL_CALLBACK. No activity transition runs here (no host renderer for Java
  // views), so a postponed enter transition only waits for its start call and
  // finishAfterTransition finishes at once, as AOSP does with no transition.
  private SharedElementCallback enterSharedElementCallback = SharedElementCallback.NULL_CALLBACK;
  private SharedElementCallback exitSharedElementCallback = SharedElementCallback.NULL_CALLBACK;
  private boolean enterTransitionPostponed;
  public void setEnterSharedElementCallback(SharedElementCallback callback) {
    enterSharedElementCallback = callback == null ? SharedElementCallback.NULL_CALLBACK : callback;
  }
  public void setExitSharedElementCallback(SharedElementCallback callback) {
    exitSharedElementCallback = callback == null ? SharedElementCallback.NULL_CALLBACK : callback;
  }
  public void postponeEnterTransition() { enterTransitionPostponed = true; }
  public void startPostponedEnterTransition() { enterTransitionPostponed = false; }
  public void finishAfterTransition() { finish(); }
  public boolean isActivityTransitionRunning() { return false; }
  public void onEnterAnimationComplete() {}
  public void onActivityReenter(int resultCode, Intent data) {}
  private LocusId locusId;
  // AOSP sends the locus to content capture and the activity manager; Quest
  // apps get no content capture service, so it is only kept.
  public void setLocusContext(LocusId locusId, Bundle bundle) { this.locusId = locusId; }
  private final Window window = new Window(this);
  private final FragmentManager fragments = new FragmentManager(this);
  public FragmentManager getFragmentManager() { return fragments; }
  private boolean changingConfigurations;
  private Object retained;
  public void recreate() { AppMain.recreateActivity(this); }
  public Object getLastNonConfigurationInstance() { return retained; }
  public Object onRetainNonConfigurationInstance() { return null; }
  public boolean isChangingConfigurations() { return changingConfigurations; }
  public int getChangingConfigurations() { return 0; }
  private final java.util.List<Application.ActivityLifecycleCallbacks> callbacks =
      new java.util.concurrent.CopyOnWriteArrayList<>();
  public void registerActivityLifecycleCallbacks(Application.ActivityLifecycleCallbacks callback) {
    callbacks.add(java.util.Objects.requireNonNull(callback));
  }
  public void unregisterActivityLifecycleCallbacks(Application.ActivityLifecycleCallbacks callback) {
    callbacks.remove(callback);
  }
  private java.util.List<Application.ActivityLifecycleCallbacks> lifecycleCallbacks() {
    var all = new java.util.ArrayList<>(getApplication().lifecycleCallbacks());
    all.addAll(callbacks);
    return all;
  }
  private Intent intent = new Intent(Intent.ACTION_MAIN);
  private volatile boolean finished;
  private boolean created, started, resumed, destroyed, postCreated;
  private int windowGeneration;
  private boolean windowFocused;
  private int orientation = -1;
  private CharSequence title = "";
  private long fullyDrawnAt = -1;
  public void reportFullyDrawn() {
    if (fullyDrawnAt >= 0) return;
    fullyDrawnAt = SystemClock.uptimeMillis();
    android.util.Log.i("Activity", getClass().getName() + " reported fully drawn at " + fullyDrawnAt + " ms");
  }
  public Activity() {
    super(null);
  }
  public final void ventureAttach(android.content.Context context) {
    ventureAttach(context, null);
  }
  public final void ventureAttach(android.content.Context context, Object previous) {
    retained = previous;
    attachBaseContext(new com.venture.runtime.ComponentContext(context, this));
  }
  // AOSP Activity.mCalled: every base lifecycle method sets it, so the
  // framework can tell that a subclass called through to super. Apps read and
  // write it by reflection (Horizon Worlds' SocialVrActivity looks it up in its
  // static initializer).
  /* package */ boolean mCalled;
  protected void onCreate(Bundle state) {
    RuntimeEnvironment.trace("Activity.onCreate");
    mCalled = true;
  }
  protected void onStart() {
    RuntimeEnvironment.trace("Activity.onStart");
    mCalled = true;
  }
  protected void onResume() {
    RuntimeEnvironment.trace("Activity.onResume");
    mCalled = true;
  }
  protected void onRestart() { mCalled = true; }
  protected void onPause() { mCalled = true; }
  protected void onStop() { mCalled = true; }
  protected void onDestroy() { mCalled = true; }
  protected void onPostCreate(Bundle state) { mCalled = true; }
  protected void onPostResume() { mCalled = true; }
  protected void onSaveInstanceState(Bundle state) {}
  protected void onRestoreInstanceState(Bundle state) { mCalled = true; }
  public void onRestoreInstanceState(Bundle state, PersistableBundle persistentState) {
    if (state != null) onRestoreInstanceState(state);
  }
  // AOSP Activity.java: the persistent-state overload also runs the ordinary hook.
  public void onSaveInstanceState(Bundle state, android.os.PersistableBundle persistentState) {
    onSaveInstanceState(state);
  }
  protected void onNewIntent(Intent i) {
    intent = i;
  }
  protected void onActivityResult(int request, int result, Intent data) {}
  public void onConfigurationChanged(android.content.res.Configuration config) { mCalled = true; }
  public void onLowMemory() { mCalled = true; }
  public void onTrimMemory(int level) { mCalled = true; }
  public Window getWindow() {
    RuntimeEnvironment.trace("Activity.getWindow");
    return window;
  }
  public WindowManager getWindowManager() {
    return (WindowManager) getSystemService(WINDOW_SERVICE);
  }
  @Override public android.view.Display getDisplay() {
    return getWindowManager().getDefaultDisplay();
  }
  public void finishAndRemoveTask() {
    finish();
  }
  public Intent getIntent() {
    RuntimeEnvironment.trace("Activity.getIntent");
    return intent;
  }
  public void setIntent(Intent i) {
    intent = i;
  }
  public Application getApplication() {
    return RuntimeEnvironment.get().application;
  }
  public ComponentName getComponentName() {
    return new ComponentName(getPackageName(), getClass().getName());
  }
  public String getLocalClassName() {
    // AOSP Activity.java: strip the application package only at a dot boundary.
    String pkg = getPackageName(), cls = getComponentName().getClassName();
    int length = pkg.length();
    return cls.startsWith(pkg) && cls.length() > length && cls.charAt(length) == '.'
        ? cls.substring(length + 1) : cls;
  }
  public SharedPreferences getPreferences(int mode) {
    return getSharedPreferences(getLocalClassName(), mode);
  }
  public Intent getParentActivityIntent() {
    try {
      String parent = getPackageManager().getActivityInfo(getComponentName(), 0).parentActivityName;
      if (parent == null) return null;
      ComponentName component = new ComponentName(getPackageName(), parent);
      Intent result = new Intent().setComponent(component);
      if (getPackageManager().getActivityInfo(component, 0).parentActivityName == null)
        result.setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
      return result;
    } catch (android.content.pm.PackageManager.NameNotFoundException e) {
      throw new IllegalStateException("Invalid parent activity declaration", e);
    }
  }
  public boolean requestWindowFeature(int f) {
    return window.requestFeature(f);
  }
  public void setContentView(View v) {
    window.setContentView(v);
  }
  public LayoutInflater getLayoutInflater() {
    return window.getLayoutInflater();
  }
  public void setContentView(int resource) {
    window.setContentView(resource);
  }
  public void setContentView(View v, ViewGroup.LayoutParams p) {
    window.setContentView(v, p);
  }
  public <T extends View> T findViewById(int id) {
    return window.getDecorView().findViewById(id);
  }
  public void addContentView(View v, ViewGroup.LayoutParams p) {
    ((ViewGroup) window.getDecorView()).addView(v, p);
  }
  public void runOnUiThread(Runnable r) {
    if (getMainLooper().isCurrentThread())
      r.run();
    else
      new Handler(getMainLooper()).post(r);
  }
  public int getRequestedOrientation() {
    return orientation;
  }
  public void setRequestedOrientation(int o) {
    orientation = o;
  }
  public void setTitle(CharSequence t) {
    title = t;
  }
  public CharSequence getTitle() {
    return title;
  }
  public void setVolumeControlStream(int stream) {
    RuntimeEnvironment.trace("Activity.setVolumeControlStream(" + stream + ")");
  }
  public boolean isFinishing() {
    return finished;
  }
  public boolean isDestroyed() {
    return destroyed;
  }
  public void finish() {
    if (!AppMain.MENU_QUIT && !getMainLooper().isCurrentThread()) {
      new Handler(getMainLooper()).post(this::finish);
      return;
    }
    beginFinish(false);
  }
  public final void ventureCancel() { beginFinish(true); }
  private void beginFinish(boolean canceled) {
    int code;
    Intent data;
    synchronized (this) {
      if (finished || destroyed) return;
      finished = true;
      // Activity.finish submits the result now, before application code in
      // onPause or onDestroy can change it.
      code = canceled ? RESULT_CANCELED : resultCode;
      data = canceled || resultData == null ? null : new Intent(resultData);
    }
    if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity finish requested activity=" + getClass().getName());
    if (AppMain.MENU_QUIT || AppMain.deferFinish()) {
      // Do not reenter a lifecycle callback or overtake a launch it queued.
      new Handler(getMainLooper()).post(() -> performFinish(code, data));
    } else performFinish(code, data);
  }
  private void performFinish(int code, Intent data) {
    performStop();
    destroy();
    AppMain.activityFinished(this, code, data);
  }
  private void destroy() {
    if (destroyed) return;
    try {
      if (created) for (var c : lifecycleCallbacks()) c.onActivityPreDestroyed(this);
      destroyed = true;
      if (created) {
        fragments.destroy();
        if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onDestroy begin activity=" + getClass().getName());
        AppMain.quitStage(this, 4);
        onDestroy();
        if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onDestroy returned activity=" + getClass().getName());
        for (var c : lifecycleCallbacks()) c.onActivityDestroyed(this);
        for (var c : lifecycleCallbacks()) c.onActivityPostDestroyed(this);
      }
    } finally { LocalServices.removeContextRegistrations(this); }
  }
  private void saveState(Bundle out) {
    for (var c : lifecycleCallbacks()) c.onActivityPreSaveInstanceState(this, out);
    onSaveInstanceState(out);
    for (var c : lifecycleCallbacks()) c.onActivitySaveInstanceState(this, out);
    for (var c : lifecycleCallbacks()) c.onActivityPostSaveInstanceState(this, out);
  }
  public final Object ventureRetain(Bundle state) {
    changingConfigurations = true;
    performPause();
    if (finished) return null;
    // ActivityThread.callActivityOnStop saves before onStop for old
    // targets and after onStop starting with Android P.
    boolean modern = getApplicationInfo().targetSdkVersion >= 28;
    if (!modern) saveState(state);
    performStop();
    if (finished) return null;
    if (modern) saveState(state);
    if (finished) return null;
    Object value = onRetainNonConfigurationInstance();
    if (!finished) destroy();
    return value;
  }
  public void onBackPressed() {
    finish();
  }
  public boolean moveTaskToBack(boolean nonRoot) {
    return false;
  }
  public void onWindowFocusChanged(boolean focus) {
    window.getDecorView().onWindowFocusChanged(focus);
  }
  // AOSP Activity.dispatchKeyEvent: the window's focused view first
  // (DecorView.superDispatchKeyEvent), then the activity's key callbacks.
  public boolean dispatchKeyEvent(KeyEvent e) {
    View focused = window.getCurrentFocus();
    if (focused != null && focused.dispatchKeyEvent(e)) return true;
    return switch (e.getAction()) {
      case KeyEvent.ACTION_DOWN -> onKeyDown(e.getKeyCode(), e);
      case KeyEvent.ACTION_UP -> onKeyUp(e.getKeyCode(), e);
      default -> false;
    };
  }
  // AOSP Activity.dispatchGenericMotionEvent: a joystick's events go to the
  // focused view (ViewGroup.dispatchGenericFocusedEvent), then onGenericMotionEvent.
  public boolean dispatchGenericMotionEvent(MotionEvent e) {
    View focused = window.getCurrentFocus();
    if (focused != null && focused.dispatchGenericMotionEvent(e)) return true;
    return onGenericMotionEvent(e);
  }
  // The resumed activity has input focus: gamepad events reach it here, as
  // Android's input dispatcher sends them to the focused window.
  private static volatile Activity focusedActivity;
  private static void deliverGamepad(InputEvent event) {
    Activity activity = focusedActivity;
    if (activity != null && activity.resumed && !activity.finished) activity.dispatchInput(event);
  }
  /** One input event from a device, as the window's input channel delivers it. */
  void dispatchInput(InputEvent event) {
    if (event instanceof KeyEvent key) dispatchKeyEvent(key);
    else if (event instanceof MotionEvent motion && (motion.getSource() & 0x1002) == 0x1002) dispatchTouchEvent(motion);
    else if (event instanceof MotionEvent motion) dispatchGenericMotionEvent(motion);
  }
  // AOSP Activity.dispatchTouchEvent: the window's views first
  // (DecorView.superDispatchTouchEvent), then onTouchEvent.
  public boolean dispatchTouchEvent(MotionEvent e) {
    if (window.getDecorView().dispatchTouchEvent(e)) return true;
    return onTouchEvent(e);
  }
  public boolean onKeyDown(int code, KeyEvent e) {
    return false;
  }
  public boolean onKeyUp(int code, KeyEvent e) {
    return false;
  }
  public boolean onKeyLongPress(int c, KeyEvent e) {
    return false;
  }
  public boolean onKeyMultiple(int c, int n, KeyEvent e) {
    return false;
  }
  public boolean onTouchEvent(MotionEvent e) {
    return false;
  }
  public boolean onGenericMotionEvent(MotionEvent e) {
    return false;
  }
  public void requestPermissions(String[] permissions, int request) {
    int[] results =
        java.util.Arrays.stream(permissions).mapToInt(this::checkSelfPermission).toArray();
    new Handler(getMainLooper())
        .post(() -> onRequestPermissionsResult(request, permissions, results));
  }
  public void onRequestPermissionsResult(int request, String[] permissions, int[] results) {}
  public boolean shouldShowRequestPermissionRationale(String p) {
    return false;
  }
  public final void performLaunch() {
    ventureCreate(null);
    performResume();
  }
  public final void ventureCreate(Bundle state) {
    if (created || finished)
      throw new IllegalStateException("Activity already launched");
    created = true;
    for (var c : lifecycleCallbacks()) c.onActivityPreCreated(this, state);
    onCreate(state);
    fragments.dispatch(1);
    for (var c : lifecycleCallbacks()) c.onActivityCreated(this, state);
    for (var c : lifecycleCallbacks()) c.onActivityPostCreated(this, state);
    start(state);
  }
  private void start(Bundle state) {
    if (started || finished || destroyed) return;
    if (postCreated) onRestart();
    if (finished) return;
    started = true;
    for (var c : lifecycleCallbacks()) c.onActivityPreStarted(this);
    onStart();
    fragments.dispatch(2);
    for (var c : lifecycleCallbacks()) c.onActivityStarted(this);
    for (var c : lifecycleCallbacks()) c.onActivityPostStarted(this);
    if (!postCreated && !finished) {
      postCreated = true;
      if (state != null) onRestoreInstanceState(state);
      if (!finished) onPostCreate(state);
    }
  }
  public final void ventureRestart() { start(null); }
  public final void performResume() {
    if (finished || resumed || destroyed) return;
    start(null);
    if (finished) return;
    resumed = true;
    focusedActivity = this;
    com.venture.runtime.Gamepads.start(Activity::deliverGamepad);
    for (var c : lifecycleCallbacks()) c.onActivityPreResumed(this);
    onResume();
    fragments.dispatch(3);
    for (var c : lifecycleCallbacks()) c.onActivityResumed(this);
    for (var c : lifecycleCallbacks()) c.onActivityPostResumed(this);
    onPostResume();
    scheduleWindow(true);
  }
  private boolean visible = true;
  public void setVisible(boolean visible) {
    if (this.visible == visible) return;
    this.visible = visible;
    window.getDecorView().setVisibility(visible ? View.VISIBLE : View.INVISIBLE);
    if (!started || finished) return;
    if (visible) scheduleWindow(resumed);
    else {
      ++windowGeneration;
      if (windowFocused) {
        windowFocused = false;
        onWindowFocusChanged(false);
      }
    }
    AppMain.visibilityChanged(this);
  }
  public final boolean ventureVisible() {
    return visible && window.getDecorView().getVisibility() == View.VISIBLE;
  }
  public final void ventureShowPaused() {
    if (started && !finished && !window.getDecorView().isAttachedToWindow())
      scheduleWindow(false);
  }
  private void scheduleWindow(boolean focus) {
    // AOSP 12L ViewRootImpl.scheduleTraversals uses Choreographer, and
    // windowFocusChanged posts a separate main-Looper message. Surface/focus
    // callbacks must not run inside the Activity's resume transaction.
    int generation = ++windowGeneration;
    Choreographer.getInstance().postFrameCallback(time -> {
      if (!started || finished || generation != windowGeneration || !ventureVisible()) return;
      if (!window.getDecorView().isAttachedToWindow()) window.attach();
      if (!focus) return;
      new Handler(Looper.getMainLooper()).post(() -> {
        if (!resumed || finished || generation != windowGeneration) return;
        windowFocused = true;
        onWindowFocusChanged(true);
        // AOSP: a window whose soft input mode asks for a visible keyboard
        // gets it on its focused text field when it gains focus.
        com.venture.runtime.SystemKeyboard.windowFocused(window.getDecorView(), window.getAttributes().softInputMode);
      });
    });
  }
  public final void performPause() {
    if (!resumed)
      return;
    ++windowGeneration;
    if (windowFocused) {
      windowFocused = false;
      onWindowFocusChanged(false);
    }
    com.venture.runtime.SystemKeyboard.windowClosed(window.getDecorView());
    resumed = false;
    if (focusedActivity == this) focusedActivity = null;
    fragments.dispatch(2);
    for (var c : lifecycleCallbacks()) c.onActivityPrePaused(this);
    if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onPause begin activity=" + getClass().getName());
    onPause();
    if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onPause returned activity=" + getClass().getName());
    for (var c : lifecycleCallbacks()) c.onActivityPaused(this);
    for (var c : lifecycleCallbacks()) c.onActivityPostPaused(this);
    // ActivityThread.handlePauseActivity: only pre-Honeycomb apps drain here.
    if (getApplicationInfo().targetSdkVersion < 11 && AppMain.drainQueuedWork()) AppMain.quitStage(this, 2);
  }
  public final void performStop() {
    performPause();
    if (started) {
      ++windowGeneration;
      started = false;
      fragments.dispatch(1);
      for (var c : lifecycleCallbacks()) c.onActivityPreStopped(this);
      if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onStop begin activity=" + getClass().getName());
      onStop();
      if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity onStop returned activity=" + getClass().getName());
      for (var c : lifecycleCallbacks()) c.onActivityStopped(this);
      for (var c : lifecycleCallbacks()) c.onActivityPostStopped(this);
    }
    AppMain.quitStage(this, 1);
    // AOSP android-12.1.0_r1 ActivityThread.java: handleStopActivity calls
    // performStopActivityInner before updateVisibility(false). Keep the
    // NativeActivity window through its onStop callback.
    if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity surface detach begin activity=" + getClass().getName());
    window.detach();
    if (AppMain.QUIT_DIAGNOSTICS) AppMain.quitLog("Activity surface detach returned activity=" + getClass().getName());
    if (getApplicationInfo().targetSdkVersion >= 11 && AppMain.drainQueuedWork()) AppMain.quitStage(this, 2);
  }
  public void finishAffinity() { finish(); }
  public boolean hasWindowFocus() { return windowFocused; }
  public android.view.View getCurrentFocus() { return getWindow().getCurrentFocus(); }
  public android.window.OnBackInvokedDispatcher getOnBackInvokedDispatcher() { return getWindow().getOnBackInvokedDispatcher(); }
  private android.window.SplashScreen.Impl splashScreen;
  public final synchronized android.window.SplashScreen getSplashScreen() {
    if (splashScreen == null) splashScreen = new android.window.SplashScreen.Impl();
    return splashScreen;
  }
  // A Quest app window shows no action bar or options panel, so the menu is never built.
  public void invalidateOptionsMenu() {}
  public boolean onCreateOptionsMenu(android.view.Menu menu) { return true; }
  public boolean onPrepareOptionsMenu(android.view.Menu menu) { return true; }
  public boolean onOptionsItemSelected(android.view.MenuItem item) { return false; }
  public void onOptionsMenuClosed(android.view.Menu menu) {}
  public void openOptionsMenu() {}
  public void closeOptionsMenu() {}
}
