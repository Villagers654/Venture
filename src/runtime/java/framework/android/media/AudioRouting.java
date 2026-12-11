package android.media;

/** AOSP's routing interface on AudioTrack and AudioRecord. Venture's mixer has one
 * route per direction, the host's endpoint, so routing never changes and listeners
 * are kept but never called. */
public interface AudioRouting {
  boolean setPreferredDevice(AudioDeviceInfo deviceInfo);
  AudioDeviceInfo getPreferredDevice();
  AudioDeviceInfo getRoutedDevice();
  default java.util.List<AudioDeviceInfo> getRoutedDevices() {
    AudioDeviceInfo device = getRoutedDevice();
    return device == null ? java.util.List.of() : java.util.List.of(device);
  }
  void addOnRoutingChangedListener(OnRoutingChangedListener listener, android.os.Handler handler);
  void removeOnRoutingChangedListener(OnRoutingChangedListener listener);
  interface OnRoutingChangedListener {
    void onRoutingChanged(AudioRouting router);
  }
}
