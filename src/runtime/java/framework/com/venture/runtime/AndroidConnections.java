package com.venture.runtime;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Authenticator;
import java.net.HttpURLConnection;
import java.net.ProtocolException;
import java.net.Proxy;
import java.net.ResponseCache;
import java.net.URL;
import java.net.URLConnection;
import java.security.Permission;
import java.security.Principal;
import java.security.cert.Certificate;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.zip.GZIPInputStream;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLPeerUnverifiedException;
import javax.net.ssl.SSLSession;
import javax.net.ssl.SSLSocketFactory;

/** Android's transparent gzip for app URL calls. The JDK still owns the connection and TLS. */
public final class AndroidConnections {
  private AndroidConnections() {}

  public static URLConnection openConnection(URL url) throws IOException {
    return adapt(url.openConnection());
  }
  public static URLConnection openConnection(URL url, Proxy proxy) throws IOException {
    return adapt(url.openConnection(proxy));
  }
  public static InputStream openStream(URL url) throws IOException {
    return openConnection(url).getInputStream();
  }
  private static URLConnection adapt(URLConnection connection) {
    // Leave app-supplied URL handlers and non-HTTP resources alone.
    if (!(connection instanceof HttpURLConnection http)
        || connection.getClass().getModule() != URL.class.getModule()) return connection;
    return http instanceof HttpsURLConnection tls ? new Secure(tls) : new Http(http);
  }

  // Reading the gzip header can block. Only do it on the first body read.
  private static final class Body extends InputStream {
    private final InputStream raw;
    private GZIPInputStream decoded;
    private boolean closed;
    Body(InputStream raw) { this.raw = raw; }
    private GZIPInputStream stream() throws IOException {
      if (closed) throw new IOException("Stream closed");
      if (decoded == null) decoded = new GZIPInputStream(raw, 8192);
      return decoded;
    }
    @Override public int read() throws IOException { return stream().read(); }
    @Override public int read(byte[] bytes, int offset, int length) throws IOException {
      Objects.checkFromIndexSize(offset, length, bytes.length);
      return length == 0 ? 0 : stream().read(bytes, offset, length);
    }
    @Override public long skip(long count) throws IOException { return count <= 0 ? 0 : stream().skip(count); }
    @Override public int available() throws IOException { return decoded == null ? 0 : decoded.available(); }
    @Override public void close() throws IOException {
      if (!closed) {
        closed = true;
        if (decoded != null) decoded.close();
        else raw.close();
      }
    }
  }

  private static final class Http extends HttpURLConnection {
    private final HttpURLConnection origin;
    private boolean prepared;
    private volatile boolean negotiated;
    private Body body;

    Http(HttpURLConnection origin) {
      super(origin.getURL());
      this.origin = origin;
    }
    private synchronized void prepare() {
      if (prepared) return;
      // Respect the caller's encoding, byte ranges and caches of wire bytes.
      if (!"HEAD".equalsIgnoreCase(origin.getRequestMethod())
          && origin.getRequestProperty("Accept-Encoding") == null && origin.getRequestProperty("Range") == null
          && ResponseCache.getDefault() == null) {
        origin.setRequestProperty("Accept-Encoding", "gzip");
        negotiated = true;
      }
      prepared = true;
    }
    private boolean decompress() {
      if (!negotiated || !"gzip".equalsIgnoreCase(origin.getContentEncoding())) return false;
      try {
        int code = origin.getResponseCode();
        return code >= 200 && code != 204 && code != 205 && code != 206 && code != 304
            && origin.getContentLengthLong() != 0;
      } catch (IOException ignored) {
        return false;
      }
    }
    private InputStream wrap(InputStream raw) {
      if (raw == null || !decompress()) return raw;
      synchronized (this) {
        if (body == null || raw != body.raw) body = new Body(raw);
        return body;
      }
    }
    private static boolean wireHeader(String name) {
      return "Content-Length".equalsIgnoreCase(name) || "Content-Encoding".equalsIgnoreCase(name);
    }
    @Override public void connect() throws IOException { prepare(); origin.connect(); }
    @Override public void disconnect() { origin.disconnect(); }
    @Override public OutputStream getOutputStream() throws IOException { prepare(); return origin.getOutputStream(); }
    @Override public InputStream getInputStream() throws IOException { prepare(); return wrap(origin.getInputStream()); }
    @Override public InputStream getErrorStream() { return wrap(origin.getErrorStream()); }
    @Override public int getResponseCode() throws IOException { prepare(); return origin.getResponseCode(); }
    @Override public String getResponseMessage() throws IOException { prepare(); return origin.getResponseMessage(); }

