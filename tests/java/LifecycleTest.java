import android.app.*;
import android.content.*;
import android.os.*;
import android.view.*;
import com.venture.runtime.*;
import java.util.*;

/** Runs the complete framework lifecycle independently of a guest native body. */
public final class LifecycleTest {
  static final List<String> events = new ArrayList<>();
  static final List<TestActivity> instances = new ArrayList<>();
  static final List<String> lifecycle = new ArrayList<>();
  static final List<String> results = new ArrayList<>();
  private static void pumpUntil(java.util.function.BooleanSupplier done) throws Exception {
    var next = MessageQueue.class.getDeclaredMethod("next");
    next.setAccessible(true);
    Handler handler = new Handler(Looper.getMainLooper());
    Runnable timeout = () -> { throw new AssertionError("Lifecycle callback timeout"); };
    handler.postDelayed(timeout, 3000);
    try {
      while (!done.getAsBoolean()) {
        Message message = (Message) next.invoke(Looper.myQueue());
        if (message == null) throw new AssertionError("Unexpected Looper shutdown");
        message.getTarget().dispatchMessage(message);
      }
    } finally { handler.removeCallbacks(timeout); }
  }
  private static void checkVisibleFrame(View view) {
    var frame = new android.graphics.Rect(-1, -1, -1, -1);
    view.getWindowVisibleDisplayFrame(frame);
    var metrics = view.getContext().getResources().getDisplayMetrics();
    if (frame.left != 0 || frame.top != 0 || frame.right != metrics.widthPixels || frame.bottom != metrics.heightPixels)
      throw new AssertionError("Visible window frame differs from the logical display");
  }
  public static class TestActivity extends Activity implements SurfaceHolder.Callback {
    public TestActivity() {
      instances.add(this);
    }
    protected void onCreate(Bundle b) {
      events.add("create");
      registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
        public void onActivityCreated(Activity a, Bundle b) {}
        public void onActivityStarted(Activity a) {}
        public void onActivityResumed(Activity a) {}
        public void onActivityPaused(Activity a) {}
        public void onActivityStopped(Activity a) {}
        public void onActivityDestroyed(Activity a) {}
        public void onActivitySaveInstanceState(Activity a, Bundle b) {}
        public void onActivityPostCreated(Activity a, Bundle b) { lifecycle.add("created"); }
        public void onActivityPostResumed(Activity a) { lifecycle.add("resumed"); }
        public void onActivityPrePaused(Activity a) { lifecycle.add("pausing"); }
        public void onActivityPostDestroyed(Activity a) { lifecycle.add("destroyed"); }
      });
      if (getBaseContext() == null)
        throw new AssertionError("base context");
      SurfaceView view = new SurfaceView(this);
      view.layout(3, 4, 10, 20);
      checkVisibleFrame(view); // Detached fallback uses display size, not child bounds.
      // Unity sets TRANSLUCENT before the surface exists (Ninja Legends); Android resolves it to RGBA_8888.
      view.getHolder().setFormat(-3);
      // Gear VR era Unity players ask for RGBX_8888 (Art Plunge quit on it).
      new SurfaceView(this).getHolder().setFormat(2);
      view.getHolder().addCallback(this);
      setContentView(view);
    }
    protected void onStart() {
      events.add("start");
    }
    protected void onPostCreate(Bundle b) { events.add("post-create"); }
    protected void onPostResume() { events.add("post-resume"); }
    protected void onActivityResult(int request, int result, Intent data) {
      results.add(request + ":" + result + ":" + data.getStringExtra("value"));
    }
    protected void onResume() {
      events.add("resume");
    }
    protected void onPause() {
      events.add("pause");
    }
    protected void onStop() {
      events.add("stop");
    }
    protected void onDestroy() {
      events.add("destroy");
    }
    public void onWindowFocusChanged(boolean focus) {
      events.add("focus:" + focus);
    }
    public void surfaceCreated(SurfaceHolder h) {
      events.add("surface-created");
      checkVisibleFrame(getWindow().getDecorView());
      if (!h.getSurface().isValid())
        throw new AssertionError("surface invalid");
    }
    public void surfaceChanged(SurfaceHolder h, int f, int w, int height) {
      events.add("surface-changed:" + w + "x" + height);
    }
    public void surfaceDestroyed(SurfaceHolder h) {
      events.add("surface-destroyed");
      if (!h.getSurface().isValid())
        throw new AssertionError("released before callback");
    }
  }
  /** Synthetic screens in the same task. A name identifies the screen across recreation. */
  public static class Screen extends Activity {
    static final Map<String, Screen> active = new HashMap<>();
    static final List<String> replies = new ArrayList<>();
    String name;
    boolean started, resumed, restored;
    int resumes;

    protected void onCreate(Bundle state) {
      super.onCreate(state);
      name = getIntent().getStringExtra("name");
      if (active.put(name, this) != null) throw new AssertionError("duplicate " + name);
      if (state != null && !name.equals(getLastNonConfigurationInstance()))
        throw new AssertionError("lost retained instance");
      if (name.equals("overlay")) setTheme(android.R.style.Theme_Translucent);
    }
    protected void onStart() { super.onStart(); started = true; }
    protected void onResume() { super.onResume(); resumed = true; ++resumes; }
    protected void onPause() { resumed = false; super.onPause(); }
    protected void onStop() { started = false; super.onStop(); }
    protected void onDestroy() { active.remove(name); super.onDestroy(); }
    protected void onSaveInstanceState(Bundle state) {
      super.onSaveInstanceState(state);
      state.putString("name", name);
    }
    public Object onRetainNonConfigurationInstance() { return name; }
    protected void onRestoreInstanceState(Bundle state) {
      super.onRestoreInstanceState(state);
      if (!started || !name.equals(state.getString("name"))) throw new AssertionError("restore");
      restored = true;
    }
    protected void onActivityResult(int request, int code, Intent data) {
      if (!started || resumed || isDestroyed()) throw new AssertionError("result outside start/resume");
      replies.add(name + ":" + request + ":" + code + ":" + (data == null ? "-" : data.getStringExtra("value")));
      if (request == 99) finish();
    }
    static Intent intent(Activity caller, String name) {
      return new Intent(caller, Screen.class).putExtra("name", name);
    }
    static Screen await(String name) throws Exception {
      pumpUntil(() -> active.containsKey(name));
      return active.get(name);
    }
  }

  static void checkTaskResults(Activity root) throws Exception {
    var declaration = new android.content.pm.ActivityInfo();
    declaration.name = Screen.class.getName();
    declaration.packageName = root.getPackageName();
    declaration.applicationInfo = root.getApplicationInfo();
    RuntimeEnvironment.get().manifest.activities.add(declaration);
    root.startActivity(Screen.intent(root, "caller"));
    Screen first = Screen.await("caller");
    first.startActivityForResult(Screen.intent(first, "child"), 0);
    Screen child = Screen.await("child");
    Intent answer = new Intent().putExtra("value", "chosen");
    child.setResult(Activity.RESULT_OK, answer);
    child.startActivity(Screen.intent(child, "cover"));
    child.finish();
    answer.putExtra("value", "changed");
    Screen cover = Screen.await("cover");
    pumpUntil(child::isDestroyed);
    if (!Screen.replies.isEmpty() || first.started || !cover.resumed)
      throw new AssertionError("answer delivered to a covered activity");
    first.recreate();
    pumpUntil(first::isDestroyed);
    Screen caller = Screen.await("caller");
    if (!first.isChangingConfigurations() || first.isFinishing() || !caller.restored
        || caller.started || caller.resumes != 0 || !Screen.replies.isEmpty())
      throw new AssertionError("recreation changed task order");
    cover.finish();
    pumpUntil(cover::isDestroyed);
    if (!caller.resumed || !Screen.replies.equals(List.of("caller:0:-1:chosen")))
      throw new AssertionError("replacement caller " + Screen.replies);

    caller.startActivityForResult(Screen.intent(caller, "middle"), 82);
    Screen middle = Screen.await("middle");
    middle.startActivity(Screen.intent(middle, "overlay"));
    Screen overlay = Screen.await("overlay");
    if (!middle.started || middle.resumed || caller.started)
      throw new AssertionError("translucent activity stopped its visible neighbor");
    middle.setResult(17);
    middle.finish();
    pumpUntil(middle::isDestroyed);
    if (!caller.started || caller.resumed || !overlay.resumed || Screen.replies.size() != 1)
      throw new AssertionError("visible caller must wait for resume");
    overlay.finish();
    pumpUntil(overlay::isDestroyed);
    if (!caller.resumed || !Screen.replies.equals(List.of("caller:0:-1:chosen", "caller:82:17:-")))
      throw new AssertionError("result after overlay " + Screen.replies);

    // A caller may cancel all outstanding launches for the same request.
    // A stale result on the child must not leak through a cancellation.
    Screen.replies.clear();
    caller.startActivityForResult(Screen.intent(caller, "lower"), 91);
    Screen lower = Screen.await("lower");
    lower.setResult(Activity.RESULT_OK, answer);
    caller.startActivityForResult(Screen.intent(caller, "upper"), 91);
    Screen upper = Screen.await("upper");
    caller.startActivityForResult(Screen.intent(caller, "other"), 92);
    Screen other = Screen.await("other");
    other.finishActivity(91);
    caller.finishActivity(90);
    caller.finishActivity(91);
    caller.finishActivity(91);
    pumpUntil(() -> lower.isDestroyed() && upper.isDestroyed());
    if (other.isFinishing() || !other.resumed || !Screen.replies.isEmpty())
      throw new AssertionError("canceled another request or resumed the caller too early");
    other.setResult(42);
    other.finish();
    pumpUntil(other::isDestroyed);
    if (!caller.resumed || !Screen.replies.equals(List.of("caller:91:0:-", "caller:91:0:-", "caller:92:42:-")))
      throw new AssertionError("finishActivity " + Screen.replies);

    Screen.replies.clear();
    caller.startActivityForResult(Screen.intent(caller, "separate").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK), 93);
    Screen separate = Screen.await("separate");
    if (separate.getCallingActivity() != null || separate.getCallingPackage() != null)
      throw new AssertionError("new task inherited a result target");
    separate.setResult(Activity.RESULT_OK, answer);
    separate.finish();
    pumpUntil(separate::isDestroyed);
    if (!caller.resumed || !Screen.replies.equals(List.of("caller:93:0:-")))
      throw new AssertionError("new task returned a result " + Screen.replies);
    Screen.replies.clear();

    caller.startActivityForResult(Screen.intent(caller, "forwarder"), 99);
    Screen forwarder = Screen.await("forwarder");
    Intent forwarded = Screen.intent(forwarder, "destination").addFlags(Intent.FLAG_ACTIVITY_FORWARD_RESULT);
    try {
      forwarder.startActivityForResult(forwarded, 42);
      throw new AssertionError("forwarding also requested a result");
    } catch (android.util.AndroidRuntimeException expected) {}
    forwarder.startActivity(forwarded);
    forwarder.finish();
    Screen destination = Screen.await("destination");
    pumpUntil(forwarder::isDestroyed);
    if (!caller.getComponentName().equals(destination.getCallingActivity()) || !Screen.replies.isEmpty())
      throw new AssertionError("result target was not transferred");
    int before = caller.resumes;
    destination.setResult(18);
    destination.finish();
    pumpUntil(caller::isDestroyed);
    if (caller.resumes != before || !Screen.active.isEmpty()
        || !Screen.replies.equals(List.of("caller:99:18:-")))
      throw new AssertionError("finish during forwarded result " + Screen.replies);
    System.out.println("PASS activity recreation, deferred results, translucent windows, cancellation and forwarding");
  }

  public static void main(String[] args) throws Exception {
    try (RecordingHost host = new RecordingHost(args[1])) {
      RuntimeEnvironment.configure(args, host);
      Looper.prepareMainLooper();
      if (ActivityThread.currentActivityThread() != null)
        throw new AssertionError("ActivityThread exists before process attachment");
      ActivityThread.ventureAttach();
      ActivityThread processThread = ActivityThread.currentActivityThread();
      if (processThread == null || processThread.getApplication() != null)
        throw new AssertionError("process attachment before Application creation");
      Application app = new Application();
      app.ventureAttach(new Context());
      RuntimeEnvironment.get().application = app;
      var audioWorker = new Thread(() -> {
        if (ActivityThread.currentActivityThread() != processThread
            || processThread.getApplication() != app)
          throw new AssertionError("audio worker process Application identity");
      });
      var workerFailure = new java.util.concurrent.atomic.AtomicReference<Throwable>();
      audioWorker.setUncaughtExceptionHandler((t, failure) -> workerFailure.set(failure));
      audioWorker.start();
      audioWorker.join(3000);
      if (audioWorker.isAlive() || workerFailure.get() != null)
        throw new AssertionError("ActivityThread worker lookup", workerFailure.get());
      TestActivity activity = new TestActivity();
      activity.ventureAttach(app);
      activity.performLaunch();
      if (events.contains("surface-created") || events.contains("focus:true"))
        throw new AssertionError("Window callbacks ran inside Activity resume");
      pumpUntil(() -> events.contains("focus:true"));
      activity.performStop();
      activity.performResume();
      pumpUntil(() -> Collections.frequency(events, "focus:true") == 2);
      activity.finish();
      if (AppMain.MENU_QUIT && (!activity.isFinishing() || activity.isDestroyed() || events.contains("destroy")))
        throw new AssertionError("finish reentered application destruction");
      pumpUntil(activity::isDestroyed);
      List<String> expected = List.of("create", "start", "post-create", "resume", "post-resume", "surface-created",
          "surface-changed:1920x1080", "focus:true", "focus:false", "pause", "stop", "surface-destroyed",
          "start", "resume", "post-resume", "surface-created", "surface-changed:1920x1080", "focus:true",
          "focus:false", "pause", "stop", "surface-destroyed", "destroy");
      if (!lifecycle.equals(List.of("created", "resumed", "pausing", "resumed", "pausing", "destroyed")))
        throw new AssertionError("Activity-local lifecycle " + lifecycle);
      if (!events.equals(expected))
        throw new AssertionError(events.toString());
      if (host.events.stream().filter(e -> e.startsWith("surface ")).count() != 2
          || host.events.stream().filter(e -> e.startsWith("release ")).count() != 2)
        throw new AssertionError("surface ownership " + host.events);
      Context context = new Context();
      String hostFile = context.getFilesDir().toString();
      if (!context.getFilesDir().isAbsolute()
          || !RuntimeEnvironment.toGuestPath(hostFile).equals("/data/user/0/" + args[0] + "/files"))
        throw new AssertionError("file path mapping");
      System.out.println("PASS lifecycle " + String.join(" -> ", events));
      events.clear();
      TestActivity cancelled = new TestActivity();
      cancelled.ventureAttach(app);
      cancelled.performLaunch();
      cancelled.performPause();
      boolean[] frameRan = {false};
      Choreographer.getInstance().postFrameCallback(time -> frameRan[0] = true);
      pumpUntil(() -> frameRan[0]);
      if (events.contains("surface-created") || events.contains("focus:true") || events.contains("focus:false"))
        throw new AssertionError("Paused Activity received stale window callbacks " + events);
      cancelled.finish();
      pumpUntil(cancelled::isDestroyed);
      System.out.println("PASS paused Activity cancels pending window traversal/focus");
      var input = new android.view.inputmethod.BaseInputConnection(new View(context), true);
      input.setComposingText("abc", 1);
      input.setComposingText("ab", 1);
      input.commitText("hello", 1);
      input.setSelection(1, 4);
      input.commitText("x", 1);
      if (!input.getEditable().toString().equals("hxo"))
        throw new AssertionError("composition replacement");
      RuntimeEnvironment.configureDisplay(1920, 1080, 320, 72, true);
      HandlerThread thread = new HandlerThread("vsync-test");
      thread.start();
      var ready = new java.util.concurrent.CountDownLatch(1);
      var frame = new java.util.concurrent.CountDownLatch(1);
      new Handler(thread.getLooper()).post(() -> {
        Choreographer.getInstance().postFrameCallback(time -> {
          if (time != 123456789L)
            throw new AssertionError("host frame timestamp");
          frame.countDown();
        });
        ready.countDown();
      });
      if (!ready.await(3, java.util.concurrent.TimeUnit.SECONDS))
        throw new AssertionError("frame request");
      Choreographer.dispatchHostVsync(123456789L);
      if (!frame.await(3, java.util.concurrent.TimeUnit.SECONDS))
        throw new AssertionError("host vsync delivery");
      thread.quitSafely();
      thread.join(3000);
      System.out.println("PASS composition and host-vsync dispatch");
      var declaration = new android.content.pm.ActivityInfo();
      declaration.name = TestActivity.class.getName();
      declaration.packageName = args[0];
      RuntimeEnvironment.get().manifest.activities.add(declaration);
      events.clear();
      instances.clear();
      Intent launch = new Intent().setComponent(new ComponentName(args[0], declaration.name));
      AppMain.startActivity(launch);
      pumpUntil(() -> !instances.isEmpty());
      TestActivity root = instances.get(0);
      root.startActivityForResult(launch, 71);
      pumpUntil(() -> instances.size() == 2);
      TestActivity child = instances.get(1);
      if (Collections.frequency(events, "pause") != 1 || Collections.frequency(events, "stop") != 1)
        throw new AssertionError("in-process activity transition " + events);
      if (!child.getCallingActivity().equals(root.getComponentName()))
        throw new AssertionError("calling activity identity");
      child.setResult(Activity.RESULT_OK, new Intent().putExtra("value", "completed"));
      child.finish();
      if (AppMain.MENU_QUIT && (!results.isEmpty() || child.isDestroyed()))
        throw new AssertionError("finish reentered result/destruction callbacks");
      pumpUntil(child::isDestroyed);
      if (!results.equals(List.of("71:-1:completed"))) throw new AssertionError("activity result " + results);
      if (root.isDestroyed() || Collections.frequency(events, "resume") != 3)
        throw new AssertionError("previous activity resume " + events);
      checkTaskResults(root);
      root.finish();
      // Finishing the last activity must end the runtime's main loop itself.
      Looper.loop();
      System.out.println("PASS in-process activity task and back navigation");
      checkPausedXrClock();
    }
  }
  private static void checkPausedXrClock() throws Exception {
    HandlerThread thread = new HandlerThread("paused-xr-clock");
    thread.start();
    try {
      Choreographer.dispatchHostVsync(System.nanoTime(), 1_000_000_000L / 72);
      var frame = new java.util.concurrent.CountDownLatch(1);
      var delivered = new java.util.concurrent.atomic.AtomicInteger();
      new Handler(thread.getLooper()).post(() ->
          Choreographer.getInstance().postFrameCallback(time -> {
            if (Looper.myLooper() != thread.getLooper())
              throw new AssertionError("frame callback left its owning Looper");
            delivered.incrementAndGet();
            frame.countDown();
          }));
      // A guest may wait for this Android pulse before its next xrWaitFrame.
      // The virtual display clock must keep running while XR pacing is paused.
      if (!frame.await(1, java.util.concurrent.TimeUnit.SECONDS))
        throw new AssertionError("Android frame stalled after the initial XR pulse");
      Choreographer.dispatchHostVsync(System.nanoTime(), 1_000_000_000L / 72);
      var drained = new java.util.concurrent.CountDownLatch(1);
      new Handler(thread.getLooper()).post(drained::countDown);
      if (!drained.await(1, java.util.concurrent.TimeUnit.SECONDS) || delivered.get() != 1)
        throw new AssertionError("host/fallback frame was delivered twice");
      System.out.println("PASS Android frames continue while XR pacing is paused");
    } finally {
      thread.quitSafely();
      thread.join(3000);
    }
  }
}
