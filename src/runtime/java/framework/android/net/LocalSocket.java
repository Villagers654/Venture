package android.net;

import java.io.Closeable;
import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

// AOSP LocalSocket: an AF_UNIX socket. The one local service of a Quest that
// lives in the app's own process is its WebViews' DevTools endpoint
// ("webview_devtools_remote_<pid>"), which web view plugins (Vuplex) connect to;
// it is served by the host browser behind android.webkit.WebView when there is
// one. Any other name has no listener, so connect fails as it does on Android
// when nothing is bound to it: IOException, connection refused.
public class LocalSocket implements Closeable {
  private static final String WEBVIEW_DEVTOOLS_PREFIX = "webview_devtools_remote_";
  private static final int CONNECT_TIMEOUT_MS = 5000;
  private java.net.Socket devtools;
  public static final int SOCKET_DGRAM = 1;
  public static final int SOCKET_STREAM = 2;
  public static final int SOCKET_SEQPACKET = 3;
  private final int type;
  private boolean closed;
  private int timeout, receiveBufferSize = 65536, sendBufferSize = 65536;
  public LocalSocket() {
    this(SOCKET_STREAM);
  }
  public LocalSocket(int sockType) {
    if (sockType != SOCKET_DGRAM && sockType != SOCKET_STREAM && sockType != SOCKET_SEQPACKET)
      throw new IllegalArgumentException("unknown sockType");
    type = sockType;
  }
  public void connect(LocalSocketAddress endpoint) throws IOException {
    if (closed) throw new IOException("socket closed");
    String name = endpoint == null ? null : endpoint.getName();
    var browser = name != null && name.startsWith(WEBVIEW_DEVTOOLS_PREFIX)
        ? com.venture.runtime.web.HostBrowser.running() : null;
    if (browser == null) throw new IOException("Connection refused");
    java.net.Socket socket = new java.net.Socket();
    socket.connect(new java.net.InetSocketAddress(java.net.InetAddress.getLoopbackAddress(), browser.relayPort()),
        CONNECT_TIMEOUT_MS);
    socket.setTcpNoDelay(true);
    if (timeout > 0) socket.setSoTimeout(timeout);
    devtools = socket;
  }
  public void connect(LocalSocketAddress endpoint, int timeout) throws IOException {
    connect(endpoint);
  }
  public void bind(LocalSocketAddress bindpoint) throws IOException {
    if (closed) throw new IOException("socket closed");
    throw new IOException("Address not available");
  }
  public LocalSocketAddress getLocalSocketAddress() {
    return null;
  }
  public LocalSocketAddress getRemoteSocketAddress() {
    return null;
  }
  private java.net.Socket connected() throws IOException {
    if (devtools == null) throw new IOException("socket not connected");
    return devtools;
  }
  public InputStream getInputStream() throws IOException {
    return connected().getInputStream();
  }
  public OutputStream getOutputStream() throws IOException {
    return connected().getOutputStream();
  }
  @Override
  public void close() throws IOException {
    closed = true;
    if (devtools != null) devtools.close();
  }
  public void shutdownInput() throws IOException {
    connected().shutdownInput();
  }
  public void shutdownOutput() throws IOException {
    connected().shutdownOutput();
  }
  public void setReceiveBufferSize(int size) throws IOException {
    receiveBufferSize = size;
  }
  public int getReceiveBufferSize() throws IOException {
    return receiveBufferSize;
  }
  public void setSoTimeout(int n) throws IOException {
    timeout = n;
    if (devtools != null) devtools.setSoTimeout(n);
  }
  public int getSoTimeout() throws IOException {
    return timeout;
  }
  public void setSendBufferSize(int n) throws IOException {
    sendBufferSize = n;
  }
  public int getSendBufferSize() throws IOException {
    return sendBufferSize;
  }
  public boolean isBound() {
    return false;
  }
  public boolean isClosed() {
    return closed;
  }
  public boolean isConnected() {
    return devtools != null && devtools.isConnected();
  }
  public boolean isInputShutdown() {
    return devtools != null && devtools.isInputShutdown();
  }
  public boolean isOutputShutdown() {
    return devtools != null && devtools.isOutputShutdown();
  }
  public FileDescriptor getFileDescriptor() {
    return null;
  }
  @Override
  public String toString() {
    return super.toString() + " type=" + type;
  }
}
