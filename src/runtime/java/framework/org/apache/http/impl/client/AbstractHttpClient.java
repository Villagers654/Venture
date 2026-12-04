package org.apache.http.impl.client;

import org.apache.http.Header;
import org.apache.http.HttpEntity;
import org.apache.http.HttpEntityEnclosingRequest;
import org.apache.http.HttpHost;
import org.apache.http.HttpRequest;
import org.apache.http.HttpResponse;
import org.apache.http.HttpVersion;
import org.apache.http.client.ClientProtocolException;
import org.apache.http.client.ResponseHandler;
import org.apache.http.client.methods.HttpRequestBase;
import org.apache.http.client.methods.HttpUriRequest;
import org.apache.http.conn.ClientConnectionManager;
import org.apache.http.entity.BasicHttpEntity;
import org.apache.http.message.BasicHttpResponse;
import org.apache.http.params.BasicHttpParams;
import org.apache.http.params.HttpConnectionParams;
import org.apache.http.params.HttpParams;
import org.apache.http.params.HttpProtocolParams;
import org.apache.http.protocol.HttpContext;
import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.URI;

/**
 * Android's legacy Apache HttpClient (org.apache.http.legacy, which Android
 * still gives apps that target API 27 or older), carried by the host's
 * HttpURLConnection: one connection per request, redirects followed as the
 * client's default redirect handler does.
 */
public abstract class AbstractHttpClient implements org.apache.http.client.HttpClient {
  private static final String[] REQUEST_PARAMETERS = {"http.connection.timeout", "http.socket.timeout",
      "http.useragent", "http.protocol.handle-redirects"};
  private HttpParams params;
  private final ClientConnectionManager manager;

  protected AbstractHttpClient(ClientConnectionManager manager, HttpParams params) {
    this.manager = manager != null ? manager : new ClientConnectionManager() {
      public void closeIdleConnections(long idletime, java.util.concurrent.TimeUnit unit) {}
      public void closeExpiredConnections() {}
      public void shutdown() {}
    };
    this.params = params;
  }
  public final synchronized HttpParams getParams() {
    if (params == null) params = new BasicHttpParams();
    return params;
  }
  public synchronized void setParams(HttpParams params) { this.params = params; }
  public final ClientConnectionManager getConnectionManager() { return manager; }

  public final HttpResponse execute(HttpUriRequest request) throws IOException {
    return execute(request, (HttpContext) null);
  }
  public final HttpResponse execute(HttpUriRequest request, HttpContext context) throws IOException {
    URI uri = request.getURI();
    if (uri == null || !uri.isAbsolute()) throw new ClientProtocolException("URI does not specify a valid host name: " + uri);
    return send(uri, request);
  }
  public final HttpResponse execute(HttpHost target, HttpRequest request) throws IOException {
    return execute(target, request, (HttpContext) null);
  }
  public final HttpResponse execute(HttpHost target, HttpRequest request, HttpContext context) throws IOException {
    String path = request.getRequestLine().getUri();
    URI uri;
    try {
      URI given = new URI(path);
      uri = given.isAbsolute() || target == null ? given
          : new URI(target.toURI() + (path.startsWith("/") ? path : "/" + path));
    } catch (java.net.URISyntaxException e) {
      throw new ClientProtocolException(e);
    }
    if (!uri.isAbsolute()) throw new ClientProtocolException("Target host must not be null");
    return send(uri, request);
  }
  public <T> T execute(HttpUriRequest request, ResponseHandler<? extends T> handler) throws IOException {
    return execute(request, handler, null);
  }
  public <T> T execute(HttpUriRequest request, ResponseHandler<? extends T> handler, HttpContext context)
      throws IOException {
    return handle(execute(request, context), handler);
  }
  public <T> T execute(HttpHost target, HttpRequest request, ResponseHandler<? extends T> handler) throws IOException {
    return execute(target, request, handler, null);
  }
  public <T> T execute(HttpHost target, HttpRequest request, ResponseHandler<? extends T> handler,
                       HttpContext context) throws IOException {
    return handle(execute(target, request, context), handler);
  }
  private static <T> T handle(HttpResponse response, ResponseHandler<? extends T> handler) throws IOException {
    try {
      return handler.handleResponse(response);
    } finally {
      HttpEntity entity = response.getEntity();
      if (entity != null) entity.consumeContent();
    }
  }

