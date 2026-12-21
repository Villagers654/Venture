package android.provider;

import android.net.Uri;

/**
 * AOSP android.provider.MediaStore, the addresses of the shared media
 * collections. Venture has no media provider behind them (a query finds
 * nothing); apps name them when they offer to save or pick a picture or video.
 */
public final class MediaStore {
  public static final String AUTHORITY = "media";
  public static final Uri AUTHORITY_URI = Uri.parse("content://" + AUTHORITY);
  public static final String VOLUME_INTERNAL = "internal", VOLUME_EXTERNAL = "external",
      VOLUME_EXTERNAL_PRIMARY = "external_primary";
  private MediaStore() {}

  public static final class Images {
    private Images() {}
    public static final class Media {
      private Media() {}
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/image";
      public static Uri getContentUri(String volumeName) {
        return AUTHORITY_URI.buildUpon().appendPath(volumeName).appendPath("images").appendPath("media").build();
      }
    }
  }

  public static final class Video {
    private Video() {}
    public static final class Media {
      private Media() {}
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/video";
      public static Uri getContentUri(String volumeName) {
        return AUTHORITY_URI.buildUpon().appendPath(volumeName).appendPath("video").appendPath("media").build();
      }
    }
  }
}
