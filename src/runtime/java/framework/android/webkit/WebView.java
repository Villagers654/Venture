package android.webkit;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.net.Uri;
import android.os.Message;
import android.util.AttributeSet;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewConfiguration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import com.venture.runtime.web.WebPage;

/**
 * AOSP android.webkit.WebView. Venture has no Chromium renderer of its own and
 * no Android view compositor, so there are two kinds of view:
 *
 * A view whose class draws itself (it overrides onDraw, as the web view plugins
 * of game engines do to get the page into a texture: Vuplex 3D WebView) runs its
 * pages in the host's browser (com.venture.runtime.web.WebPage): they load,
 * run script, call JavaScript bridges and are drawn, a frame at a time, through
 * onDraw into the Surface canvas the plugin hands to super.onDraw.
 *
 * Any other view has nowhere to show a page, so it has no web engine: it keeps
 * WebView's contract for the apps that embed one (sign-in helpers): navigation
 * state and back/forward history, settings, the client callback sequence on the
 * UI thread, find and download listeners, and destroy(). Every load commits a
 * history entry and reports onPageStarted, progress and onPageFinished like
 * Chromium. about:, data: and loadData documents load (blank). Any other URL
 * also reports a main-frame onReceivedError, as a device whose WebView failed
 * the request would; apps then show their own fallback instead of waiting.
 */
public class WebView extends android.widget.AbsoluteLayout {
  public static final int RENDERER_PRIORITY_WAIVED = 0, RENDERER_PRIORITY_BOUND = 1,
      RENDERER_PRIORITY_IMPORTANT = 2;
  public static final String SCHEME_TEL = "tel:", SCHEME_MAILTO = "mailto:", SCHEME_GEO = "geo:0,0?q=";

  public interface FindListener {
    void onFindResultReceived(int activeMatchOrdinal, int numberOfMatches, boolean isDoneCounting);
  }
  public abstract static class VisualStateCallback {
    public abstract void onComplete(long requestId);
  }
  public class WebViewTransport {
    private WebView webview;
    public synchronized void setWebView(WebView webview) { this.webview = webview; }
    public synchronized WebView getWebView() { return webview; }
  }
  public static class HitTestResult {
    public static final int UNKNOWN_TYPE = 0, ANCHOR_TYPE = 1, PHONE_TYPE = 2, GEO_TYPE = 3,
        EMAIL_TYPE = 4, IMAGE_TYPE = 5, IMAGE_ANCHOR_TYPE = 6, SRC_ANCHOR_TYPE = 7,
        SRC_IMAGE_ANCHOR_TYPE = 8, EDIT_TEXT_TYPE = 9;
    private int type = UNKNOWN_TYPE;
    private String extra;
    public HitTestResult() {}
    public void setType(int type) { this.type = type; }
    public void setExtra(String extra) { this.extra = extra; }
    public int getType() { return type; }
    public String getExtra() { return extra; }
  }

