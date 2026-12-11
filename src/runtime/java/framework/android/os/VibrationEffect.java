package android.os;

/**
 * AOSP android.os.VibrationEffect: one-shot, waveform and predefined vibrations. A vibrator that
 * plays them (a gamepad's motors, com.venture.runtime.Gamepads) reads them as a timeline of
 * (milliseconds, amplitude 0..255) steps with an optional repeat index.
 */
public abstract class VibrationEffect implements Parcelable {
  public static final int DEFAULT_AMPLITUDE = -1, MAX_AMPLITUDE = 255;
  public static final int EFFECT_CLICK = 0, EFFECT_DOUBLE_CLICK = 1, EFFECT_TICK = 2, EFFECT_THUD = 3,
      EFFECT_POP = 4, EFFECT_HEAVY_CLICK = 5;
  VibrationEffect() {}
  public static VibrationEffect createOneShot(long milliseconds, int amplitude) {
    var effect = new OneShot(milliseconds, amplitude);
    effect.validate();
    return effect;
  }
  /** Off and on durations, starting with off, at full strength. */
  public static VibrationEffect createWaveform(long[] timings, int repeat) {
    int[] amplitudes = new int[timings.length];
    for (int i = 0; i < amplitudes.length; ++i) amplitudes[i] = i % 2 == 0 ? 0 : DEFAULT_AMPLITUDE;
    return createWaveform(timings, amplitudes, repeat);
  }
  public static VibrationEffect createWaveform(long[] timings, int[] amplitudes, int repeat) {
    var effect = new Waveform(timings.clone(), amplitudes.clone(), repeat);
    effect.validate();
    return effect;
  }
  public static VibrationEffect createPredefined(int effectId) {
    var effect = new Prebaked(effectId);
    effect.validate();
    return effect;
  }
  public abstract long getDuration();
  public abstract void validate();
  /** Steps as (milliseconds, amplitude 0..255) pairs; DEFAULT_AMPLITUDE plays at full strength. */
  public abstract long[] ventureTimeline();
  /** The step the timeline repeats from, or -1. */
  public int ventureRepeat() { return -1; }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    long[] timeline = ventureTimeline();
    out.writeInt(ventureRepeat());
    out.writeInt(timeline.length);
    for (long v : timeline) out.writeLong(v);
  }
  public static final Parcelable.Creator<VibrationEffect> CREATOR = new Parcelable.Creator<>() {
    @Override public VibrationEffect createFromParcel(Parcel in) {
      int repeat = in.readInt(), n = in.readInt() / 2;
      long[] timings = new long[n];
      int[] amplitudes = new int[n];
      for (int i = 0; i < n; ++i) {
        timings[i] = in.readLong();
        amplitudes[i] = (int) in.readLong();
      }
      return new Waveform(timings, amplitudes, repeat);
    }
    @Override public VibrationEffect[] newArray(int size) { return new VibrationEffect[size]; }
  };

  private static int strength(int amplitude) { return amplitude == DEFAULT_AMPLITUDE ? MAX_AMPLITUDE : amplitude; }

  static final class OneShot extends VibrationEffect {
    private final long duration;
    private final int amplitude;
    OneShot(long duration, int amplitude) {
      this.duration = duration;
      this.amplitude = amplitude;
    }
    @Override public long getDuration() { return duration; }
    public int getAmplitude() { return amplitude; }
    @Override public long[] ventureTimeline() { return new long[] {duration, strength(amplitude)}; }
    @Override public void validate() {
      if (amplitude < -1 || amplitude == 0 || amplitude > 255)
        throw new IllegalArgumentException("amplitude must either be DEFAULT_AMPLITUDE, "
            + "or between 1 and 255 inclusive (amplitude=" + amplitude + ")");
      if (duration <= 0) throw new IllegalArgumentException("duration must be positive (duration=" + duration + ")");
    }
  }

  static final class Waveform extends VibrationEffect {
    private final long[] timings;
    private final int[] amplitudes;
    private final int repeat;
    Waveform(long[] timings, int[] amplitudes, int repeat) {
      this.timings = timings;
      this.amplitudes = amplitudes;
      this.repeat = repeat;
    }
    @Override public long getDuration() {
      if (repeat >= 0) return Long.MAX_VALUE;
      long total = 0;
      for (long t : timings) total += t;
      return total;
    }
    @Override public int ventureRepeat() { return repeat; }
    @Override public long[] ventureTimeline() {
      long[] out = new long[timings.length * 2];
      for (int i = 0; i < timings.length; ++i) {
        out[2 * i] = timings[i];
        out[2 * i + 1] = strength(amplitudes[i]);
      }
      return out;
    }
    @Override public void validate() {
      if (timings.length == 0) throw new IllegalArgumentException("timing array must not be empty");
      if (timings.length != amplitudes.length)
        throw new IllegalArgumentException("timing and amplitude arrays must be of equal length");
      long total = 0;
      for (long t : timings) {
        if (t < 0) throw new IllegalArgumentException("timings must all be >= 0");
        total += t;
      }
      if (total == 0) throw new IllegalArgumentException("at least one timing must be > 0");
      for (int a : amplitudes)
        if (a < -1 || a > 255)
          throw new IllegalArgumentException("amplitudes must all be DEFAULT_AMPLITUDE or between 0 and 255");
      if (repeat < -1 || repeat >= timings.length)
        throw new IllegalArgumentException("repeat index must be within the bounds of the timings array");
    }
  }

  /** A device's built-in effect; a gamepad plays it as a short pulse of matching weight. */
  static final class Prebaked extends VibrationEffect {
    private final int id;
    Prebaked(int id) { this.id = id; }
    public int getId() { return id; }
    @Override public long getDuration() { return -1; }
    @Override public long[] ventureTimeline() {
      return switch (id) {
        case EFFECT_TICK -> new long[] {10, 120};
        case EFFECT_DOUBLE_CLICK -> new long[] {20, 200, 80, 0, 20, 200};
        case EFFECT_THUD, EFFECT_HEAVY_CLICK -> new long[] {30, 255};
        default -> new long[] {20, 200};  // click, pop
      };
    }
    @Override public void validate() {
      if (id < EFFECT_CLICK || id > EFFECT_HEAVY_CLICK && id != 21)
        throw new IllegalArgumentException("Unknown prebaked effect type (value=" + id + ")");
    }
  }
}
