package android.media;

import android.content.Context;
import android.view.Display;
import java.util.IdentityHashMap;

/** The in-process device route; no remote casting/presentation provider is installed. */
public class MediaRouter {
  public static final int ROUTE_TYPE_LIVE_AUDIO = 1, ROUTE_TYPE_LIVE_VIDEO = 2,
      ROUTE_TYPE_USER = 0x800000, CALLBACK_FLAG_PERFORM_ACTIVE_SCAN = 1,
      CALLBACK_FLAG_UNFILTERED_EVENTS = 2, CALLBACK_FLAG_REQUEST_DISCOVERY = 4,
      CALLBACK_FLAG_PASSIVE_DISCOVERY = 8;
  private final RouteCategory system = new RouteCategory("System", ROUTE_TYPE_LIVE_AUDIO | ROUTE_TYPE_LIVE_VIDEO, false);
  private final RouteInfo local = new RouteInfo(system);
  private final IdentityHashMap<Callback, Integer> callbacks = new IdentityHashMap<>();
  // Routes an app publishes itself (androidx.mediarouter's legacy provider);
  // AOSP keeps them with the system routes. They are listed, never selected.
  private final java.util.List<RouteInfo> routes = new java.util.ArrayList<>(java.util.List.of(local));
  private final java.util.List<RouteCategory> categories = new java.util.ArrayList<>(java.util.List.of(system));
  public RouteInfo getDefaultRoute() { return local; }
  public RouteInfo getSelectedRoute(int types) { return local; }
  public synchronized int getRouteCount() { return routes.size(); }
  public synchronized RouteInfo getRouteAt(int index) { return routes.get(index); }
  public synchronized int getCategoryCount() { return categories.size(); }
  public synchronized RouteCategory getCategoryAt(int index) { return categories.get(index); }
  public RouteCategory getSystemCategory() { return system; }
  public synchronized RouteCategory createRouteCategory(CharSequence name, boolean groupable) {
    RouteCategory category = new RouteCategory(name, ROUTE_TYPE_USER, groupable);
    categories.add(category);
    return category;
  }
  public RouteCategory createRouteCategory(int nameResId, boolean groupable) {
    return createRouteCategory("", groupable);
  }
  public UserRouteInfo createUserRoute(RouteCategory category) { return new UserRouteInfo(category); }
  public void addUserRoute(UserRouteInfo route) {
    java.util.List<Callback> notify;
    synchronized (this) {
      if (routes.contains(route)) return;
      routes.add(route);
      notify = new java.util.ArrayList<>(callbacks.keySet());
    }
    for (Callback callback : notify) callback.onRouteAdded(this, route);
  }
  public void removeUserRoute(UserRouteInfo route) {
    java.util.List<Callback> notify;
    synchronized (this) {
      if (!routes.remove(route)) return;
      notify = new java.util.ArrayList<>(callbacks.keySet());
    }
    for (Callback callback : notify) callback.onRouteRemoved(this, route);
  }
  public void clearUserRoutes() {
    for (RouteInfo route : snapshot()) if (route instanceof UserRouteInfo user) removeUserRoute(user);
  }
  private synchronized java.util.List<RouteInfo> snapshot() { return new java.util.ArrayList<>(routes); }
  public synchronized void addCallback(int types, Callback callback) { addCallback(types, callback, 0); }
  public synchronized void addCallback(int types, Callback callback, int flags) {
    java.util.Objects.requireNonNull(callback);
    callbacks.merge(callback, types, (a, b) -> a | b);
  }
  public synchronized void removeCallback(Callback callback) { callbacks.remove(callback); }
  public void selectRoute(int types, RouteInfo route) {
    if (!snapshot().contains(route)) throw new IllegalArgumentException("Route does not belong to this router");
    // The only route is already selected; Android does not emit a change here.
  }
  public static class RouteInfo {
    public static final int PLAYBACK_TYPE_LOCAL = 0, PLAYBACK_TYPE_REMOTE = 1,
        PLAYBACK_VOLUME_FIXED = 0, PLAYBACK_VOLUME_VARIABLE = 1;
    public static final int DEVICE_TYPE_UNKNOWN = 0, DEVICE_TYPE_TV = 1, DEVICE_TYPE_SPEAKER = 2,
        DEVICE_TYPE_BLUETOOTH = 3;
    final RouteCategory category;
    Object tag;
    protected RouteInfo() { this(null); }
    RouteInfo(RouteCategory category) { this.category = category; }
    public RouteCategory getCategory() { return category; }
    public RouteGroup getGroup() { return null; }
    public Object getTag() { return tag; }
    public void setTag(Object tag) { this.tag = tag; }
    public CharSequence getStatus() { return null; }
    public boolean isConnecting() { return false; }
    public int getDeviceType() { return DEVICE_TYPE_UNKNOWN; }
    public android.graphics.drawable.Drawable getIconDrawable() { return null; }
    public int getVolumeHandling() { return PLAYBACK_VOLUME_FIXED; }
    public int getVolume() { return 0; }
    public int getVolumeMax() { return 0; }
    public void requestSetVolume(int volume) {}
    public void requestUpdateVolume(int direction) {}
    public CharSequence getName() { return "Device"; }
    public CharSequence getName(Context context) { return getName(); }
    public CharSequence getDescription() { return "Local application output"; }
    public int getSupportedTypes() { return ROUTE_TYPE_LIVE_AUDIO | ROUTE_TYPE_LIVE_VIDEO; }
    public boolean matchesTypes(int types) { return (getSupportedTypes() & types) != 0; }
    public boolean isEnabled() { return true; }
    public int getPlaybackType() { return PLAYBACK_TYPE_LOCAL; }
    public int getPlaybackStream() { return AudioManager.STREAM_MUSIC; }
    // Android's presentation display is an additional display, never the default.
    public Display getPresentationDisplay() { return null; }
  }
  public static class RouteGroup extends RouteInfo {
    RouteGroup() { super(null); }
    public int getRouteCount() { return 0; }
    public RouteInfo getRouteAt(int index) { throw new IndexOutOfBoundsException(index); }
  }
  public static class RouteCategory {
    private final CharSequence name;
    private final int types;
    private final boolean groupable;
    RouteCategory(CharSequence name, int types, boolean groupable) {
      this.name = name; this.types = types; this.groupable = groupable;
    }
    public CharSequence getName() { return name; }
    public CharSequence getName(Context context) { return name; }
    public int getSupportedTypes() { return types; }
    public boolean isGroupable() { return groupable; }
    public boolean isSystem() { return types != ROUTE_TYPE_USER; }
    public java.util.List<RouteInfo> getRoutes(java.util.List<RouteInfo> out) {
      if (out == null) out = new java.util.ArrayList<>();
      return out;
    }
  }
  /** An app's own route: its state is whatever the app sets. */
  public static class UserRouteInfo extends RouteInfo {
    private CharSequence name = "", description, status;
    private int playbackType = PLAYBACK_TYPE_REMOTE, playbackStream = AudioManager.STREAM_MUSIC;
    private int volume, volumeMax, volumeHandling = PLAYBACK_VOLUME_FIXED;
    private android.graphics.drawable.Drawable icon;
    private VolumeCallback volumeCallback;
    UserRouteInfo(RouteCategory category) { super(category); }
    @Override public CharSequence getName() { return name; }
    public void setName(CharSequence name) { this.name = name; }
    public void setName(int resId) {}
    @Override public CharSequence getDescription() { return description; }
    public void setDescription(CharSequence description) { this.description = description; }
    @Override public CharSequence getStatus() { return status; }
    public void setStatus(CharSequence status) { this.status = status; }
    @Override public int getSupportedTypes() { return ROUTE_TYPE_USER; }
    @Override public int getPlaybackType() { return playbackType; }
    public void setPlaybackType(int type) { playbackType = type; }
    @Override public int getPlaybackStream() { return playbackStream; }
    public void setPlaybackStream(int stream) { playbackStream = stream; }
    @Override public int getVolume() { return volume; }
    public void setVolume(int volume) { this.volume = Math.max(0, Math.min(volume, volumeMax)); }
    @Override public int getVolumeMax() { return volumeMax; }
    public void setVolumeMax(int max) { volumeMax = max; }
    @Override public int getVolumeHandling() { return volumeHandling; }
    public void setVolumeHandling(int handling) { volumeHandling = handling; }
    @Override public android.graphics.drawable.Drawable getIconDrawable() { return icon; }
    public void setIconDrawable(android.graphics.drawable.Drawable icon) { this.icon = icon; }
    public void setIconResource(int resId) {}
    public void setVolumeCallback(VolumeCallback callback) { volumeCallback = callback; }
    @Override public void requestSetVolume(int volume) {
      if (volumeCallback != null) volumeCallback.onVolumeSetRequest(this, volume);
    }
    @Override public void requestUpdateVolume(int direction) {
      if (volumeCallback != null) volumeCallback.onVolumeUpdateRequest(this, direction);
    }
    public void setRemoteControlClient(Object client) {}
    public Object getRemoteControlClient() { return null; }
  }
  public abstract static class VolumeCallback {
    public abstract void onVolumeUpdateRequest(RouteInfo info, int direction);
    public abstract void onVolumeSetRequest(RouteInfo info, int volume);
  }
  public abstract static class Callback {
    public abstract void onRouteSelected(MediaRouter router, int type, RouteInfo info);
    public abstract void onRouteUnselected(MediaRouter router, int type, RouteInfo info);
    public abstract void onRouteAdded(MediaRouter router, RouteInfo info);
    public abstract void onRouteRemoved(MediaRouter router, RouteInfo info);
    public abstract void onRouteChanged(MediaRouter router, RouteInfo info);
    public abstract void onRouteGrouped(MediaRouter router, RouteInfo info, RouteGroup group, int index);
    public abstract void onRouteUngrouped(MediaRouter router, RouteInfo info, RouteGroup group);
    public abstract void onRouteVolumeChanged(MediaRouter router, RouteInfo info);
    public void onRoutePresentationDisplayChanged(MediaRouter router, RouteInfo info) {}
  }
  public static class SimpleCallback extends Callback {
    public void onRouteSelected(MediaRouter router, int type, RouteInfo info) {}
    public void onRouteUnselected(MediaRouter router, int type, RouteInfo info) {}
    public void onRouteAdded(MediaRouter router, RouteInfo info) {}
    public void onRouteRemoved(MediaRouter router, RouteInfo info) {}
    public void onRouteChanged(MediaRouter router, RouteInfo info) {}
    public void onRouteGrouped(MediaRouter router, RouteInfo info, RouteGroup group, int index) {}
    public void onRouteUngrouped(MediaRouter router, RouteInfo info, RouteGroup group) {}
    public void onRouteVolumeChanged(MediaRouter router, RouteInfo info) {}
  }
}
