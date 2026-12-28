package android.media;
public class AudioManager {
  public static final String PROPERTY_OUTPUT_SAMPLE_RATE =
                                 "android.media.property.OUTPUT_SAMPLE_RATE",
                             PROPERTY_OUTPUT_FRAMES_PER_BUFFER =
                                 "android.media.property.OUTPUT_FRAMES_PER_BUFFER";
  public static final int GET_DEVICES_INPUTS = 1, GET_DEVICES_OUTPUTS = 2, GET_DEVICES_ALL = 3;
  public static final int STREAM_VOICE_CALL = 0, STREAM_SYSTEM = 1, STREAM_RING = 2, STREAM_ALARM = 4,
                          STREAM_NOTIFICATION = 5, STREAM_DTMF = 8, STREAM_ACCESSIBILITY = 10;
  public static final int STREAM_MUSIC = 3, AUDIOFOCUS_GAIN = 1, AUDIOFOCUS_REQUEST_GRANTED = 1,
                          AUDIOFOCUS_REQUEST_FAILED = 0;
  public static final int AUDIOFOCUS_NONE = 0, AUDIOFOCUS_GAIN_TRANSIENT = 2, AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK = 3,
                          AUDIOFOCUS_GAIN_TRANSIENT_EXCLUSIVE = 4, AUDIOFOCUS_LOSS = -1, AUDIOFOCUS_LOSS_TRANSIENT = -2,
                          AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK = -3, AUDIOFOCUS_REQUEST_DELAYED = 2;
  public static final int ADJUST_RAISE = 1, ADJUST_LOWER = -1, ADJUST_SAME = 0, ADJUST_MUTE = -100,
                          ADJUST_UNMUTE = 100, ADJUST_TOGGLE_MUTE = 101;
  public static final int FLAG_SHOW_UI = 1, FLAG_PLAY_SOUND = 4, FLAG_VIBRATE = 16;
  public static final int ERROR = -1, ERROR_DEAD_OBJECT = -6, AUDIO_SESSION_ID_GENERATE = 0;
  public static final int PLAYBACK_OFFLOAD_NOT_SUPPORTED = 0, PLAYBACK_OFFLOAD_SUPPORTED = 1,
                          PLAYBACK_OFFLOAD_GAPLESS_SUPPORTED = 2;
  public static final String ACTION_AUDIO_BECOMING_NOISY = "android.media.AUDIO_BECOMING_NOISY",
                             ACTION_HDMI_AUDIO_PLUG = "android.media.action.HDMI_AUDIO_PLUG";
  private static final java.util.concurrent.atomic.AtomicInteger sessions = new java.util.concurrent.atomic.AtomicInteger(1);
  private boolean muted;
  public static final int MODE_INVALID = -2, MODE_CURRENT = -1, MODE_NORMAL = 0, MODE_RINGTONE = 1,
                          MODE_IN_CALL = 2, MODE_IN_COMMUNICATION = 3, MODE_CALL_SCREENING = 4;
  private int volume = 15, mode = MODE_NORMAL;
  private boolean microphoneMute, speakerphone;
  private AudioDeviceInfo communicationDevice;
  private OnAudioFocusChangeListener focus;
  private record Route(int id, boolean input, String name) {}
  private static final java.util.concurrent.ScheduledExecutorService inventoryWorker =
      java.util.concurrent.Executors.newSingleThreadScheduledExecutor(r -> {
        Thread t = new Thread(r, "Android-AudioInventory");
        t.setDaemon(true);
        return t;
      });
  private static final class Registration {
    final AudioDeviceCallback callback;
    final android.os.Handler handler;
    volatile boolean active = true;
    java.util.Map<Route, AudioDeviceInfo> previous = java.util.Map.of();
    Registration(AudioDeviceCallback callback, android.os.Handler handler) {
      this.callback = callback;
      this.handler = handler;
    }
  }
  private final java.util.Map<AudioDeviceCallback, Registration> deviceCallbacks =
      new java.util.IdentityHashMap<>();
  private java.util.concurrent.ScheduledFuture<?> inventoryPoll;
  public synchronized void registerAudioDeviceCallback(
      AudioDeviceCallback callback, android.os.Handler handler) {
    java.util.Objects.requireNonNull(callback);
    if (deviceCallbacks.containsKey(callback))
      return;
    deviceCallbacks.put(callback,
        new Registration(callback,
            handler == null ? new android.os.Handler(android.os.Looper.getMainLooper()) : handler));
    if (inventoryPoll == null)
      inventoryPoll = inventoryWorker.scheduleWithFixedDelay(
          this::pollDevices, 0, 1, java.util.concurrent.TimeUnit.SECONDS);
  }
  public synchronized void unregisterAudioDeviceCallback(AudioDeviceCallback callback) {
    Registration removed = deviceCallbacks.remove(callback);
    if (removed != null)
      removed.active = false;
    if (deviceCallbacks.isEmpty() && inventoryPoll != null) {
      inventoryPoll.cancel(false);
      inventoryPoll = null;
    }
  }
  private void pollDevices() {
    try {
      var current = new java.util.LinkedHashMap<Route, AudioDeviceInfo>();
      for (var device : getDevices(GET_DEVICES_ALL))
        current.put(
            new Route(device.getId(), device.isSource(), device.getProductName().toString()),
            device);
      synchronized (this) {
        for (Registration registration : deviceCallbacks.values()) {
          var removed = registration.previous.entrySet()
                            .stream()
                            .filter(e -> !current.containsKey(e.getKey()))
                            .map(java.util.Map.Entry::getValue)
                            .toArray(AudioDeviceInfo[] ::new);
          var added = current.entrySet()
                          .stream()
                          .filter(e -> !registration.previous.containsKey(e.getKey()))
                          .map(java.util.Map.Entry::getValue)
                          .toArray(AudioDeviceInfo[] ::new);
          registration.previous = java.util.Map.copyOf(current);
          if (removed.length != 0 || added.length != 0)
            registration.handler.post(() -> {
              if (!registration.active)
                return;
              if (removed.length != 0)
                registration.callback.onAudioDevicesRemoved(removed);
              if (registration.active && added.length != 0)
                registration.callback.onAudioDevicesAdded(added);
            });
        }
      }
    } catch (RuntimeException failure) {
      android.util.Log.e(
          "AudioManager", "Device inventory failed: " + failure.getClass().getSimpleName());
    }
  }
  // The host reports music activity, but exposes no individual players or playback events.
  public java.util.List<AudioPlaybackConfiguration> getActivePlaybackConfigurations() {
    return new java.util.ArrayList<>();
  }
  public abstract static class AudioPlaybackCallback {
    public void onPlaybackConfigChanged(java.util.List<AudioPlaybackConfiguration> configs) {}
  }
  public void registerAudioPlaybackCallback(AudioPlaybackCallback cb, android.os.Handler handler) {
    java.util.Objects.requireNonNull(cb);
  }
  public void unregisterAudioPlaybackCallback(AudioPlaybackCallback cb) {
    java.util.Objects.requireNonNull(cb);
  }
  public java.util.List<AudioRecordingConfiguration> getActiveRecordingConfigurations() {
    var list = new java.util.ArrayList<AudioRecordingConfiguration>();
    for (AudioRecord record : AudioRecord.active)
      list.add(new AudioRecordingConfiguration(record));
    return list;
  }
  public abstract static class AudioRecordingCallback {
    public void onRecordingConfigChanged(java.util.List<AudioRecordingConfiguration> configs) {}
  }
  public void registerAudioRecordingCallback(AudioRecordingCallback cb, android.os.Handler handler) {
    java.util.Objects.requireNonNull(cb);
  }
  public void unregisterAudioRecordingCallback(AudioRecordingCallback cb) {}
  public AudioDeviceInfo[] getDevices(int flags) {
    if ((flags & ~GET_DEVICES_ALL) != 0)
      throw new IllegalArgumentException("Audio device flags");
    return java.util.Arrays.stream(com.venture.runtime.RuntimeEnvironment.host().audioDevices())
        .filter(d
            -> d.isSource() ? (flags & GET_DEVICES_INPUTS) != 0
                            : (flags & GET_DEVICES_OUTPUTS) != 0)
        .toArray(AudioDeviceInfo[] ::new);
  }
  public interface OnAudioFocusChangeListener {
    void onAudioFocusChange(int change);
  }
  public synchronized int getStreamVolume(int stream) {
    return volume;
  }
  public int getStreamMaxVolume(int stream) {
    return 15;
  }
  public int getStreamMinVolume(int stream) {
    return 0;
  }
  public void setStreamVolume(int stream, int v, int flags) {
    synchronized (this) {
      if (!changeVolume(v)) return;
    }
    notifyVolume(stream);
  }
  private boolean changeVolume(int requested) {
    int next = Math.max(0, Math.min(requested, 15));
    if (next == volume) return false;
    volume = next;
    return true;
  }
  private static void notifyVolume(int stream) {
    // A synchronous observer can call back into AudioManager.
    String name = switch (stream) {
      case STREAM_VOICE_CALL -> "voice";
      case STREAM_SYSTEM -> "system";
      case STREAM_RING -> "ring";
      case STREAM_MUSIC -> "music";
      case STREAM_ALARM -> "alarm";
      case STREAM_NOTIFICATION -> "notification";
      case 6 -> "bluetooth_sco";
      case STREAM_DTMF -> "dtmf";
      case STREAM_ACCESSIBILITY -> "accessibility";
      default -> null;
    };
    if (name != null) com.venture.runtime.ContentChanges.current().notifyChange(
        android.provider.Settings.System.getUriFor("volume_" + name), null, 0);
    if (com.venture.runtime.RuntimeEnvironment.current() != null)
      android.util.Log.w("AudioManager", "Volume policy updated; host audio gain bridge unavailable");
  }
  public boolean isMusicActive() {
    return com.venture.runtime.RuntimeEnvironment.host().isMusicActive();
  }
  public String getProperty(String key) {
    final int index;
    if (PROPERTY_OUTPUT_SAMPLE_RATE.equals(key)) index = 0;
    else if (PROPERTY_OUTPUT_FRAMES_PER_BUFFER.equals(key)) index = 1;
    else return null;
    // Android always answers both, even without an open output device.
    return Integer.toString(AudioSystem.primaryOutput(index));
  }
  public boolean isBluetoothScoOn() {
    return false;
  }
  public boolean isBluetoothA2dpOn() {
    return false;
  }
  public boolean isWiredHeadsetOn() {
    return false;
  }
  public synchronized boolean isSpeakerphoneOn() {
    return speakerphone;
  }
  // Voice chat (Photon Voice, WebRTC) asks for communication routing; the
  // host mixer keeps its default devices, so the choices are only recorded.
  public synchronized int getMode() {
    return mode;
  }
  public synchronized void setMode(int value) {
    if (value >= MODE_NORMAL && value <= MODE_CALL_SCREENING)
      mode = value;
  }
  public synchronized boolean isMicrophoneMute() {
    return microphoneMute;
  }
  public synchronized void setMicrophoneMute(boolean on) {
    microphoneMute = on;
  }
  public synchronized void setSpeakerphoneOn(boolean on) {
    speakerphone = on;
  }
  public boolean isBluetoothScoAvailableOffCall() {
    return false;
  }
  public void setBluetoothScoOn(boolean on) {}
  public java.util.List<AudioDeviceInfo> getAvailableCommunicationDevices() {
    return java.util.List.of(getDevices(GET_DEVICES_OUTPUTS));
  }
  public synchronized boolean setCommunicationDevice(AudioDeviceInfo device) {
    java.util.Objects.requireNonNull(device);
    if (!device.isSink())
      throw new IllegalArgumentException("Invalid device: " + device);
    for (var available : getAvailableCommunicationDevices())
      if (available.getId() == device.getId()) {
        communicationDevice = available;
        return true;
      }
    return false;
  }
  public synchronized AudioDeviceInfo getCommunicationDevice() {
    if (communicationDevice != null)
      return communicationDevice;
    var devices = getAvailableCommunicationDevices();
    return devices.isEmpty() ? null : devices.get(0);
  }
  public synchronized void clearCommunicationDevice() {
    communicationDevice = null;
  }
  public synchronized int requestAudioFocus(
      OnAudioFocusChangeListener l, int stream, int duration) {
    if (focus != null && focus != l)
      focus.onAudioFocusChange(-1);
    focus = l;
    return 1;
  }
  public int requestAudioFocus(AudioFocusRequest request) {
    return requestAudioFocus(java.util.Objects.requireNonNull(request).listener(), STREAM_MUSIC, request.getFocusGain());
  }
  public int abandonAudioFocusRequest(AudioFocusRequest request) {
    return abandonAudioFocus(java.util.Objects.requireNonNull(request).listener());
  }
  // Unique positive ids; AOSP hands out session ids in steps of 8.
  public int generateAudioSessionId() { return sessions.getAndIncrement() << 3 | 1; }
  // AOSP AudioManager.isVolumeFixed (API 21) reports config_useFixedVolume;
  // a Quest's media volume is user adjustable, so it is not fixed.
  public boolean isVolumeFixed() { return false; }
  public synchronized boolean isStreamMute(int stream) { return muted; }
  public synchronized void setStreamMute(int stream, boolean state) { muted = state; }
  public void adjustStreamVolume(int stream, int direction, int flags) {
    boolean changed = false;
    synchronized (this) {
      switch (direction) {
        case ADJUST_RAISE, ADJUST_LOWER -> changed = changeVolume(volume + direction);
        case ADJUST_MUTE -> muted = true;
        case ADJUST_UNMUTE -> muted = false;
        case ADJUST_TOGGLE_MUTE -> muted = !muted;
        case ADJUST_SAME -> {}
        default -> throw new IllegalArgumentException("Bad direction " + direction);
      }
    }
    if (changed) notifyVolume(stream);
  }
  public Spatializer getSpatializer() { return new Spatializer(); }
  public static boolean isOffloadedPlaybackSupported(AudioFormat format, AudioAttributes attributes) { return false; }
  public static int getPlaybackOffloadSupport(AudioFormat format, AudioAttributes attributes) {
    return PLAYBACK_OFFLOAD_NOT_SUPPORTED;
  }
  public synchronized int abandonAudioFocus(OnAudioFocusChangeListener l) {
    if (focus == l)
      focus = null;
    return 1;
  }
  public void startBluetoothSco() {
    android.util.Log.w("AudioManager", "Bluetooth SCO unavailable");
  }
  public void stopBluetoothSco() {}
  // Views' click sounds: the host plays no system sound effects.
  public void playSoundEffect(int effectType) {}
  public void playSoundEffect(int effectType, int userId) {}
  public void playSoundEffect(int effectType, float volume) {}
  public boolean areNavigationRepeatSoundEffectsEnabled() {
    return false;
  }
  public void preDispatchKeyEvent(android.view.KeyEvent event, int stream) {}
  public void dispatchMediaKeyEvent(android.view.KeyEvent event) {}
  // Audio HAL key/value parameters: a Quest's HAL answers "" for keys it does not know
  // (ExoPlayer asks for offloadVariableRateSupported).
  public String getParameters(String keys) { return ""; }
  public void setParameters(String keyValuePairs) {}
  // No routing or direct (passthrough) output: the default device, mixed PCM.
  public java.util.List<AudioDeviceInfo> getAudioDevicesForAttributes(AudioAttributes attributes) {
    java.util.Objects.requireNonNull(attributes);
    return java.util.List.of();
  }
  public static int getDirectPlaybackSupport(AudioFormat format, AudioAttributes attributes) { return 0; }
  public java.util.List<Object> getDirectProfilesForAttributes(AudioAttributes attributes) {
    java.util.Objects.requireNonNull(attributes);
    return java.util.List.of();
  }
}
