package android.view;

/**
 * Android input devices are distinct from controllers supplied by OpenXR. As on any Android device
 * (a Quest included), EventHub's virtual keyboard always exists: id -1, named "Virtual", an
 * alphabetic keyboard source with the virtual key character map and no physical keys. A Quest also
 * lists a mouse device (its pointer for 2D panels): Unity's Input System makes Mouse.current from
 * it, and games read Mouse.current unchecked (Hyper Bullet's trigger check reads its left button
 * every frame). Here it is an internal mouse that never reports events. The PC's gamepads are the
 * other devices (com.venture.runtime.Gamepads), as a paired Bluetooth gamepad is on a Quest.
 */
public final class InputDevice {
  public static final int SOURCE_CLASS_NONE = 0, SOURCE_CLASS_BUTTON = 1, SOURCE_CLASS_POINTER = 2,
      SOURCE_CLASS_TRACKBALL = 4, SOURCE_CLASS_POSITION = 8, SOURCE_CLASS_JOYSTICK = 16,
      SOURCE_CLASS_MASK = 255, SOURCE_ANY = -256, SOURCE_UNKNOWN = 0, SOURCE_STYLUS = 0x4002,
      SOURCE_BLUETOOTH_STYLUS = 0xc002, SOURCE_TRACKBALL = 0x10004, SOURCE_MOUSE_RELATIVE = 0x20004,
      SOURCE_TOUCHPAD = 0x100008, SOURCE_TOUCH_NAVIGATION = 0x200000, SOURCE_ROTARY_ENCODER = 0x400000,
      SOURCE_HDMI = 0x2000001, SOURCE_SENSOR = 0x4000000;
  public static final int SOURCE_KEYBOARD = 0x101, SOURCE_DPAD = 0x201,
      SOURCE_GAMEPAD = 0x401, SOURCE_TOUCHSCREEN = 0x1002, SOURCE_MOUSE = 0x2002,
      SOURCE_JOYSTICK = 0x1000010;
  public static final int KEYBOARD_TYPE_NONE = 0, KEYBOARD_TYPE_NON_ALPHABETIC = 1, KEYBOARD_TYPE_ALPHABETIC = 2;
  // EventHub::createVirtualKeyboardLocked: uniqueId "<virtual>", name "Virtual", no vendor or
  // product; the descriptor is the SHA-1 of ":0000:0000:uniqueId:<virtual>name:Virtual".
  private static final InputDevice VIRTUAL = new InputDevice(KeyCharacterMap.VIRTUAL_KEYBOARD, "Virtual",
      "a718a782d34bc767f4689c232d64d527998ea7fd", SOURCE_KEYBOARD, KEYBOARD_TYPE_ALPHABETIC);
  /** The mouse device's id: the first evdev device id, internal, below the gamepads' (10 and up). */
  public static final int MOUSE_ID = 1;
  private static final InputDevice MOUSE = new InputDevice(MOUSE_ID, "Mouse",
      "8b6f0f1d2b5c3a7e4d9c1f0a6e2b7d3c5a9f4e1b", SOURCE_MOUSE, KEYBOARD_TYPE_NONE);
  private static final android.os.Vibrator NO_VIBRATOR = new android.os.Vibrator();

  /** One axis a device reports (AOSP InputDevice.MotionRange). */
  public static final class MotionRange {
    private final int axis, source;
    private final float min, max, flat, fuzz, resolution;
    private MotionRange(int axis, int source, float min, float max, float flat, float fuzz, float resolution) {
      this.axis = axis;
      this.source = source;
      this.min = min;
      this.max = max;
      this.flat = flat;
      this.fuzz = fuzz;
      this.resolution = resolution;
    }
    public int getAxis() { return axis; }
    public int getSource() { return source; }
    public boolean isFromSource(int source) { return (this.source & source) == source; }
    public float getMin() { return min; }
    public float getMax() { return max; }
    public float getRange() { return max - min; }
    public float getFlat() { return flat; }
    public float getFuzz() { return fuzz; }
    public float getResolution() { return resolution; }
  }

