package android.webkit;

import android.graphics.Bitmap;
import android.view.MotionEvent;
import java.lang.reflect.Method;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.function.Consumer;

/**
 * One headless JavaFX toolkit per game process, one offscreen stage per view.
 * Resolve the optional JavaFX API only through the verified component loader.
 * The installer serializes requests while the toolkit starts. Only the FX
 * thread touches WebKit, and Android callbacks always run on the view thread.
 */
final class WebRenderer {
  private static final ExecutorService installer = Executors.newSingleThreadExecutor(
      Thread.ofPlatform().daemon().name("WebView component").factory());
  private static ClassLoader loader;
  private static volatile Method later;

  private static Class<?> fx(String name) throws Exception {
    return loader.loadClass("javafx." + name);
  }

  private static synchronized void start(ClassLoader component) throws Exception {
    if (installer.isShutdown()) return;
    loader = component;
    Thread.currentThread().setContextClassLoader(loader);
    System.setProperty("glass.platform", "Monocle");
    System.setProperty("monocle.platform", "Headless");
    System.setProperty("prism.order", "sw");
    // Missing transitive font libraries can crash native WebKit on its first
    // layout. Resolve the Linux font backends before any WebPage is created.
    if (System.getProperty("os.name").equals("Linux")) {
      Class.forName("com.sun.javafx.font.freetype.OSFreetype", true, loader);
      Class.forName("com.sun.javafx.font.freetype.OSPango", true, loader);
    }
    Class<?> platform = fx("application.Platform");
    platform.getMethod("startup", Runnable.class).invoke(null, (Runnable) () -> {});
    platform.getMethod("setImplicitExit", boolean.class).invoke(null, false);
    later = platform.getMethod("runLater", Runnable.class);
  }

  static void shutdown() {
    installer.shutdownNow();
    synchronized (WebRenderer.class) {
      if (later != null) {
        try { fx("application.Platform").getMethod("exit").invoke(null); }
        catch (Exception e) { android.util.Log.w("WebView", "WebKit shutdown failed", e); }
      }
    }
  }

  private final android.os.Handler ui = new android.os.Handler(android.os.Looper.getMainLooper());
  private final WebView view;
  private volatile boolean destroyed;
  private Object stage, node, engine, image;
  private int width, height;
  private int[] pixels;
  private Bitmap bitmap;
  private boolean drawing;

  WebRenderer(WebView view) { this.view = view; }

  private interface Task { void run() throws Exception; }

  private void submit(Task task, Runnable failed) {
    if (installer.isShutdown()) return;
    try {
      later.invoke(null, (Runnable) () -> {
        try { task.run(); }
        catch (Exception | LinkageError e) { failure(e, failed); }
      });
    } catch (Exception | LinkageError e) { failure(e, failed); }
  }

  private void failure(Throwable e, Runnable failed) {
    android.util.Log.w("WebView", "WebKit operation failed", e);
    ui.post(failed);
  }

  private void create() throws Exception {
    node = fx("scene.web.WebView").getConstructor().newInstance();
    engine = node.getClass().getMethod("getEngine").invoke(node);
    var env = com.venture.runtime.RuntimeEnvironment.current();
    if (env != null) engine.getClass().getMethod("setUserDataDirectory", java.io.File.class)
        .invoke(engine, new java.io.File(env.data, "app_webview/webkit"));
    // A showing window is required for WebKit pulses. Monocle keeps it in memory.
    Object scene = fx("scene.Scene").getConstructor(fx("scene.Parent")).newInstance(node);
    stage = fx("stage.Stage").getConstructor().newInstance();
    stage.getClass().getMethod("setScene", scene.getClass()).invoke(stage, scene);
    stage.getClass().getMethod("show").invoke(stage);
  }

  private Object call(String method, String argument) throws Exception {
    return engine.getClass().getMethod(method, String.class).invoke(engine, argument);
  }

  private Object worker(String method) throws Exception {
    Object worker = engine.getClass().getMethod("getLoadWorker").invoke(engine);
    return fx("concurrent.Worker").getMethod(method).invoke(worker);
  }

  void load(int id, String url, String html, String mime) {
    boolean javascript = view.getSettings().getJavaScriptEnabled();
    String agent = view.getSettings().getUserAgentString();
    Runnable failed = () -> view.completed(id, false, null);
    if (installer.isShutdown()) return;
    installer.execute(() -> {
      try {
        if (!view.current(id)) return;
        // Never hold the shutdown lock across network I/O or another game's install.
        if (later == null) start(WebComponent.install());
        submit(() -> begin(id, url, html, mime, javascript, agent), failed);
      } catch (Exception | LinkageError e) { failure(e, failed); }
    });
  }

  private void begin(int id, String url, String html, String mime, boolean javascript, String agent) throws Exception {
    if (!view.current(id)) return;
    if (engine == null) create();
    engine.getClass().getMethod("setJavaScriptEnabled", boolean.class).invoke(engine, javascript);
    call("setUserAgent", agent);
    if (html == null) call("load", url);
    else engine.getClass().getMethod("loadContent", String.class, String.class).invoke(engine, html, mime);
    poll(id);
  }

