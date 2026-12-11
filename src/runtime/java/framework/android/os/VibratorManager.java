package android.os;

import android.content.Context;

/** Android device vibrators are separate from OpenXR controller haptics. */
public class VibratorManager {
  private final Context context;
  /** AOSP's constructor for a device's own manager (a gamepad's). */
  protected VibratorManager() {
    this.context = null;
  }
  public VibratorManager(Context context) {
    this.context = java.util.Objects.requireNonNull(context);
  }
  // AOSP android12-release SystemVibratorManager: absent vibrator service
  // yields no IDs and a NullVibrator for an unavailable device. Our existing
  // Vibrator implements that no-device behavior (hasVibrator() == false).
  public int[] getVibratorIds() { return new int[0]; }
  public Vibrator getVibrator(int vibratorId) { return getDefaultVibrator(); }
  public Vibrator getDefaultVibrator() {
    return context == null ? new Vibrator() : (Vibrator) context.getSystemService(Context.VIBRATOR_SERVICE);
  }
  public final void vibrate(CombinedVibration effect) {
    vibrate(effect, null);
  }
  public final void vibrate(CombinedVibration effect, VibrationAttributes attributes) {
    vibrate(Process.myUid(), null, effect, null, attributes);
  }
  public void vibrate(int uid, String opPkg, CombinedVibration effect, String reason, VibrationAttributes attributes) {
    android.util.Log.w("Vibrator", "No host vibration device");
  }
  public void cancel() {}
}
