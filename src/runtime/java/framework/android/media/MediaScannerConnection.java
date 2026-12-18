package android.media;

import android.content.ComponentName;
import android.content.Context;
import android.content.ServiceConnection;
import android.net.Uri;
import android.os.AsyncTask;
import android.os.IBinder;

public class MediaScannerConnection implements ServiceConnection {
  public interface OnScanCompletedListener {
    void onScanCompleted(String path, Uri uri);
  }

  public interface MediaScannerConnectionClient extends OnScanCompletedListener {
    void onMediaScannerConnected();
  }

  private final MediaScannerConnectionClient client;
  private boolean connected;

  public MediaScannerConnection(Context context, MediaScannerConnectionClient client) {
    this.client = client;
  }

  public synchronized void connect() {
    if (connected) return;
    connected = true;
    if (client != null) client.onMediaScannerConnected();
  }

  public synchronized void disconnect() { connected = false; }
  public synchronized boolean isConnected() { return connected; }

  public synchronized void scanFile(String path, String mimeType) {
    if (!connected) throw new IllegalStateException("MediaScannerConnection is not connected");
    scanFile(null, new String[] {path}, null, client);
  }

  public static void scanFile(Context context, String[] paths, String[] mimeTypes,
                              OnScanCompletedListener callback) {
    if (callback == null) return;
    String[] pending = paths.clone();
    AsyncTask.THREAD_POOL_EXECUTOR.execute(() -> {
      // No MediaStore provider is available. Complete each request with Android's
      // failure result so callers can finish their directory walk.
      for (String path : pending) callback.onScanCompleted(path, null);
    });
  }

  @Override public void onServiceConnected(ComponentName name, IBinder service) { connect(); }
  @Override public void onServiceDisconnected(ComponentName name) { disconnect(); }
}