  private void poll(int id) throws Exception {
    if (!view.current(id)) return;
    String state = worker("getState").toString();
    if (state.equals("RUNNING") || state.equals("SCHEDULED")) {
      ui.postDelayed(() -> {
        if (view.current(id)) submit(() -> poll(id), () -> view.completed(id, false, null));
      }, 40);
      return;
    }
    String title = (String) engine.getClass().getMethod("getTitle").invoke(engine);
    // WebKit can deliver the title notification after the load worker finishes.
    if (title == null && state.equals("SUCCEEDED")) {
      var document = (org.w3c.dom.Document) engine.getClass().getMethod("getDocument").invoke(engine);
      if (document != null) {
        var element = document.getElementsByTagName("title").item(0);
        if (element != null) title = element.getTextContent();
      }
    }
    String pageTitle = title;
    ui.post(() -> view.completed(id, state.equals("SUCCEEDED"), pageTitle));
  }

  void evaluate(String script, Consumer<String> callback) {
    if (later == null) {
      ui.post(() -> callback.accept("null"));
      return;
    }
    submit(() -> {
      if (destroyed) return;
      Object result = call("executeScript", "JSON.stringify((0,eval)(" + org.json.JSONObject.quote(script) + "))");
      ui.post(() -> callback.accept(result == null || result.equals("undefined") ? "null" : result.toString()));
    }, () -> callback.accept("null"));
  }

  void draw(android.graphics.Canvas canvas) {
    if (bitmap != null) canvas.drawBitmap(bitmap, 0, 0, null);
    int w = view.getWidth(), h = view.getHeight();
    if (later == null || drawing || w <= 0 || h <= 0 || (long) w * h > 16777216) return;
    drawing = true;
    submit(() -> {
      if (engine == null || destroyed) {
        ui.post(() -> drawing = false);
        return;
      }
      if (width != w || height != h) {
        stage.getClass().getMethod("setWidth", double.class).invoke(stage, (double) w);
        stage.getClass().getMethod("setHeight", double.class).invoke(stage, (double) h);
        node.getClass().getMethod("resize", double.class, double.class).invoke(node, (double) w, (double) h);
        image = fx("scene.image.WritableImage").getConstructor(int.class, int.class).newInstance(w, h);
        pixels = new int[w * h];
        width = w;
        height = h;
      }
      node.getClass().getMethod("snapshot", fx("scene.SnapshotParameters"), image.getClass()).invoke(node, null, image);
      Object reader = image.getClass().getMethod("getPixelReader").invoke(image);
      Object format = fx("scene.image.PixelFormat").getMethod("getIntArgbInstance").invoke(null);
      fx("scene.image.PixelReader").getMethod("getPixels", int.class, int.class, int.class, int.class,
          fx("scene.image.WritablePixelFormat"), int[].class, int.class, int.class)
          .invoke(reader, 0, 0, w, h, format, pixels, 0, w);
      ui.post(() -> {
        drawing = false;
        if (destroyed) return;
        if (bitmap == null || bitmap.getWidth() != w || bitmap.getHeight() != h) {
          bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
          // Snapshot and view dimensions are both physical pixels.
          bitmap.setDensity(Bitmap.DENSITY_NONE);
        }
        bitmap.setPixels(pixels, 0, w, 0, 0, w, h);
        ui.postDelayed(() -> { if (!destroyed) view.invalidate(); }, 33);
      });
    }, () -> drawing = false);
  }

  void touch(MotionEvent event) {
    if (later == null) return;
    double x = event.getX(), y = event.getY();
    String type = switch (event.getActionMasked()) {
      case MotionEvent.ACTION_DOWN -> "MOUSE_PRESSED";
      case MotionEvent.ACTION_MOVE -> "MOUSE_DRAGGED";
      default -> "MOUSE_RELEASED";
    };
    submit(() -> {
      if (node == null || destroyed) return;
      var mouse = fx("scene.input.MouseEvent");
      var button = fx("scene.input.MouseButton");
      Object input = mouse.getConstructor(fx("event.EventType"), double.class, double.class, double.class, double.class,
          button, int.class, boolean.class, boolean.class, boolean.class, boolean.class, boolean.class, boolean.class,
          boolean.class, boolean.class, boolean.class, boolean.class, fx("scene.input.PickResult"))
          .newInstance(mouse.getField(type).get(null), x, y, x, y, button.getField("PRIMARY").get(null), 1,
              false, false, false, false, !type.equals("MOUSE_RELEASED"), false, false, false, false, true, null);
      node.getClass().getMethod("fireEvent", fx("event.Event")).invoke(node, input);
    }, () -> {});
  }

  void stop() {
    if (later != null) submit(() -> { if (engine != null) worker("cancel"); }, () -> {});
  }

  void destroy() {
    destroyed = true;
    bitmap = null;
    if (later != null) submit(() -> {
      if (stage != null) stage.getClass().getMethod("close").invoke(stage);
      if (engine != null) call("load", null);
      image = stage = engine = node = null;
      pixels = null;
    }, () -> {});
  }
}
