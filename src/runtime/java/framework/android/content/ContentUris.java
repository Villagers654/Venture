package android.content;

import android.net.Uri;

public class ContentUris {
  public static long parseId(Uri uri) {
    String id = uri.getLastPathSegment();
    return id == null ? -1 : Long.parseLong(id);
  }
  public static Uri.Builder appendId(Uri.Builder builder, long id) {
    return builder.appendEncodedPath(Long.toString(id));
  }
  public static Uri withAppendedId(Uri uri, long id) { return appendId(uri.buildUpon(), id).build(); }
  public static Uri removeId(Uri uri) {
    var path = uri.getPathSegments();
    if (path.isEmpty()) throw new IllegalArgumentException("No path segments to remove");
    Long.parseLong(path.getLast());
    Uri.Builder builder = uri.buildUpon().path(null);
    for (int i = 0; i < path.size() - 1; ++i) builder.appendPath(path.get(i));
    return builder.build();
  }
}
