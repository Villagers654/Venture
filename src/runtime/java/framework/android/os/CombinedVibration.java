package android.os;

/** AOSP android.os.CombinedVibration: one effect for every motor, or one per motor id. */
public abstract class CombinedVibration {
  CombinedVibration() {}
  public static CombinedVibration createParallel(VibrationEffect effect) {
    effect.validate();
    return new Mono(effect);
  }
  public static ParallelCombination startParallel() { return new ParallelCombination(); }
  public abstract long getDuration();
  public abstract void validate();

  public static final class ParallelCombination {
    private final android.util.SparseArray<VibrationEffect> effects = new android.util.SparseArray<>();
    ParallelCombination() {}
    public ParallelCombination addVibrator(int vibratorId, VibrationEffect effect) {
      effects.put(vibratorId, effect);
      return this;
    }
    public CombinedVibration combine() {
      if (effects.size() == 0) throw new IllegalStateException("Combination must have at least one element to combine.");
      var stereo = new Stereo(effects);
      stereo.validate();
      return stereo;
    }
  }
  public static final class Mono extends CombinedVibration {
    private final VibrationEffect effect;
    Mono(VibrationEffect effect) { this.effect = effect; }
    public VibrationEffect getEffect() { return effect; }
    @Override public long getDuration() { return effect.getDuration(); }
    @Override public void validate() { effect.validate(); }
  }
  public static final class Stereo extends CombinedVibration {
    private final android.util.SparseArray<VibrationEffect> effects;
    Stereo(android.util.SparseArray<VibrationEffect> effects) { this.effects = effects.clone(); }
    public android.util.SparseArray<VibrationEffect> getEffects() { return effects; }
    @Override public long getDuration() {
      long longest = 0;
      for (int i = 0; i < effects.size(); ++i) longest = Math.max(longest, effects.valueAt(i).getDuration());
      return longest;
    }
    @Override public void validate() {
      for (int i = 0; i < effects.size(); ++i) effects.valueAt(i).validate();
    }
  }
}
