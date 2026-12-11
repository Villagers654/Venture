package android.content.pm;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.graphics.drawable.Icon;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;
import java.util.Set;

// API 25 launcher shortcut, as apps build it. Horizon OS launchers show none,
// so ShortcutManager keeps them for the app to read back.
public final class ShortcutInfo implements Parcelable {
  public static final String SHORTCUT_CATEGORY_CONVERSATION = "android.shortcut.conversation";
  public static final int DISABLED_REASON_NOT_DISABLED = 0, DISABLED_REASON_BY_APP = 1;
  public static final Creator<ShortcutInfo> CREATOR = new Creator<>() {
    @Override public ShortcutInfo createFromParcel(Parcel source) { return new ShortcutInfo(source.readString(), source.readString()); }
    @Override public ShortcutInfo[] newArray(int size) { return new ShortcutInfo[size]; }
  };
  private final String id, packageName;
  ComponentName activity;
  Icon icon;
  CharSequence shortLabel, longLabel, disabledMessage;
  Intent[] intents;
  Set<String> categories;
  PersistableBundle extras;
  int rank;
  boolean enabled = true, dynamic, pinned;
  long lastChanged = System.currentTimeMillis();

  private ShortcutInfo(String id, String packageName) {
    this.id = id;
    this.packageName = packageName;
  }
  public String getId() { return id; }
  public String getPackage() { return packageName; }
  public ComponentName getActivity() { return activity; }
  public CharSequence getShortLabel() { return shortLabel; }
  public CharSequence getLongLabel() { return longLabel; }
  public CharSequence getDisabledMessage() { return disabledMessage; }
  public int getDisabledReason() { return enabled ? DISABLED_REASON_NOT_DISABLED : DISABLED_REASON_BY_APP; }
  public Intent getIntent() { return intents == null || intents.length == 0 ? null : new Intent(intents[intents.length - 1]); }
  public Intent[] getIntents() {
    if (intents == null) return new Intent[0];
    Intent[] copy = new Intent[intents.length];
    for (int i = 0; i < intents.length; ++i) copy[i] = new Intent(intents[i]);
    return copy;
  }
  public Set<String> getCategories() { return categories; }
  public PersistableBundle getExtras() { return extras; }
  public int getRank() { return rank; }
  public long getLastChangedTimestamp() { return lastChanged; }
  public boolean isEnabled() { return enabled; }
  public boolean isDynamic() { return dynamic; }
  public boolean isPinned() { return pinned; }
  public boolean isDeclaredInManifest() { return false; }
  public boolean isImmutable() { return false; }
  public android.os.UserHandle getUserHandle() { return android.os.Process.myUserHandle(); }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) { dest.writeString(id); dest.writeString(packageName); }
  @Override public String toString() { return "ShortcutInfo {id=" + id + "}"; }

  public static class Builder {
    private final ShortcutInfo info;
    public Builder(Context context, String id) {
      if (id == null || id.isEmpty()) throw new IllegalArgumentException("Shortcut ID must be provided");
      info = new ShortcutInfo(id, context.getPackageName());
    }
    public Builder setActivity(ComponentName activity) { info.activity = activity; return this; }
    public Builder setIcon(Icon icon) { info.icon = icon; return this; }
    public Builder setShortLabel(CharSequence label) {
      if (label == null || label.length() == 0) throw new IllegalArgumentException("Short label must be provided");
      info.shortLabel = label; return this;
    }
    public Builder setLongLabel(CharSequence label) { info.longLabel = label; return this; }
    public Builder setDisabledMessage(CharSequence message) { info.disabledMessage = message; return this; }
    public Builder setIntent(Intent intent) { return setIntents(new Intent[] {intent}); }
    public Builder setIntents(Intent[] intents) {
      if (intents == null || intents.length == 0) throw new IllegalArgumentException("Intents must be provided");
      for (Intent intent : intents) {
        if (intent == null) throw new NullPointerException("intent cannot be null");
        if (intent.getAction() == null) throw new NullPointerException("intent's action must be set");
      }
      info.intents = intents.clone(); return this;
    }
    public Builder setCategories(Set<String> categories) { info.categories = categories; return this; }
    public Builder setExtras(PersistableBundle extras) { info.extras = extras; return this; }
    public Builder setRank(int rank) {
      if (rank < 0) throw new IllegalArgumentException("Rank cannot be negative");
      info.rank = rank; return this;
    }
    public Builder setLongLived(boolean longLived) { return this; }
    public ShortcutInfo build() { return info; }
  }
}