  private static boolean webContentsDebugging, rendererUnavailableReported;
  private static String dataDirectorySuffix;
  public static void setWebContentsDebuggingEnabled(boolean enabled) { webContentsDebugging = enabled; }
  public static synchronized void setDataDirectorySuffix(String suffix) {
    if (suffix.indexOf('/') >= 0) throw new IllegalArgumentException("Suffix " + suffix + " contains a path separator");
    dataDirectorySuffix = suffix;
  }
  public static void disableWebView() {}
  public static void clearClientCertPreferences(Runnable onCleared) {
    if (onCleared != null) new android.os.Handler(android.os.Looper.getMainLooper()).post(onCleared);
  }
  /** Safe Browsing needs Google Play Services, which a Quest does not have. */
  public static void startSafeBrowsing(Context context, ValueCallback<Boolean> callback) {
    if (callback != null) new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> callback.onReceiveValue(false));
  }
  public static void setSafeBrowsingWhitelist(List<String> hosts, ValueCallback<Boolean> callback) {
    if (callback != null) callback.onReceiveValue(true);
  }
  public static Uri getSafeBrowsingPrivacyPolicyUrl() {
    return Uri.parse("https://www.google.com/chrome/browser/privacy/");
  }
  @Deprecated public static String findAddress(String addr) { return null; }
  public static ClassLoader getWebViewClassLoader() { return WebView.class.getClassLoader(); }

  /** "on" runs every view's pages in the host browser, "off" none; unset decides per view (openPage). */
  private static final String ENV_ENGINE = "VENTURE_WEBVIEW_ENGINE", ENGINE_ON = "on", ENGINE_OFF = "off";
  private static final String JAVASCRIPT_SCHEME = "javascript:";
  private static final int PROGRESS_STARTED = 10, PROGRESS_DONE = 100;
  // A frame that found no Surface to draw into is offered again this often; a drawn one, this often.
  private static final int FRAME_RETRY_MS = 100, FRAME_REFRESH_MS = 500;
  // How many offers of one frame go unanswered before the log says the view has no Surface.
  private static final int FRAME_RETRIES_BEFORE_REPORT = 50;
  private static final String CONSOLE_LOG_TAG = "chromium";
  // Pages log whole messages, sign-in tokens included: the runtime log keeps the start of each line only.
  private static final int CONSOLE_LOG_LIMIT = 160;

  private record Entry(String url, String originalUrl, String title) {}
  private final List<Entry> history = new ArrayList<>();
  private int index = -1, progress = 100, navigation;
  private final WebSettings settings = new WebSettings() {};
  private WebViewClient client = new WebViewClient();
  private WebChromeClient chromeClient;
  private DownloadListener downloadListener;
  private FindListener findListener;
  private final Map<String, Object> javascriptInterfaces = new HashMap<>();
  private boolean destroyed, paused, networkAvailable = true;
  private float scale = 1f;
  private int initialScale, rendererPriority = RENDERER_PRIORITY_IMPORTANT;
  private boolean rendererWaivedWhenNotVisible;
  private String findQuery;
  boolean acceptThirdPartyCookies;
  // The page in the host browser; null for a view without a web engine.
  private final WebPage page;
  // The address the app sees for the load in progress when the browser's differs (loadDataWithBaseURL).
  private String pendingShownUrl;
  private boolean loadPending;
  // The page's latest picture, premultiplied ARGB; UI thread only.
  private int[] frame;
  private int frameWidth, frameHeight;
  // Mouse buttons held down on the page, as MotionEvent.BUTTON_* bits.
  private int mouseButtons;
  private boolean frameDrawn, frameOfferPosted, frameUndrawnReported;
  private int frameRetries, drawnWidth, drawnHeight;
  private final Canvas scratchCanvas = new Canvas();

  public WebView(Context context) { this(context, null); }
  public WebView(Context context, AttributeSet attrs) { this(context, attrs, 0); }
  public WebView(Context context, AttributeSet attrs, int defStyleAttr) { this(context, attrs, defStyleAttr, 0); }
  public WebView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
    super(context, attrs, defStyleAttr, defStyleRes);
    if (context == null) throw new IllegalArgumentException("Invalid context argument");
    setFocusable(true);
    setFocusableInTouchMode(true);
    page = openPage();
  }

  private WebPage openPage() {
    String mode = com.venture.runtime.HostEnvironment.getenv(ENV_ENGINE);
    var env = com.venture.runtime.RuntimeEnvironment.current();
    if (env == null || ENGINE_OFF.equalsIgnoreCase(mode)) return null;
    if (!ENGINE_ON.equalsIgnoreCase(mode) && !drawsItself()) return null;
    if (!WebPage.available()) return null;
    return new WebPage(env.data, env.cache, env.apk, new PageClient());
  }

  /** True for a subclass with its own onDraw: it shows the page somewhere itself, usually in a texture. */
  private boolean drawsItself() {
    for (Class<?> c = getClass(); c != null && c != WebView.class; c = c.getSuperclass()) {
      try {
        c.getDeclaredMethod("onDraw", Canvas.class);
        return true;
      } catch (NoSuchMethodException | LinkageError notHere) {
        // Not declared by this class: look at its parent.
      }
    }
    return false;
  }
  @Deprecated public WebView(Context context, AttributeSet attrs, int defStyleAttr, boolean privateBrowsing) {
    this(context, attrs, defStyleAttr, 0);
  }

  public WebSettings getSettings() { return settings; }
  public void setWebViewClient(WebViewClient client) { this.client = client == null ? new WebViewClient() : client; }
  public WebViewClient getWebViewClient() { return client; }
  public void setWebChromeClient(WebChromeClient client) { chromeClient = client; }
  public WebChromeClient getWebChromeClient() { return chromeClient; }
  public void setDownloadListener(DownloadListener listener) { downloadListener = listener; }
  public void setFindListener(FindListener listener) { findListener = listener; }

  // Navigation.
  public void loadUrl(String url, Map<String, String> additionalHttpHeaders) { loadUrl(url); }
  public void loadUrl(String url) {
    if (destroyed || url == null) return;
    if (URLUtil.isJavaScriptUrl(url)) {
      // javascript: runs in the current page.
      if (page != null) page.evaluate(Uri.decode(url.substring(JAVASCRIPT_SCHEME.length())), null);
      return;
    }
    if (page != null) {
      commitLoad(url, url, null);
      page.navigate(url);
      return;
    }
    navigate(url, url, isLocalDocument(url));
  }
  public void postUrl(String url, byte[] postData) {
    if (destroyed || url == null) return;
    if (page == null && URLUtil.isNetworkUrl(url)) navigate(url, url, false); else loadUrl(url);
  }
  public void loadData(String data, String mimeType, String encoding) {
    if (destroyed) return;
    String url = "data:" + (mimeType == null ? "text/html" : mimeType) + ("base64".equals(encoding) ? ";base64" : "")
        + "," + (data == null ? "" : data);
    if (page != null) {
      commitLoad(url, url, null);
      page.navigate(url);
      return;
    }
    navigate(url, null, true);
  }
  public void loadDataWithBaseURL(String baseUrl, String data, String mimeType, String encoding, String historyUrl) {
    if (destroyed) return;
    String url = baseUrl == null || URLUtil.isDataUrl(baseUrl) ? "about:blank" : baseUrl;
    String shown = historyUrl == null || historyUrl.isEmpty() ? "about:blank" : historyUrl;
    if (page != null) {
      commitLoad(url, shown, shown);
      page.loadHtml(data, baseUrl);
      return;
    }
    navigate(url, shown, true);
  }
  public void reload() {
    if (destroyed || index < 0) return;
    if (page != null) {
      page.reload();
      return;
    }
    Entry e = history.get(index);
    start(e.url, isLocalDocument(e.url) || URLUtil.isDataUrl(e.url), true);
  }
  public void stopLoading() {
    if (destroyed) return;
    ++navigation;
    if (page != null) page.stopLoading();
  }
  public boolean canGoBack() { return canGoBackOrForward(-1); }
  public void goBack() { goBackOrForward(-1); }
  public boolean canGoForward() { return canGoBackOrForward(1); }
  public void goForward() { goBackOrForward(1); }
  public boolean canGoBackOrForward(int steps) {
    int target = index + steps;
    return !destroyed && target >= 0 && target < history.size() && steps != 0;
  }
  public void goBackOrForward(int steps) {
    if (!canGoBackOrForward(steps)) return;
    index += steps;
    if (page != null) {
      loadPending = false;
      page.goBackOrForward(steps);
      return;
    }
    Entry e = history.get(index);
    start(e.url, isLocalDocument(e.url) || URLUtil.isDataUrl(e.url), false);
  }
  public void clearHistory() {
    if (index < 0) return;
    Entry current = history.get(index);
    history.clear();
    history.add(current);
    index = 0;
  }
  public WebBackForwardList copyBackForwardList() {
    List<Entry> items = List.copyOf(history);
    int current = index;
    return new Snapshot(items, current);
  }
  public String getUrl() { return index < 0 ? null : history.get(index).url; }
  public String getOriginalUrl() { return index < 0 ? null : history.get(index).originalUrl; }
  public String getTitle() { return index < 0 ? null : history.get(index).title; }
  public Bitmap getFavicon() { return null; }
  public int getProgress() { return progress; }
  public int getContentHeight() { return 0; }

  private static boolean isLocalDocument(String url) { return URLUtil.isAboutUrl(url) || URLUtil.isDataUrl(url); }

  /** A load the app asked for, on a view with a web engine: its history entry, and what the load is called. */
  private void commitLoad(String url, String historyUrl, String shownUrl) {
    while (history.size() > index + 1) history.remove(history.size() - 1);
    history.add(new Entry(historyUrl, url, historyUrl));
    index = history.size() - 1;
    loadPending = true;
    pendingShownUrl = shownUrl;
    page.setUserAgent(settings.getUserAgentString());
  }

  private void navigate(String url, String historyUrl, boolean loads) {
    while (history.size() > index + 1) history.remove(history.size() - 1);
    String shown = historyUrl != null ? historyUrl : url;
    history.add(new Entry(shown, url, shown));
    index = history.size() - 1;
    start(url, loads, false);
  }
  private void start(String url, boolean loads, boolean reload) {
    if (!loads && !rendererUnavailableReported) {
      rendererUnavailableReported = true;
      android.util.Log.w("WebView", "No web engine: network and file pages report a load error");
    }
    int id = ++navigation;
    progress = 10;
    String shown = getUrl();
    post(() -> {
      if (destroyed || id != navigation) return;
      client.onPageStarted(this, shown, null);
      if (chromeClient != null) chromeClient.onProgressChanged(this, progress);
      if (loads) {
        client.onPageCommitVisible(this, shown);
        client.doUpdateVisitedHistory(this, shown, reload);
      } else {
        client.onReceivedError(this, new Request(url, true), new LoadError(WebViewClient.ERROR_UNKNOWN,
            "net::ERR_NOT_IMPLEMENTED"));
      }
      if (destroyed || id != navigation) return;
      progress = 100;
      if (chromeClient != null) {
        chromeClient.onReceivedTitle(this, getTitle());
        chromeClient.onProgressChanged(this, progress);
      }
      client.onPageFinished(this, shown);
    });
  }

  // Scripts and bridges.
  public void evaluateJavascript(String script, ValueCallback<String> resultCallback) {
    if (destroyed) return;
    if (page != null) {
      page.evaluate(script, resultCallback == null ? null : value -> post(() -> resultCallback.onReceiveValue(value)));
      return;
    }
    if (resultCallback == null) return;
    // Chromium reports an evaluation with no result as the JSON string "null".
    post(() -> resultCallback.onReceiveValue("null"));
  }
  public void addJavascriptInterface(Object object, String name) {
    if (destroyed || object == null || name == null) return;
    synchronized (javascriptInterfaces) { javascriptInterfaces.put(name, object); }
    if (page != null) page.addBridge(name, bridgeMethods(object).toArray(new String[0]));
  }
  public void removeJavascriptInterface(String name) {
    synchronized (javascriptInterfaces) { javascriptInterfaces.remove(name); }
    if (page != null && name != null) page.removeBridge(name);
  }

  /** The methods page script may call: the public ones marked @JavascriptInterface. */
  private static List<String> bridgeMethods(Object object) {
    List<String> names = new ArrayList<>();
    for (java.lang.reflect.Method method : object.getClass().getMethods())
      if (method.isAnnotationPresent(JavascriptInterface.class) && !names.contains(method.getName()))
        names.add(method.getName());
    return names;
  }

  /** A call from page script, on the page's bridge thread as on Android (never the UI thread). */
  private void bridgeCall(String objectName, String methodName, org.json.JSONArray arguments) {
    Object target;
    synchronized (javascriptInterfaces) { target = javascriptInterfaces.get(objectName); }
    if (target == null) return;
    for (java.lang.reflect.Method method : target.getClass().getMethods()) {
      if (!method.getName().equals(methodName) || method.getParameterCount() != arguments.length()
          || !method.isAnnotationPresent(JavascriptInterface.class)) continue;
      Class<?>[] types = method.getParameterTypes();
      Object[] values = new Object[types.length];
      for (int i = 0; i < types.length; i++) values[i] = bridgeArgument(arguments.opt(i), types[i]);
      try {
        method.setAccessible(true);
        method.invoke(target, values);
      } catch (java.lang.reflect.InvocationTargetException e) {
        android.util.Log.w("WebView", "JavaScript interface " + objectName + "." + methodName + " threw", e.getCause());
      } catch (ReflectiveOperationException | RuntimeException e) {
        android.util.Log.w("WebView", "Cannot call JavaScript interface " + objectName + "." + methodName, e);
      }
      return;
    }
  }

  /** A script value as the Java parameter type, the way Chromium's bridge coerces it. */
  private static Object bridgeArgument(Object value, Class<?> type) {
    boolean absent = value == null || value == org.json.JSONObject.NULL;
    if (type == String.class) return absent ? null : String.valueOf(value);
    if (type == boolean.class || type == Boolean.class) return !absent && Boolean.TRUE.equals(value);
    Number number = value instanceof Number n ? n : 0;
    if (type == int.class || type == Integer.class) return number.intValue();
    if (type == long.class || type == Long.class) return number.longValue();
    if (type == float.class || type == Float.class) return number.floatValue();
    if (type == double.class || type == Double.class) return number.doubleValue();
    if (type == short.class || type == Short.class) return number.shortValue();
    if (type == byte.class || type == Byte.class) return number.byteValue();
    if (type == char.class || type == Character.class) return (char) number.intValue();
    return absent || !type.isInstance(value) ? null : value;
  }
  public void postVisualStateCallback(long requestId, VisualStateCallback callback) {
    if (!destroyed && callback != null) post(() -> callback.onComplete(requestId));
  }

  // Find in page: there is no document text, so every search completes with no matches.
  public void findAllAsync(String find) {
    if (destroyed) return;
    findQuery = find;
    reportFind();
  }
  @Deprecated public int findAll(String find) {
    findAllAsync(find);
    return 0;
  }
  public void findNext(boolean forward) { if (!destroyed && findQuery != null) reportFind(); }
  public void clearMatches() { findQuery = null; }
  private void reportFind() {
    FindListener listener = findListener;
    if (listener != null) post(() -> listener.onFindResultReceived(0, 0, true));
  }

  // Lifecycle and state.
  public void onPause() { paused = true; }
  public void onResume() { paused = false; }
  public void pauseTimers() {}
  public void resumeTimers() {}
  public void destroy() {
    if (destroyed) return;
    destroyed = true;
    ++navigation;
    if (page != null) page.close();
    frame = null;
    synchronized (javascriptInterfaces) { javascriptInterfaces.clear(); }
    findListener = null;
    downloadListener = null;
  }
  public void clearCache(boolean includeDiskFiles) {}
  public void clearFormData() {}
  public void clearSslPreferences() {}
  public void freeMemory() {}
  public void setNetworkAvailable(boolean networkUp) { networkAvailable = networkUp; }
  public void setRendererPriorityPolicy(int priority, boolean waivedWhenNotVisible) {
    rendererPriority = priority;
    rendererWaivedWhenNotVisible = waivedWhenNotVisible;
  }
  public int getRendererRequestedPriority() { return rendererPriority; }
  public boolean getRendererPriorityWaivedWhenNotVisible() { return rendererWaivedWhenNotVisible; }
  public void requestFocusNodeHref(Message hrefMsg) {
    if (hrefMsg == null) return;
    var data = hrefMsg.getData();
    data.putString("url", null);
    data.putString("title", null);
    data.putString("src", null);
    hrefMsg.setData(data);
    hrefMsg.sendToTarget();
  }
  public void requestImageRef(Message msg) {
    if (msg == null) return;
    var data = msg.getData();
    data.putString("url", null);
    msg.setData(data);
    msg.sendToTarget();
  }
  public HitTestResult getHitTestResult() { return new HitTestResult(); }
  public android.print.PrintDocumentAdapter createPrintDocumentAdapter(String documentName) {
    return new android.print.PrintDocumentAdapter() {};
  }
  @Deprecated public android.print.PrintDocumentAdapter createPrintDocumentAdapter() {
    return createPrintDocumentAdapter("default");
  }

  // Zoom and scrolling.
  public void setInitialScale(int scaleInPercent) { initialScale = scaleInPercent; }
  @Deprecated public float getScale() { return scale; }
  /** AOSP: factor is clamped by the page; values outside [0.01, 100] are rejected. */
  public void zoomBy(float zoomFactor) {
    if (zoomFactor < 0.01f) throw new IllegalArgumentException("zoomFactor must be greater than 0.01.");
    if (zoomFactor > 100f) throw new IllegalArgumentException("zoomFactor must be less than 100.");
  }
  public boolean zoomIn() { return false; }
  public boolean zoomOut() { return false; }
  public boolean pageUp(boolean top) { return false; }
  public boolean pageDown(boolean bottom) { return false; }
  public void flingScroll(int vx, int vy) {}
  public boolean overlayHorizontalScrollbar() { return true; }
  public boolean overlayVerticalScrollbar() { return false; }

  // The page in the host browser: its size, its picture, and what it reports.
  @Override protected void onMeasure(int widthSpec, int heightSpec) {
    super.onMeasure(widthSpec, heightSpec);
    if (page == null) return;
    // A plugin's view is never laid out by a window: the size it is measured at is the page's.
    int width = MeasureSpec.getMode(widthSpec) == MeasureSpec.EXACTLY ? MeasureSpec.getSize(widthSpec) : getMeasuredWidth();
    int height = MeasureSpec.getMode(heightSpec) == MeasureSpec.EXACTLY ? MeasureSpec.getSize(heightSpec) : getMeasuredHeight();
    page.setSize(width, height);
  }
  @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) {
    super.onSizeChanged(w, h, oldw, oldh);
    if (page != null) page.setSize(w, h);
  }
  @Override public void setBackgroundColor(int color) {
    super.setBackgroundColor(color);
    if (page != null) page.setTransparent(android.graphics.Color.alpha(color) == 0);
  }
  // Pointer input. A plugin has no window to get events from: it makes them from the game's
  // pointer (a controller's ray on the panel) and dispatches them to the view, a mouse's as
  // Android reports one: down, move and up as touch events, hovering and the wheel as generic ones.
  @Override public boolean onTouchEvent(MotionEvent event) {
    if (page == null) return super.onTouchEvent(event);
    if (fromMouse(event)) mouseEvent(event);
    else touchEvent(event);
    return true;
  }
  @Override public boolean onGenericMotionEvent(MotionEvent event) {
    if (page == null || !fromMouse(event)) return super.onGenericMotionEvent(event);
    mouseEvent(event);
    return true;
  }
  @Override public boolean onHoverEvent(MotionEvent event) {
    if (page == null || !fromMouse(event)) return super.onHoverEvent(event);
    mouseEvent(event);
    return true;
  }

  private static boolean fromMouse(MotionEvent event) {
    return (event.getSource() & InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE
        || (event.getPointerCount() > 0 && event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE);
  }

  private void mouseEvent(MotionEvent event) {
    float x = event.getX(), y = event.getY();
    switch (event.getActionMasked()) {
      case MotionEvent.ACTION_DOWN -> {
        // A mouse's down event carries the button; one that names none is the primary button's.
        int button = Integer.lowestOneBit(event.getButtonState() != 0 ? event.getButtonState() : MotionEvent.BUTTON_PRIMARY);
        mouseButtons |= button;
        page.mouse(WebPage.MOUSE_PRESSED, x, y, button, mouseButtons, 0, 0);
      }
      case MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
        int button = Integer.lowestOneBit(mouseButtons != 0 ? mouseButtons : MotionEvent.BUTTON_PRIMARY);
        mouseButtons &= ~button;
        page.mouse(WebPage.MOUSE_RELEASED, x, y, button, mouseButtons, 0, 0);
      }
      case MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_HOVER_ENTER,
          MotionEvent.ACTION_HOVER_EXIT ->
        page.mouse(WebPage.MOUSE_MOVED, x, y, Integer.lowestOneBit(mouseButtons), mouseButtons, 0, 0);
      case MotionEvent.ACTION_SCROLL -> {
        // Android's wheel axes count notches, positive towards the page's start.
        ViewConfiguration configuration = ViewConfiguration.get(getContext());
        page.mouse(WebPage.MOUSE_WHEEL, x, y, 0, mouseButtons,
            -event.getAxisValue(MotionEvent.AXIS_HSCROLL) * configuration.getScaledHorizontalScrollFactor(),
            -event.getAxisValue(MotionEvent.AXIS_VSCROLL) * configuration.getScaledVerticalScrollFactor());
      }
      // ACTION_BUTTON_PRESS and ACTION_BUTTON_RELEASE repeat what the down and up events said.
      default -> { }
    }
  }

  private void touchEvent(MotionEvent event) {
    int action = event.getActionMasked();
    String type = switch (action) {
      case MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> WebPage.TOUCH_START;
      case MotionEvent.ACTION_MOVE -> WebPage.TOUCH_MOVE;
      case MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> WebPage.TOUCH_END;
      case MotionEvent.ACTION_CANCEL -> WebPage.TOUCH_CANCEL;
      default -> null;
    };
    if (type == null) return;
    // The browser is told the fingers that stay: all but the one an up event lifts, none after a cancel.
    boolean lifts = WebPage.TOUCH_END.equals(type);
    int count = WebPage.TOUCH_CANCEL.equals(type) ? 0 : event.getPointerCount() - (lifts ? 1 : 0);
    float[] points = new float[2 * count];
    int[] ids = new int[count];
    for (int i = 0, n = 0; i < event.getPointerCount() && n < count; i++) {
      if (lifts && i == event.getActionIndex()) continue;
      points[2 * n] = event.getX(i);
      points[2 * n + 1] = event.getY(i);
      ids[n++] = event.getPointerId(i);
    }
    page.touch(type, points, ids);
  }

  /** Draws the page's latest picture; only a Surface's canvas can take it (SurfaceFrames). */
  @Override protected void onDraw(Canvas canvas) {
    super.onDraw(canvas);
    if (frame == null || canvas == null) return;
    if (com.venture.runtime.web.SurfaceFrames.draw(canvas, frame, frameWidth, frameHeight)) frameDrawn = true;
  }
  /**
   * Android redraws an invalidated view through onDraw; with no view system here, the page's
   * new picture calls it directly. A plugin's override then draws the view into its Surface.
   * The latest picture is offered again at intervals: soon while no Surface took it (the plugin
   * had none yet, or has drawing switched off), and slowly afterwards, so a consumer that
   * missed the last frame of a page that then stood still catches up.
   */
  private void presentFrame() {
    if (destroyed || frame == null) return;
    frameDrawn = false;
    try {
      onDraw(scratchCanvas);
    } catch (RuntimeException e) {
      android.util.Log.w("WebView", "onDraw failed for a page frame", e);
    }
    if (frameDrawn) {
      frameRetries = 0;
      if (drawnWidth != frameWidth || drawnHeight != frameHeight) {
        drawnWidth = frameWidth;
        drawnHeight = frameHeight;
        android.util.Log.i("WebView", "Page frames of " + frameWidth + "x" + frameHeight + " are drawn into the view's Surface");
      }
    } else if (++frameRetries == FRAME_RETRIES_BEFORE_REPORT && !frameUndrawnReported) {
      frameUndrawnReported = true;
      android.util.Log.i("WebView", "The page has a picture (" + frameWidth + "x" + frameHeight
          + ") but " + getClass().getName() + ".onDraw draws it into no Surface");
    }
    if (frameOfferPosted) return;
    frameOfferPosted = true;
    postDelayed(() -> {
      frameOfferPosted = false;
      presentFrame();
    }, frameDrawn ? FRAME_REFRESH_MS : FRAME_RETRY_MS);
  }

  private void pageStarted(String url) {
    if (destroyed) return;
    String shown = pendingShownUrl != null ? pendingShownUrl : url;
    if (loadPending && index >= 0) {
      history.set(index, new Entry(shown, history.get(index).originalUrl, shown));
    } else if (index < 0 || !history.get(index).url.equals(shown)) {
      // The page went somewhere by itself (a link, a redirect, script).
      while (history.size() > index + 1) history.remove(history.size() - 1);
      history.add(new Entry(shown, shown, shown));
      index = history.size() - 1;
    }
    loadPending = false;
    pendingShownUrl = null;
    progress = PROGRESS_STARTED;
    client.onPageStarted(this, shown, null);
    if (chromeClient != null) chromeClient.onProgressChanged(this, progress);
  }
  private void pageFinished() {
    if (destroyed) return;
    String shown = getUrl();
    progress = PROGRESS_DONE;
    client.onPageCommitVisible(this, shown);
    if (chromeClient != null) chromeClient.onProgressChanged(this, progress);
    client.onPageFinished(this, shown);
  }
  private void pageUrlChanged(String url) {
    if (destroyed) return;
    while (history.size() > index + 1) history.remove(history.size() - 1);
    history.add(new Entry(url, url, index < 0 ? url : history.get(index).title));
    index = history.size() - 1;
    client.doUpdateVisitedHistory(this, url, false);
  }
  private void pageTitle(String title) {
    if (destroyed || index < 0) return;
    Entry e = history.get(index);
    history.set(index, new Entry(e.url, e.originalUrl, title));
    if (chromeClient != null) chromeClient.onReceivedTitle(this, title);
  }
  private void pageConsole(String level, String text, String source, int line) {
    if (destroyed) return;
    ConsoleMessage.MessageLevel messageLevel = switch (level) {
      case "error", "assert" -> ConsoleMessage.MessageLevel.ERROR;
      case "warning" -> ConsoleMessage.MessageLevel.WARNING;
      case "debug" -> ConsoleMessage.MessageLevel.DEBUG;
      default -> ConsoleMessage.MessageLevel.LOG;
    };
    // As Chromium does when no client takes the message, it goes to the log.
    if (chromeClient == null || !chromeClient.onConsoleMessage(new ConsoleMessage(text, source, line, messageLevel)))
      android.util.Log.i(CONSOLE_LOG_TAG, "[CONSOLE(" + line + ")] \""
          + (text.length() > CONSOLE_LOG_LIMIT ? text.substring(0, CONSOLE_LOG_LIMIT) + "..." : text)
          + "\", source: " + source);
  }

  /** The page's reports, brought from its threads to the UI thread, where an app expects its callbacks. */
  private final class PageClient implements WebPage.Client {
    @Override public void onPageStarted(String url) { post(() -> pageStarted(url)); }
    @Override public void onPageFinished(String url) { post(WebView.this::pageFinished); }
    @Override public void onLoadError(String url, String description) {
      post(() -> {
        if (!destroyed) client.onReceivedError(WebView.this, new Request(url, true),
            new LoadError(WebViewClient.ERROR_UNKNOWN, description));
      });
    }
    @Override public void onUrlChanged(String url) { post(() -> pageUrlChanged(url)); }
    @Override public void onTitle(String title) { post(() -> pageTitle(title)); }
    @Override public void onConsoleMessage(String level, String text, String source, int line) {
      post(() -> pageConsole(level, text, source, line));
    }
    @Override public void onFrame(int[] argb, int width, int height) {
      post(() -> {
        frame = argb;
        frameWidth = width;
        frameHeight = height;
        presentFrame();
      });
    }
    @Override public void onBridgeCall(String object, String method, org.json.JSONArray arguments) {
      bridgeCall(object, method, arguments);
    }
  }

  // Snapshot types handed to the app.
  private static final class Item extends WebHistoryItem {
    private final Entry entry;
    Item(Entry entry) { this.entry = entry; }
    @Override public String getUrl() { return entry.url; }
    @Override public String getOriginalUrl() { return entry.originalUrl; }
    @Override public String getTitle() { return entry.title; }
    @Override public Bitmap getFavicon() { return null; }
    @Override protected Item clone() { return new Item(entry); }
  }
  private static final class Snapshot extends WebBackForwardList {
    private final List<Entry> items;
    private final int current;
    Snapshot(List<Entry> items, int current) { this.items = items; this.current = current; }
    @Override public WebHistoryItem getCurrentItem() { return current < 0 ? null : new Item(items.get(current)); }
    @Override public int getCurrentIndex() { return current; }
    @Override public WebHistoryItem getItemAtIndex(int i) {
      return i < 0 || i >= items.size() ? null : new Item(items.get(i));
    }
    @Override public int getSize() { return items.size(); }
    @Override protected Snapshot clone() { return new Snapshot(items, current); }
  }
  private static final class Request implements WebResourceRequest {
    private final Uri url;
    private final boolean mainFrame;
    Request(String url, boolean mainFrame) { this.url = Uri.parse(url); this.mainFrame = mainFrame; }
    @Override public Uri getUrl() { return url; }
    @Override public boolean isForMainFrame() { return mainFrame; }
    @Override public boolean hasGesture() { return false; }
    @Override public String getMethod() { return "GET"; }
    @Override public Map<String, String> getRequestHeaders() { return Map.of(); }
  }
  private static final class LoadError extends WebResourceError {
    private final int code;
    private final String description;
    LoadError(int code, String description) { this.code = code; this.description = description; }
    @Override public int getErrorCode() { return code; }
    @Override public CharSequence getDescription() { return description; }
  }
}