  private HttpResponse send(URI uri, HttpRequest request) throws IOException {
    HttpRequestBase abortable = request instanceof HttpRequestBase base ? base : null;
    if (abortable != null && abortable.isAborted()) throw new IOException("Request already aborted");
    String scheme = uri.getScheme() == null ? "" : uri.getScheme().toLowerCase(java.util.Locale.ROOT);
    if (!scheme.equals("http") && !scheme.equals("https")) throw new ClientProtocolException("Unsupported scheme: " + scheme);
    // The request's parameters over the client's, as the client's parameter stack reads them.
    HttpParams p = new BasicHttpParams();
    for (HttpParams source : new HttpParams[] {getParams(), request.getParams()})
      if (source != null)
        for (String name : REQUEST_PARAMETERS) {
          Object value = source.getParameter(name);
          if (value != null) p.setParameter(name, value);
        }
    String method = request.getRequestLine().getMethod();
    HttpURLConnection c = (HttpURLConnection) uri.toURL().openConnection();
    try {
      c.setConnectTimeout(Math.max(0, HttpConnectionParams.getConnectionTimeout(p)));
      c.setReadTimeout(Math.max(0, HttpConnectionParams.getSoTimeout(p)));
      c.setInstanceFollowRedirects(p.getBooleanParameter("http.protocol.handle-redirects", true));
      c.setUseCaches(false);
      c.setRequestMethod(method);
      String agent = HttpProtocolParams.getUserAgent(p);
      if (agent != null) c.setRequestProperty("User-Agent", agent);
      for (Header h : request.getAllHeaders()) {
        String name = h.getName();
        if (name.equalsIgnoreCase("Content-Length") || name.equalsIgnoreCase("Host")
            || name.equalsIgnoreCase("Transfer-Encoding") || name.equalsIgnoreCase("Connection")) continue;
        c.addRequestProperty(name, h.getValue());
      }
      HttpEntity body = request instanceof HttpEntityEnclosingRequest e ? e.getEntity() : null;
      if (body != null) {
        if (body.getContentType() != null && c.getRequestProperty("Content-Type") == null)
          c.setRequestProperty("Content-Type", body.getContentType().getValue());
        if (body.getContentEncoding() != null && c.getRequestProperty("Content-Encoding") == null)
          c.setRequestProperty("Content-Encoding", body.getContentEncoding().getValue());
        c.setDoOutput(true);
        long length = body.getContentLength();
        if (length >= 0) c.setFixedLengthStreamingMode(length);
        else c.setChunkedStreamingMode(0);
      }
      if (abortable != null) abortable.ventureAbortHook(c::disconnect);
      if (body != null) {
        try (java.io.OutputStream out = c.getOutputStream()) {
          body.writeTo(out);
        }
      }
      int code = c.getResponseCode();
      if (code < 0) throw new ClientProtocolException("Invalid HTTP response");
      BasicHttpResponse response = new BasicHttpResponse(HttpVersion.HTTP_1_1, code, c.getResponseMessage());
      for (int i = 0;; ++i) {
        String name = c.getHeaderFieldKey(i), value = c.getHeaderField(i);
        if (name == null && value == null) break;
        if (name != null) response.addHeader(name, value);
      }
      java.io.InputStream in;
      try {
        in = c.getInputStream();
      } catch (IOException errorStatus) {
        in = c.getErrorStream();
      }
      if (in != null && !method.equals("HEAD")) {
        BasicHttpEntity entity = new BasicHttpEntity();
        entity.setContent(in);
        entity.setContentLength(c.getContentLengthLong());
        entity.setContentType(c.getContentType());
        entity.setContentEncoding(c.getContentEncoding());
        response.setEntity(entity);
      } else if (in != null) {
        in.close();
      }
      return response;
    } catch (IOException e) {
      c.disconnect();
      if (abortable != null && abortable.isAborted()) throw new IOException("Request aborted", e);
      throw e;
    } finally {
      if (abortable != null) abortable.ventureAbortHook(null);
    }
  }
}
