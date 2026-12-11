package org.apache.http.impl;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.FilterOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import org.apache.http.ConnectionClosedException;
import org.apache.http.Header;
import org.apache.http.HttpEntity;
import org.apache.http.HttpEntityEnclosingRequest;
import org.apache.http.HttpException;
import org.apache.http.HttpRequest;
import org.apache.http.HttpResponse;
import org.apache.http.HttpVersion;
import org.apache.http.ProtocolException;
import org.apache.http.ProtocolVersion;
import org.apache.http.entity.BasicHttpEntity;
import org.apache.http.message.BasicHttpEntityEnclosingRequest;
import org.apache.http.message.BasicHttpRequest;
import org.apache.http.message.BasicRequestLine;
import org.apache.http.params.HttpConnectionParams;
import org.apache.http.params.HttpParams;
import org.apache.http.protocol.HTTP;

/** HTTP/1.x server side of one accepted socket (HttpCore 4.0's DefaultHttpServerConnection):
 * request heads and bodies in, response heads and bodies out, with Content-Length, chunked
 * and close-delimited framing. */
public class DefaultHttpServerConnection implements org.apache.http.HttpServerConnection {
  private volatile Socket socket;
  private volatile boolean open;
  private InputStream in;
  private OutputStream out;

  public void bind(Socket socket, HttpParams params) throws IOException {
    if (socket == null) throw new IllegalArgumentException("Socket may not be null");
    if (params == null) throw new IllegalArgumentException("HTTP parameters may not be null");
    socket.setTcpNoDelay(HttpConnectionParams.getTcpNoDelay(params));
    socket.setSoTimeout(HttpConnectionParams.getSoTimeout(params));
    int linger = HttpConnectionParams.getLinger(params);
    if (linger >= 0) socket.setSoLinger(linger > 0, linger);
    int buffer = HttpConnectionParams.getSocketBufferSize(params);
    if (buffer <= 0) buffer = 8192;
    this.socket = socket;
    in = new BufferedInputStream(socket.getInputStream(), buffer);
    out = new BufferedOutputStream(socket.getOutputStream(), buffer);
    open = true;
  }
  public Socket getSocket() { return socket; }
  public java.net.InetAddress getRemoteAddress() { Socket s = socket; return s == null ? null : s.getInetAddress(); }
  public int getRemotePort() { Socket s = socket; return s == null ? -1 : s.getPort(); }
  public java.net.InetAddress getLocalAddress() { Socket s = socket; return s == null ? null : s.getLocalAddress(); }
  public int getLocalPort() { Socket s = socket; return s == null ? -1 : s.getLocalPort(); }
  private void assertOpen() { if (!open) throw new IllegalStateException("Connection is not open"); }

  private String readLine(boolean first) throws IOException {
    ByteArrayOutputStream line = new ByteArrayOutputStream();
    for (;;) {
      int b = in.read();
      if (b < 0) {
        if (line.size() == 0) {
          if (first) throw new ConnectionClosedException("Client closed connection");
          throw new ConnectionClosedException("Connection closed in the middle of a message");
        }
        break;
      }
      if (b == '\n') break;
      line.write(b);
      if (line.size() > 65536) throw new IOException("Maximum line length limit exceeded");
    }
    String s = line.toString(StandardCharsets.ISO_8859_1);
    return s.endsWith("\r") ? s.substring(0, s.length() - 1) : s;
  }
  private static ProtocolVersion version(String text) throws ProtocolException {
    if (!text.startsWith("HTTP/")) throw new ProtocolException("Invalid HTTP version: " + text);
    int dot = text.indexOf('.', 5);
    try {
      int major = Integer.parseInt(text.substring(5, dot)), minor = Integer.parseInt(text.substring(dot + 1));
      return major == 1 && minor == 1 ? HttpVersion.HTTP_1_1 : major == 1 && minor == 0 ? HttpVersion.HTTP_1_0 : new HttpVersion(major, minor);
    } catch (RuntimeException e) { throw new ProtocolException("Invalid HTTP version: " + text); }
  }

