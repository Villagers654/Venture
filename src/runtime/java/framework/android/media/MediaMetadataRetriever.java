package android.media;

import android.content.Context;
import android.graphics.Bitmap;
import android.net.Uri;
import android.webkit.MimeTypeMap;
import java.io.FileDescriptor;
import java.io.IOException;
import java.util.Map;

/** Local metadata and previews use the same file mapping and codecs as playback. */
public class MediaMetadataRetriever implements AutoCloseable {
  public static final int OPTION_PREVIOUS_SYNC = 0, OPTION_NEXT_SYNC = 1, OPTION_CLOSEST_SYNC = 2, OPTION_CLOSEST = 3;
  public static final int METADATA_KEY_DURATION = 9, METADATA_KEY_NUM_TRACKS = 10, METADATA_KEY_MIMETYPE = 12,
      METADATA_KEY_HAS_AUDIO = 16, METADATA_KEY_HAS_VIDEO = 17, METADATA_KEY_VIDEO_WIDTH = 18,
      METADATA_KEY_VIDEO_HEIGHT = 19, METADATA_KEY_BITRATE = 20, METADATA_KEY_VIDEO_ROTATION = 24,
      METADATA_KEY_VIDEO_FRAME_COUNT = 32, METADATA_KEY_COLOR_STANDARD = 35, METADATA_KEY_COLOR_TRANSFER = 36,
      METADATA_KEY_COLOR_RANGE = 37, METADATA_KEY_SAMPLERATE = 38, METADATA_KEY_VIDEO_CODEC_MIME_TYPE = 40;

  private final MediaExtractor extractor = new MediaExtractor();
  private MediaFormat video, audio;
  private int index;
  private long duration, bitrate;
  private String type;

  private interface Source { void open() throws IOException; }

  private synchronized void set(Source source, String mime) {
    release();
    try {
      source.open();
      type = mime;
      for (int i = 0; i < extractor.getTrackCount(); i++) {
        var format = extractor.getTrackFormat(i);
        var codec = format.getString(MediaFormat.KEY_MIME);
        if (video == null && codec.startsWith("video/")) {
          video = format;
          index = i;
        }
        if (audio == null && codec.startsWith("audio/")) audio = format;
        duration = Math.max(duration, format.getLong(MediaFormat.KEY_DURATION, 0));
        bitrate += format.getInteger(MediaFormat.KEY_BIT_RATE, 0);
      }
    } catch (IOException e) {
      release();
      throw new IllegalArgumentException("Cannot open media source", e);
    }
  }

  public void setDataSource(String path) { setDataSource(path, null); }
  public void setDataSource(String path, Map<String, String> headers) {
    if (path == null) throw new IllegalArgumentException("Missing path");
    String extension = MimeTypeMap.getFileExtensionFromUrl(path);
    set(() -> extractor.setDataSource(path, headers), MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension));
  }
  public void setDataSource(Context context, Uri uri) {
    set(() -> extractor.setDataSource(context, uri, null), context.getContentResolver().getType(uri));
  }
  public void setDataSource(FileDescriptor fd) { setDataSource(fd, 0, Long.MAX_VALUE); }
  public void setDataSource(FileDescriptor fd, long offset, long length) {
    set(() -> extractor.setDataSource(fd, offset, length), null);
  }
  public void setDataSource(MediaDataSource source) { set(() -> extractor.setDataSource(source), null); }

  private static String number(MediaFormat format, String key) {
    return format != null && format.containsKey(key) ? Integer.toString(format.getInteger(key)) : null;
  }
  public synchronized String extractMetadata(int key) {
    if (extractor.getTrackCount() == 0) return null;
    return switch (key) {
      case METADATA_KEY_NUM_TRACKS -> Integer.toString(extractor.getTrackCount());
      case METADATA_KEY_DURATION -> duration > 0 ? Long.toString(duration / 1000) : null;
      case METADATA_KEY_BITRATE -> bitrate > 0 ? Long.toString(bitrate) : null;
      case METADATA_KEY_MIMETYPE -> type;
      case METADATA_KEY_HAS_AUDIO -> audio != null ? "yes" : null;
      case METADATA_KEY_HAS_VIDEO -> video != null ? "yes" : null;
      case METADATA_KEY_VIDEO_WIDTH -> number(video, MediaFormat.KEY_WIDTH);
      case METADATA_KEY_VIDEO_HEIGHT -> number(video, MediaFormat.KEY_HEIGHT);
      case METADATA_KEY_VIDEO_ROTATION -> video != null ? Integer.toString(video.getInteger(MediaFormat.KEY_ROTATION, 0)) : null;
      case METADATA_KEY_VIDEO_FRAME_COUNT -> number(video, "frame-count");
      case METADATA_KEY_VIDEO_CODEC_MIME_TYPE -> video != null ? video.getString(MediaFormat.KEY_MIME) : null;
      case METADATA_KEY_COLOR_STANDARD -> number(video, MediaFormat.KEY_COLOR_STANDARD);
      case METADATA_KEY_COLOR_TRANSFER -> number(video, MediaFormat.KEY_COLOR_TRANSFER);
      case METADATA_KEY_COLOR_RANGE -> number(video, MediaFormat.KEY_COLOR_RANGE);
      case METADATA_KEY_SAMPLERATE -> number(audio, MediaFormat.KEY_SAMPLE_RATE);
      default -> null;
    };
  }

  public Bitmap getFrameAtTime() { return getFrameAtTime(-1); }
  public Bitmap getFrameAtTime(long us) { return getFrameAtTime(us, OPTION_CLOSEST_SYNC); }
  public synchronized Bitmap getFrameAtTime(long us, int option) {
    checkOption(option);
    return video == null ? null : extractor.frame(index, us, option, 0, 0);
  }
  private static void checkOption(int option) {
    if (option < OPTION_PREVIOUS_SYNC || option > OPTION_CLOSEST)
      throw new IllegalArgumentException("Unknown frame option " + option);
  }
  public synchronized Bitmap getScaledFrameAtTime(long us, int option, int width, int height) {
    checkOption(option);
    if (width < 1 || height < 1) throw new IllegalArgumentException("Invalid preview size");
    if (video == null) return null;
    int w = video.getInteger(MediaFormat.KEY_WIDTH, 0), h = video.getInteger(MediaFormat.KEY_HEIGHT, 0);
    if (w <= 0 || h <= 0) return null;
    double scale = Math.min(1.0, Math.min((double) width / w, (double) height / h));
    return extractor.frame(index, us, option, Math.max(1, (int) Math.round(w * scale)),
                           Math.max(1, (int) Math.round(h * scale)));
  }
  public synchronized void release() {
    extractor.release();
    video = audio = null;
    type = null;
    duration = bitrate = 0;
  }
  @Override public void close() throws IOException { release(); }
}
