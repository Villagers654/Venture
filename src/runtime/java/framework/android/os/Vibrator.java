package android.os;

/**
 * A vibration motor. The default one has no device (the PC has none to drive); a gamepad's comes
 * from its InputDevice. Every vibrate call reaches the per-caller vibrate(uid, ...) that AOSP's
 * vibrators (a 2D process's InputDeviceVibrator included) override.
 */
public class Vibrator {
  public Vibrator() {}
  public boolean hasVibrator() {
    return false;
  }
  public boolean hasAmplitudeControl() {
    return false;
  }
  public void vibrate(long milliseconds) {
    vibrate(VibrationEffect.createOneShot(milliseconds, VibrationEffect.DEFAULT_AMPLITUDE));
  }
  public void vibrate(long[] pattern, int repeat) {
    vibrate(VibrationEffect.createWaveform(pattern, repeat));
  }
  public void vibrate(VibrationEffect effect) {
    vibrate(effect, (VibrationAttributes) null);
  }
  public void vibrate(VibrationEffect effect, android.media.AudioAttributes attributes) {
    vibrate(effect, (VibrationAttributes) null);
  }
  public void vibrate(VibrationEffect effect, VibrationAttributes attributes) {
    effect.validate();
    vibrate(Process.myUid(), null, effect, null, attributes);
  }
  public void vibrate(int uid, String opPkg, VibrationEffect effect, String reason, VibrationAttributes attributes) {
    android.util.Log.w("Vibrator", "No host vibration device");
  }
  public boolean isVibrating() { return false; }
  public void cancel() {}
  // View.performHapticFeedback: a panel has no vibration motor.
  public void performHapticFeedback(int constant, int flags, String reason, int privFlags, int usage) {}
  public void performHapticFeedbackForInputDevice(int constant, int deviceId, int source, String reason,
                                                  int privFlags, int usage) {}
}
