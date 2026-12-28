package android.content;

import com.venture.runtime.ContentChanges;

public class ContentResolver {
  public static final String SCHEME_CONTENT = "content";
  public static final String SCHEME_ANDROID_RESOURCE = "android.resource";
  public static final String SCHEME_FILE = "file";
  public static final String QUERY_ARG_SQL_SELECTION = "android:query-arg-sql-selection";
  public static final String QUERY_ARG_SQL_SELECTION_ARGS = "android:query-arg-sql-selection-args";
  public static final String QUERY_ARG_SQL_SORT_ORDER = "android:query-arg-sql-sort-order";
  public String getType(android.net.Uri uri) {
    java.util.Objects.requireNonNull(uri);
    // AOSP ContentResolver delegates content MIME queries to the provider and
    // returns null when no provider handles the authority (e.g. absent GMS).
    if (!"content".equals(uri.getScheme()) || uri.getAuthority() == null) return null;
    var provider = com.venture.runtime.RuntimeEnvironment.get().contentProviders.get(uri.getAuthority());
    if (provider == null) return null;
    try {
      return provider.getType(uri);
    } catch (Exception failure) {
      // AOSP 12L ContentResolver.getType catches provider Exceptions, not Errors.
      // URI and provider messages may contain credentials; log only the type.
      android.util.Log.w("ContentResolver", "Provider MIME query failed (" + failure.getClass().getSimpleName() + ")");
      return null;
    }
  }
  public static final int NOTIFY_SYNC_TO_NETWORK = 1, NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS = 2,
      NOTIFY_INSERT = 4, NOTIFY_UPDATE = 8, NOTIFY_DELETE = 16;

