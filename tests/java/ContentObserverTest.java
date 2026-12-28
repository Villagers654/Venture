import android.app.Application;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.Context;
import android.database.CharArrayBuffer;
import android.database.ContentObserver;
import android.database.CursorWrapper;
import android.database.MatrixCursor;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Handler;
import android.os.HandlerThread;
import android.provider.MediaStore;
import android.provider.Settings;
import java.util.ArrayList;
import java.util.Collection;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class ContentObserverTest {
  private static void check(boolean ok, String what) {
    if (!ok) throw new AssertionError(what);
  }

  private static final Uri ROOT = MediaStore.Images.Media.EXTERNAL_CONTENT_URI;
  private static final Uri ROW = ContentUris.withAppendedId(ROOT, 31);
  private static final Uri OTHER = MediaStore.Video.Media.EXTERNAL_CONTENT_URI;

  static class Changes extends ContentObserver {
    final List<Uri> changes = new ArrayList<>();
    int flags;
    boolean self;
    Changes() { super(null); }
    @Override public void onChange(boolean self, Uri uri, int flags) {
      changes.add(uri);
      this.self = self;
      this.flags = flags;
    }
  }

  private static void singleDelivery(ContentResolver owner, ContentResolver sender) {
    Uri key = Uri.parse("content://items/row/2");
    Uri built = new Uri.Builder().scheme("content").encodedAuthority("items/row").path("/2").build();
    check(key.equals(built) && !key.getAuthority().equals(built.getAuthority()), "same text, different components");
    List<Uri> seen = new ArrayList<>();
    var observer = new ContentObserver(null) {
      @Override public void onChange(boolean self, Collection<Uri> changed, int flags) {
        check(!self && flags == ContentResolver.NOTIFY_UPDATE && changed.size() == 1, "single batch contract");
        seen.addAll(changed);
      }
    };
    owner.registerContentObserver(key, true, observer);
    Uri fresh = Uri.parse(new String(key.toString()));
    sender.notifyChange(built, null, ContentResolver.NOTIFY_UPDATE);
    sender.notifyChange(fresh, null, ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS);
    sender.notifyChange(fresh, observer, ContentResolver.NOTIFY_UPDATE);
    sender.notifyChange(fresh, null, ContentResolver.NOTIFY_UPDATE);
    check(seen.size() == 1 && seen.get(0) == fresh, "preserve current Uri object");
    sender.unregisterContentObserver(observer);
    owner.registerContentObserver(built, false, observer);
    sender.notifyChange(key, null, ContentResolver.NOTIFY_UPDATE);
    sender.notifyChange(built, null, ContentResolver.NOTIFY_UPDATE);
    check(seen.size() == 2 && seen.get(1) == built, "preserve builder authority");
    owner.unregisterContentObserver(observer);
  }

  private static void addresses() {
    check(ROW.toString().equals("content://media/external/images/media/31"), "image row");
    check(ContentUris.parseId(ROW) == 31 && ContentUris.removeId(ROW).equals(ROOT), "content IDs");
    check(ContentUris.parseId(MediaStore.AUTHORITY_URI) == -1, "empty path");
    var escaped = Uri.parse("content://items/a%2Fb?q=v#f");
    check(ContentUris.removeId(ContentUris.withAppendedId(escaped, Long.MIN_VALUE)).equals(escaped),
        "encoded segment, query and fragment");
    try {
      ContentUris.removeId(ROOT);
      throw new AssertionError("nonnumeric ID");
    } catch (NumberFormatException expected) {}
    check(MediaStore.Files.getContentUri("internal", 42).toString().equals("content://media/internal/file/42"),
        "file URI");
    check(MediaStore.Audio.Playlists.Members.getContentUri("external", 5).toString()
        .equals("content://media/external/audio/playlists/5/members"), "member URI");
  }

  private static void matching(ContentResolver a, ContentResolver b) {
    Changes exact = new Changes(), tree = new Changes(), row = new Changes();
    a.registerContentObserver(ROOT, false, exact);
    a.registerContentObserver(ROOT, true, tree);
    a.registerContentObserver(ROW, false, row);
    Uri queried = Uri.parse(ROW + "?color=red#anchor");
    b.notifyChange(queried, null, ContentResolver.NOTIFY_UPDATE);
    check(tree.changes.equals(List.of(queried)) && tree.flags == ContentResolver.NOTIFY_UPDATE
        && exact.changes.isEmpty() && row.changes.equals(List.of(queried)), "flags across contexts");
    b.notifyChange(ROOT, null, ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS);
    check(tree.changes.size() == 1 && row.changes.size() == 2 && exact.changes.size() == 1, "skip at leaf");
    b.notifyChange(ROW, null, ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS);
    check(tree.changes.size() == 2 && row.changes.size() == 3, "ancestor still notified");
    b.notifyChange(Uri.parse(ROOT + "x/31"), null);
    b.notifyChange(Uri.parse("content://5@media/external/images/media/31"), null);
    check(tree.changes.size() == 2 && row.changes.size() == 3, "authorities, users and segments");
    b.notifyChange(ROOT, tree);
    check(tree.changes.size() == 2 && exact.flags == ContentResolver.NOTIFY_SYNC_TO_NETWORK, "source excluded");
    b.unregisterContentObserver(tree);
    b.unregisterContentObserver(row);
    b.unregisterContentObserver(exact);
    b.unregisterContentObserver(exact);

    Changes self = new Changes() { @Override public boolean deliverSelfNotifications() { return true; } };
    Uri key = Uri.parse("content://items/a%2Fb");
    a.registerContentObserver(key, true, self);
    b.notifyChange(Uri.parse("content://items/a/b"), self);
    b.notifyChange(Uri.parse("content://0@items/a%2fb/c"), self, false);
    check(self.self && self.changes.size() == 1 && self.flags == 0, "self delivery and decoded path");
    b.unregisterContentObserver(self);

    List<List<Uri>> batches = new ArrayList<>();
    ContentObserver batch = new ContentObserver(null) {
      @Override public void onChange(boolean self, Collection<Uri> uris, int flags) {
        check(flags == ContentResolver.NOTIFY_INSERT, "batch flags");
        batches.add(List.copyOf(uris));
      }
    };
    a.registerContentObserver(ROOT, true, batch);
    b.notifyChange(List.of(ROW, OTHER, ROOT), null, ContentResolver.NOTIFY_INSERT);
    check(batches.equals(List.of(List.of(ROW, ROOT))), "ordered batch");
    a.registerContentObserver(ROW, false, batch);
    b.notifyChange(ROW, null, ContentResolver.NOTIFY_INSERT);
    check(batches.equals(List.of(List.of(ROW, ROOT), List.of(ROW, ROW))), "single URI batched twice");
    a.unregisterContentObserver(batch);

    ContentObserver once = new ContentObserver(null) {
      @Override public void onChange(boolean self) { a.unregisterContentObserver(this); }
    };
    a.registerContentObserver(ROOT, true, once);
    a.registerContentObserver(ROOT, true, row);
    a.registerContentObserver(ROOT, true, row);
    int before = row.changes.size();
    b.notifyChange(ROW, null);
    a.unregisterContentObserver(row);
    b.notifyChange(ROW, null);
    check(row.changes.size() == before + 2, "snapshot, duplicate registration and unregister all");
  }

  private static void repeatedChanges(ContentResolver resolver) {
    Uri base = Uri.parse("content://data/items");
    Uri first = Uri.parse("content://data/items/1?q=A");
    Uri second = Uri.parse("content://data/items/1?q=B");
    Changes tree = new Changes();
    resolver.registerContentObserver(first, false, tree);
    Uri same = Uri.parse(first.toString());
    resolver.notifyChange(same, null);
    resolver.notifyChange(new Uri.Builder().scheme("content").encodedAuthority("data/items")
        .path("1").encodedQuery("q=A").build(), null);
    check(tree.changes.size() == 1 && tree.changes.get(0) == same, "retain newly supplied URI and components");
    resolver.unregisterContentObserver(tree);
    tree.changes.clear();
    resolver.registerContentObserver(base, true, tree);
    resolver.notifyChange(first, null);
    resolver.notifyChange(second, null);
    resolver.notifyChange(Uri.parse("content://data/itemset/1"), null);
    resolver.notifyChange(new Uri.Builder().scheme("content").encodedAuthority("data/items")
        .path("1").build(), null);
    resolver.notifyChange(Uri.parse("content://5@data/items/1"), null);
    check(tree.changes.equals(List.of(first, second)), "raw prefix respects segments, components and users");

    var others = new ArrayList<Changes>();
    for (int i = 0; i < 12; i++) {
      Changes listener = new Changes();
      resolver.registerContentObserver(base, true, listener);
      others.add(listener);
    }
    resolver.notifyChange(first, null, ContentResolver.NOTIFY_INSERT);
    resolver.notifyChange(second, tree, ContentResolver.NOTIFY_UPDATE);
    resolver.notifyChange(Uri.parse("content://5@data/items/1"), null);
    resolver.notifyChange(base, null, ContentResolver.NOTIFY_UPDATE);
    resolver.notifyChange(base, null, ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS);
    for (Changes other : others) {
      check(other.changes.equals(List.of(first, second, base)) && other.flags == ContentResolver.NOTIFY_UPDATE,
          "repeated paths preserve current URI, user, flags and source");
    }
    check(tree.changes.equals(List.of(first, second, first, base)), "self filter for repeated paths");
    resolver.unregisterContentObserver(tree);
    resolver.notifyChange(base, null);
    check(tree.changes.size() == 4 && others.get(0).changes.size() == 4, "snapshot invalidated after removal");
    Uri sibling = Uri.parse("content://data/items/2");
    Changes row = new Changes();
    resolver.notifyChange(first, null);
    resolver.notifyChange(sibling, null);
    resolver.notifyChange(Uri.parse("content://data/itemset/2"), null);
    check(others.get(0).changes.size() == 6, "match consecutive rows, reject a sibling prefix");
    resolver.registerContentObserver(sibling, false, row);
    resolver.notifyChange(first, null);
    resolver.notifyChange(sibling, null);
    resolver.notifyChange(first, null);
    check(row.changes.equals(List.of(sibling)), "row filter survives directory changes");
    resolver.unregisterContentObserver(row);
    for (Changes other : others) resolver.unregisterContentObserver(other);
  }

  private static void cursors(ContentResolver a, ContentResolver b) {
    class Table extends MatrixCursor {
      Table() { super(new String[]{"item"}); }
      void changed() { onChange(true); }
    }
    Table table = new Table();
    table.addRow(new Object[]{"hello"});
    Changes local = new Changes(), outside = new Changes();
    try (CursorWrapper cursor = new CursorWrapper(table)) {
      cursor.moveToFirst();
      CharArrayBuffer buf = new CharArrayBuffer(2);
      cursor.copyStringToBuffer(0, buf);
      check(buf.sizeCopied == 5 && String.valueOf(buf.data, 0, buf.sizeCopied).equals("hello"), "wrapped row");
      cursor.registerContentObserver(local);
      var watched = new ArrayList<>(List.of(ROOT, OTHER));
      cursor.setNotificationUris(a, watched);
      watched.clear();
      check(cursor.getNotificationUri().equals(ROOT) && cursor.getNotificationUris().size() == 2, "stored URIs");
      b.notifyChange(ROW, null);
      b.notifyChange(OTHER, null);
      check(local.changes.size() == 2 && local.changes.getFirst() == null, "whole cursor invalidated");
      cursor.setNotificationUri(b, OTHER);
      a.notifyChange(ROW, null);
      cursor.deactivate();
      a.notifyChange(OTHER, null);
      check(local.changes.size() == 2, "old and deactivated watches removed");
      check(cursor.requery(), "requery");
      a.notifyChange(OTHER, null);
      a.registerContentObserver(OTHER, false, outside);
      table.changed();
      check(local.changes.size() == 3 && outside.changes.equals(List.of(OTHER)), "resume and no echo");
      a.unregisterContentObserver(outside);
    }
    a.notifyChange(OTHER, null);
    check(local.changes.size() == 3, "closed watch");
  }

  private static void posted(ContentResolver a) throws Exception {
    HandlerThread worker = new HandlerThread("observer-test");
    worker.start();
    try {
      var latch = new CountDownLatch(2);
      var seen = new ArrayList<Uri>();
      ContentObserver observer = new ContentObserver(new Handler(worker.getLooper())) {
        @Override public void onChange(boolean self, Uri uri) {
          check(Thread.currentThread() == worker, "wrong thread");
          seen.add(uri);
          latch.countDown();
        }
      };
      a.registerContentObserver(ROOT, true, observer);
      a.notifyChange(ROW, null);
      observer.dispatchChange(false);
      check(latch.await(5, TimeUnit.SECONDS) && ROW.equals(seen.get(0)) && seen.get(1) == null, "posted delivery");
      a.unregisterContentObserver(observer);
    } finally {
      worker.quitSafely();
      worker.join(5000);
      check(!worker.isAlive(), "looper stopped");
    }
  }

  private static void volume(Context context) {
    AudioManager audio = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
    var count = new AtomicInteger();
    var observer = new ContentObserver(null) {
      @Override public void onChange(boolean self, Uri uri) {
        check(!Thread.holdsLock(audio), "volume callback under lock");
        check(uri.equals(Settings.System.getUriFor("volume_music")), "volume address");
        count.incrementAndGet();
      }
    };
    var resolver = context.getContentResolver();
    resolver.registerContentObserver(Settings.System.CONTENT_URI, true, observer);
    audio.setStreamVolume(AudioManager.STREAM_MUSIC, 6, 0);
    audio.setStreamVolume(AudioManager.STREAM_MUSIC, 6, 0);
    audio.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_RAISE, 0);
    resolver.unregisterContentObserver(observer);
    check(count.get() == 2 && audio.getStreamVolume(AudioManager.STREAM_MUSIC) == 7, "volume changes");
  }

  public static void main(String[] args) throws Exception {
    Application app = new Application();
    var a = app.getContentResolver();
    var b = new Application().getContentResolver();
    addresses();
    singleDelivery(a, b);
    matching(a, b);
    repeatedChanges(a);
    cursors(a, b);
    posted(a);
    volume(app);
  }
}