    @Override public String getHeaderField(String name) {
      prepare();
      return wireHeader(name) && decompress() ? null : origin.getHeaderField(name);
    }
    @Override public Map<String, List<String>> getHeaderFields() {
      prepare();
      var fields = origin.getHeaderFields();
      if (!decompress()) return fields;
      var copy = new LinkedHashMap<>(fields);
      copy.keySet().removeIf(Http::wireHeader);
      return Collections.unmodifiableMap(copy);
    }
    private int headerIndex(int index) {
      prepare();
      if (index <= 0 || !decompress()) return index;
      // Entry zero is the status line. Preserve repeated fields and wire order.
      for (int i = 1; ; ++i) {
        String key = origin.getHeaderFieldKey(i);
        if (key == null || (!wireHeader(key) && --index == 0)) return i;
      }
    }
    @Override public String getHeaderField(int i) { return origin.getHeaderField(headerIndex(i)); }
    @Override public String getHeaderFieldKey(int i) { return origin.getHeaderFieldKey(headerIndex(i)); }

    @Override public void setRequestMethod(String method) throws ProtocolException {
      origin.setRequestMethod(method);
    }
    @Override public String getRequestMethod() { return origin.getRequestMethod(); }
    @Override public void setInstanceFollowRedirects(boolean follow) { origin.setInstanceFollowRedirects(follow); }
    @Override public boolean getInstanceFollowRedirects() { return origin.getInstanceFollowRedirects(); }
    @Override public void setAuthenticator(Authenticator auth) { origin.setAuthenticator(auth); }
    @Override public void setFixedLengthStreamingMode(int size) { origin.setFixedLengthStreamingMode(size); }
    @Override public void setFixedLengthStreamingMode(long size) { origin.setFixedLengthStreamingMode(size); }
    @Override public void setChunkedStreamingMode(int size) { origin.setChunkedStreamingMode(size); }
    @Override public synchronized void setRequestProperty(String name, String value) {
      origin.setRequestProperty(name, value);
      if ("Accept-Encoding".equalsIgnoreCase(name)) negotiated = false;
    }
    @Override public synchronized void addRequestProperty(String name, String value) {
      // If a failed attempt left the request editable, the first explicit
      // value replaces the automatic one. Keep the flag if the JDK rejects it.
      if (negotiated && "Accept-Encoding".equalsIgnoreCase(name)) setRequestProperty(name, value);
      else origin.addRequestProperty(name, value);
    }
    @Override public synchronized String getRequestProperty(String name) {
      String value = origin.getRequestProperty(name);
      return negotiated && "Accept-Encoding".equalsIgnoreCase(name) ? null : value;
    }
    @Override public synchronized Map<String, List<String>> getRequestProperties() {
      // Let the JDK enforce its own connection-state checks first.
      var fields = origin.getRequestProperties();
      if (!negotiated) return fields;
      var copy = new LinkedHashMap<>(fields);
      copy.keySet().removeIf("Accept-Encoding"::equalsIgnoreCase);
      return Collections.unmodifiableMap(copy);
    }
    @Override public void setReadTimeout(int timeout) { origin.setReadTimeout(timeout); }
    @Override public int getReadTimeout() { return origin.getReadTimeout(); }
    @Override public void setConnectTimeout(int timeout) { origin.setConnectTimeout(timeout); }
    @Override public int getConnectTimeout() { return origin.getConnectTimeout(); }
    @Override public void setDoInput(boolean enabled) { origin.setDoInput(enabled); }
    @Override public boolean getDoInput() { return origin.getDoInput(); }
    @Override public void setDoOutput(boolean enabled) { origin.setDoOutput(enabled); }
    @Override public boolean getDoOutput() { return origin.getDoOutput(); }
    @Override public void setUseCaches(boolean enabled) { origin.setUseCaches(enabled); }
    @Override public boolean getUseCaches() { return origin.getUseCaches(); }
    @Override public void setDefaultUseCaches(boolean enabled) { origin.setDefaultUseCaches(enabled); }
    @Override public boolean getDefaultUseCaches() { return origin.getDefaultUseCaches(); }
    @Override public void setIfModifiedSince(long time) { origin.setIfModifiedSince(time); }
    @Override public long getIfModifiedSince() { return origin.getIfModifiedSince(); }
    @Override public void setAllowUserInteraction(boolean enabled) { origin.setAllowUserInteraction(enabled); }
    @Override public boolean getAllowUserInteraction() { return origin.getAllowUserInteraction(); }
    @Override public boolean usingProxy() { return origin.usingProxy(); }
    @Override public URL getURL() { return origin.getURL(); }
    @Override public Permission getPermission() throws IOException { return origin.getPermission(); }
    @Override public String toString() { return origin.toString(); }
  }

  // Keep the public HttpsURLConnection type, including the application's TLS settings.
  private static final class Secure extends HttpsURLConnection {
    private final HttpsURLConnection tls;
    private final Http http;

