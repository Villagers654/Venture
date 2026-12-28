package android.net;

import java.io.Closeable;
import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

// Only explicitly supported in-process Android services are reachable.
public class LocalSocket implements Closeable {
  public static final int SOCKET_DGRAM = 1;
  public static final int SOCKET_STREAM = 2;
  public static final int SOCKET_SEQPACKET = 3;
  private final int type;
  private boolean closed, inputShutdown, outputShutdown;
  private LocalSocketAddress remote;
  private InputStream input;
  private OutputStream output;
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
    if (remote != null) throw new IOException("already connected");
    if (type != SOCKET_STREAM || endpoint == null ||
        endpoint.getNamespace() != LocalSocketAddress.Namespace.ABSTRACT)
      throw new IOException("Connection refused");
    var connection = android.webkit.WebViewDevTools.connect(endpoint.getName());
    input = connection.input();
    output = connection.output();
    remote = endpoint;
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
    return remote;
  }
  public InputStream getInputStream() throws IOException {
    if (closed) throw new IOException("socket closed");
    if (remote == null) throw new IOException("socket not connected");
    return input;
  }
  public OutputStream getOutputStream() throws IOException {
    if (closed) throw new IOException("socket closed");
    if (remote == null) throw new IOException("socket not connected");
    return output;
  }
  @Override
  public void close() throws IOException {
    if (closed) return;
    closed = true;
    if (remote != null) {
      try { output.close(); } finally { input.close(); }
    }
  }
  public void shutdownInput() throws IOException {
    getInputStream().close();
    inputShutdown = true;
  }
  public void shutdownOutput() throws IOException {
    getOutputStream().close();
    outputShutdown = true;
  }
  public void setReceiveBufferSize(int size) throws IOException {
    receiveBufferSize = size;
  }
  public int getReceiveBufferSize() throws IOException {
    return receiveBufferSize;
  }
  public void setSoTimeout(int n) throws IOException {
    timeout = n;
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
    return remote != null;
  }
  public boolean isClosed() {
    return closed;
  }
  public boolean isConnected() {
    return remote != null;
  }
  public boolean isInputShutdown() {
    return inputShutdown;
  }
  public boolean isOutputShutdown() {
    return outputShutdown;
  }
  public FileDescriptor getFileDescriptor() {
    return null;
  }
  @Override
  public String toString() {
    return super.toString() + " type=" + type;
  }
}
