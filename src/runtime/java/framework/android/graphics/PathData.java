package android.graphics;

import java.util.Arrays;
import java.util.concurrent.atomic.AtomicInteger;

import static android.graphics.PathIterator.*;

// Original verbs and control points. A copy of a path or a PathMeasure holds
// a snapshot. The first write after sharing detaches just the live prefix.
final class PathData {
  private static final AtomicInteger ids = new AtomicInteger();
  static final PathData EMPTY = new PathData().share();

  byte[] verbs;
  float[] points;
  float[] weights;
  int size, coords, conics, move;
  private int generation;
  boolean shared;

  PathData() {
    verbs = new byte[8];
    points = new float[16];
    weights = new float[0];
  }
  PathData(PathData source) {
    size = source.size;
    coords = source.coords;
    conics = source.conics;
    verbs = Arrays.copyOf(source.verbs, size);
    points = Arrays.copyOf(source.points, coords);
    weights = Arrays.copyOf(source.weights, conics);
    move = source.move;
  }

  PathData share() {
    shared = true;
    return this;
  }
  void changed() {
    generation = 0;
  }
  int id() {
    int id = generation;
    return id == 0 ? allocateId() : id;
  }
  // Distinct paths can ask for the ID of the same frozen data in parallel.
  private synchronized int allocateId() {
    if (generation == 0) {
      int id = ids.incrementAndGet();
      generation = id != 0 ? id : ids.incrementAndGet();
    }
    return generation;
  }

  void reserve(int operations, int coordinates, int rational) {
    if (operations > verbs.length) verbs = Arrays.copyOf(verbs, grow(verbs.length, operations, 8));
    if (coordinates > points.length) points = Arrays.copyOf(points, grow(points.length, coordinates, 16));
    if (rational > weights.length) weights = Arrays.copyOf(weights, grow(weights.length, rational, 4));
  }
  private static int grow(int old, int n, int min) {
    return Math.max(n, Math.max(min, old + (old >> 1)));
  }

  int append(int verb, int n) {
    if (size == verbs.length || coords + n > points.length || (verb == VERB_CONIC && conics == weights.length))
      reserve(size + 1, coords + n, conics + (verb == VERB_CONIC ? 1 : 0));
    verbs[size++] = (byte) verb;
    int at = coords;
    if (verb == VERB_MOVE) move = at;
    coords += n;
    return at;
  }
  int last() {
    return size == 0 ? VERB_DONE : verbs[size - 1];
  }
  int current() {
    return last() == VERB_CLOSE ? move : coords - 2;
  }
  float x() {
    return coords == 0 ? 0 : points[current()];
  }
  float y() {
    return coords == 0 ? 0 : points[current() + 1];
  }

  void add(PathData other) {
    if (other.size == 0) return;
    int start = coords;
    reserve(size + other.size, start + other.coords, conics + other.conics);
    System.arraycopy(other.verbs, 0, verbs, size, other.size);
    System.arraycopy(other.points, 0, points, start, other.coords);
    System.arraycopy(other.weights, 0, weights, conics, other.conics);
    move = start + other.move;
    size += other.size;
    coords += other.coords;
    conics += other.conics;
  }
  boolean finite() {
    for (int i = 0; i < coords; ++i) if (!Float.isFinite(points[i])) return false;
    return true;
  }
}