  private final int id, sources, keyboardType, vendor, product, controllerNumber;
  private final String name, descriptor;
  private final java.util.List<MotionRange> ranges;
  private android.os.VibratorManager vibratorManager;
  private InputDevice(int id, String name, String descriptor, int sources, int keyboardType) {
    this(id, name, descriptor, sources, keyboardType, 0, 0, 0, java.util.List.of());
  }
  private InputDevice(int id, String name, String descriptor, int sources, int keyboardType, int vendor,
      int product, int controllerNumber, java.util.List<MotionRange> ranges) {
    this.id = id;
    this.name = name;
    this.descriptor = descriptor;
    this.sources = sources;
    this.keyboardType = keyboardType;
    this.vendor = vendor;
    this.product = product;
    this.controllerNumber = controllerNumber;
    this.ranges = ranges;
  }
  private static InputDevice of(com.venture.runtime.Gamepads.Device pad) {
    var ranges = new java.util.ArrayList<MotionRange>();
    for (int axis : com.venture.runtime.Gamepads.AXES) {
      float[] r = com.venture.runtime.Gamepads.range(axis);
      ranges.add(new MotionRange(axis, SOURCE_JOYSTICK, r[0], r[1], r[2], r[3], 0));
    }
    return new InputDevice(pad.id, pad.name, pad.descriptor, com.venture.runtime.Gamepads.SOURCES,
        KEYBOARD_TYPE_NON_ALPHABETIC, pad.vendor, pad.product, pad.controllerNumber,
        java.util.Collections.unmodifiableList(ranges));
  }
  public int getId() { return id; }
  public int getControllerNumber() { return controllerNumber; }
  public String getDescriptor() { return descriptor; }
  public String getName() { return name; }
  public int getVendorId() { return vendor; }
  public int getProductId() { return product; }
  public java.util.List<MotionRange> getMotionRanges() { return ranges; }
  public MotionRange getMotionRange(int axis) {
    for (MotionRange range : ranges) if (range.axis == axis) return range;
    return null;
  }
  public MotionRange getMotionRange(int axis, int source) {
    for (MotionRange range : ranges) if (range.axis == axis && range.isFromSource(source)) return range;
    return null;
  }
  public int getSources() { return sources; }
  public boolean supportsSource(int source) { return (sources & source) == source; }
  public int getKeyboardType() { return keyboardType; }
  public KeyCharacterMap getKeyCharacterMap() { return KeyCharacterMap.load(id); }
  public boolean isVirtual() { return id < 0; }
  public boolean isExternal() { return id >= 0 && id != MOUSE_ID; }
  public boolean isEnabled() { return true; }
  public boolean hasMicrophone() { return false; }
  /** A gamepad has its BUTTON_* keys; no key layout backs the virtual keyboard, so it has none (InputManager.deviceHasKeys). */
  public boolean[] hasKeys(int... keys) {
    boolean[] result = new boolean[keys.length];
    if (isPad()) for (int i = 0; i < keys.length; ++i) result[i] = com.venture.runtime.Gamepads.hasKey(keys[i]);
    return result;
  }
  private boolean isPad() { return id >= 0 && id != MOUSE_ID; }
  // Devices without a vibrator return a NullVibrator and an empty vibrator manager, never null.
  // A gamepad has its two motors (Gamepads.LOW_MOTOR, HIGH_MOTOR), as an Xbox pad on Android.
  private android.os.Vibrator vibrator;
  public synchronized android.os.Vibrator getVibrator() {
    if (!isPad()) return NO_VIBRATOR;
    if (vibrator == null) vibrator = new com.venture.runtime.Gamepads.PadVibrator(id, -1);
    return vibrator;
  }
  public synchronized android.os.VibratorManager getVibratorManager() {
    if (vibratorManager != null) return vibratorManager;
    if (!isPad()) {
      vibratorManager = new android.os.VibratorManager(new android.content.Context()) {
        @Override public android.os.Vibrator getDefaultVibrator() { return NO_VIBRATOR; }
      };
      return vibratorManager;
    }
    final int pad = id;
    final android.os.Vibrator both = getVibrator();
    final android.os.Vibrator[] motors = {new com.venture.runtime.Gamepads.PadVibrator(pad, 0),
        new com.venture.runtime.Gamepads.PadVibrator(pad, 1)};
    vibratorManager = new android.os.VibratorManager() {
      @Override public int[] getVibratorIds() { return new int[] {0, 1}; }
      @Override public android.os.Vibrator getVibrator(int vibratorId) {
        return vibratorId == 0 || vibratorId == 1 ? motors[vibratorId] : NO_VIBRATOR;
      }
      @Override public android.os.Vibrator getDefaultVibrator() { return both; }
      @Override public void vibrate(int uid, String opPkg, android.os.CombinedVibration effect, String reason,
          android.os.VibrationAttributes attributes) {
        if (effect instanceof android.os.CombinedVibration.Mono mono) {
          com.venture.runtime.Gamepads.rumble(pad, mono.getEffect(), mono.getEffect());
        } else if (effect instanceof android.os.CombinedVibration.Stereo stereo) {
          com.venture.runtime.Gamepads.rumble(pad, stereo.getEffects().get(0), stereo.getEffects().get(1));
        }
      }
      @Override public void cancel() { com.venture.runtime.Gamepads.cancelRumble(pad); }
    };
    return vibratorManager;
  }
  public static int[] getDeviceIds() {
    var pads = com.venture.runtime.Gamepads.devices();
    int[] ids = new int[pads.length + 2];
    ids[0] = KeyCharacterMap.VIRTUAL_KEYBOARD;
    ids[1] = MOUSE_ID;
    for (int i = 0; i < pads.length; ++i) ids[i + 2] = pads[i].id;
    return ids;
  }
  public static InputDevice getDevice(int id) {
    if (id == KeyCharacterMap.VIRTUAL_KEYBOARD) return VIRTUAL;
    if (id == MOUSE_ID) return MOUSE;
    var pad = com.venture.runtime.Gamepads.device(id);
    return pad == null ? null : of(pad);
  }
}
