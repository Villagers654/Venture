package com.venture.runtime.web;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * What an Android app finds behind the abstract socket "webview_devtools_remote_<pid>":
 * the DevTools endpoint of its own WebViews. Web view plugins (Vuplex 3D WebView)
 * connect to it to find their page, run scripts in it and send it pointer and key
 * input. This relay answers on a loopback port with the host browser's endpoint,
 * reduced to this process's pages and worded as Android's WebView words it.
 */
final class DevToolsRelay {
  private static final String PATH_JSON = "/json", PATH_LIST = "/json/list";
  // Android's endpoint has no host to name, so its page sockets read "ws:///devtools/page/<id>".
  private static final String ANDROID_SOCKET_PREFIX = "ws:///devtools/page/";
  private static final String FIELD_ID = "id", FIELD_TYPE = "type", FIELD_SOCKET = "webSocketDebuggerUrl",
      FIELD_FRONTEND = "devtoolsFrontendUrl", TYPE_PAGE = "page";
  private static final String HEADER_HOST = "host:", HEADER_ORIGIN = "origin:", HEADER_UPGRADE = "upgrade:";
  // Chromium's embedded server writes its headers without a space after the colon, and the
  // plugins parse the number as written.
  private static final String REPLY_OK = "HTTP/1.1 200 OK\r\nContent-Length:%d\r\nContent-Type:application/json; charset=UTF-8\r\n\r\n";
  private static final String REPLY_NOT_FOUND = "HTTP/1.1 404 Not Found\r\nContent-Length:0\r\n\r\n";
  private static final String LINE_END = "\r\n";
  private static final int CONNECT_TIMEOUT_MS = 5000, COPY_BUFFER_BYTES = 65536, BACKLOG = 16;

  private final HostBrowser browser;
  private final ServerSocket server;

  DevToolsRelay(HostBrowser browser) throws IOException {
    this.browser = browser;
    server = new ServerSocket(0, BACKLOG, InetAddress.getLoopbackAddress());
    Thread accept = new Thread(this::accept, "DevTools-relay");
    accept.setDaemon(true);
    accept.start();
  }

  int port() { return server.getLocalPort(); }

  private void accept() {
    while (!server.isClosed()) {
      try {
        Socket client = server.accept();
        Thread serve = new Thread(() -> serve(client), "DevTools-relay-client");
        serve.setDaemon(true);
        serve.start();
      } catch (IOException e) {
        if (!server.isClosed()) WebLog.warn("DevTools relay accept failed: " + e.getMessage());
      }
    }
  }

  private void serve(Socket client) {
    try (client) {
      client.setTcpNoDelay(true);
      InputStream in = client.getInputStream();
      OutputStream out = client.getOutputStream();
      for (String head; (head = HostBrowser.readHead(in)) != null;) {
        String[] lines = head.split(LINE_END);
        String[] request = lines[0].split(" ");
        String path = request.length > 1 ? request[1] : "";
        if (isUpgrade(lines)) {
          tunnel(client, in, out, lines);
          return;
        }
        byte[] body = path.startsWith(PATH_JSON) ? json(request[0], path) : null;
        if (body == null) {
          out.write(REPLY_NOT_FOUND.getBytes(StandardCharsets.ISO_8859_1));
        } else {
          out.write(String.format(REPLY_OK, body.length).getBytes(StandardCharsets.ISO_8859_1));
          out.write(body);
        }
        out.flush();
      }
    } catch (IOException e) {
      // The app closed its socket, or the browser went away: either ends this client.
    }
  }

  private static boolean isUpgrade(String[] lines) {
    for (String line : lines)
      if (line.regionMatches(true, 0, HEADER_UPGRADE, 0, HEADER_UPGRADE.length())) return true;
    return false;
  }

  /** The browser's answer for a /json request: page lists hold this process's pages only. */
  private byte[] json(String method, String path) throws IOException {
    String answer = browser.http(method, path);
    if (!path.equals(PATH_JSON) && !path.equals(PATH_LIST)) return answer.getBytes(StandardCharsets.UTF_8);
    try {
      JSONArray all = new JSONArray(answer), mine = new JSONArray();
      for (int i = 0; i < all.length(); i++) {
        JSONObject page = all.getJSONObject(i);
        String id = page.optString(FIELD_ID);
        if (!TYPE_PAGE.equals(page.optString(FIELD_TYPE)) || !browser.owns(id)) continue;
        page.put(FIELD_SOCKET, ANDROID_SOCKET_PREFIX + id);
        page.remove(FIELD_FRONTEND);
        mine.put(page);
      }
      return mine.toString().getBytes(StandardCharsets.UTF_8);
    } catch (JSONException e) {
      throw new IOException("unreadable DevTools page list: " + e.getMessage());
    }
  }

  /** Hands a WebSocket upgrade to the browser and copies bytes both ways until either side closes. */
  private void tunnel(Socket client, InputStream fromClient, OutputStream toClient, String[] lines) throws IOException {
    try (Socket upstream = new Socket()) {
      upstream.connect(new InetSocketAddress(InetAddress.getLoopbackAddress(), browser.port()), CONNECT_TIMEOUT_MS);
      upstream.setTcpNoDelay(true);
      // The browser checks Host against its own address and refuses web origins: name it as a local client.
      StringBuilder head = new StringBuilder(lines[0]).append(LINE_END).append("Host: 127.0.0.1:")
          .append(browser.port()).append(LINE_END);
      for (int i = 1; i < lines.length; i++) {
        String line = lines[i];
        if (line.isEmpty() || line.regionMatches(true, 0, HEADER_HOST, 0, HEADER_HOST.length())
            || line.regionMatches(true, 0, HEADER_ORIGIN, 0, HEADER_ORIGIN.length())) continue;
        head.append(line).append(LINE_END);
      }
      head.append(LINE_END);
      OutputStream toBrowser = upstream.getOutputStream();
      toBrowser.write(head.toString().getBytes(StandardCharsets.ISO_8859_1));
      toBrowser.flush();
      Thread back = new Thread(() -> {
        copy(upstreamInput(upstream), toClient);
        closeQuietly(client);
      }, "DevTools-relay-reply");
      back.setDaemon(true);
      back.start();
      copy(fromClient, toBrowser);
    }
  }

  private static InputStream upstreamInput(Socket upstream) {
    try {
      return upstream.getInputStream();
    } catch (IOException e) {
      return InputStream.nullInputStream();
    }
  }

  private static void copy(InputStream from, OutputStream to) {
    byte[] buffer = new byte[COPY_BUFFER_BYTES];
    try {
      for (int n; (n = from.read(buffer)) >= 0;) {
        to.write(buffer, 0, n);
        to.flush();
      }
    } catch (IOException closed) {
      // One side closing its socket is how a tunnel ends.
    }
  }

  private static void closeQuietly(Socket socket) {
    try {
      socket.close();
    } catch (IOException ignored) {
      // Already closed.
    }
  }
}
