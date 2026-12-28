package com.venture.runtime;

import android.content.ContentResolver;
import android.database.ContentObserver;
import android.net.Uri;
import android.os.UserHandle;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;

/** One content service per running application, shared by its contexts. */
public final class ContentChanges {
  // Only the classic Uri implementation knows whether equal encodings
  // preserve component boundaries. The layoutlib implementation uses
  // the decoded authority and path comparisons below.
  public interface EncodedUri {
    boolean ventureSameEncoded(Uri base);
    boolean ventureChildOf(Uri base);
  }

  // Publish immutable snapshots per authority. Writes hold this service's lock.
  // The reverse index only links registrations of the same observer, so removing
  // an observer doesn't require visiting unrelated authorities or invoking app code.
  private static final class Group {
    static final Group NONE = new Group(new Watch[0], false);
    final Watch[] items;
    final boolean mayRepeat;
    Group(Watch[] items, boolean mayRepeat) {
      this.items = items;
      this.mayRepeat = mayRepeat;
    }

    // Reuse the last match within this immutable group. Keep only the
    // normalized path, never a notified Uri or its query.
    private record Selection(int user, int filter, String path, boolean subtree, Watch[] matches) {
      boolean covers(String changed) { return subtree ? changed.startsWith(path) : path.equals(changed); }
    }
    private volatile Selection recent;
    Watch[] select(int user, String path, int flags) {
      int filter = flags & ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS;
      Selection old = recent;
      if (old != null && user == old.user && filter == old.filter && old.covers(path))
        return old.matches;
      var matches = new ArrayList<Watch>();
      // Consecutive row changes under an unwatched directory have the same
      // interested ancestors. A single registration inside makes the exact
      // row significant. The trailing slash keeps siblings distinct.
      int directory = path.lastIndexOf('/') + 1;
      for (Watch item : items) {
        if (directory > 0 && item.path.regionMatches(0, path, 0, directory)) directory = 0;
        if (item.matches(user, path, flags)) matches.add(item);
      }
      Watch[] next = matches.size() == items.length ? items : matches.toArray(Watch[]::new);
      if (directory > 0 && directory <= 256)
        recent = new Selection(user, filter, path.substring(0, directory), true, next);
      else if (path.length() <= 256)
        recent = new Selection(user, filter, path, false, next);
      return next;
    }
  }
  // A cursor may register, receive changes and close while every other
  // subscription stays put. Append to the group only when another watch
  // arrives, so that removing the newest one can reuse the whole group.
  private record Bucket(Group group, Watch last) {
    boolean mayRepeat() {
      return group.mayRepeat || last != null && last.previous != null && group != Group.NONE;
    }
    Bucket append(Watch next) {
      if (last == null) return new Bucket(group, next);
      Watch[] items = Arrays.copyOf(group.items, group.items.length + 1);
      items[items.length - 1] = last;
      return new Bucket(new Group(items, mayRepeat()), next);
    }
    Bucket without(Watch watch) {
      Watch tail = last != null && last.observer == watch.observer ? null : last;
      if (last == watch && watch.previous == null)
        return group == Group.NONE ? null : new Bucket(group, null);
      int keep = 0;
      for (Watch item : group.items) if (item.observer != watch.observer) ++keep;
      if (keep == 0) return tail == null ? null : new Bucket(Group.NONE, tail);
      if (keep == group.items.length) return tail == last ? this : new Bucket(group, tail);
      Watch[] next = new Watch[keep];
      int i = 0;
      for (Watch item : group.items) if (item.observer != watch.observer) next[i++] = item;
      return new Bucket(new Group(next, keep > 1 && group.mayRepeat), tail);
    }
  }

  // Empty and single-registration services do not need the indexes. A null
  // slot tells readers to look in the index instead.
  private static final class Single {
    final Uri uri;
    final String authority;
    final int user;
    final int skip;
    final ContentObserver observer;
    final boolean plain, local;
    private Watch resolved;
    Single(Address address, boolean descendants, ContentObserver observer) {
      uri = address.uri;
      authority = address.authority;
      user = address.user;
      skip = descendants ? ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS : 0;
      this.observer = observer;
      plain = authority.indexOf('@') < 0 && uri.toString().startsWith("content://");
      local = user == UserHandle.myUserId() || user == -1;
    }

    Watch watch() {
      // Watch is immutable. Concurrent callers can derive the same result.
      Watch w = resolved;
      if (w == null) resolved = w = new Watch(authority, user, path(uri),
          skip != 0, observer, null);
      return w;
    }

    void sendOther(Uri uri, boolean self, int flags) {
      if (plain && skip != 0 && (flags & skip) == 0
          && uri instanceof EncodedUri && ((EncodedUri) uri).ventureChildOf(this.uri)) {
        if (local) dispatchOne(observer, self, uri, flags);
        return;
      }
      // Reject a different provider without building an address or a path.
      String target = uri.getAuthority();
      if (target != null && !authority.equals(target) && target.indexOf('@') < 0) return;
      Address a = Address.of(uri, UserHandle.myUserId());
      if (matches(a, flags)) dispatchOne(observer, self, a.uri, flags);
    }

