package android.hardware.input;

public final class InputManager {
  public interface InputDeviceListener {
    void onInputDeviceAdded(int deviceId);
    void onInputDeviceRemoved(int deviceId);
    void onInputDeviceChanged(int deviceId);
  }
  private static final InputManager INSTANCE = new InputManager();
  private final java.util.Map<InputDeviceListener, android.os.Handler> listeners = new java.util.HashMap<>();
  public static InputManager getInstance() { return INSTANCE; }
  public int[] getInputDeviceIds() { return android.view.InputDevice.getDeviceIds(); }
  public android.view.InputDevice getInputDevice(int id) { return android.view.InputDevice.getDevice(id); }
  // The host's gamepads come and go (com.venture.runtime.Gamepads); XR controllers are OpenXR's.
  private InputManager() {
    com.venture.runtime.Gamepads.addListener((id, added) -> {
      java.util.List<java.util.Map.Entry<InputDeviceListener, android.os.Handler>> targets;
      synchronized (this) { targets = new java.util.ArrayList<>(listeners.entrySet()); }
      for (var target : targets) {
        InputDeviceListener listener = target.getKey();
        target.getValue().post(() -> {
          if (added) listener.onInputDeviceAdded(id);
          else listener.onInputDeviceRemoved(id);
        });
      }
    });
  }
  public synchronized void registerInputDeviceListener(InputDeviceListener listener, android.os.Handler handler) {
    java.util.Objects.requireNonNull(listener);
    listeners.put(listener, handler == null ? new android.os.Handler() : handler);
  }
  /** Whether a device (or any device, -1) has each key (InputManager.deviceHasKeys). */
  public boolean[] deviceHasKeys(int id, int[] keyCodes) {
    boolean[] result = new boolean[keyCodes.length];
    for (int device : id == -1 ? getInputDeviceIds() : new int[] {id}) {
      var info = getInputDevice(device);
      if (info == null) continue;
      boolean[] has = info.hasKeys(keyCodes);
      for (int i = 0; i < result.length; ++i) result[i] |= has[i];
    }
    return result;
  }
  public synchronized void unregisterInputDeviceListener(InputDeviceListener listener) { listeners.remove(listener); }
  // View.requestPointerCapture: a panel's pointer stays a pointer.
  public void requestPointerCapture(android.os.IBinder windowToken, int mode) {}
}
