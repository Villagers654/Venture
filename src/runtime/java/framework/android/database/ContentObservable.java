package android.database;

import android.net.Uri;

public class ContentObservable extends Observable<ContentObserver> {
  @Override public void registerObserver(ContentObserver observer) { super.registerObserver(observer); }

  private ContentObserver[] snapshot() {
    synchronized (mObservers) { return mObservers.toArray(ContentObserver[]::new); }
  }

  @Deprecated public void dispatchChange(boolean selfChange) { dispatchChange(selfChange, null); }
  public void dispatchChange(boolean selfChange, Uri uri) {
    for (ContentObserver observer : snapshot())
      if (!selfChange || observer.deliverSelfNotifications()) observer.dispatchChange(selfChange, uri);
  }
  @Deprecated public void notifyChange(boolean selfChange) {
    for (ContentObserver observer : snapshot()) observer.onChange(selfChange);
  }
}