  public void registerContentObserver(
      android.net.Uri uri, boolean descendants, android.database.ContentObserver observer) {
    registerContentObserver(uri, descendants, observer, android.os.UserHandle.myUserId());
  }
  public void unregisterContentObserver(android.database.ContentObserver observer) {
    ContentChanges.current().unregister(observer);
  }
  public void notifyChange(android.net.Uri uri, android.database.ContentObserver source) {
    notifyChange(uri, source, NOTIFY_SYNC_TO_NETWORK);
  }
  @Deprecated
  public void notifyChange(android.net.Uri uri, android.database.ContentObserver source, boolean syncToNetwork) {
    notifyChange(uri, source, syncToNetwork ? NOTIFY_SYNC_TO_NETWORK : 0);
  }
  public void notifyChange(android.net.Uri uri, android.database.ContentObserver source, int flags) {
    ContentChanges.current().notifyChange(uri, source, flags);
  }
  public void notifyChange(java.util.Collection<android.net.Uri> uris, android.database.ContentObserver source,
      int flags) {
    ContentChanges.current().notifyChange(uris, source, flags);
  }
  /** Provider queries; null when no provider serves the authority, as on Android. */
  public android.database.Cursor query(android.net.Uri uri, String[] projection, String selection,
      String[] selectionArgs, String sortOrder) {
    java.util.Objects.requireNonNull(uri);
    if (!"content".equals(uri.getScheme()) || uri.getAuthority() == null) return null;
    var provider = com.venture.runtime.RuntimeEnvironment.get().contentProviders.get(uri.getAuthority());
    return provider == null ? null : provider.query(uri, projection, selection, selectionArgs, sortOrder);
  }
  // The Khronos OpenXR loader asks the runtime broker with the CancellationSignal overload.
  public final android.database.Cursor query(android.net.Uri uri, String[] projection, String selection,
      String[] selectionArgs, String sortOrder, android.os.CancellationSignal cancellationSignal) {
    if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
    var provider = provider(uri);
    return provider == null ? null
        : provider.query(uri, projection, selection, selectionArgs, sortOrder, cancellationSignal);
  }
  public final android.database.Cursor query(android.net.Uri uri, String[] projection,
      android.os.Bundle queryArgs, android.os.CancellationSignal cancellationSignal) {
    if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
    var provider = provider(uri);
    return provider == null ? null : provider.query(uri, projection, queryArgs, cancellationSignal);
  }
  private static ContentProvider provider(android.net.Uri uri) {
    java.util.Objects.requireNonNull(uri);
    if (!"content".equals(uri.getScheme()) || uri.getAuthority() == null) return null;
    return com.venture.runtime.RuntimeEnvironment.get().contentProviders.get(uri.getAuthority());
  }
  /** A client for an in-process provider; null when no provider serves the authority, as on Android. */
  public final ContentProviderClient acquireContentProviderClient(String name) {
    java.util.Objects.requireNonNull(name, "name");
    var provider = com.venture.runtime.RuntimeEnvironment.get().contentProviders.get(name);
    return provider == null ? null : new ContentProviderClient(provider, name);
  }
  public final ContentProviderClient acquireContentProviderClient(android.net.Uri uri) {
    var provider = provider(uri);
    return provider == null ? null : new ContentProviderClient(provider, uri.getAuthority());
  }
  public final ContentProviderClient acquireUnstableContentProviderClient(String name) { return acquireContentProviderClient(name); }
  public final ContentProviderClient acquireUnstableContentProviderClient(android.net.Uri uri) { return acquireContentProviderClient(uri); }
  /** Writes to an in-process provider; Android fails an unknown authority with IllegalArgumentException. */
  private static ContentProvider writable(android.net.Uri uri) {
    var provider = provider(uri);
    if (provider == null) throw new IllegalArgumentException("Unknown URL " + uri);
    return provider;
  }
  public final android.net.Uri insert(android.net.Uri uri, ContentValues values) {
    return writable(uri).insert(uri, values);
  }
  public final int bulkInsert(android.net.Uri uri, ContentValues[] values) {
    return writable(uri).bulkInsert(uri, values);
  }
  public final int update(android.net.Uri uri, ContentValues values, String selection, String[] selectionArgs) {
    return writable(uri).update(uri, values, selection, selectionArgs);
  }
  public final int delete(android.net.Uri uri, String selection, String[] selectionArgs) {
    return writable(uri).delete(uri, selection, selectionArgs);
  }
  public final android.os.Bundle call(android.net.Uri uri, String method, String arg, android.os.Bundle extras) {
    return writable(uri).call(uri.getAuthority(), method, arg, extras);
  }
  public void registerContentObserver(android.net.Uri uri, boolean descendants,
                                      android.database.ContentObserver observer, int userHandle) {
    ContentChanges.current().register(uri, descendants, observer, userHandle);
  }
  /** A resource named by an android.resource URI (ImageView.setImageURI and similar). */
  public class OpenResourceIdResult {
    public android.content.res.Resources r;
    public int id;
  }
  public OpenResourceIdResult getResourceId(android.net.Uri uri) throws java.io.FileNotFoundException {
    String authority = uri.getAuthority();
    if (authority == null || authority.isEmpty()) throw new java.io.FileNotFoundException("No authority: " + uri);
    boolean system = authority.equals("android");
    if (!system && !authority.equals(com.venture.runtime.RuntimeEnvironment.get().manifest.info.packageName))
      throw new java.io.FileNotFoundException("No package found for authority: " + uri);
    android.content.res.Resources resources =
        system ? android.content.res.Resources.getSystem() : com.venture.runtime.RuntimeEnvironment.resources();
    java.util.List<String> path = uri.getPathSegments();
    if (path == null) throw new java.io.FileNotFoundException("No path: " + uri);
    int id = 0;
    if (path.size() == 1) {
      try {
        id = Integer.parseInt(path.get(0));
      } catch (NumberFormatException e) {
        throw new java.io.FileNotFoundException("Single path segment is not a resource ID: " + uri);
      }
    } else if (path.size() == 2) {
      id = resources.getIdentifier(path.get(1), path.get(0), authority);
    } else {
      throw new java.io.FileNotFoundException("More than two path segments: " + uri);
    }
    if (id == 0) throw new java.io.FileNotFoundException("No resource found for: " + uri);
    OpenResourceIdResult result = new OpenResourceIdResult();
    result.r = resources;
    result.id = id;
    return result;
  }
  /** Files, the app's resources, and files the app's own providers open (openFile). */
  public android.graphics.Bitmap loadThumbnail(android.net.Uri uri, android.util.Size size,
                                               android.os.CancellationSignal signal) throws java.io.IOException {
    if (signal != null) signal.throwIfCanceled();
    int w = size.getWidth(), h = size.getHeight();
    if (w < 1 || h < 1) throw new IllegalArgumentException("Invalid thumbnail size");
    String type = getType(uri);
    android.graphics.Bitmap result;
    if (type != null && type.startsWith("image/")) {
      var options = new android.graphics.BitmapFactory.Options();
      options.inJustDecodeBounds = true;
      try (var stream = openInputStream(uri)) {
        android.graphics.BitmapFactory.decodeStream(stream, null, options);
      }
      if (signal != null) signal.throwIfCanceled();
      options.inJustDecodeBounds = false;
      options.inSampleSize = Math.max(1, Math.max(options.outWidth / w, options.outHeight / h));
      try (var stream = openInputStream(uri)) {
        result = android.graphics.BitmapFactory.decodeStream(stream, null, options);
      }
    } else {
      try (var asset = openAssetFileDescriptor(uri, "r", signal);
           var media = new android.media.MediaMetadataRetriever()) {
        if (asset == null) throw new java.io.FileNotFoundException("Missing media descriptor");
        long length = asset.getDeclaredLength();
        media.setDataSource(asset.getFileDescriptor(), asset.getStartOffset(), length < 0 ? Long.MAX_VALUE : length);
        if (signal != null) signal.throwIfCanceled();
        result = media.getScaledFrameAtTime(-1, android.media.MediaMetadataRetriever.OPTION_PREVIOUS_SYNC, w, h);
      } catch (IllegalArgumentException ex) {
        throw new java.io.IOException("Cannot read preview", ex);
      }
    }
    if (signal != null) signal.throwIfCanceled();
    if (result == null) throw new java.io.IOException("No thumbnail available");
    if (result.getWidth() <= w && result.getHeight() <= h) return result;
    double ratio = Math.min((double) w / result.getWidth(), (double) h / result.getHeight());
    return android.graphics.Bitmap.createScaledBitmap(result, Math.max(1, (int) (ratio * result.getWidth())),
        Math.max(1, (int) (ratio * result.getHeight())), true);
  }
  public final java.io.InputStream openInputStream(android.net.Uri uri) throws java.io.FileNotFoundException {
    java.util.Objects.requireNonNull(uri, "uri");
    String scheme = uri.getScheme();
    if (SCHEME_ANDROID_RESOURCE.equals(scheme)) {
      OpenResourceIdResult resource = getResourceId(uri);
      try {
        return resource.r.openRawResource(resource.id);
      } catch (RuntimeException e) {
        throw new java.io.FileNotFoundException("Resource does not exist: " + uri);
      }
    }
    if (SCHEME_FILE.equals(scheme) || scheme == null) return new java.io.FileInputStream(uri.getPath());
    var provider = provider(uri);
    if (provider == null) throw new java.io.FileNotFoundException("No content provider: " + uri);
    android.os.ParcelFileDescriptor descriptor = provider.openFile(uri, "r");
    if (descriptor == null) throw new java.io.FileNotFoundException("No file for " + uri);
    return new android.os.ParcelFileDescriptor.AutoCloseInputStream(descriptor);
  }
  /** Files and documents providers open: file URIs, and content URIs through the provider's openFile. */
  public final android.os.ParcelFileDescriptor openFileDescriptor(android.net.Uri uri, String mode)
      throws java.io.FileNotFoundException {
    return openFileDescriptor(uri, mode, null);
  }
  public final android.os.ParcelFileDescriptor openFileDescriptor(android.net.Uri uri, String mode,
      android.os.CancellationSignal signal) throws java.io.FileNotFoundException {
    java.util.Objects.requireNonNull(uri, "uri");
    if (signal != null) signal.throwIfCanceled();
    String scheme = uri.getScheme();
    if (SCHEME_FILE.equals(scheme))
      return android.os.ParcelFileDescriptor.open(new java.io.File(uri.getPath()),
          android.os.ParcelFileDescriptor.parseMode(mode));
    var provider = provider(uri);
    if (provider == null) throw new java.io.FileNotFoundException("No content provider: " + uri);
    android.os.ParcelFileDescriptor descriptor = provider.openFile(uri, mode);
    if (descriptor == null) throw new java.io.FileNotFoundException("No file for " + uri);
    return descriptor;
  }
  public final android.content.res.AssetFileDescriptor openAssetFileDescriptor(android.net.Uri uri, String mode)
      throws java.io.FileNotFoundException {
    return openAssetFileDescriptor(uri, mode, null);
  }
  public final android.content.res.AssetFileDescriptor openAssetFileDescriptor(android.net.Uri uri, String mode,
      android.os.CancellationSignal signal) throws java.io.FileNotFoundException {
    if (signal != null) signal.throwIfCanceled();
    var provider = provider(uri);
    if (provider != null) return provider.openAssetFile(uri, mode, signal);
    var descriptor = openFileDescriptor(uri, mode, signal);
    return new android.content.res.AssetFileDescriptor(descriptor, 0, android.content.res.AssetFileDescriptor.UNKNOWN_LENGTH);
  }
  public final android.content.res.AssetFileDescriptor openTypedAssetFileDescriptor(android.net.Uri uri, String filter,
      android.os.Bundle options) throws java.io.FileNotFoundException {
    return openTypedAssetFileDescriptor(uri, filter, options, null);
  }
  public final android.content.res.AssetFileDescriptor openTypedAssetFileDescriptor(android.net.Uri uri, String filter,
      android.os.Bundle options, android.os.CancellationSignal signal) throws java.io.FileNotFoundException {
    if (signal != null) signal.throwIfCanceled();
    var provider = provider(uri);
    if (provider == null) throw new java.io.FileNotFoundException("No content provider for asset");
    return provider.openTypedAssetFile(uri, java.util.Objects.requireNonNull(filter), options, signal);
  }
  public final java.io.OutputStream openOutputStream(android.net.Uri uri) throws java.io.FileNotFoundException {
    return openOutputStream(uri, "w");
  }
  public final java.io.OutputStream openOutputStream(android.net.Uri uri, String mode)
      throws java.io.FileNotFoundException {
    return new android.os.ParcelFileDescriptor.AutoCloseOutputStream(openFileDescriptor(uri, mode));
  }
  /** A provider call by authority (DocumentsContract's document operations). */
  public final android.os.Bundle call(String authority, String method, String arg, android.os.Bundle extras) {
    java.util.Objects.requireNonNull(authority, "authority");
    var provider = com.venture.runtime.RuntimeEnvironment.get().contentProviders.get(authority);
    if (provider == null) throw new IllegalArgumentException("Unknown authority " + authority);
    return provider.call(authority, method, arg, extras);
  }
  // A picked document's grant already lasts across launches (HostDocuments keeps
  // its roots), so taking or releasing a persistable grant changes nothing.
  public void takePersistableUriPermission(android.net.Uri uri, int modeFlags) {
    java.util.Objects.requireNonNull(uri, "uri");
  }
  public void releasePersistableUriPermission(android.net.Uri uri, int modeFlags) {
    java.util.Objects.requireNonNull(uri, "uri");
  }
}
