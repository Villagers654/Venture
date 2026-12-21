package com.venture.runtime.web;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The host's Chromium (Chrome, else Edge) run without a window as this process's
 * web engine. android.webkit.WebView pages are its tabs, driven over the Chrome
 * DevTools Protocol; the browser keeps its own profile per game under the game's
 * data folder, so a sign-in survives restarts and never touches the player's
 * everyday browser profile.
 */
public final class HostBrowser {
  /** A browser executable to use instead of the installed one, or "off" for no web engine. */
  public static final String ENV_BROWSER = "VENTURE_WEBVIEW_BROWSER";
  private static final String BROWSER_OFF = "off";
  private static final String PROFILE_FOLDER = "webview-profile";
  private static final String ACTIVE_PORT_FILE = "DevToolsActivePort";
  private static final String BROWSER_LOG_FILE = "venture-browser.log";
  private static final String[] WINDOWS_ROOTS = {"ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"};
  private static final String[] WINDOWS_BROWSERS = {"Google\\Chrome\\Application\\chrome.exe",
      "Microsoft\\Edge\\Application\\msedge.exe"};
  private static final String[] PATH_BROWSERS = {"google-chrome", "chromium", "chromium-browser", "microsoft-edge"};
  // --headless=new is the full browser without a window: same renderer, codecs and DevTools as the visible one.
  private static final String[] BROWSER_ARGUMENTS = {"--headless=new", "--remote-debugging-port=0",
      "--remote-allow-origins=*", "--no-first-run", "--no-default-browser-check", "--disable-extensions",
      "--disable-sync", "--disable-background-timer-throttling", "--disable-renderer-backgrounding",
      "--disable-backgrounding-occluded-windows", "--autoplay-policy=no-user-gesture-required",
      "--allow-file-access-from-files", "--hide-scrollbars",
      "--disable-features=Translate,msImplicitSignin,msEdgeWelcomePage,EdgeIdentity"};
  private static final String INITIAL_PAGE = "about:blank";
  private static final int START_TIMEOUT_MS = 20000, START_POLL_MS = 50, HTTP_TIMEOUT_MS = 5000,
      COMMAND_TIMEOUT_MS = 10000, CLOSE_WAIT_MS = 2000;
  private static final String HEAD_END = "\r\n\r\n";
  private static final String CONTENT_LENGTH = "content-length:";

  private static HostBrowser running;
  private static boolean unavailable;

  private final int port;
  private final Process process;  // null when a browser left by an earlier run was adopted
  private final DevToolsSession browser;
  private final DevToolsRelay relay;
  private final Set<String> targets = ConcurrentHashMap.newKeySet();

  /** The browser of this process, started on first use; null when the host has none or it failed to start. */
  public static synchronized HostBrowser start(File dataFolder) {
    if (running != null || unavailable) return running;
    try {
      running = new HostBrowser(new File(dataFolder, PROFILE_FOLDER));
      WebLog.info("Web engine: host browser on DevTools port " + running.port
          + (running.process == null ? " (adopted from an earlier run)" : ""));
    } catch (IOException e) {
      unavailable = true;
      WebLog.warn("No web engine: " + e.getMessage());
    }
    return running;
  }

  /** True when the host has a browser to start. Starts nothing. */
  public static boolean installed() { return findExecutable() != null; }

  /** The already started browser, or null. Never starts one. */
  public static synchronized HostBrowser running() { return running; }

  private HostBrowser(File profile) throws IOException {
    Files.createDirectories(profile.toPath());
    File portFile = new File(profile, ACTIVE_PORT_FILE);
    String[] endpoint = adopt(portFile);
    Process started = null;
    if (endpoint == null) {
      String executable = findExecutable();
      if (executable == null) throw new IOException("no Chrome or Edge found (set " + ENV_BROWSER + ")");
      Files.deleteIfExists(portFile.toPath());
      List<String> command = new ArrayList<>();
      command.add(executable);
      command.addAll(List.of(BROWSER_ARGUMENTS));
      command.add("--user-data-dir=" + profile.getAbsolutePath());
      command.add(INITIAL_PAGE);
      File log = new File(profile, BROWSER_LOG_FILE);
      started = new ProcessBuilder(command).redirectErrorStream(true).redirectOutput(log).start();
      endpoint = awaitEndpoint(portFile, started);
    }
    process = started;
    port = Integer.parseInt(endpoint[0]);
    try {
      browser = new DevToolsSession(port, endpoint[1], "browser", null);
      relay = new DevToolsRelay(this);
    } catch (IOException e) {
      if (started != null) started.destroy();
      throw e;
    }
    Runtime.getRuntime().addShutdownHook(new Thread(this::shutdown, "WebView-shutdown"));
  }

  /** A browser an earlier run of this game left on this profile still answers: use it instead of a second one. */
  private static String[] adopt(File portFile) {
    String[] endpoint = readEndpoint(portFile);
    if (endpoint == null) return null;
    try {
      http(Integer.parseInt(endpoint[0]), "GET", "/json/version");
      return endpoint;
    } catch (IOException | NumberFormatException gone) {
      return null;
    }
  }

