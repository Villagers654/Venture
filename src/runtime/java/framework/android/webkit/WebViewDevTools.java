package android.webkit;

import java.io.*;
import java.lang.ref.WeakReference;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.*;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import org.json.*;

import static java.nio.charset.StandardCharsets.UTF_8;

/**
 * Process-local subset of Android WebView's DevTools socket. Vuplex discovers
 * unattached pages over HTTP, then opens a second connection for the WebSocket.
 * No host socket or externally accessible debugging port is involved.
 */
public final class WebViewDevTools {
  private static final String NAME = "webview_devtools_remote";
  private static final String PATH = "/devtools/page/";
  private static final Map<String, Page> pages = new LinkedHashMap<>();
  private static final Set<Thread> connections = new HashSet<>();
  private static long nextId;
  private static boolean enabled;

  private WebViewDevTools() {}

  static final class Page extends WeakReference<WebView> {
    final String id;
    String url = "about:blank", title = "";
    Thread owner;

    Page(WebView view) {
      super(view);
      id = Long.toString(++nextId);
    }
  }

  static synchronized Page register(WebView view) {
    pages.values().removeIf(page -> page.get() == null);
    Page page = new Page(view);
    pages.put(page.id, page);
    return page;
  }

  // Publish navigation state on the view thread. Discovery must never read
  // mutable history from the client's background thread.
  static synchronized void update(Page page, String url, String title) {
    page.url = url;
    page.title = title;
  }

  static synchronized void unregister(Page page) {
    pages.remove(page.id);
    if (page.owner != null) page.owner.interrupt();
  }

  static synchronized void setEnabled(boolean value) {
    enabled = value;
    if (!enabled) connections.forEach(Thread::interrupt);
  }

  public record Connection(InputStream input, OutputStream output) {}

  public static synchronized Connection connect(String name) throws IOException {
    if (!enabled || !(NAME.equals(name) || (NAME + "_" + android.os.Process.myPid()).equals(name)))
      throw new IOException("Connection refused");
    var requests = new PipedInputStream(65536);
    var responses = new PipedInputStream(65536);
    // Socket writes are visible even when the client does not call flush().
    var client = new Connection(responses, new PipedOutputStream(requests) {
      @Override public void write(int b) throws IOException {
        super.write(b);
        flush();
      }
      @Override public void write(byte[] b, int off, int len) throws IOException {
        super.write(b, off, len);
        flush();
      }
    });
    var server = new PipedOutputStream(responses);
    Thread worker = Thread.ofVirtual().name("WebView DevTools").unstarted(() -> {
      try (requests; server) {
        serve(new DataInputStream(requests), new DataOutputStream(server));
      } catch (IOException | JSONException ignored) {
        // The peer disconnected or sent a malformed request.
      } finally {
        synchronized (WebViewDevTools.class) { connections.remove(Thread.currentThread()); }
      }
    });
    connections.add(worker);
    worker.start();
    return client;
  }

  private static synchronized String list(String host) throws JSONException {
    JSONArray targets = new JSONArray();
    for (Page page : pages.values()) {
      if (!enabled || page.get() == null) continue;
      JSONObject target = new JSONObject().put("id", page.id).put("type", "page")
          .put("title", page.title).put("url", page.url)
          .put("description", new JSONObject().put("attached", page.owner != null)
              .put("visible", true).put("empty", false).toString());
      if (page.owner == null) target.put("webSocketDebuggerUrl", "ws://" + host + PATH + page.id);
      targets.put(target);
    }
    return targets.toString();
  }

  private static synchronized Page attach(String path) {
    if (!enabled || !path.startsWith(PATH)) return null;
    Page page = pages.get(path.substring(PATH.length()));
    if (page == null || page.get() == null || page.owner != null || Thread.currentThread().isInterrupted()) return null;
    page.owner = Thread.currentThread();
    return page;
  }