  public HttpRequest receiveRequestHeader() throws HttpException, IOException {
    assertOpen();
    String line = readLine(true);
    while (line.isEmpty()) line = readLine(true);  // RFC 7230 3.5: ignore leading empty lines
    String[] parts = line.trim().split(" +");
    if (parts.length < 2 || parts.length > 3) throw new ProtocolException("Invalid request line: " + line);
    ProtocolVersion v = parts.length == 3 ? version(parts[2]) : HttpVersion.HTTP_0_9;
    BasicRequestLine requestLine = new BasicRequestLine(parts[0], parts[1], v);
    java.util.List<String[]> headers = new java.util.ArrayList<>();
    for (String h = readLine(false); !h.isEmpty(); h = readLine(false)) {
      if ((h.charAt(0) == ' ' || h.charAt(0) == '\t') && !headers.isEmpty()) {
        String[] last = headers.get(headers.size() - 1);
        last[1] = last[1] + ' ' + h.trim();
        continue;
      }
      int colon = h.indexOf(':');
      if (colon <= 0) throw new ProtocolException("Invalid header: " + h);
      headers.add(new String[] {h.substring(0, colon).trim(), h.substring(colon + 1).trim()});
      if (headers.size() > 1000) throw new IOException("Maximum header count exceeded");
    }
    boolean body = false;
    for (String[] h : headers)
      body |= h[0].equalsIgnoreCase(HTTP.CONTENT_LEN) || h[0].equalsIgnoreCase(HTTP.TRANSFER_ENCODING);
    BasicHttpRequest request = body ? new BasicHttpEntityEnclosingRequest(requestLine) : new BasicHttpRequest(requestLine);
    for (String[] h : headers) request.addHeader(h[0], h[1]);
    return request;
  }

  public void receiveRequestEntity(HttpEntityEnclosingRequest request) throws HttpException, IOException {
    if (request == null) throw new IllegalArgumentException("HTTP request may not be null");
    assertOpen();
    BasicHttpEntity entity = new BasicHttpEntity();
    Header te = request.getFirstHeader(HTTP.TRANSFER_ENCODING), cl = request.getFirstHeader(HTTP.CONTENT_LEN);
    if (te != null && HTTP.CHUNK_CODING.equalsIgnoreCase(te.getValue())) {
      entity.setChunked(true);
      entity.setContent(new ChunkedInput());
    } else if (cl != null) {
      long length;
      try { length = Long.parseLong(cl.getValue().trim()); }
      catch (NumberFormatException e) { throw new ProtocolException("Invalid content length: " + cl.getValue()); }
      if (length < 0) throw new ProtocolException("Negative content length: " + length);
      entity.setContentLength(length);
      entity.setContent(new LengthInput(length));
    } else {
      entity.setContent(in);
    }
    Header type = request.getFirstHeader(HTTP.CONTENT_TYPE), encoding = request.getFirstHeader(HTTP.CONTENT_ENCODING);
    if (type != null) entity.setContentType(type);
    if (encoding != null) entity.setContentEncoding(encoding);
    request.setEntity(entity);
  }

  public void sendResponseHeader(HttpResponse response) throws HttpException, IOException {
    if (response == null) throw new IllegalArgumentException("HTTP response may not be null");
    assertOpen();
    var status = response.getStatusLine();
    StringBuilder head = new StringBuilder().append(status.getProtocolVersion()).append(' ').append(status.getStatusCode());
    if (status.getReasonPhrase() != null) head.append(' ').append(status.getReasonPhrase());
    head.append("\r\n");
    for (Header h : response.getAllHeaders()) head.append(h.getName()).append(": ").append(h.getValue()).append("\r\n");
    head.append("\r\n");
    out.write(head.toString().getBytes(StandardCharsets.ISO_8859_1));
  }

  public void sendResponseEntity(HttpResponse response) throws HttpException, IOException {
    if (response == null) throw new IllegalArgumentException("HTTP response may not be null");
    assertOpen();
    HttpEntity entity = response.getEntity();
    if (entity == null) return;
    Header te = response.getFirstHeader(HTTP.TRANSFER_ENCODING), cl = response.getFirstHeader(HTTP.CONTENT_LEN);
    OutputStream body;
    if (te != null && HTTP.CHUNK_CODING.equalsIgnoreCase(te.getValue())) body = new ChunkedOutput(out);
    else if (cl != null) body = new LengthOutput(out, Long.parseLong(cl.getValue().trim()));
    else body = new FilterOutputStream(out) {
      @Override public void write(byte[] b, int off, int len) throws IOException { out.write(b, off, len); }
      @Override public void close() throws IOException { flush(); }
    };
    entity.writeTo(body);
    body.close();
  }

