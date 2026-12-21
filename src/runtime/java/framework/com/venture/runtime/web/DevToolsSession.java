package com.venture.runtime.web;

import java.io.Closeable;
import java.io.IOException;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * One Chrome DevTools Protocol connection (the browser's, or a page's): numbered
 * commands with their replies, and events. Replies and events arrive on this
 * session's reader thread.
 */
final class DevToolsSession implements Closeable {
  interface Listener {
    void onEvent(String method, JSONObject params);
    void onClosed();
  }

  static final String FIELD_ID = "id", FIELD_METHOD = "method", FIELD_PARAMS = "params", FIELD_RESULT = "result",
      FIELD_ERROR = "error";

  private final WebSocketClient socket;
  private final Listener listener;
  private final AtomicInteger nextId = new AtomicInteger();
  private final Map<Integer, Consumer<JSONObject>> pending = new ConcurrentHashMap<>();
  private volatile boolean closed;

  DevToolsSession(int port, String path, String name, Listener listener) throws IOException {
    socket = new WebSocketClient(port, path);
    this.listener = listener;
    Thread reader = new Thread(this::read, "DevTools-" + name);
    reader.setDaemon(true);
    reader.start();
  }

  private void read() {
    try {
      for (String text; (text = socket.receive()) != null;) dispatch(text);
    } catch (IOException e) {
      if (!closed) WebLog.warn("DevTools connection lost: " + e.getMessage());
    } finally {
      closed = true;
      socket.close();
      // A command still waiting never gets its reply: answer it with an error so no caller hangs.
      for (Integer id : pending.keySet()) {
        Consumer<JSONObject> reply = pending.remove(id);
        if (reply != null) deliver(reply, closedReply());
      }
      if (listener != null) listener.onClosed();
    }
  }

  private static JSONObject closedReply() {
    try {
      return new JSONObject().put(FIELD_ERROR, new JSONObject().put("message", "DevTools connection closed"));
    } catch (JSONException impossible) {
      throw new IllegalStateException(impossible);
    }
  }

  private void dispatch(String text) {
    try {
      JSONObject message = new JSONObject(text);
      if (message.has(FIELD_ID)) {
        Consumer<JSONObject> reply = pending.remove(message.getInt(FIELD_ID));
        if (reply != null) deliver(reply, message);
      } else if (listener != null && message.has(FIELD_METHOD)) {
        JSONObject params = message.optJSONObject(FIELD_PARAMS);
        listener.onEvent(message.getString(FIELD_METHOD), params != null ? params : new JSONObject());
      }
    } catch (JSONException e) {
      WebLog.warn("Unreadable DevTools message: " + e.getMessage());
    }
  }

  private static void deliver(Consumer<JSONObject> reply, JSONObject message) {
    try {
      reply.accept(message);
    } catch (RuntimeException e) {
      WebLog.warn("DevTools reply handler failed", e);
    }
  }

  boolean isClosed() { return closed; }

  /** Sends a command; reply (may be null) gets the whole answer: FIELD_RESULT or FIELD_ERROR. */
  void send(String method, JSONObject params, Consumer<JSONObject> reply) {
    int id = nextId.incrementAndGet();
    try {
      JSONObject message = new JSONObject().put(FIELD_ID, id).put(FIELD_METHOD, method);
      if (params != null) message.put(FIELD_PARAMS, params);
      if (reply != null) pending.put(id, reply);
      socket.send(message.toString());
    } catch (IOException | JSONException e) {
      Consumer<JSONObject> waiting = pending.remove(id);
      if (waiting != null) deliver(waiting, closedReply());
    }
  }

  /** Sends a command and waits for its result object; throws when the browser reports an error or is too slow. */
  JSONObject call(String method, JSONObject params, long timeoutMs) throws IOException {
    CountDownLatch done = new CountDownLatch(1);
    JSONObject[] answer = new JSONObject[1];
    send(method, params, message -> {
      answer[0] = message;
      done.countDown();
    });
    try {
      if (!done.await(timeoutMs, TimeUnit.MILLISECONDS)) throw new IOException(method + " timed out");
    } catch (InterruptedException e) {
      Thread.currentThread().interrupt();
      throw new IOException(method + " interrupted");
    }
    JSONObject error = answer[0].optJSONObject(FIELD_ERROR);
    if (error != null) throw new IOException(method + ": " + error.optString("message"));
    JSONObject result = answer[0].optJSONObject(FIELD_RESULT);
    return result != null ? result : new JSONObject();
  }

  @Override
  public void close() {
    closed = true;
    socket.close();
  }
}
