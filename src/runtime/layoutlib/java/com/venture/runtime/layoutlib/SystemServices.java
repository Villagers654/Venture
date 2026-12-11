package com.venture.runtime.layoutlib;

import android.app.VentureActivities;
import android.view.IWindowManager;
import android.view.WindowManagerGlobal;
import android.view.inputmethod.InputMethodManager;
import com.android.internal.view.IInputMethodManager;
import java.lang.reflect.Field;

/**
 * The system services a 2D process's framework code reaches over Binder, served
 * in process (android.os.ServiceManager). Activity manager calls are served by
 * android.app.VentureActivities.
 */
final class SystemServices {
  private SystemServices() {}

  static void install() {
    windowManager();
    inputMethodManager();
    inputManager();
  }

  /**
   * The input manager service: the input devices layoutlib's natives describe
   * (Layoutlib.inputDevices), which never change, and the host's gamepads
   * (com.venture.runtime.Gamepads), which come and go as a paired Bluetooth
   * pad does on a Quest. KeyCharacterMap.load asks it for a device's key map,
   * as an action bar's menu does when a window prepares its panel.
   */
  private static void inputManager() {
    android.hardware.input.IInputManager service = VentureActivities.proxy(android.hardware.input.IInputManager.class,
        (method, args) -> {
          android.view.InputDevice[] devices = allDevices();
          switch (method.getName()) {
            case "getInputDeviceIds": {
              int[] ids = new int[devices.length];
              for (int i = 0; i < ids.length; ++i) ids[i] = devices[i].getId();
              return ids;
            }
            case "getInputDevice":
              for (android.view.InputDevice device : devices)
                if (device.getId() == (int) args[0]) return device;
              return null;
            case "hasKeys": {
              // deviceId (-1 for any), source mask, key codes, out results.
              int id = (int) args[0];
              int[] codes = (int[]) args[2];
              boolean[] out = (boolean[]) args[3];
              boolean any = false;
              for (int i = 0; i < codes.length && i < out.length; ++i) {
                boolean has = false;
                for (com.venture.runtime.Gamepads.Device pad : com.venture.runtime.Gamepads.devices())
                  if ((id == -1 || id == pad.id) && com.venture.runtime.Gamepads.hasKey(codes[i])) has = true;
                out[i] |= has;
                any |= has;
              }
              return any;
            }
            case "registerInputDevicesChangedListener":
              synchronized (deviceListeners) {
                deviceListeners.add((android.hardware.input.IInputDevicesChangedListener) args[0]);
              }
              return null;
            // A gamepad's two motors, as InputDeviceVibrator and InputDeviceVibratorManager drive them.
            case "getVibratorIds":
              return com.venture.runtime.Gamepads.device((int) args[0]) != null ? new int[] {0, 1} : new int[0];
            case "vibrate":
              com.venture.runtime.Gamepads.rumble((int) args[0], (android.os.VibrationEffect) args[1],
                  (android.os.VibrationEffect) args[1]);
              return null;
            case "vibrateCombined": {
              int id = (int) args[0];
              if (args[1] instanceof android.os.CombinedVibration.Mono mono) {
                com.venture.runtime.Gamepads.rumble(id, mono.getEffect(), mono.getEffect());
              } else if (args[1] instanceof android.os.CombinedVibration.Stereo stereo) {
                var effects = stereo.getEffects();
                com.venture.runtime.Gamepads.rumble(id, effects.get(0), effects.get(1));
              }
              return null;
            }
            case "cancelVibrate":
              com.venture.runtime.Gamepads.cancelRumble((int) args[0]);
              return null;
            case "isVibrating":
              return com.venture.runtime.Gamepads.isRumbling((int) args[0]);
            case "registerVibratorStateListener":
            case "unregisterVibratorStateListener":
              return false;
            default:
              return null;
          }
        });
    android.hardware.input.InputManagerGlobal.sInstance = new android.hardware.input.InputManagerGlobal(service);
    com.venture.runtime.Gamepads.addListener((id, added) -> devicesChanged());
  }

  private static final java.util.List<android.hardware.input.IInputDevicesChangedListener> deviceListeners =
      new java.util.ArrayList<>();
  private static final java.util.Map<Integer, android.view.InputDevice> gamepads = new java.util.HashMap<>();

  /** InputManagerGlobal learns of additions and removals as the system server tells it: ids and generations. */
  private static void devicesChanged() {
    android.view.InputDevice[] devices = allDevices();
    int[] idsAndGenerations = new int[devices.length * 2];
    for (int i = 0; i < devices.length; ++i) {
      idsAndGenerations[2 * i] = devices[i].getId();
      idsAndGenerations[2 * i + 1] = devices[i].getGeneration();
    }
    java.util.List<android.hardware.input.IInputDevicesChangedListener> targets;
    synchronized (deviceListeners) { targets = new java.util.ArrayList<>(deviceListeners); }
    for (var listener : targets) {
      try {
        listener.onInputDevicesChanged(idsAndGenerations);
      } catch (android.os.RemoteException | RuntimeException e) {
        android.util.Log.w("InputManager", "Input device listener failed", e);
      }
    }
  }

