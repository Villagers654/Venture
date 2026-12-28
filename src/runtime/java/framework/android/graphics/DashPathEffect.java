package android.graphics;

/** Alternating on and off distances in the path's local coordinates. */
public class DashPathEffect extends PathEffect {
  final float[] intervals;
  final float phase;

  public DashPathEffect(float[] intervals, float phase) {
    if (intervals.length < 2) throw new ArrayIndexOutOfBoundsException();
    float[] copy = intervals.clone();
    float period = 0;
    for (float length : copy) {
      if (!(length >= 0)) { period = 0; break; }
      period += length;
    }
    // A pattern rejected by Skia leaves the original stroke in place.
    if ((copy.length & 1) != 0 || !(period > 0) || !Float.isFinite(period) || !Float.isFinite(phase)) {
      this.intervals = null;
      this.phase = 0;
    } else {
      this.intervals = copy;
      float offset = phase % period;
      this.phase = offset < 0 ? offset + period : offset;
    }
  }
}
