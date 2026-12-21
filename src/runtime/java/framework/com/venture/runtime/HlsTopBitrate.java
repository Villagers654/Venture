package com.venture.runtime;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLConnection;
import java.net.URLStreamHandler;
import java.nio.charset.StandardCharsets;
import java.security.Permission;
import java.security.cert.Certificate;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLPeerUnverifiedException;
import javax.net.ssl.SSLSocketFactory;

/**
 * Keeps only the highest-bandwidth variant of each resolution in HLS master
 * playlists, so adaptive players (ExoPlayer) do not start or dip into a
 * lower-bitrate copy of the same picture. A PC link has the bandwidth; a
 * Quest's on-device estimate is what these ladders are tuned for.
 *
 * Removed lines are overwritten with '#' comment padding of the same length,
 * so Content-Length and byte ranges stay valid. On by default; set
 * VENTURE_HLS_TOP_BITRATE=0 to turn off.
 */
public final class HlsTopBitrate {
  private static final String ENV = "VENTURE_HLS_TOP_BITRATE";
  private static final String STREAM_INF = "#EXT-X-STREAM-INF:";
  private static final String PLAYLIST_SUFFIX = ".m3u8";
  private static final int MAX_PLAYLIST_BYTES = 8 << 20;
  private HlsTopBitrate() {}

  public static void install() {
    if ("0".equals(System.getenv(ENV))) return;
    try {
      // Created before the factory: these URLs carry the JDK's own handlers,
      // and URL(context, spec) inherits a same-protocol context's handler.
      final URL httpsBase = new URL("https://venture.invalid/");
      final URL httpBase = new URL("http://venture.invalid/");
      URL.setURLStreamHandlerFactory(protocol -> {
        if (!"https".equals(protocol) && !"http".equals(protocol)) return null;
        final URL base = "https".equals(protocol) ? httpsBase : httpBase;
        return new URLStreamHandler() {
          @Override protected URLConnection openConnection(URL u) throws IOException {
            return wrap(new URL(base, u.toExternalForm()).openConnection());
          }
          @Override protected URLConnection openConnection(URL u, java.net.Proxy proxy) throws IOException {
            return wrap(new URL(base, u.toExternalForm()).openConnection(proxy));
          }
        };
      });
    } catch (IOException | Error e) {
      RuntimeEnvironment.host().log(5, "venture", "HLS top-bitrate filter not installed: " + e);
    }
  }

  private static URLConnection wrap(URLConnection c) {
    if (!(c instanceof HttpsURLConnection https)) return c;
    String path = c.getURL().getPath();
    if (path == null || !path.endsWith(PLAYLIST_SUFFIX)) return c;
    return new Filtered(https);
  }

  /** The playlist with lower duplicates of each resolution padded out; the input when nothing changes. */
  static byte[] filter(byte[] body) {
    String text = new String(body, StandardCharsets.ISO_8859_1);  // byte-for-byte
    if (!text.contains(STREAM_INF)) return body;
    String[] lines = text.split("\n", -1);
    Map<String, Long> best = new HashMap<>();
    for (String line : lines) {
      if (!line.startsWith(STREAM_INF)) continue;
      String key = group(line);
      long bandwidth = attribute(line, "BANDWIDTH");
      if (key != null && bandwidth >= 0) best.merge(key, bandwidth, Math::max);
    }
    boolean changed = false;
    Map<String, Boolean> kept = new HashMap<>();
    for (int i = 0; i < lines.length; ++i) {
      if (!lines[i].startsWith(STREAM_INF)) continue;
      String key = group(lines[i]);
      long bandwidth = attribute(lines[i], "BANDWIDTH");
      if (key == null || bandwidth < 0) continue;
      // Keep the first variant at the group's top bandwidth; pad out the rest.
      if (bandwidth == best.get(key) && kept.putIfAbsent(key, true) == null) continue;
      lines[i] = pad(lines[i]);
      for (int j = i + 1; j < lines.length; ++j) {
        if (lines[j].isBlank()) continue;
        if (!lines[j].startsWith("#")) lines[j] = pad(lines[j]);  // its URI line
        break;
      }
      changed = true;
    }
    if (!changed) return body;
    byte[] out = String.join("\n", lines).getBytes(StandardCharsets.ISO_8859_1);
    return out.length == body.length ? out : body;
  }
  private static String group(String line) {
    String resolution = text(line, "RESOLUTION");
    if (resolution == null) return null;
    String rate = text(line, "FRAME-RATE");
    return resolution + "@" + (rate == null ? "" : rate);
  }
  private static String text(String line, String name) {
    int at = line.indexOf("," + name + "=");
    if (at < 0) at = line.indexOf(":" + name + "=");
    if (at < 0) return null;
    int start = at + name.length() + 2;
    if (start < line.length() && line.charAt(start) == '"') {
      int end = line.indexOf('"', start + 1);
      return end < 0 ? null : line.substring(start + 1, end);
    }
    int end = line.indexOf(',', start);
    return line.substring(start, end < 0 ? line.length() : end).trim();
  }
  private static long attribute(String line, String name) {
    try {
      String value = text(line, name);
      return value == null ? -1 : Long.parseLong(value);
    } catch (NumberFormatException e) {
      return -1;
    }
  }
  private static String pad(String line) {
    boolean cr = line.endsWith("\r");
    int length = line.length() - (cr ? 1 : 0);
    if (length == 0) return line;
    return "#" + " ".repeat(length - 1) + (cr ? "\r" : "");
  }

