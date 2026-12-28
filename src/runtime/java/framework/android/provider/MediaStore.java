package android.provider;

import android.content.ContentUris;
import android.net.Uri;

/** Addresses and column names for apps that observe media collections. */
public final class MediaStore {
  public static final String AUTHORITY = "media";
  public static final Uri AUTHORITY_URI = Uri.parse("content://media");
  public static final String VOLUME_INTERNAL = "internal", VOLUME_EXTERNAL = "external",
      VOLUME_EXTERNAL_PRIMARY = "external_primary";

  private static Uri collection(String volume, String path) {
    return AUTHORITY_URI.buildUpon().appendPath(volume).appendEncodedPath(path).build();
  }

  public interface MediaColumns extends BaseColumns {
    String DATA = "_data", DISPLAY_NAME = "_display_name", SIZE = "_size", MIME_TYPE = "mime_type";
    String DATE_ADDED = "date_added", DATE_MODIFIED = "date_modified", DATE_TAKEN = "datetaken";
    String VOLUME_NAME = "volume_name", RELATIVE_PATH = "relative_path", TITLE = "title";
    String WIDTH = "width", HEIGHT = "height", DURATION = "duration";
    String BUCKET_ID = "bucket_id", BUCKET_DISPLAY_NAME = "bucket_display_name";
  }
  public interface DownloadColumns extends MediaColumns {}

  public static final class Files {
    public interface FileColumns extends MediaColumns {
      String MEDIA_TYPE = "media_type", PARENT = "parent";
      int MEDIA_TYPE_NONE = 0, MEDIA_TYPE_IMAGE = 1, MEDIA_TYPE_AUDIO = 2, MEDIA_TYPE_VIDEO = 3,
          MEDIA_TYPE_PLAYLIST = 4, MEDIA_TYPE_SUBTITLE = 5, MEDIA_TYPE_DOCUMENT = 6;
    }
    public static Uri getContentUri(String volume) { return collection(volume, "file"); }
    public static Uri getContentUri(String volume, long id) {
      return ContentUris.withAppendedId(getContentUri(volume), id);
    }
  }

  public static final class Downloads implements DownloadColumns {
    public static final String CONTENT_TYPE = "vnd.android.cursor.dir/download";
    public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
    public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
    public static Uri getContentUri(String volume) { return collection(volume, "downloads"); }
    public static Uri getContentUri(String volume, long id) {
      return ContentUris.withAppendedId(getContentUri(volume), id);
    }
  }

  public static final class Images {
    public interface ImageColumns extends MediaColumns {
      String DESCRIPTION = "description", ORIENTATION = "orientation";
    }
    public static final class Media implements ImageColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/image";
      public static final String DEFAULT_SORT_ORDER = "bucket_display_name";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "images/media"); }
      public static Uri getContentUri(String volume, long id) {
        return ContentUris.withAppendedId(getContentUri(volume), id);
      }
    }
    public static class Thumbnails implements BaseColumns {
      public static final String DEFAULT_SORT_ORDER = "image_id ASC";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "images/thumbnails"); }
    }
  }

  public static final class Video {
    public interface VideoColumns extends MediaColumns {
      String RESOLUTION = "resolution", DESCRIPTION = "description";
    }
    public static final class Media implements VideoColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/video";
      public static final String DEFAULT_SORT_ORDER = "title";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "video/media"); }
      public static Uri getContentUri(String volume, long id) {
        return ContentUris.withAppendedId(getContentUri(volume), id);
      }
    }
    public static class Thumbnails implements BaseColumns {
      public static final String DEFAULT_SORT_ORDER = "video_id ASC";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "video/thumbnails"); }
    }
  }

  public static final class Audio {
    public interface AudioColumns extends MediaColumns {
      String ALBUM = "album", ALBUM_ID = "album_id", ARTIST = "artist", ARTIST_ID = "artist_id";
      String IS_MUSIC = "is_music", TRACK = "track", TITLE_KEY = "title_key";
    }
    public interface AlbumColumns { String ALBUM = "album", ALBUM_KEY = "album_key"; }
    public interface ArtistColumns { String ARTIST = "artist", ARTIST_KEY = "artist_key"; }
    public interface PlaylistsColumns { String NAME = "name"; }
    public interface GenresColumns { String NAME = "name"; }
    public static final class Media implements AudioColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/audio";
      public static final String ENTRY_CONTENT_TYPE = "vnd.android.cursor.item/audio";
      public static final String DEFAULT_SORT_ORDER = "title_key";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "audio/media"); }
      public static Uri getContentUri(String volume, long id) {
        return ContentUris.withAppendedId(getContentUri(volume), id);
      }
    }
    public static final class Albums implements BaseColumns, AlbumColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/albums";
      public static final String ENTRY_CONTENT_TYPE = "vnd.android.cursor.item/album";
      public static final String DEFAULT_SORT_ORDER = "album_key";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "audio/albums"); }
    }
    public static final class Artists implements BaseColumns, ArtistColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/artists";
      public static final String ENTRY_CONTENT_TYPE = "vnd.android.cursor.item/artist";
      public static final String DEFAULT_SORT_ORDER = "artist_key";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "audio/artists"); }
    }
    public static final class Playlists implements BaseColumns, PlaylistsColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/playlist";
      public static final String ENTRY_CONTENT_TYPE = "vnd.android.cursor.item/playlist";
      public static final String DEFAULT_SORT_ORDER = "name";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "audio/playlists"); }
      public static final class Members implements AudioColumns {
        public static final String AUDIO_ID = "audio_id", PLAYLIST_ID = "playlist_id";
        public static Uri getContentUri(String volume, long id) {
          return Uri.withAppendedPath(ContentUris.withAppendedId(Playlists.getContentUri(volume), id), "members");
        }
      }
    }
    public static final class Genres implements BaseColumns, GenresColumns {
      public static final String CONTENT_TYPE = "vnd.android.cursor.dir/genre";
      public static final String ENTRY_CONTENT_TYPE = "vnd.android.cursor.item/genre";
      public static final String DEFAULT_SORT_ORDER = "name";
      public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
      public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);
      public static Uri getContentUri(String volume) { return collection(volume, "audio/genres"); }
      public static Uri getContentUriForAudioId(String volume, int id) {
        return Uri.withAppendedPath(Media.getContentUri(volume, id), "genres");
      }
      public static final class Members implements AudioColumns {
        public static final String AUDIO_ID = "audio_id", GENRE_ID = "genre_id";
        public static Uri getContentUri(String volume, long id) {
          return Uri.withAppendedPath(ContentUris.withAppendedId(Genres.getContentUri(volume), id), "members");
        }
      }
    }
  }
}
