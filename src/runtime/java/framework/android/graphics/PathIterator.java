package android.graphics;

import java.util.ConcurrentModificationException;
import java.util.Iterator;

// AOSP graphics/java/android/graphics/PathIterator.java. Android's iterator
// returns VERB_DONE even for next() after the last element.
public class PathIterator implements Iterator<PathIterator.Segment> {
  public static final int VERB_MOVE = 0, VERB_LINE = 1, VERB_QUAD = 2, VERB_CONIC = 3,
      VERB_CUBIC = 4, VERB_CLOSE = 5, VERB_DONE = 6;
  private final Path owner;
  private final int generation;
  private final PathData data;
  private int verb, coordinate, conic;

  PathIterator(Path path) {
    owner = path;
    data = path.data();
    generation = path.getGenerationId();
  }
  PathIterator(PathData snapshot) {
    owner = null;
    data = snapshot;
    generation = 0;
  }

  public int peek() {
    if (owner != null && owner.getGenerationId() != generation)
      throw new ConcurrentModificationException("Path changed during iteration");
    return verb < data.size ? data.verbs[verb] : VERB_DONE;
  }
  @Override public boolean hasNext() {
    return peek() != VERB_DONE;
  }
  public int next(float[] points, int offset) {
    if (offset < 0 || offset > points.length - 8) throw new ArrayIndexOutOfBoundsException();
    int kind = peek();
    if (kind == VERB_DONE) return kind;
    ++verb;
    if (kind == VERB_CLOSE) return kind;
    int n = switch (kind) {
      case VERB_MOVE, VERB_LINE -> 2;
      case VERB_CUBIC -> 6;
      default -> 4;
    };
    int previous = kind == VERB_MOVE ? 0 : 2;
    System.arraycopy(data.points, coordinate - previous, points, offset, n + previous);
    coordinate += n;
    if (kind == VERB_CONIC) points[offset + 6] = data.weights[conic++];
    return kind;
  }
  @Override public Segment next() {
    float[] points = new float[8];
    return new Segment(next(points, 0), points);
  }

  public static class Segment {
    private final int verb;
    private final float[] points;
    private final float weight;
    private Segment(int verb, float[] points) {
      this.verb = verb;
      this.points = points;
      weight = verb == VERB_CONIC ? points[6] : 0;
    }
    public int getVerb() { return verb; }
    public float[] getPoints() { return points; }
    public float getConicWeight() { return weight; }
  }
}
