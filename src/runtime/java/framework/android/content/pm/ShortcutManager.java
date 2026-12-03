package android.content.pm;

import android.content.Context;
import android.content.IntentSender;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// API 25 (Context.SHORTCUT_SERVICE). Horizon OS launchers show no app
// shortcuts and cannot pin them; the app's dynamic shortcuts are kept for this
// process, so publishing, listing and removing them behave as on Android.
public class ShortcutManager {
  public static final int FLAG_MATCH_MANIFEST = 1, FLAG_MATCH_DYNAMIC = 2, FLAG_MATCH_PINNED = 4, FLAG_MATCH_CACHED = 8;
  private static final int MAX_PER_ACTIVITY = 15;
  private final Map<String, ShortcutInfo> dynamic = new LinkedHashMap<>();

  public ShortcutManager(Context context) {}
  public synchronized boolean setDynamicShortcuts(List<ShortcutInfo> shortcuts) {
    check(shortcuts, shortcuts.size());
    dynamic.clear();
    put(shortcuts);
    return true;
  }
  public synchronized List<ShortcutInfo> getDynamicShortcuts() { return new ArrayList<>(dynamic.values()); }
  public List<ShortcutInfo> getManifestShortcuts() { return new ArrayList<>(); }
  public List<ShortcutInfo> getPinnedShortcuts() { return new ArrayList<>(); }
  public synchronized List<ShortcutInfo> getShortcuts(int matchFlags) {
    return (matchFlags & FLAG_MATCH_DYNAMIC) != 0 ? getDynamicShortcuts() : new ArrayList<>();
  }
  public synchronized boolean addDynamicShortcuts(List<ShortcutInfo> shortcuts) {
    int added = 0;
    for (ShortcutInfo s : shortcuts) if (!dynamic.containsKey(s.getId())) ++added;
    check(shortcuts, dynamic.size() + added);
    put(shortcuts);
    return true;
  }
  public synchronized void pushDynamicShortcut(ShortcutInfo shortcut) {
    dynamic.remove(shortcut.getId());
    if (dynamic.size() >= MAX_PER_ACTIVITY) {
      // Android drops the lowest-ranked (highest rank number) dynamic shortcut.
      ShortcutInfo last = null;
      for (ShortcutInfo s : dynamic.values()) if (last == null || s.getRank() >= last.getRank()) last = s;
      dynamic.remove(last.getId());
    }
    put(List.of(shortcut));
  }
  public synchronized boolean updateShortcuts(List<ShortcutInfo> shortcuts) {
    for (ShortcutInfo s : shortcuts) if (dynamic.containsKey(s.getId())) put(List.of(s));
    return true;
  }
  public synchronized void removeDynamicShortcuts(List<String> ids) { for (String id : ids) dynamic.remove(id); }
  public synchronized void removeAllDynamicShortcuts() { dynamic.clear(); }
  public synchronized void removeLongLivedShortcuts(List<String> ids) { removeDynamicShortcuts(ids); }
  public synchronized void disableShortcuts(List<String> ids) { removeDynamicShortcuts(ids); }
  public synchronized void disableShortcuts(List<String> ids, CharSequence message) { removeDynamicShortcuts(ids); }
  public void enableShortcuts(List<String> ids) {}
  public int getMaxShortcutCountPerActivity() { return MAX_PER_ACTIVITY; }
  public boolean isRateLimitingActive() { return false; }
  public int getIconMaxWidth() { return 192; }
  public int getIconMaxHeight() { return 192; }
  public void reportShortcutUsed(String shortcutId) {}
  public boolean isRequestPinShortcutSupported() { return false; }
  public boolean requestPinShortcut(ShortcutInfo shortcut, IntentSender resultIntent) { return false; }
  public android.content.Intent createShortcutResultIntent(ShortcutInfo shortcut) { return new android.content.Intent(); }

  private void check(List<ShortcutInfo> shortcuts, int total) {
    for (ShortcutInfo s : shortcuts)
      if (s.shortLabel == null || s.intents == null)
        throw new IllegalArgumentException("Shortcut " + s.getId() + " must have a short label and an intent");
    if (total > MAX_PER_ACTIVITY)
      throw new IllegalArgumentException("Max number of dynamic shortcuts exceeded");
  }
  private void put(List<ShortcutInfo> shortcuts) {
    for (ShortcutInfo s : shortcuts) {
      s.dynamic = true;
      s.lastChanged = System.currentTimeMillis();
      dynamic.put(s.getId(), s);
    }
  }
}