    boolean matches(Address a, int flags) {
      return authority.equals(a.authority) && watch().matches(a.user, path(a.uri), flags);
    }
  }
  private static final Single EMPTY = new Single(new Address("", 0, Uri.EMPTY), false, null);
  // Venture hosts one application for the lifetime of the process. A resolver
  // created before startup sees the same service once the app is attached.
  private static final ContentChanges INSTANCE = new ContentChanges();
  private volatile Single slot = EMPTY;
  private final ConcurrentHashMap<String, Bucket> authorities = new ConcurrentHashMap<>();
  private final IdentityHashMap<ContentObserver, Watch> registrations = new IdentityHashMap<>();

  public static ContentChanges current() {
    return INSTANCE;
  }

  private record Address(String authority, int user, Uri uri) {
    static String plainAuthority(Uri uri) {
      String encoded = uri.getEncodedAuthority();
      if (encoded == null) return "";
      return encoded.indexOf('@') < 0 ? uri.getAuthority() : null;
    }
    static Address of(Uri uri, int user) {
      String authority = plainAuthority(uri);
      return authority != null ? new Address(authority, user, uri) : withUser(uri, user);
    }
    private static Address withUser(Uri uri, int user) {
      String authority = uri.getEncodedAuthority();
      int at = authority.lastIndexOf('@');
      if (at > 0) {
        try {
          user = Integer.parseInt(authority, 0, at, 10);
          authority = authority.substring(at + 1);
          uri = uri.buildUpon().encodedAuthority(authority).build();
        } catch (NumberFormatException ignored) {
          // Only a numeric prefix denotes an Android user.
        }
      }
      return new Address(Uri.decode(authority), user, uri);
    }
  }

  // Android compares decoded path segments, ignoring empty ones. Most provider
  // paths are already in that form. For the rest, keep an encoded slash inside
  // its segment distinct from a real separator (and from a literal "%2F").
  private static String path(Uri uri) {
    String raw = uri.getEncodedPath();
    if (raw == null || raw.isEmpty()) return "";
    if (raw.startsWith("/") && !raw.endsWith("/") && raw.indexOf('%') < 0 && !raw.contains("//"))
      return raw;
    var out = new StringBuilder(raw.length());
    for (String segment : uri.getPathSegments())
      out.append('/').append(segment.replace("%", "%25").replace("/", "%2F"));
    return out.toString();
  }

  private record Watch(String authority, int user, String path, boolean descendants,
                       ContentObserver observer, Watch previous) {
    boolean matches(int target, String changed, int flags) {
      if (user != target && user != -1 && target != -1) return false;
      // AOSP ContentService.ObserverNode: changing a parent also invalidates
      // its children. The skip flag filters descendant subscriptions at and
      // below the change, leaving interested ancestors alone.
      if (path.length() < changed.length())
        return descendants && changed.charAt(path.length()) == '/' && changed.startsWith(path);
      if (descendants && (flags & ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS) != 0) return false;
      if (path.length() == changed.length()) return path.equals(changed);
      return path.charAt(changed.length()) == '/' && path.startsWith(changed);
    }
  }

  public synchronized void register(Uri uri, boolean descendants, ContentObserver observer, int user) {
    Objects.requireNonNull(observer);
    Address a = Address.of(uri, user == -2 ? UserHandle.myUserId() : user);
    Single first = slot;
    if (first == EMPTY) {
      slot = new Single(a, descendants, observer);
      return;
    }
    if (first != null) {
      addToIndex(first.watch());
      slot = null;
    }
    addToIndex(new Watch(a.authority, a.user, path(a.uri), descendants, observer,
        registrations.get(observer)));
  }

  private void addToIndex(Watch watch) {
    Bucket old = authorities.get(watch.authority);
    registrations.put(watch.observer, watch);
    authorities.put(watch.authority, old == null ? new Bucket(Group.NONE, watch) : old.append(watch));
  }

  public synchronized void unregister(ContentObserver observer) {
    Objects.requireNonNull(observer);
    if (slot != null) {
      if (slot.observer == observer) slot = EMPTY;
      return;
    }
    for (Watch w = registrations.remove(observer); w != null; w = w.previous) {
      Bucket bucket = authorities.get(w.authority);
      if (bucket == null) continue;
      Bucket next = bucket.without(w);
      if (next == null) authorities.remove(w.authority);
      else if (next != bucket) authorities.put(w.authority, next);
    }
    if (registrations.isEmpty()) slot = EMPTY;
  }

