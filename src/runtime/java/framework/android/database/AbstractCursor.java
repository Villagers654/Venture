package android.database;

import android.content.ContentResolver;
import android.net.Uri;
import android.os.Bundle;
import java.lang.ref.Cleaner;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;
import java.util.Arrays;

/** AOSP android.database.AbstractCursor: position, column lookup and observer bookkeeping. */
public abstract class AbstractCursor implements Cursor {
  protected int mPos = -1;
  protected volatile boolean mClosed;
  protected ContentResolver mContentResolver;
  private final ContentObservable contentObservers = new ContentObservable();
  private final ArrayList<DataSetObserver> dataSetObservers = new ArrayList<>();
  private final Object notificationLock = new Object();
  private List<Uri> notifyUris;
  private Watch watch;
  private Cleaner.Cleanable cleanup;
  private Bundle extras = Bundle.EMPTY;

  public abstract int getCount();
  public abstract String[] getColumnNames();
  public abstract String getString(int column);
  public void copyStringToBuffer(int column, CharArrayBuffer buffer) {
    String value = getString(column);
    if (value == null) {
      buffer.sizeCopied = 0;
      return;
    }
    if (buffer.data == null || buffer.data.length < value.length()) buffer.data = value.toCharArray();
    else value.getChars(0, value.length(), buffer.data, 0);
    buffer.sizeCopied = value.length();
  }
  public abstract short getShort(int column);
  public abstract int getInt(int column);
  public abstract long getLong(int column);
  public abstract float getFloat(int column);
  public abstract double getDouble(int column);
  public abstract boolean isNull(int column);
  public int getType(int column) { return FIELD_TYPE_STRING; }
  public byte[] getBlob(int column) { throw new UnsupportedOperationException("getBlob is not supported"); }
  /** Windowed cursors return their window; other cursors have none. */
  public CursorWindow getWindow() { return null; }
  public int getColumnCount() { return getColumnNames().length; }
  @Deprecated public void deactivate() { onDeactivateOrClose(); }
  @Deprecated public boolean requery() {
    synchronized (notificationLock) {
      if (mClosed) return false;
      if (notifyUris != null && watch == null) subscribe();
    }
    for (var o : new ArrayList<>(dataSetObservers)) o.onChanged();
    return true;
  }
  protected void onDeactivateOrClose() {
    synchronized (notificationLock) { unsubscribe(); }
    for (var o : new ArrayList<>(dataSetObservers)) o.onInvalidated();
  }
  public boolean isClosed() { return mClosed; }
  public void close() {
    mClosed = true;
    contentObservers.unregisterAll();
    onDeactivateOrClose();
  }
  public boolean onMove(int oldPosition, int newPosition) { return true; }
  public final int getPosition() { return mPos; }
  public final boolean moveToPosition(int position) {
    final int count = getCount();
    if (position >= count) {
      mPos = count;
      return false;
    }
    if (position < 0) {
      mPos = -1;
      return false;
    }
    if (position == mPos) return true;
    boolean result = onMove(mPos, position);
    mPos = result ? position : -1;
    return result;
  }
  public final boolean move(int offset) { return moveToPosition(mPos + offset); }
  public final boolean moveToFirst() { return moveToPosition(0); }
  public final boolean moveToLast() { return moveToPosition(getCount() - 1); }
  public final boolean moveToNext() { return moveToPosition(mPos + 1); }
  public final boolean moveToPrevious() { return moveToPosition(mPos - 1); }
  public final boolean isFirst() { return mPos == 0 && getCount() != 0; }
  public final boolean isLast() { int count = getCount(); return mPos == count - 1 && count != 0; }
  public final boolean isBeforeFirst() { return getCount() == 0 || mPos == -1; }
  public final boolean isAfterLast() { return getCount() == 0 || mPos == getCount(); }
  public int getColumnIndex(String columnName) {
    int dot = columnName.lastIndexOf('.');  // "table.column" names the column
    if (dot != -1) columnName = columnName.substring(dot + 1);
    String[] names = getColumnNames();
    for (int i = 0; i < names.length; ++i)
      if (names[i].equalsIgnoreCase(columnName)) return i;
    return -1;
  }
  public int getColumnIndexOrThrow(String columnName) {
    int index = getColumnIndex(columnName);
    if (index < 0)
      throw new IllegalArgumentException("column '" + columnName + "' does not exist. Available columns: "
          + Arrays.toString(getColumnNames()));
    return index;
  }
  public String getColumnName(int columnIndex) { return getColumnNames()[columnIndex]; }
  public void registerContentObserver(ContentObserver observer) { contentObservers.registerObserver(observer); }
  public void unregisterContentObserver(ContentObserver observer) {
    if (!mClosed) contentObservers.unregisterObserver(observer);
  }
  public void registerDataSetObserver(DataSetObserver observer) { dataSetObservers.add(observer); }
  public void unregisterDataSetObserver(DataSetObserver observer) { dataSetObservers.remove(observer); }
  public void setNotificationUri(ContentResolver cr, Uri uri) { setNotificationUris(cr, List.of(uri)); }
  public void setNotificationUris(ContentResolver cr, List<Uri> uris) {
    Objects.requireNonNull(cr);
    List<Uri> copy = List.copyOf(uris);
    if (copy.isEmpty()) throw new IllegalArgumentException("No notification URIs");
    synchronized (notificationLock) {
      unsubscribe();
      notifyUris = copy;
      mContentResolver = cr;
      if (!mClosed) subscribe();
    }
  }
  public Uri getNotificationUri() {
    synchronized (notificationLock) { return notifyUris == null ? null : notifyUris.getFirst(); }
  }
  public List<Uri> getNotificationUris() {
    synchronized (notificationLock) { return notifyUris; }
  }

