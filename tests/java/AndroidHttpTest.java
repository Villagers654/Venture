package android.net;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.ResponseCache;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.zip.GZIPOutputStream;
import javax.net.ssl.HttpsURLConnection;

/** Exercise public Android URL semantics against a loopback-only HTTP server. */
public final class AndroidHttpTest {
  private static final byte[] PLAIN = "a compressed response ü\n".repeat(4096).getBytes(StandardCharsets.UTF_8);
  private static byte[] gzip;
  private static String base;
  private static int checks;

  private static void check(boolean ok, String what) {
    ++checks;
    if (!ok) throw new AssertionError(what);
  }
  private static void serve(HttpExchange request) throws IOException {
    try (request) {
      String path = request.getRequestURI().getPath();
      byte[] sent = request.getRequestBody().readAllBytes();
      String encoding = request.getRequestHeaders().getFirst("Accept-Encoding");
      boolean compressed = "gzip".equalsIgnoreCase(encoding);
      var headers = request.getResponseHeaders();
      headers.set("X-Asked", encoding == null ? "none" : encoding);
      headers.set("X-Written", Integer.toString(sent.length));
      headers.set("Content-Type", "text/plain");
      if (path.equals("/redirect")) {
        headers.set("Location", "/data");
        request.sendResponseHeaders(302, -1);
        return;
      }
      if ("HEAD".equals(request.getRequestMethod()) || path.equals("/empty") || path.equals("/unchanged")) {
        headers.set("Content-Encoding", "gzip");
        request.sendResponseHeaders(path.equals("/empty") ? 204 : path.equals("/unchanged") ? 304 : 200, -1);
        return;
      }
      if (compressed) headers.set("Content-Encoding", "GZip");
      byte[] data = compressed ? gzip : PLAIN;
      if (path.equals("/truncated")) data = Arrays.copyOf(gzip, gzip.length - 5);
      if (path.equals("/invalid")) data = new byte[]{10, 20, 30};
      request.sendResponseHeaders(path.equals("/error") ? 400 : 200, path.equals("/chunked") ? 0 : data.length);
      request.getResponseBody().write(data);
    }
  }
  private static HttpURLConnection open(String path) throws IOException {
    return (HttpURLConnection) new URL(base + path).openConnection();
  }
  private static void checkBody(HttpURLConnection c) throws IOException {
    check("gzip".equals(c.getHeaderField("X-Asked")), "negotiated gzip");
    check(c.getRequestProperty("aCcEpT-EnCoDiNg") == null, "automatic gzip is not an app request property");
    check(c.getContentEncoding() == null && c.getContentLength() == -1 && c.getContentLengthLong() == -1,
          "decoded metadata");
    check(c.getHeaderFields().keySet().stream().noneMatch(k ->
        "Content-Encoding".equalsIgnoreCase(k) || "Content-Length".equalsIgnoreCase(k)), "header map");
    check(c.getHeaderField(0).startsWith("HTTP/"), "status line");
    int types = 0;
    for (int i = 1; c.getHeaderFieldKey(i) != null; ++i) {
      String key = c.getHeaderFieldKey(i);
      check(!"Content-Encoding".equalsIgnoreCase(key) && !"Content-Length".equalsIgnoreCase(key), "indexed header");
      if ("Content-Type".equalsIgnoreCase(key) && "text/plain".equals(c.getHeaderField(i))) types++;
    }
    check(types == 1, "header index and value agree");
    try (InputStream in = c.getInputStream()) {
      check(c.getInputStream() == in && Arrays.equals(in.readAllBytes(), PLAIN), "single decoded stream");
    }
  }
  public static void main(String[] args) throws Exception {
    var out = new ByteArrayOutputStream();
    try (var packed = new GZIPOutputStream(out)) { packed.write(PLAIN); }
    gzip = out.toByteArray();
    var server = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
    server.createContext("/", AndroidHttpTest::serve);
    server.start();
    base = "http://127.0.0.1:" + server.getAddress().getPort();
    try {
      checkBody(open("/data"));
      checkBody((HttpURLConnection) new Network(1).openConnection(new URL(base + "/chunked")));
      checkBody((HttpURLConnection) new URL(base + "/data").openConnection(Proxy.NO_PROXY));
      var redirect = open("/redirect");
      checkBody(redirect);
      check("/data".equals(redirect.getURL().getPath()), "redirected URL");
      try (var in = new URL(base + "/data").openStream()) {
        check(Arrays.equals(PLAIN, in.readAllBytes()), "URL.openStream");
      }
      var post = open("/data");
      post.setDoOutput(true);
      post.setFixedLengthStreamingMode(4L);
      try (var stream = post.getOutputStream()) { stream.write(new byte[4]); }
      checkBody(post);
      check("4".equals(post.getHeaderField("X-Written")), "streaming request untouched");
      var explicit = open("/data");
      explicit.addRequestProperty("accept-encoding", "gzip");
      try (var in = explicit.getInputStream()) {
        check("gzip".equals(explicit.getRequestProperty("ACCEPT-ENCODING")), "explicit encoding stays visible");
        check(Arrays.equals(gzip, in.readAllBytes()) && explicit.getContentLengthLong() == gzip.length
            && "gzip".equalsIgnoreCase(explicit.getContentEncoding()), "explicit gzip exposes wire bytes");
      }
      for (String name : new String[]{"rAnGe", "ACCEPT-ENCODING"}) {
        var connection = open("/data");
        connection.setRequestProperty(name, name.equals("rAnGe") ? "bytes=0-" : "identity");
        try (var in = connection.getInputStream()) {
          check((name.equals("rAnGe") ? "bytes=0-" : "identity").equals(connection.getRequestProperty(name)),
              "explicit property stays visible for " + name);
          check(Arrays.equals(PLAIN, in.readAllBytes()) && connection.getContentLength() == PLAIN.length,
              "explicit request " + name);
        }
      }
      var head = open("/data");
      head.setRequestMethod("HEAD");
      check("none".equals(head.getHeaderField("X-Asked")) && head.getInputStream().read() == -1, "HEAD");
      var empty = open("/empty");
      check(empty.getResponseCode() == 204 && empty.getInputStream().read() == -1, "no content");
      var unchanged = open("/unchanged");
      check(unchanged.getResponseCode() == 304 && unchanged.getInputStream().read() == -1, "not modified");
      var error = open("/error");
      check(error.getErrorStream() == null && error.getResponseCode() == 400, "error status");
      try (var in = error.getErrorStream()) {
        check(Arrays.equals(PLAIN, in.readAllBytes()) && error.getContentLength() == -1, "error body");
      }
      for (String path : new String[]{"/invalid", "/truncated"}) {
        try (var in = open(path).getInputStream()) {
          try {
            in.readAllBytes();
            throw new AssertionError("expected gzip error " + path);
          } catch (IOException expected) {}
        }
      }
      ResponseCache previous = ResponseCache.getDefault();
      try {
        ResponseCache.setDefault(new ResponseCache() {
          @Override public java.net.CacheResponse get(java.net.URI uri, String method,
              java.util.Map<String, java.util.List<String>> fields) { return null; }
          @Override public java.net.CacheRequest put(java.net.URI uri, java.net.URLConnection c) { return null; }
        });
        var cached = open("/data");
        try (var in = cached.getInputStream()) {
          check("none".equals(cached.getHeaderField("X-Asked")) && Arrays.equals(PLAIN, in.readAllBytes()),
                "cache retains representation");
        }
      } finally { ResponseCache.setDefault(previous); }

      var tls = (HttpsURLConnection) new URL("https://example.invalid/test").openConnection();
      tls.setConnectTimeout(1234);
      var factory = tls.getSSLSocketFactory();
      tls.setSSLSocketFactory(factory);
      check(tls.getConnectTimeout() == 1234 && tls.getSSLSocketFactory() == factory, "HTTPS settings");
      tls.disconnect();

      var custom = new HttpURLConnection(new URL(base)) {
        public void connect() {}
        public void disconnect() {}
        public boolean usingProxy() { return false; }
      };
      URL appUrl = new URL(null, base, new java.net.URLStreamHandler() {
        @Override protected java.net.URLConnection openConnection(URL u) { return custom; }
      });
      check(appUrl.openConnection() == custom, "custom HTTP handler retained");
      try (var in = AndroidHttpTest.class.getResource("AndroidHttpTest.class").openStream()) {
        check(in.read() == 0xca, "non-HTTP resource");
      }
    } finally { server.stop(0); }
    System.out.println("AndroidHttpTest " + checks + " checks passed");
  }
}
