package com.venture.runtime.web;

import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Base64;

/**
 * An RFC 6455 client for the host browser's DevTools endpoint: plain ws:// on the
 * loopback interface, text messages only. The bundled Java runtime has no
 * java.net.http module, so the framing is done here.
 */
final class WebSocketClient implements Closeable {
  private static final int OPCODE_CONTINUATION = 0x0, OPCODE_TEXT = 0x1, OPCODE_BINARY = 0x2, OPCODE_CLOSE = 0x8,
      OPCODE_PING = 0x9, OPCODE_PONG = 0xA;
  private static final int FIN = 0x80, OPCODE_MASK = 0x0F, MASKED = 0x80, LENGTH_MASK = 0x7F;
  private static final int LENGTH_16 = 126, LENGTH_64 = 127, MAX_SHORT_LENGTH = 125, MAX_16_LENGTH = 0xFFFF;
  private static final int KEY_BYTES = 16, MASK_BYTES = 4;
  private static final int CONNECT_TIMEOUT_MS = 5000;
  // A screencast frame of a large page is a few megabytes of base64; anything far beyond is not DevTools.
  private static final long MAX_MESSAGE_BYTES = 256L * 1024 * 1024;
  private static final String HEAD_END = "\r\n\r\n";
  private static final String SWITCHING_PROTOCOLS = " 101 ";

  private final Socket socket;
  private final DataInputStream in;
  private final OutputStream out;
  private final SecureRandom random = new SecureRandom();
  private volatile boolean closed;

  WebSocketClient(int port, String path) throws IOException {
    socket = new Socket();
    socket.connect(new java.net.InetSocketAddress(InetAddress.getLoopbackAddress(), port), CONNECT_TIMEOUT_MS);
    socket.setTcpNoDelay(true);
    in = new DataInputStream(new java.io.BufferedInputStream(socket.getInputStream()));
    out = socket.getOutputStream();
    byte[] key = new byte[KEY_BYTES];
    random.nextBytes(key);
    // No Origin header: Chromium refuses DevTools sockets from web origins it was not told to allow.
    String request = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + port + "\r\nUpgrade: websocket\r\n"
        + "Connection: Upgrade\r\nSec-WebSocket-Key: " + Base64.getEncoder().encodeToString(key)
        + "\r\nSec-WebSocket-Version: 13" + HEAD_END;
    out.write(request.getBytes(StandardCharsets.ISO_8859_1));
    out.flush();
    String head = readHead();
    int lineEnd = head.indexOf("\r\n");
    String status = lineEnd < 0 ? head : head.substring(0, lineEnd);
    if (!status.contains(SWITCHING_PROTOCOLS)) {
      socket.close();
      throw new IOException("DevTools refused the WebSocket: " + status);
    }
  }

  private String readHead() throws IOException {
    StringBuilder head = new StringBuilder();
    while (head.length() < HEAD_END.length() || head.indexOf(HEAD_END, head.length() - HEAD_END.length()) < 0) {
      int c = in.read();
      if (c < 0) throw new EOFException("DevTools closed the connection during the handshake");
      head.append((char) c);
    }
    return head.toString();
  }

  /** Sends one text message. Safe from any thread. */
  void send(String text) throws IOException {
    write(OPCODE_TEXT, text.getBytes(StandardCharsets.UTF_8));
  }

  private synchronized void write(int opcode, byte[] payload) throws IOException {
    if (closed) throw new IOException("WebSocket closed");
    ByteArrayOutputStream frame = new ByteArrayOutputStream(payload.length + KEY_BYTES);
    frame.write(FIN | opcode);
    if (payload.length <= MAX_SHORT_LENGTH) {
      frame.write(MASKED | payload.length);
    } else if (payload.length <= MAX_16_LENGTH) {
      frame.write(MASKED | LENGTH_16);
      frame.write(payload.length >>> 8);
      frame.write(payload.length);
    } else {
      frame.write(MASKED | LENGTH_64);
      for (int shift = 56; shift >= 0; shift -= 8) frame.write((int) ((long) payload.length >>> shift));
    }
    byte[] mask = new byte[MASK_BYTES];
    random.nextBytes(mask);
    frame.write(mask, 0, MASK_BYTES);
    for (int i = 0; i < payload.length; i++) frame.write(payload[i] ^ mask[i % MASK_BYTES]);
    out.write(frame.toByteArray());
    out.flush();
  }

  /** Blocks for the next text message; null once the peer closed. One reader thread only. */
  String receive() throws IOException {
    ByteArrayOutputStream message = null;
    while (true) {
      int first;
      try {
        first = in.readUnsignedByte();
      } catch (EOFException end) {
        return null;
      }
      int second = in.readUnsignedByte();
      long length = second & LENGTH_MASK;
      if (length == LENGTH_16) length = in.readUnsignedShort();
      else if (length == LENGTH_64) length = in.readLong();
      if (length < 0 || length > MAX_MESSAGE_BYTES) throw new IOException("WebSocket frame of " + length + " bytes");
      byte[] mask = null;
      if ((second & MASKED) != 0) {
        mask = new byte[MASK_BYTES];
        in.readFully(mask);
      }
      byte[] payload = new byte[(int) length];
      in.readFully(payload);
      if (mask != null) for (int i = 0; i < payload.length; i++) payload[i] ^= mask[i % MASK_BYTES];
      int opcode = first & OPCODE_MASK;
      switch (opcode) {
        case OPCODE_PING -> write(OPCODE_PONG, payload);
        case OPCODE_PONG -> {}
        case OPCODE_CLOSE -> {
          return null;
        }
        case OPCODE_TEXT, OPCODE_BINARY, OPCODE_CONTINUATION -> {
          boolean last = (first & FIN) != 0;
          if (message == null && last) return new String(payload, StandardCharsets.UTF_8);
          if (message == null) message = new ByteArrayOutputStream(payload.length * 2);
          if (message.size() + (long) payload.length > MAX_MESSAGE_BYTES) throw new IOException("WebSocket message too large");
          message.write(payload, 0, payload.length);
          if (last) return message.toString(StandardCharsets.UTF_8);
        }
        default -> throw new IOException("WebSocket opcode " + opcode);
      }
    }
  }

  @Override
  public void close() {
    closed = true;
    try {
      socket.close();
    } catch (IOException ignored) {
      // Closing a dead socket has nothing left to release.
    }
  }
}