  protected void onChange(boolean selfChange) {
    Watch active;
    List<Uri> uris;
    synchronized (notificationLock) {
      if (mClosed) return;
      active = watch;
      uris = notifyUris;
    }
    // AOSP AbstractCursor invalidates the cursor as a whole. Only changes
    // initiated by this cursor should be sent back to the resolver.
    contentObservers.dispatchChange(selfChange, null);
    if (selfChange && active != null)
      for (Uri uri : uris) active.resolver.notifyChange(uri, active);
  }

  private void subscribe() {
    watch = new Watch(this, mContentResolver);
    cleanup = Watch.CLEANER.register(this, watch);
    try {
      for (Uri uri : notifyUris) mContentResolver.registerContentObserver(uri, true, watch);
    } catch (RuntimeException failure) {
      unsubscribe();
      throw failure;
    }
  }
  private void unsubscribe() {
    if (cleanup == null) return;
    watch = null;
    cleanup.clean();
    cleanup = null;
  }

  // Neither the resolver nor the cleanup action may keep a cursor alive.
  private static final class Watch extends ContentObserver implements Runnable {
    static final Cleaner CLEANER = Cleaner.create();
    private final WeakReference<AbstractCursor> cursor;
    private final ContentResolver resolver;

    Watch(AbstractCursor cursor, ContentResolver resolver) {
      super(null);
      this.cursor = new WeakReference<>(cursor);
      this.resolver = resolver;
    }
    @Override public void run() { resolver.unregisterContentObserver(this); }
    @Override public void onChange(boolean selfChange) {
      AbstractCursor owner = cursor.get();
      if (owner == null) return;
      synchronized (owner.notificationLock) {
        if (owner.watch != this || owner.mClosed) return;
      }
      owner.onChange(false);
    }
  }
  public boolean getWantsAllOnMoveCalls() { return false; }
  public void setExtras(Bundle value) { extras = value == null ? Bundle.EMPTY : value; }
  public Bundle getExtras() { return extras; }
  public Bundle respond(Bundle value) { return Bundle.EMPTY; }
  protected void checkPosition() {
    if (mPos == -1 || getCount() == mPos) throw new CursorIndexOutOfBoundsException(mPos, getCount());
  }
}
