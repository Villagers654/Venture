package com.venture.runtime.web;

/** The web engine's log lines: the runtime log inside a game, standard error in a standalone test. */
final class WebLog {
  static final String TAG = "WebView";
  private WebLog() {}

  static void info(String message) {
    if (com.venture.runtime.RuntimeEnvironment.current() != null) android.util.Log.i(TAG, message);
    else System.err.println("[" + TAG + "] " + message);
  }

  static void warn(String message) {
    if (com.venture.runtime.RuntimeEnvironment.current() != null) android.util.Log.w(TAG, message);
    else System.err.println("[" + TAG + "] W " + message);
  }

  static void warn(String message, Throwable cause) {
    if (com.venture.runtime.RuntimeEnvironment.current() != null) android.util.Log.w(TAG, message, cause);
    else {
      System.err.println("[" + TAG + "] W " + message);
      cause.printStackTrace();
    }
  }
}
