package android.content;

import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;

/** A handle on one of the process's own providers (the only providers Venture runs),
 * acquired by authority from ContentResolver. Release only marks it released. */
public class ContentProviderClient implements AutoCloseable {
  private final ContentProvider provider;
  private final String authority;
  private boolean released;

  ContentProviderClient(ContentProvider provider, String authority) {
    this.provider = provider;
    this.authority = authority;
  }
  public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
    return provider.query(uri, projection, selection, selectionArgs, sortOrder);
  }
  public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder,
      CancellationSignal cancellationSignal) {
    return provider.query(uri, projection, selection, selectionArgs, sortOrder, cancellationSignal);
  }
  public Cursor query(Uri uri, String[] projection, Bundle queryArgs, CancellationSignal cancellationSignal) {
    return provider.query(uri, projection, queryArgs, cancellationSignal);
  }
  public String getType(Uri uri) { return provider.getType(uri); }
  public Uri insert(Uri uri, ContentValues values) { return provider.insert(uri, values); }
  public Uri insert(Uri uri, ContentValues values, Bundle extras) { return provider.insert(uri, values, extras); }
  public int bulkInsert(Uri uri, ContentValues[] values) { return provider.bulkInsert(uri, values); }
  public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
    return provider.update(uri, values, selection, selectionArgs);
  }
  public int update(Uri uri, ContentValues values, Bundle extras) { return provider.update(uri, values, extras); }
  public int delete(Uri uri, String selection, String[] selectionArgs) { return provider.delete(uri, selection, selectionArgs); }
  public int delete(Uri uri, Bundle extras) { return provider.delete(uri, extras); }
  public Bundle call(String method, String arg, Bundle extras) { return provider.call(authority, method, arg, extras); }
  public Bundle call(String authority, String method, String arg, Bundle extras) {
    return provider.call(authority, method, arg, extras);
  }
  public android.os.ParcelFileDescriptor openFile(Uri uri, String mode) throws java.io.FileNotFoundException {
    return provider.openFile(uri, mode);
  }
  public android.content.res.AssetFileDescriptor openTypedAssetFile(Uri uri, String mimeTypeFilter, Bundle opts,
      CancellationSignal signal) throws java.io.FileNotFoundException {
    return new android.content.res.AssetFileDescriptor(provider.openFile(uri, "r"), 0,
        android.content.res.AssetFileDescriptor.UNKNOWN_LENGTH);
  }
  public ContentProvider getLocalContentProvider() { return provider; }
  public synchronized boolean release() {
    if (released) throw new IllegalStateException("Already released");
    released = true;
    return true;
  }
  @Deprecated public boolean releaseReference() { return release(); }
  @Override public void close() { synchronized (this) { if (released) return; released = true; } }
}