  /** An HTTPS connection whose successful body is filtered; everything else is the JDK's. */
  private static final class Filtered extends HttpsURLConnection {
    private final HttpsURLConnection c;
    private InputStream body;
    Filtered(HttpsURLConnection c) { super(c.getURL()); this.c = c; }

    @Override public InputStream getInputStream() throws IOException {
      if (body != null) return body;
      InputStream in = c.getInputStream();
      String encoding = c.getContentEncoding();
      if (encoding != null && !"identity".equalsIgnoreCase(encoding)) return body = in;
      byte[] bytes;
      try (in) {
        bytes = in.readNBytes(MAX_PLAYLIST_BYTES + 1);
      }
      if (bytes.length <= MAX_PLAYLIST_BYTES) {
        byte[] filtered = filter(bytes);
        if (filtered != bytes)
          RuntimeEnvironment.host().log(4, "venture", "HLS: kept the top-bitrate variant of each resolution in " + c.getURL().getPath());
        bytes = filtered;
      }
      return body = new ByteArrayInputStream(bytes);
    }

    @Override public void connect() throws IOException { c.connect(); }
    @Override public void disconnect() { c.disconnect(); }
    @Override public boolean usingProxy() { return c.usingProxy(); }
    @Override public String getCipherSuite() { return c.getCipherSuite(); }
    @Override public Certificate[] getLocalCertificates() { return c.getLocalCertificates(); }
    @Override public Certificate[] getServerCertificates() throws SSLPeerUnverifiedException { return c.getServerCertificates(); }
    @Override public void setHostnameVerifier(HostnameVerifier v) { c.setHostnameVerifier(v); }
    @Override public HostnameVerifier getHostnameVerifier() { return c.getHostnameVerifier(); }
    @Override public void setSSLSocketFactory(SSLSocketFactory f) { c.setSSLSocketFactory(f); }
    @Override public SSLSocketFactory getSSLSocketFactory() { return c.getSSLSocketFactory(); }
    @Override public URL getURL() { return c.getURL(); }
    @Override public void setRequestMethod(String method) throws java.net.ProtocolException { c.setRequestMethod(method); }
    @Override public String getRequestMethod() { return c.getRequestMethod(); }
    @Override public int getResponseCode() throws IOException { return c.getResponseCode(); }
    @Override public String getResponseMessage() throws IOException { return c.getResponseMessage(); }
    @Override public InputStream getErrorStream() { return c.getErrorStream(); }
    @Override public OutputStream getOutputStream() throws IOException { return c.getOutputStream(); }
    @Override public void setInstanceFollowRedirects(boolean follow) { c.setInstanceFollowRedirects(follow); }
    @Override public boolean getInstanceFollowRedirects() { return c.getInstanceFollowRedirects(); }
    @Override public void setFixedLengthStreamingMode(int length) { c.setFixedLengthStreamingMode(length); }
    @Override public void setFixedLengthStreamingMode(long length) { c.setFixedLengthStreamingMode(length); }
    @Override public void setChunkedStreamingMode(int chunk) { c.setChunkedStreamingMode(chunk); }
    @Override public void setConnectTimeout(int timeout) { c.setConnectTimeout(timeout); }
    @Override public int getConnectTimeout() { return c.getConnectTimeout(); }
    @Override public void setReadTimeout(int timeout) { c.setReadTimeout(timeout); }
    @Override public int getReadTimeout() { return c.getReadTimeout(); }
    @Override public void setDoInput(boolean v) { c.setDoInput(v); }
    @Override public boolean getDoInput() { return c.getDoInput(); }
    @Override public void setDoOutput(boolean v) { c.setDoOutput(v); }
    @Override public boolean getDoOutput() { return c.getDoOutput(); }
    @Override public void setUseCaches(boolean v) { c.setUseCaches(v); }
    @Override public boolean getUseCaches() { return c.getUseCaches(); }
    @Override public void setIfModifiedSince(long v) { c.setIfModifiedSince(v); }
    @Override public long getIfModifiedSince() { return c.getIfModifiedSince(); }
    @Override public void setAllowUserInteraction(boolean v) { c.setAllowUserInteraction(v); }
    @Override public boolean getAllowUserInteraction() { return c.getAllowUserInteraction(); }
    @Override public void setRequestProperty(String k, String v) { c.setRequestProperty(k, v); }
    @Override public void addRequestProperty(String k, String v) { c.addRequestProperty(k, v); }
    @Override public String getRequestProperty(String k) { return c.getRequestProperty(k); }
    @Override public Map<String, List<String>> getRequestProperties() { return c.getRequestProperties(); }
    @Override public String getHeaderField(String name) { return c.getHeaderField(name); }
    @Override public String getHeaderField(int n) { return c.getHeaderField(n); }
    @Override public String getHeaderFieldKey(int n) { return c.getHeaderFieldKey(n); }
    @Override public Map<String, List<String>> getHeaderFields() { return c.getHeaderFields(); }
    @Override public long getHeaderFieldDate(String name, long fallback) { return c.getHeaderFieldDate(name, fallback); }
    @Override public int getContentLength() { return c.getContentLength(); }
    @Override public long getContentLengthLong() { return c.getContentLengthLong(); }
    @Override public String getContentType() { return c.getContentType(); }
    @Override public String getContentEncoding() { return c.getContentEncoding(); }
    @Override public long getDate() { return c.getDate(); }
    @Override public long getExpiration() { return c.getExpiration(); }
    @Override public long getLastModified() { return c.getLastModified(); }
    @Override public Permission getPermission() throws IOException { return c.getPermission(); }
    @Override public String toString() { return c.toString(); }
  }
}