  private static String[] readEndpoint(File portFile) {
    try {
      List<String> lines = Files.readAllLines(portFile.toPath(), StandardCharsets.UTF_8);
      if (lines.size() < 2 || lines.get(0).isBlank() || lines.get(1).isBlank()) return null;
      return new String[] {lines.get(0).trim(), lines.get(1).trim()};
    } catch (IOException missing) {
      return null;
    }
  }

  private static String[] awaitEndpoint(File portFile, Process started) throws IOException {
    for (int waited = 0; waited < START_TIMEOUT_MS; waited += START_POLL_MS) {
      String[] endpoint = readEndpoint(portFile);
      if (endpoint != null) return endpoint;
      if (!started.isAlive()) throw new IOException("the browser exited with code " + started.exitValue());
      try {
        Thread.sleep(START_POLL_MS);
      } catch (InterruptedException e) {
        Thread.currentThread().interrupt();
        break;
      }
    }
    started.destroy();
    throw new IOException("the browser did not open its DevTools port");
  }

  private static String findExecutable() {
    String chosen = System.getenv(ENV_BROWSER);
    if (chosen != null && !chosen.isBlank()) {
      if (chosen.equalsIgnoreCase(BROWSER_OFF)) return null;
      return new File(chosen).isFile() ? chosen : null;
    }
    for (String browser : WINDOWS_BROWSERS)
      for (String root : WINDOWS_ROOTS) {
        String folder = System.getenv(root);
        if (folder == null) continue;
        File candidate = new File(folder, browser);
        if (candidate.isFile()) return candidate.getPath();
      }
    String path = System.getenv("PATH");
    if (path != null)
      for (String folder : path.split(File.pathSeparator))
        for (String name : PATH_BROWSERS) {
          File candidate = new File(folder, name);
          if (candidate.isFile() && candidate.canExecute()) return candidate.getPath();
        }
    return null;
  }

  int port() { return port; }
  /** The loopback port android.net.LocalSocket connects to for "webview_devtools_remote_<pid>". */
  public int relayPort() { return relay.port(); }
  boolean owns(String targetId) { return targets.contains(targetId); }

  /** Opens a tab in its own (invisible) window, so no tab is a throttled background one. */
  String createTarget(int width, int height) throws IOException {
    try {
      JSONObject params = new JSONObject().put("url", INITIAL_PAGE).put("newWindow", true).put("width", width)
          .put("height", height);
      String id = browser.call("Target.createTarget", params, COMMAND_TIMEOUT_MS).getString("targetId");
      targets.add(id);
      return id;
    } catch (JSONException e) {
      throw new IOException("Target.createTarget: " + e.getMessage());
    }
  }

  void closeTarget(String id) {
    if (!targets.remove(id)) return;
    try {
      browser.send("Target.closeTarget", new JSONObject().put("targetId", id), null);
    } catch (JSONException impossible) {
      throw new IllegalStateException(impossible);
    }
  }

  String http(String method, String path) throws IOException { return http(port, method, path); }

  /** One request to the browser's DevTools HTTP endpoint; returns the body. */
  private static String http(int port, String method, String path) throws IOException {
    try (Socket socket = new Socket()) {
      socket.connect(new InetSocketAddress(InetAddress.getLoopbackAddress(), port), HTTP_TIMEOUT_MS);
      socket.setSoTimeout(HTTP_TIMEOUT_MS);
      OutputStream out = socket.getOutputStream();
      out.write((method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + port + HEAD_END)
          .getBytes(StandardCharsets.ISO_8859_1));
      out.flush();
      InputStream in = socket.getInputStream();
      String head = readHead(in);
      if (head == null) throw new IOException("DevTools closed the connection");
      int length = contentLength(head);
      byte[] body = in.readNBytes(length);
      if (body.length < length) throw new IOException("DevTools reply cut short");
      return new String(body, StandardCharsets.UTF_8);
    }
  }

  /** Reads an HTTP head including its blank line; null at a clean end of stream before any byte. */
  static String readHead(InputStream in) throws IOException {
    ByteArrayOutputStream head = new ByteArrayOutputStream();
    int matched = 0;
    while (matched < HEAD_END.length()) {
      int c = in.read();
      if (c < 0) {
        if (head.size() == 0) return null;
        throw new IOException("connection closed inside an HTTP head");
      }
      head.write(c);
      matched = c == HEAD_END.charAt(matched) ? matched + 1 : c == HEAD_END.charAt(0) ? 1 : 0;
    }
    return head.toString(StandardCharsets.ISO_8859_1);
  }

  static int contentLength(String head) {
    for (String line : head.split("\r\n"))
      if (line.regionMatches(true, 0, CONTENT_LENGTH, 0, CONTENT_LENGTH.length()))
        return Integer.parseInt(line.substring(CONTENT_LENGTH.length()).trim());
    return 0;
  }

  private void shutdown() {
    browser.send("Browser.close", null, null);
    if (process == null) return;
    try {
      if (!process.waitFor(CLOSE_WAIT_MS, java.util.concurrent.TimeUnit.MILLISECONDS)) process.destroy();
    } catch (InterruptedException e) {
      process.destroy();
    }
  }
}
