package android.database;

import android.net.Uri;
import android.os.Handler;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Collections;
import java.util.List;

public abstract class ContentObserver {
  private final Handler handler;

  public ContentObserver(Handler handler) { this.handler = handler; }
  public boolean deliverSelfNotifications() { return false; }
  public void onChange(boolean selfChange) {}
  public void onChange(boolean selfChange, Uri uri) { onChange(selfChange); }
  public void onChange(boolean selfChange, Uri uri, int flags) { onChange(selfChange, uri); }
  public void onChange(boolean selfChange, Collection<Uri> uris, int flags) {
    // Single-URI delivery still goes through this overload for observers
    // overriding it. The default implementation can skip the iterator.
    if (uris instanceof List<Uri> list && list.size() == 1)
      onChange(selfChange, list.get(0), flags);
    else
      dispatchBatch(selfChange, uris, flags);
  }

  private void dispatchBatch(boolean selfChange, Collection<Uri> uris, int flags) {
    for (Uri uri : uris) onChange(selfChange, uri, flags);
  }

  public final void dispatchChange(boolean selfChange) { dispatchChange(selfChange, null); }
  public final void dispatchChange(boolean selfChange, Uri uri) { dispatchChange(selfChange, uri, 0); }
  public final void dispatchChange(boolean selfChange, Uri uri, int flags) {
    if (handler == null) onChange(selfChange, Collections.singletonList(uri), flags);
    else postChange(selfChange, Collections.singletonList(uri), flags);
  }
  public final void dispatchChange(boolean selfChange, Collection<Uri> uris, int flags) {
    if (handler == null) onChange(selfChange, uris, flags);
    // A caller may reuse the collection before the Handler gets a turn.
    else postChange(selfChange, new ArrayList<>(uris), flags);
  }

  private void postChange(boolean selfChange, Collection<Uri> pending, int flags) {
    handler.post(() -> onChange(selfChange, pending, flags));
  }
}
