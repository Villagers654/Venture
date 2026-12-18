package com.venture.runtime;

import android.content.ContentProvider;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.webkit.MimeTypeMap;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/** Read-only MediaStore collections in this package's emulated external
 * storage. Never index the host's libraries, document grants or app data. */
public final class HostMedia extends ContentProvider {
  private static final String[] DEFAULT = {"_id", "_display_name", "_data", "mime_type", "_size", "date_modified"};
  private final Path root;
  private Map<Long, Entry> entries = Map.of();

  public static void install() {
    var env = RuntimeEnvironment.get();
    env.contentProviders.putIfAbsent("media", new HostMedia(env.data.toPath().resolve("external")));
  }

  private HostMedia(Path root) { this.root = root; }
  @Override public boolean onCreate() { return true; }

  private static final class Entry {
    final Path file;
    final String mime, bucket, name;
    final int type, bucketId;
    final long id, size, modified;
    boolean probed;
    Integer width, height;
    Long duration;

    Entry(Path file, String mime, int type, long id, BasicFileAttributes attrs) {
      this.file = file; this.mime = mime; this.type = type; this.id = id;
      size = attrs.size(); modified = attrs.lastModifiedTime().toMillis();
      name = file.getFileName().toString();
      bucket = file.getParent().getFileName().toString();
      bucketId = RuntimeEnvironment.toGuestPath(file.getParent().toString()).toLowerCase(Locale.ROOT).hashCode();
    }

    // Folder and name queries never open a movie. Read stream headers on
    // demand, once per version of the file, without starting a codec.
    void probe() {
      if (probed || type == 1) return;
      probed = true;
      MediaExtractor extractor = new MediaExtractor();
      try {
        extractor.setDataSource(file.toString());
        for (int i = 0; i < extractor.getTrackCount(); ++i) {
          MediaFormat format = extractor.getTrackFormat(i);
          if (format.containsKey(MediaFormat.KEY_WIDTH)) width = format.getInteger(MediaFormat.KEY_WIDTH);
          if (format.containsKey(MediaFormat.KEY_HEIGHT)) height = format.getInteger(MediaFormat.KEY_HEIGHT);
          if (format.containsKey(MediaFormat.KEY_DURATION))
            duration = Math.max(duration == null ? 0 : duration, format.getLong(MediaFormat.KEY_DURATION) / 1000);
        }
      } catch (IOException | RuntimeException ignored) {
        // A partially copied or unrecognized file can still be listed.
      } finally { extractor.release(); }
    }

    Object column(String key) {
      return switch (key) {
        case "_id" -> id;
        case "_data" -> RuntimeEnvironment.toGuestPath(file.toString());
        case "_display_name" -> name;
        case "title" -> name.substring(0, name.lastIndexOf('.'));
        case "mime_type" -> mime;
        case "media_type" -> type;
        case "bucket_id" -> bucketId;
        case "bucket_display_name" -> bucket;
        case "volume_name" -> "external_primary";
        case "_size" -> size;
        case "date_modified", "date_added" -> modified / 1000;
        case "width" -> { probe(); yield width; }
        case "height" -> { probe(); yield height; }
        case "duration" -> { probe(); yield duration; }
        default -> null;
      };
    }
  }

  private boolean inside(Path path) throws IOException {
    return !Files.isSymbolicLink(path) && path.toRealPath().startsWith(root.getParent().toRealPath().resolve("external"));
  }