    Secure(HttpsURLConnection tls) {
      super(tls.getURL());
      this.tls = tls;
      this.http = new Http(tls);
    }
    @Override public void setRequestMethod(String method) throws ProtocolException {
      http.setRequestMethod(method);
    }
    @Override public String getRequestMethod() { return http.getRequestMethod(); }
    @Override public void setInstanceFollowRedirects(boolean follow) { http.setInstanceFollowRedirects(follow); }
    @Override public boolean getInstanceFollowRedirects() { return http.getInstanceFollowRedirects(); }
    @Override public void setAuthenticator(Authenticator auth) { http.setAuthenticator(auth); }
    @Override public void setFixedLengthStreamingMode(int size) { http.setFixedLengthStreamingMode(size); }
    @Override public void setFixedLengthStreamingMode(long size) { http.setFixedLengthStreamingMode(size); }
    @Override public void setChunkedStreamingMode(int size) { http.setChunkedStreamingMode(size); }
    @Override public void setRequestProperty(String name, String value) { http.setRequestProperty(name, value); }
    @Override public void addRequestProperty(String name, String value) { http.addRequestProperty(name, value); }
    @Override public String getRequestProperty(String name) { return http.getRequestProperty(name); }
    @Override public Map<String, List<String>> getRequestProperties() { return http.getRequestProperties(); }
    @Override public void setReadTimeout(int timeout) { http.setReadTimeout(timeout); }
    @Override public int getReadTimeout() { return http.getReadTimeout(); }
    @Override public void setConnectTimeout(int timeout) { http.setConnectTimeout(timeout); }
    @Override public int getConnectTimeout() { return http.getConnectTimeout(); }
    @Override public void setDoInput(boolean enabled) { http.setDoInput(enabled); }
    @Override public boolean getDoInput() { return http.getDoInput(); }
    @Override public void setDoOutput(boolean enabled) { http.setDoOutput(enabled); }
    @Override public boolean getDoOutput() { return http.getDoOutput(); }
    @Override public void setUseCaches(boolean enabled) { http.setUseCaches(enabled); }
    @Override public boolean getUseCaches() { return http.getUseCaches(); }
    @Override public void setDefaultUseCaches(boolean enabled) { http.setDefaultUseCaches(enabled); }
    @Override public boolean getDefaultUseCaches() { return http.getDefaultUseCaches(); }
    @Override public void setIfModifiedSince(long time) { http.setIfModifiedSince(time); }
    @Override public long getIfModifiedSince() { return http.getIfModifiedSince(); }
    @Override public void setAllowUserInteraction(boolean enabled) { http.setAllowUserInteraction(enabled); }
    @Override public boolean getAllowUserInteraction() { return http.getAllowUserInteraction(); }
    @Override public boolean usingProxy() { return http.usingProxy(); }
    @Override public URL getURL() { return http.getURL(); }
    @Override public Permission getPermission() throws IOException { return http.getPermission(); }
    @Override public String toString() { return http.toString(); }
    @Override public void connect() throws IOException { http.connect(); }
    @Override public void disconnect() { http.disconnect(); }
    @Override public InputStream getInputStream() throws IOException { return http.getInputStream(); }
    @Override public InputStream getErrorStream() { return http.getErrorStream(); }
    @Override public OutputStream getOutputStream() throws IOException { return http.getOutputStream(); }
    @Override public int getResponseCode() throws IOException { return http.getResponseCode(); }
    @Override public String getResponseMessage() throws IOException { return http.getResponseMessage(); }
    @Override public String getHeaderField(String name) { return http.getHeaderField(name); }
    @Override public String getHeaderField(int i) { return http.getHeaderField(i); }
    @Override public String getHeaderFieldKey(int i) { return http.getHeaderFieldKey(i); }
    @Override public Map<String, List<String>> getHeaderFields() { return http.getHeaderFields(); }

    @Override public void setHostnameVerifier(HostnameVerifier verifier) { tls.setHostnameVerifier(verifier); }
    @Override public HostnameVerifier getHostnameVerifier() { return tls.getHostnameVerifier(); }
    @Override public void setSSLSocketFactory(SSLSocketFactory factory) { tls.setSSLSocketFactory(factory); }
    @Override public SSLSocketFactory getSSLSocketFactory() { return tls.getSSLSocketFactory(); }
    @Override public String getCipherSuite() { return tls.getCipherSuite(); }
    @Override public Certificate[] getServerCertificates() throws SSLPeerUnverifiedException {
      return tls.getServerCertificates();
    }
    @Override public Certificate[] getLocalCertificates() { return tls.getLocalCertificates(); }
    @Override public Principal getPeerPrincipal() throws SSLPeerUnverifiedException {
      return tls.getPeerPrincipal();
    }
    @Override public Principal getLocalPrincipal() { return tls.getLocalPrincipal(); }
    @Override public Optional<SSLSession> getSSLSession() { return tls.getSSLSession(); }
  }
}
