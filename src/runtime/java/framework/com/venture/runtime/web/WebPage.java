package com.venture.runtime.web;

import java.awt.Graphics2D;
import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;
import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Base64;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.function.Consumer;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The page behind one android.webkit.WebView: a tab of the host browser. Calls
 * queue in order and never block the caller (the app's UI thread); the tab is
 * opened by the first of them. What the page does comes back through Client, on
 * this page's own threads.
 */
public final class WebPage {
  /** Page happenings, reported with Android URLs (file:///android_asset/...). Called off the UI thread. */
  public interface Client {
    void onPageStarted(String url);
    void onPageFinished(String url);
    void onLoadError(String url, String description);
    void onUrlChanged(String url);
    void onTitle(String title);
    void onConsoleMessage(String level, String text, String source, int line);
    /** A new picture of the page: premultiplied ARGB, valid until the frame after next arrives. */
    void onFrame(int[] argb, int width, int height);
    /** Page script called a method of an object added with addBridge. Runs on the page's bridge thread. */
    void onBridgeCall(String object, String method, JSONArray arguments);
  }

  private static final String BINDING = "__ventureBridge";
  private static final String BRIDGE_OBJECT = "o", BRIDGE_METHOD = "m", BRIDGE_ARGUMENTS = "a";
  // Defines window[name] with the Java object's methods; each call reaches Java through the binding.
  private static final String BRIDGE_SCRIPT = "(function(n,ms){if(window[n])return;var o={};ms.forEach(function(m){"
      + "o[m]=function(){window." + BINDING + "(JSON.stringify({" + BRIDGE_OBJECT + ":n," + BRIDGE_METHOD + ":m,"
      + BRIDGE_ARGUMENTS + ":Array.prototype.slice.call(arguments)}));};});window[n]=o;})(%s,%s)";
  private static final String TITLE_SCRIPT = "document.title";
  private static final String HISTORY_SCRIPT = "history.go(%d)";
  private static final String DATA_URL_PREFIX = "data:text/html;charset=utf-8;base64,";
  private static final String BASE_TAG = "<base href=\"%s\">";
  private static final String FORMAT_JPEG = "jpeg", FORMAT_PNG = "png";
  private static final int JPEG_QUALITY = 85;
  private static final int DEFAULT_WIDTH = 1280, DEFAULT_HEIGHT = 720;
  private static final int FRAME_BUFFERS = 3;
  private static final int CONNECT_TIMEOUT_MS = 10000;
  private static final String ERROR_NO_ENGINE = "net::ERR_FAILED (no web engine)";

  /** Kinds of mouse input (mouse) and of touch input (touch). */
  public static final String MOUSE_PRESSED = "mousePressed", MOUSE_RELEASED = "mouseReleased",
      MOUSE_MOVED = "mouseMoved", MOUSE_WHEEL = "mouseWheel";
  public static final String TOUCH_START = "touchStart", TOUCH_MOVE = "touchMove", TOUCH_END = "touchEnd",
      TOUCH_CANCEL = "touchCancel";
  /** Mouse buttons as bits, the lowest first: the names the browser knows them by. */
  private static final String[] MOUSE_BUTTONS = {"left", "right", "middle", "back", "forward"};
  private static final String MOUSE_BUTTON_NONE = "none";

  private final Client client;
  private final File dataFolder;
  private final AssetFiles assets;
  private final ExecutorService commands = Executors.newSingleThreadExecutor(r -> daemon(r, "WebView-commands"));
  private final ExecutorService bridge = Executors.newSingleThreadExecutor(r -> daemon(r, "JavaBridge"));
  private final Map<String, String> bridgeScripts = new LinkedHashMap<>();  // object name -> script id
  private final Object frameLock = new Object();
  private final BufferedImage[] frames = new BufferedImage[FRAME_BUFFERS];
  private HostBrowser browser;
  private DevToolsSession session;
  private String targetId;
  private String pendingFrame, pendingFrameSession;
  private int frameIndex;
  private volatile String url = "about:blank";
  private volatile int width = DEFAULT_WIDTH, height = DEFAULT_HEIGHT;
  private volatile boolean transparent, closed;
  private String userAgent;

  private static Thread daemon(Runnable r, String name) {
    Thread thread = new Thread(r, name);
    thread.setDaemon(true);
    return thread;
  }

  /** True when this host has a browser to run pages in. Cheap: it starts nothing. */
  public static boolean available() { return HostBrowser.installed(); }

  /**
   * @param dataFolder the game's data folder (the browser profile lives in it)
   * @param cacheFolder where file:///android_asset/ files are unpacked for the browser
   * @param apk the game's APK, the source of those files
   */
  public WebPage(File dataFolder, File cacheFolder, File apk, Client client) {
    this.client = client;
    this.dataFolder = dataFolder;
    assets = new AssetFiles(apk, cacheFolder);
    commands.execute(this::connect);
    Thread decoder = daemon(this::decodeFrames, "WebView-frames");
    decoder.start();
  }

  private void run(Runnable command) {
    try {
      commands.execute(() -> {
        if (!closed) command.run();
      });
    } catch (RejectedExecutionException closedAlready) {
      // The page was closed; a late call has nothing to act on.
    }
  }

  private void connect() {
    try {
      browser = HostBrowser.start(dataFolder);
      if (browser == null) return;
      targetId = browser.createTarget(width, height);
      session = new DevToolsSession(browser.port(), "/devtools/page/" + targetId, "page", new Events());
      session.call("Page.enable", null, CONNECT_TIMEOUT_MS);
      session.call("Runtime.enable", null, CONNECT_TIMEOUT_MS);
      session.call("Runtime.addBinding", object("name", BINDING), CONNECT_TIMEOUT_MS);
      applySize();
      startScreencast();
    } catch (IOException e) {
      WebLog.warn("Could not open a browser page: " + e.getMessage());
      if (session != null) session.close();
      session = null;
    }
  }

  private static JSONObject object(Object... pairs) {
    try {
      JSONObject o = new JSONObject();
      for (int i = 0; i < pairs.length; i += 2) o.put((String) pairs[i], pairs[i + 1]);
      return o;
    } catch (JSONException e) {
      throw new IllegalArgumentException(e);
    }
  }

  private boolean ready() { return session != null && !session.isClosed(); }

  private void applySize() {
    session.send("Emulation.setDeviceMetricsOverride",
        object("width", width, "height", height, "deviceScaleFactor", 1, "mobile", false), null);
  }

  private void startScreencast() {
    session.send("Page.stopScreencast", null, null);
    if (transparent) {
      session.send("Emulation.setDefaultBackgroundColorOverride",
          object("color", object("r", 0, "g", 0, "b", 0, "a", 0)), null);
      session.send("Page.startScreencast", object("format", FORMAT_PNG, "everyNthFrame", 1), null);
    } else {
      session.send("Emulation.setDefaultBackgroundColorOverride", new JSONObject(), null);
      session.send("Page.startScreencast", object("format", FORMAT_JPEG, "quality", JPEG_QUALITY, "everyNthFrame", 1),
          null);
    }
  }

  /** The page's current address, as Android names it. */
  public String url() { return url; }

  public void setSize(int newWidth, int newHeight) {
    if (newWidth <= 0 || newHeight <= 0 || (newWidth == width && newHeight == height)) return;
    width = newWidth;
    height = newHeight;
    run(() -> {
      if (ready()) applySize();
    });
  }

  /** A transparent page shows what is behind the view wherever it paints nothing. */
  public void setTransparent(boolean value) {
    if (transparent == value) return;
    transparent = value;
    run(() -> {
      if (ready()) startScreencast();
    });
  }

  public void setUserAgent(String value) {
    run(() -> {
      if (value == null || value.equals(userAgent) || !ready()) return;
      userAgent = value;
      session.send("Emulation.setUserAgentOverride", object("userAgent", value), null);
    });
  }

  public void navigate(String address) {
    run(() -> {
      if (!ready()) {
        failLoad(address, ERROR_NO_ENGINE);
        return;
      }
      session.send("Page.navigate", object("url", assets.toHost(address)), reply -> {
        JSONObject error = reply.optJSONObject(DevToolsSession.FIELD_ERROR);
        JSONObject result = reply.optJSONObject(DevToolsSession.FIELD_RESULT);
        String failure = error != null ? error.optString("message") : result == null ? "" : result.optString("errorText");
        if (!failure.isEmpty()) {
          failLoad(address, failure);
        } else if (result != null && !result.has("loaderId")) {
          // Only the fragment changed, which loads no document: Android still reports a load.
          url = address;
          client.onPageStarted(address);
          client.onPageFinished(address);
        }
      });
    });
  }

  private void failLoad(String address, String description) {
    client.onPageStarted(address);
    client.onLoadError(address, description);
    client.onPageFinished(address);
  }

  /** Loads markup as the document; relative addresses in it resolve against baseUrl when it is given. */
  public void loadHtml(String html, String baseUrl) {
    String markup = html == null ? "" : html;
    if (baseUrl != null && !baseUrl.isEmpty()) markup = String.format(BASE_TAG, assets.toHost(baseUrl)) + markup;
    navigate(DATA_URL_PREFIX + Base64.getEncoder().encodeToString(markup.getBytes(StandardCharsets.UTF_8)));
  }

  /** Runs script in the page; result (may be null) gets the value as JSON text, "null" when there is none. */
  public void evaluate(String script, Consumer<String> result) {
    run(() -> {
      if (!ready()) {
        if (result != null) result.accept("null");
        return;
      }
      session.send("Runtime.evaluate", object("expression", script, "returnByValue", true, "userGesture", true),
          result == null ? null : reply -> result.accept(jsonValue(reply)));
    });
  }

  private static String jsonValue(JSONObject reply) {
    JSONObject result = reply.optJSONObject(DevToolsSession.FIELD_RESULT);
    JSONObject remote = result == null ? null : result.optJSONObject("result");
    Object value = remote == null ? null : remote.opt("value");
    if (value == null || value == JSONObject.NULL) return "null";
    return value instanceof String text ? JSONObject.quote(text) : value.toString();
  }

  /**
   * Mouse input at a point of the page, in its pixels. The buttons are bits as Android's
   * MotionEvent.BUTTON_* and the DOM's MouseEvent.buttons have them (primary 1, secondary 2,
   * middle 4): `button` is the one pressed or released, `buttons` all that are down afterwards.
   * The wheel distances apply to MOUSE_WHEEL only, in pixels, positive towards the page's end.
   */
  public void mouse(String type, float x, float y, int button, int buttons, float wheelX, float wheelY) {
    run(() -> {
      if (!ready()) return;
      JSONObject event = object("type", type, "x", x, "y", y, "button", buttonName(button), "buttons", buttons,
          "clickCount", MOUSE_PRESSED.equals(type) || MOUSE_RELEASED.equals(type) ? 1 : 0);
      if (MOUSE_WHEEL.equals(type)) {
        try {
          event.put("deltaX", wheelX).put("deltaY", wheelY);
        } catch (JSONException e) {
          return;
        }
      }
      session.send("Input.dispatchMouseEvent", event, null);
    });
  }

  private static String buttonName(int button) {
    int index = button == 0 ? MOUSE_BUTTONS.length : Integer.numberOfTrailingZeros(button);
    return index < MOUSE_BUTTONS.length ? MOUSE_BUTTONS[index] : MOUSE_BUTTON_NONE;
  }

  /** Touch input: the fingers still on the page after the event, as x, y pairs in its pixels, with their ids. */
  public void touch(String type, float[] points, int[] ids) {
    run(() -> {
      if (!ready()) return;
      JSONArray touches = new JSONArray();
      for (int i = 0; i < ids.length; i++) touches.put(object("x", points[2 * i], "y", points[2 * i + 1], "id", ids[i]));
      session.send("Input.dispatchTouchEvent", object("type", type, "touchPoints", touches), null);
    });
  }

  public void reload() { command("Page.reload"); }
  public void stopLoading() { command("Page.stopLoading"); }
  public void goBackOrForward(int steps) { evaluate(String.format(HISTORY_SCRIPT, steps), null); }

  private void command(String method) {
    run(() -> {
      if (ready()) session.send(method, null, null);
    });
  }

  /** Makes window[name] in every document from now on, with the given methods calling Client.onBridgeCall. */
  public void addBridge(String name, String[] methods) {
    String script = String.format(BRIDGE_SCRIPT, JSONObject.quote(name), new JSONArray(java.util.List.of(methods)));
    run(() -> {
      if (!ready()) return;
      removeBridgeScript(name);
      session.send("Page.addScriptToEvaluateOnNewDocument", object("source", script), reply -> {
        JSONObject result = reply.optJSONObject(DevToolsSession.FIELD_RESULT);
        if (result != null) synchronized (bridgeScripts) {
          bridgeScripts.put(name, result.optString("identifier"));
        }
      });
      session.send("Runtime.evaluate", object("expression", script), null);
    });
  }

  public void removeBridge(String name) {
    run(() -> {
      if (ready()) removeBridgeScript(name);
    });
  }

  private void removeBridgeScript(String name) {
    String id;
    synchronized (bridgeScripts) {
      id = bridgeScripts.remove(name);
    }
    if (id != null) session.send("Page.removeScriptToEvaluateOnNewDocument", object("identifier", id), null);
  }

  public void close() {
    if (closed) return;
    closed = true;
    synchronized (frameLock) {
      frameLock.notifyAll();
    }
    try {
      commands.execute(() -> {
        if (session != null) session.close();
        if (browser != null && targetId != null) browser.closeTarget(targetId);
      });
    } catch (RejectedExecutionException ignored) {
      // Already shut down.
    }
    commands.shutdown();
    bridge.shutdown();
  }

  private final class Events implements DevToolsSession.Listener {
    @Override
    public void onEvent(String method, JSONObject params) {
      switch (method) {
        case "Page.frameNavigated" -> {
          JSONObject frame = params.optJSONObject("frame");
          if (frame == null || frame.has("parentId")) return;
          url = assets.toGuest(frame.optString("url") + frame.optString("urlFragment"));
          client.onPageStarted(url);
        }
        case "Page.navigatedWithinDocument" -> {
          // A page target's main frame carries the target's id; a child frame's own address is not the page's.
          String address = assets.toGuest(params.optString("url"));
          if (params.optString("frameId").equals(targetId) && !address.equals(url)) {
            url = address;
            client.onUrlChanged(address);
          }
        }
        case "Page.loadEventFired" -> {
          client.onPageFinished(url);
          session.send("Runtime.evaluate", object("expression", TITLE_SCRIPT, "returnByValue", true), reply -> {
            JSONObject result = reply.optJSONObject(DevToolsSession.FIELD_RESULT);
            JSONObject remote = result == null ? null : result.optJSONObject("result");
            if (remote != null) client.onTitle(remote.optString("value"));
          });
        }
        case "Page.javascriptDialogOpening" ->
          // No one can answer an alert on a page without a window; an unanswered one stops the page.
          session.send("Page.handleJavaScriptDialog", object("accept", true), null);
        case "Runtime.consoleAPICalled" -> console(params);
        case "Runtime.bindingCalled" -> {
          if (BINDING.equals(params.optString("name"))) bridgeCall(params.optString("payload"));
        }
        case "Page.screencastFrame" -> {
          synchronized (frameLock) {
            // The browser sends the next frame only after this one is acknowledged, which the
            // decoder does when it takes it: a slow decoder slows the stream instead of queueing.
            pendingFrame = params.optString("data");
            pendingFrameSession = params.optString("sessionId");
            frameLock.notifyAll();
          }
        }
        case "Inspector.targetCrashed" -> WebLog.warn("The browser page crashed");
        default -> {}
      }
    }

    @Override
    public void onClosed() {
      if (!closed) WebLog.warn("The browser page's DevTools connection closed");
    }
  }

  private void console(JSONObject params) {
    StringBuilder text = new StringBuilder();
    JSONArray arguments = params.optJSONArray("args");
    for (int i = 0; arguments != null && i < arguments.length(); i++) {
      JSONObject argument = arguments.optJSONObject(i);
      if (argument == null) continue;
      if (text.length() > 0) text.append(' ');
      Object value = argument.opt("value");
      text.append(value != null ? String.valueOf(value) : argument.optString("description", argument.optString("type")));
    }
    String source = "";
    int line = 0;
    JSONObject stack = params.optJSONObject("stackTrace");
    JSONArray callFrames = stack == null ? null : stack.optJSONArray("callFrames");
    JSONObject top = callFrames == null ? null : callFrames.optJSONObject(0);
    if (top != null) {
      source = assets.toGuest(top.optString("url"));
      line = top.optInt("lineNumber") + 1;
    }
    client.onConsoleMessage(params.optString("type"), text.toString(), source, line);
  }

  private void bridgeCall(String payload) {
    try {
      JSONObject call = new JSONObject(payload);
      String object = call.getString(BRIDGE_OBJECT), method = call.getString(BRIDGE_METHOD);
      JSONArray arguments = call.optJSONArray(BRIDGE_ARGUMENTS);
      bridge.execute(() -> client.onBridgeCall(object, method, arguments != null ? arguments : new JSONArray()));
    } catch (JSONException | RejectedExecutionException e) {
      WebLog.warn("Unreadable bridge call from the page: " + e.getMessage());
    }
  }

  private void decodeFrames() {
    while (!closed) {
      String data, screencast;
      synchronized (frameLock) {
        while (pendingFrame == null && !closed) {
          try {
            frameLock.wait();
          } catch (InterruptedException e) {
            return;
          }
        }
        if (closed) return;
        data = pendingFrame;
        screencast = pendingFrameSession;
        pendingFrame = null;
      }
      DevToolsSession current = session;
      if (current != null) {
        try {
          current.send("Page.screencastFrameAck", new JSONObject().put("sessionId", Integer.parseInt(screencast)), null);
        } catch (JSONException | NumberFormatException e) {
          WebLog.warn("Unusable screencast session id: " + screencast);
        }
      }
      try {
        BufferedImage decoded = javax.imageio.ImageIO.read(new ByteArrayInputStream(Base64.getDecoder().decode(data)));
        if (decoded == null) continue;
        BufferedImage frame = frameBuffer(decoded.getWidth(), decoded.getHeight());
        Graphics2D g = frame.createGraphics();
        try {
          g.setComposite(java.awt.AlphaComposite.Src);
          g.drawImage(decoded, 0, 0, null);
        } finally {
          g.dispose();
        }
        client.onFrame(((DataBufferInt) frame.getRaster().getDataBuffer()).getData(), frame.getWidth(), frame.getHeight());
      } catch (IOException | IllegalArgumentException e) {
        WebLog.warn("Undecodable page frame: " + e.getMessage());
      }
    }
  }

  /** The next of a few rotating buffers, so the frame handed to the client stays intact while the next decodes. */
  private BufferedImage frameBuffer(int frameWidth, int frameHeight) {
    frameIndex = (frameIndex + 1) % FRAME_BUFFERS;
    BufferedImage buffer = frames[frameIndex];
    if (buffer == null || buffer.getWidth() != frameWidth || buffer.getHeight() != frameHeight)
      buffer = frames[frameIndex] = new BufferedImage(frameWidth, frameHeight, BufferedImage.TYPE_INT_ARGB_PRE);
    return buffer;
  }
}