  public void notifyChange(Uri uri, ContentObserver source, int flags) {
    Objects.requireNonNull(uri);
    Single one = slot;
    if (one == EMPTY) return;
    if (one == null) {
      notifyIndexed(uri, source, flags, deliverSelf(source));
      return;
    }
    if (source != null && !deliverSelf(source) && source == one.observer) return;
    if (uri == one.uri || (uri instanceof EncodedUri && ((EncodedUri) uri).ventureSameEncoded(one.uri))) {
      if (one.local && (flags & one.skip) == 0)
        dispatchOne(one.observer, source == one.observer, uri, flags);
    } else {
      one.sendOther(uri, source == one.observer, flags);
    }
  }

  private void notifyIndexed(Uri uri, ContentObserver source, int flags, boolean self) {
    String authority = Address.plainAuthority(uri);
    int user = UserHandle.myUserId();
    if (authority == null) {
      Address a = Address.withUser(uri, user);
      authority = a.authority;
      user = a.user;
      uri = a.uri;
    }
    Bucket bucket = authorities.get(authority);
    if (bucket != null) collect(uri, user, bucket, source, flags, self, null);
  }

  public void notifyChange(Collection<Uri> uris, ContentObserver source, int flags) {
    Objects.requireNonNull(uris);
    Single one = slot;
    if (one == EMPTY) return;
    boolean self = deliverSelf(source);
    if (one != null) {
      if (one.observer == source && !self) return;
      var changes = new ArrayList<Uri>();
      for (Uri uri : uris) {
        Address a = Address.of(uri, UserHandle.myUserId());
        if (one.matches(a, flags)) changes.add(a.uri);
      }
      if (!changes.isEmpty()) dispatch(one.observer, one.observer == source, changes, flags);
      return;
    }
    Batches batches = new Batches();
    for (Uri uri : uris) {
      Address a = Address.of(uri, UserHandle.myUserId());
      Bucket bucket = authorities.get(a.authority);
      if (bucket != null) collect(a.uri, a.user, bucket, source, flags, self, batches);
    }
    batches.send(source, flags);
  }

  private static final class Batches {
    private ContentObserver first;
    private final ArrayList<Uri> changes = new ArrayList<>();
    private IdentityHashMap<ContentObserver, ArrayList<Uri>> others;

    void add(ContentObserver observer, Uri uri) {
      if (first == null) first = observer;
      if (first == observer) {
        changes.add(uri);
        return;
      }
      if (others == null) others = new IdentityHashMap<>(4);
      others.computeIfAbsent(observer, key -> new ArrayList<>()).add(uri);
    }

    void send(ContentObserver source, int flags) {
      if (first != null) dispatch(first, first == source, changes, flags);
      if (others != null) others.forEach((observer, list) -> dispatch(observer, observer == source, list, flags));
    }
  }

  private static boolean deliverSelf(ContentObserver source) {
    if (source == null) return false;
    try {
      return source.deliverSelfNotifications();
    } catch (RuntimeException failure) {
      report(failure);
      return false;
    }
  }

  private static void collect(Uri uri, int user, Bucket bucket, ContentObserver source,
                              int flags, boolean deliverSelf, Batches batches) {
    String path = path(uri);
    Group group = bucket.group;
    boolean selected = group.items.length >= 8;
    Watch[] list = selected ? group.select(user, path, flags) : group.items;
    int size = bucket.last == null ? list.length : list.length + 1;
    // Batch multi-URI calls and duplicate matches. Do this after filtering
    // so that a lone match never has to allocate a batch.
    boolean standalone = batches == null;
    if (standalone && size > 1 && bucket.mayRepeat()) batches = new Batches();
    List<Uri> single = null;
    // A stable snapshot allows an app to unregister or register from a callback.
    for (int i = 0; i < size; i++) {
      Watch watch = i < list.length ? list[i] : bucket.last;
      if ((!selected || i == list.length) && !watch.matches(user, path, flags)) continue;
      ContentObserver observer = watch.observer;
      if (observer == source && !deliverSelf) continue;
      if (batches != null) {
        batches.add(observer, uri);
      } else if (size == 1) {
        dispatchOne(observer, observer == source, uri, flags);
      } else {
        if (single == null) single = List.of(uri);
        dispatch(observer, observer == source, single, flags);
      }
    }
    if (standalone && batches != null) batches.send(source, flags);
  }

  private static void dispatchOne(ContentObserver observer, boolean self, Uri uri, int flags) {
    try {
      observer.dispatchChange(self, uri, flags);
    } catch (RuntimeException failure) {
      report(failure);
    }
  }

  private static void dispatch(ContentObserver observer, boolean self, Collection<Uri> changes, int flags) {
    try {
      observer.dispatchChange(self, changes, flags);
    } catch (RuntimeException failure) {
      report(failure);
    }
  }

  private static void report(RuntimeException failure) {
    // Avoid logging provider addresses and exception messages supplied by apps.
    System.getLogger("ContentResolver").log(System.Logger.Level.WARNING,
        "Observer failed (" + failure.getClass().getSimpleName() + ")");
  }
}