  /** The fixed devices, then each connected gamepad as an Xbox-style Android device. */
  private static synchronized android.view.InputDevice[] allDevices() {
    android.view.InputDevice[] fixed = inputDevices();
    com.venture.runtime.Gamepads.Device[] pads = com.venture.runtime.Gamepads.devices();
    if (pads.length == 0 && gamepads.isEmpty()) return fixed;
    java.util.Set<Integer> present = new java.util.HashSet<>();
    android.view.InputDevice[] all = java.util.Arrays.copyOf(fixed, fixed.length + pads.length);
    for (int i = 0; i < pads.length; ++i) {
      com.venture.runtime.Gamepads.Device pad = pads[i];
      present.add(pad.id);
      all[fixed.length + i] = gamepads.computeIfAbsent(pad.id, id -> gamepad(pad, fixed));
    }
    gamepads.keySet().retainAll(present);
    return all;
  }

  private static android.view.InputDevice gamepad(com.venture.runtime.Gamepads.Device pad,
      android.view.InputDevice[] fixed) {
    android.view.KeyCharacterMap map = null;
    for (android.view.InputDevice device : fixed)
      if (device.getId() == android.view.KeyCharacterMap.VIRTUAL_KEYBOARD) map = device.getKeyCharacterMap();
    android.view.InputDevice.Builder builder = new android.view.InputDevice.Builder()
        .setId(pad.id).setGeneration(1).setControllerNumber(pad.controllerNumber).setName(pad.name)
        .setVendorId(pad.vendor).setProductId(pad.product).setDescriptor(pad.descriptor).setExternal(true)
        .setHasVibrator(true).setSources(com.venture.runtime.Gamepads.SOURCES)
        .setKeyboardType(android.view.InputDevice.KEYBOARD_TYPE_NON_ALPHABETIC);
    if (map != null) builder.setKeyCharacterMap(map);
    for (int axis : com.venture.runtime.Gamepads.AXES) {
      float[] r = com.venture.runtime.Gamepads.range(axis);
      builder.addMotionRange(axis, android.view.InputDevice.SOURCE_JOYSTICK, r[0], r[1], r[2], r[3], 0f);
    }
    return builder.build();
  }

  private static android.view.InputDevice[] devices;

  /**
   * layoutlib's devices, and Android's virtual keyboard (ID -1) when they lack
   * it: every Android device has one, and KeyCharacterMap.load falls back to it.
   * It takes the key map of layoutlib's keyboard (Generic.kcm).
   */
  private static synchronized android.view.InputDevice[] inputDevices() {
    if (devices != null) return devices;
    android.view.InputDevice[] known = Layoutlib.inputDevices();
    if (known == null) known = new android.view.InputDevice[0];
    android.view.KeyCharacterMap map = null;
    for (android.view.InputDevice device : known) {
      if (device.getId() == android.view.KeyCharacterMap.VIRTUAL_KEYBOARD) return devices = known;
      if (map == null) map = device.getKeyCharacterMap();
    }
    android.util.Log.i("InputManager", known.length + " input devices; virtual keyboard key map "
        + (map != null ? "from " + known[0].getName() : "missing"));
    if (map == null) return devices = known;
    android.view.InputDevice virtual = new android.view.InputDevice.Builder()
        .setId(android.view.KeyCharacterMap.VIRTUAL_KEYBOARD).setName("Virtual").setDescriptor("virtual")
        .setIsVirtualDevice(true).setSources(android.view.InputDevice.SOURCE_KEYBOARD)
        .setKeyboardType(android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC).setKeyCharacterMap(map).build();
    devices = java.util.Arrays.copyOf(known, known.length + 1);
    devices[known.length] = virtual;
    return devices;
  }

  /**
   * The input method manager service. A view's text input reaches Venture's
   * system keyboard in process (see InputMethodManager's Venture rules), so the
   * service only accepts the framework's client and focus reports.
   */
  private static void inputMethodManager() {
    IInputMethodManager service = VentureActivities.proxy(IInputMethodManager.class, (method, args) -> null);
    setStatic(InputMethodManager.class.getPackageName() + ".IInputMethodManagerGlobalInvoker", "sServiceCache", service);
  }

  private static void setStatic(String className, String name, Object value) {
    try {
      Field field = Class.forName(className).getDeclaredField(name);
      field.setAccessible(true);
      field.set(null, value);
    } catch (ReflectiveOperationException e) {
      throw new IllegalStateException(className + " has no field " + name, e);
    }
  }

  /**
   * The window manager service, as framework code sees it: windows are Venture's
   * panels, so it answers only the questions views ask (a device with a
   * navigation bar and no menu key, so action bars show their overflow menu, and
   * normal animation speed). WindowManagerGlobal caches it; set before any view
   * exists, its first lookup never reads the animator scale from system_server's
   * shared memory, which a 2D process does not have.
   */
  private static void windowManager() {
    IWindowManager service = VentureActivities.proxy(IWindowManager.class, (method, args) -> switch (method.getName()) {
      case "hasNavigationBar" -> true;
      case "getCurrentAnimatorScale" -> 1f;
      case "getAnimationScale" -> 1f;
      case "getAnimationScales" -> new float[] {1f, 1f, 1f};
      default -> null;
    });
    setStatic(WindowManagerGlobal.class.getName(), "sWindowManagerService", service);
  }
}