  private void refresh() throws IOException {
    Map<Long, Entry> next = new LinkedHashMap<>();
    if (Files.isDirectory(root, LinkOption.NOFOLLOW_LINKS) && inside(root))
      Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
        @Override public FileVisitResult preVisitDirectory(Path dir, BasicFileAttributes attrs) throws IOException {
          String name = dir.getFileName().toString();
          if (attrs.isOther() || name.startsWith(".") || name.equalsIgnoreCase("Android") ||
              !inside(dir) || Files.exists(dir.resolve(".nomedia"))) return FileVisitResult.SKIP_SUBTREE;
          return FileVisitResult.CONTINUE;
        }
        @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) throws IOException {
          String name = file.getFileName().toString();
          int dot = name.lastIndexOf('.');
          if (!attrs.isRegularFile() || attrs.isSymbolicLink() || dot <= 0 || name.startsWith("."))
            return FileVisitResult.CONTINUE;
          String mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substring(dot+1).toLowerCase(Locale.ROOT));
          if (mime == null) return FileVisitResult.CONTINUE;
          int type = mime.startsWith("image/") ? 1 : mime.startsWith("audio/") ? 2 : mime.startsWith("video/") ? 3 : 0;
          if (type == 0 || !inside(file)) return FileVisitResult.CONTINUE;
          long id = Integer.toUnsignedLong(root.relativize(file).toString().hashCode()) + 1;
          while (next.containsKey(id)) ++id;
          Entry old = entries.get(id);
          next.put(id, old != null && old.file.equals(file) && old.size == attrs.size() &&
                   old.modified == attrs.lastModifiedTime().toMillis() ? old : new Entry(file, mime, type, id, attrs));
          return FileVisitResult.CONTINUE;
        }
        @Override public FileVisitResult visitFileFailed(Path file, IOException e) { return FileVisitResult.CONTINUE; }
      });
    entries = next;
  }

  private record Collection(int type, long id) {
    boolean matches(Entry entry) { return (id == 0 || id == entry.id) && (type == 0 || type == entry.type); }
    static Collection parse(Uri uri) {
      var parts = uri.getPathSegments();
      if (parts.size() < 2 || !(parts.get(0).equals("external") || parts.get(0).equals("external_primary"))) return null;
      int type = switch (parts.get(1)) {
        case "file" -> 0; case "images" -> 1; case "audio" -> 2; case "video" -> 3; default -> -1;
      };
      int n = type == 0 ? 2 : 3;
      if (type < 0 || parts.size() < n || (type != 0 && !parts.get(2).equals("media"))) return null;
      if (parts.size() == n) return new Collection(type, 0);
      if (parts.size() != n + 1) return null;
      try {
        long id = Long.parseLong(parts.get(n));
        return id > 0 ? new Collection(type, id) : null;
      } catch (NumberFormatException e) { return null; }
    }
  }

  // Restrict selection to common ID and media-kind predicates. No caller
  // text is interpreted as a host path or passed to a database engine.
  private static boolean selected(Entry entry, String selection, String[] args) {
    if (selection == null || selection.isBlank()) return true;
    int arg = 0;
    for (String clause : selection.toLowerCase(Locale.ROOT).replaceAll("[\\s()]", "").split("and")) {
      if (clause.equals("media_typein1,3")) {
        if (entry.type != 1 && entry.type != 3) return false;
      } else {
        int eq = clause.indexOf('=');
        if (eq < 1) return false;
        String value = clause.substring(eq + 1);
        if (value.equals("?")) {
          if (args == null || arg == args.length) return false;
          value = args[arg++];
        }
        String column = clause.substring(0, eq);
        if (!column.equals("_id") && !column.equals("bucket_id") && !column.equals("media_type")) return false;
        if (!entry.column(column).toString().equals(value)) return false;
      }
    }
    return true;
  }

  @Override public synchronized Cursor query(Uri uri, String[] projection, String selection,
                                               String[] args, String sortOrder) {
    Collection collection = Collection.parse(uri);
    if (collection == null) return null;
    String[] columns = projection == null ? DEFAULT : projection;
    MatrixCursor cursor = new MatrixCursor(columns);
    try { refresh(); } catch (IOException e) { return cursor; }
    var rows = new ArrayList<Entry>();
    for (var entry : entries.values())
      if (collection.matches(entry) && selected(entry, selection, args)) rows.add(entry);
    if (sortOrder != null) {
      String order = sortOrder.toLowerCase(Locale.ROOT);
      Comparator<Entry> by = order.startsWith("date_") ? Comparator.comparingLong(e -> e.modified) :
                             Comparator.comparing(e -> e.name, String.CASE_INSENSITIVE_ORDER);
      rows.sort(order.endsWith(" desc") ? by.reversed() : by);
    }
    for (var entry : rows) {
      var row = cursor.newRow();
      for (String key : columns) row.add(entry.column(key));
    }
    return cursor;
  }

  private synchronized Entry resolve(Uri uri) {
    Collection collection = Collection.parse(uri);
    if (collection == null || collection.id == 0) return null;
    try {
      if (!entries.containsKey(collection.id)) refresh();
      Entry entry = entries.get(collection.id);
      if (entry != null && collection.matches(entry) && inside(entry.file) &&
          Files.isRegularFile(entry.file, LinkOption.NOFOLLOW_LINKS)) return entry;
    } catch (IOException ignored) {}
    return null;
  }
  @Override public String getType(Uri uri) {
    Entry entry = resolve(uri);
    return entry == null ? null : entry.mime;
  }
  @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
    Entry entry = resolve(uri);
    if (entry == null || !"r".equals(mode)) throw new FileNotFoundException("No readable media for URI");
    return ParcelFileDescriptor.open(entry.file.toFile(), ParcelFileDescriptor.MODE_READ_ONLY);
  }
}
