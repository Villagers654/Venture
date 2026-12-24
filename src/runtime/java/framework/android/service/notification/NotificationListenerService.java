package android.service.notification;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;

/** Apps can declare listeners, but Venture has no system notification service to bind them. */
public abstract class NotificationListenerService extends Service {
  public static final String SERVICE_INTERFACE =
      "android.service.notification.NotificationListenerService";

  @Override public IBinder onBind(Intent intent) { return null; }
  public void onListenerConnected() {}
  public void onListenerDisconnected() {}
}