  public void flush() throws IOException { assertOpen(); out.flush(); }
  public boolean isOpen() { Socket s = socket; return open && s != null && !s.isClosed(); }
  public boolean isStale() {
    if (!isOpen()) return true;
    try {
      int timeout = socket.getSoTimeout();
      try {
        socket.setSoTimeout(1);
        in.mark(1);
        if (in.read() < 0) return true;
        in.reset();
        return false;
      } finally { socket.setSoTimeout(timeout); }
    } catch (java.net.SocketTimeoutException e) {
      return false;
    } catch (IOException e) {
      return true;
    }
  }
  public void setSocketTimeout(int timeout) {
    Socket s = socket;
    if (s != null) try { s.setSoTimeout(timeout); } catch (java.net.SocketException ignored) {}
  }
  public int getSocketTimeout() {
    Socket s = socket;
    if (s == null) return -1;
    try { return s.getSoTimeout(); } catch (java.net.SocketException e) { return -1; }
  }
  public void close() throws IOException {
    if (!open) return;
    open = false;
    Socket s = socket;
    try {
      out.flush();
      try { s.shutdownOutput(); } catch (IOException | UnsupportedOperationException ignored) {}
      try { s.shutdownInput(); } catch (IOException | UnsupportedOperationException ignored) {}
    } finally { s.close(); }
  }
  public void shutdown() throws IOException {
    open = false;
    Socket s = socket;
    if (s != null) s.close();
  }
  @Override public String toString() {
    Socket s = socket;
    return s == null ? "[Not bound]" : s.getRemoteSocketAddress() + "<->" + s.getLocalSocketAddress();
  }

  private final class LengthInput extends InputStream {
    private long left;
    LengthInput(long length) { left = length; }
    @Override public int read() throws IOException {
      if (left <= 0) return -1;
      int b = in.read();
      if (b >= 0) --left;
      return b;
    }
    @Override public int read(byte[] b, int off, int len) throws IOException {
      if (left <= 0) return -1;
      int n = in.read(b, off, (int) Math.min(len, left));
      if (n > 0) left -= n;
      return n;
    }
    @Override public int available() throws IOException { return (int) Math.min(in.available(), left); }
    @Override public void close() throws IOException { while (left > 0 && skip(left) > 0) {} }
  }
  private final class ChunkedInput extends InputStream {
    private long left;
    private boolean eof, started;
    private boolean next() throws IOException {
      if (eof) return false;
      if (left > 0) return true;
      if (started) readLine(false);  // CRLF after the previous chunk
      started = true;
      String size = readLine(false);
      int ext = size.indexOf(';');
      try { left = Long.parseLong((ext >= 0 ? size.substring(0, ext) : size).trim(), 16); }
      catch (NumberFormatException e) { throw new IOException("Bad chunk header: " + size); }
      if (left == 0) {
        eof = true;
        while (!readLine(false).isEmpty()) {}  // trailers
        return false;
      }
      return true;
    }
    @Override public int read() throws IOException {
      if (!next()) return -1;
      int b = in.read();
      if (b >= 0) --left;
      return b;
    }
    @Override public int read(byte[] b, int off, int len) throws IOException {
      if (!next()) return -1;
      int n = in.read(b, off, (int) Math.min(len, left));
      if (n > 0) left -= n;
      return n;
    }
    @Override public void close() throws IOException {
      byte[] skip = new byte[2048];
      while (read(skip, 0, skip.length) >= 0) {}
    }
  }
  private static final class LengthOutput extends FilterOutputStream {
    private long left;
    LengthOutput(OutputStream out, long length) { super(out); left = length; }
    @Override public void write(int b) throws IOException { if (left > 0) { out.write(b); --left; } }
    @Override public void write(byte[] b, int off, int len) throws IOException {
      int n = (int) Math.min(len, left);
      if (n > 0) { out.write(b, off, n); left -= n; }
    }
    @Override public void close() throws IOException { flush(); }
  }
  private static final class ChunkedOutput extends FilterOutputStream {
    private boolean closed;
    ChunkedOutput(OutputStream out) { super(out); }
    @Override public void write(int b) throws IOException { write(new byte[] {(byte) b}, 0, 1); }
    @Override public void write(byte[] b, int off, int len) throws IOException {
      if (closed) throw new IOException("Attempted write to closed stream.");
      if (len == 0) return;
      out.write((Integer.toHexString(len) + "\r\n").getBytes(StandardCharsets.ISO_8859_1));
      out.write(b, off, len);
      out.write('\r');
      out.write('\n');
    }
    @Override public void close() throws IOException {
      if (closed) return;
      closed = true;
      out.write("0\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1));
      flush();
    }
  }
}