  private static void serve(DataInputStream in, DataOutputStream out) throws IOException, JSONException {
    StringBuilder header = new StringBuilder();
    while (true) {
      if (header.length() >= 16384 || Thread.currentThread().isInterrupted()) return;
      int c = in.readUnsignedByte();
      if (c == '\n' && !header.isEmpty() && header.charAt(header.length() - 1) == '\n') break;
      if (c != '\r') header.append((char) c);
    }
    String[] lines = header.toString().split("\n");
    if (lines.length == 0) return;
    String[] request = lines[0].split(" ");
    if (request.length < 3 || !request[0].equals("GET")) return;
    String path = request[1].split("\\?", 2)[0];
    Map<String, String> fields = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
    for (int i = 1; i < lines.length; ++i) {
      String line = lines[i];
      int colon = line.indexOf(':');
      if (colon > 0) fields.put(line.substring(0, colon), line.substring(colon + 1).trim());
    }
    if (path.equals("/json") || path.equals("/json/") || path.equals("/json/list")) {
      byte[] body = list(fields.getOrDefault("Host", "localhost")).getBytes(UTF_8);
      out.writeBytes("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=UTF-8\r\n"
          + "Connection: close\r\nContent-Length: " + body.length + "\r\n\r\n");
      out.write(body);
      return;
    }
    String key = fields.get("Sec-WebSocket-Key");
    Page page = key != null && "websocket".equalsIgnoreCase(fields.get("Upgrade")) ? attach(path) : null;
    if (page == null) {
      out.writeBytes("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
      return;
    }
    try {
      String challenge = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
      byte[] digest = MessageDigest.getInstance("SHA-1").digest(challenge.getBytes(UTF_8));
      out.writeBytes("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
          + "Sec-WebSocket-Accept: " + Base64.getEncoder().encodeToString(digest) + "\r\n\r\n");
      out.flush();
      messages(page, in, out);
    } catch (NoSuchAlgorithmException impossible) {
      throw new AssertionError(impossible);
    } finally {
      synchronized (WebViewDevTools.class) { page.owner = null; }
    }
  }

  private static void messages(Page page, DataInputStream in, DataOutputStream out)
      throws IOException, JSONException {
    while (!Thread.currentThread().isInterrupted()) {
      int opcode = in.readUnsignedByte();
      int size = in.readUnsignedByte();
      if ((size & 128) == 0) return;
      long length = size & 127;
      if (length == 126) length = in.readUnsignedShort();
      else if (length == 127) length = in.readLong();
      if (length < 0 || length > 1024 * 1024) return;
      byte[] mask = new byte[4], body = new byte[(int) length];
      in.readFully(mask);
      in.readFully(body);
      for (int i = 0; i < body.length; ++i) body[i] ^= mask[i % 4];
      if (opcode == 0x88 || opcode == 0x89) {
        if (length > 125) return;
        out.writeByte(opcode == 0x88 ? 0x88 : 0x8a);
      } else if (opcode == 0x81) {
        JSONObject command = new JSONObject(new String(body, UTF_8));
        body = dispatch(page, command).toString().getBytes(UTF_8);
        out.writeByte(0x81);
      } else return;
      if (body.length < 126) out.writeByte(body.length);
      else if (body.length <= 65535) {
        out.writeByte(126);
        out.writeShort(body.length);
      } else {
        out.writeByte(127);
        out.writeLong(body.length);
      }
      out.write(body);
      out.flush();
      if (opcode == 0x88) return;
    }
  }

  private static JSONObject dispatch(Page page, JSONObject command) throws JSONException, IOException {
    JSONObject reply = new JSONObject().put("id", command.get("id"));
    JSONObject result = new JSONObject();
    WebView view = page.get();
    if (view == null) throw new EOFException();
    switch (command.getString("method")) {
      case "Page.enable", "Runtime.enable" -> {}
      case "Page.reload" -> view.post(view::reload);
      case "Runtime.evaluate" -> {
        String expression = command.getJSONObject("params").getString("expression");
        var response = new CompletableFuture<String>();
        view.post(() -> view.evaluateJavascript(expression, response::complete));
        String json;
        try {
          json = response.get(10, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
          throw new InterruptedIOException();
        } catch (java.util.concurrent.ExecutionException | java.util.concurrent.TimeoutException e) {
          return reply.put("error", new JSONObject().put("code", -32000).put("message", "Evaluation failed"));
        }
        Object value = new JSONTokener(json).nextValue();
        String type = value instanceof Number ? "number" : value instanceof Boolean ? "boolean"
            : value instanceof String ? "string" : "object";
        JSONObject remote = new JSONObject().put("type", type).put("value", value);
        if (value == JSONObject.NULL) remote.put("subtype", "null");
        result.put("result", remote);
      }
      default -> {
        return reply.put("error", new JSONObject().put("code", -32601).put("message", "Method not found"));
      }
    }
    return reply.put("result", result);
  }
}
