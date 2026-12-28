package android.graphics;

import java.util.Arrays;

// A band is one or more [left, top, right, bottom] tuples sharing the
// same vertical extent. Adjacent intervals and identical bands coalesce.
final class RegionSpans {
  private int[] data;
  private int size, previous = -1;

  RegionSpans(int capacity) {
    data = new int[Math.max(16, capacity)];
  }
  void reset() {
    previous = -1;
    size = 0;
  }
  void finishCopy(Region dst) {
    if (size <= 4) finish(dst);
    else dst.install(Arrays.copyOf(data, size));
    if (data.length > 4096) data = new int[64];
  }
  private void reserve(int count) {
    if (size + count > data.length)
      data = Arrays.copyOf(data, Math.max(size + count, data.length + (data.length >> 1)));
  }
  int size() { return size; }
  void add(int l, int t, int r, int b) {
    if (l >= r) return;
    if (size != 0 && data[size - 3] == t && data[size - 2] >= l) {
      data[size - 2] = Math.max(data[size - 2], r);
      return;
    }
    reserve(4);
    data[size++] = l;
    data[size++] = t;
    data[size++] = r;
    data[size++] = b;
  }
  // A contour with just two active edges produces at most one interval.
  void single(int l, int top, int r, int bottom) {
    if (l >= r) return;
    if (previous >= 0 && size - previous == 4 && data[previous] == l &&
        data[previous + 2] == r && data[previous + 3] == top) {
      data[previous + 3] = bottom;
      return;
    }
    previous = size;
    add(l, top, r, bottom);
  }
  private static boolean same(int[] a, int i, int j, int end) {
    if (i < 0 || j - i != end - j || a[j - 1] != a[j + 1]) return false;
    for (; j < end; i += 4, j += 4)
      if (a[i] != a[j] || a[i + 2] != a[j + 2]) return false;
    return true;
  }
  void finishBand(int begin) {
    if (begin == size) return;
    if (same(data, previous, begin, size)) {
      int end = data[size - 1];
      for (int i = previous + 3; i < begin; i += 4) data[i] = end;
      size = begin;
    } else previous = begin;
  }
  boolean finish(Region dst) {
    if (size == 0) {
      dst.setEmpty();
      return false;
    }
    if (size == 4) return dst.set(data[0], data[1], data[2], data[3]);
    return dst.install(size == data.length ? data : Arrays.copyOf(data, size));
  }
  private static int end(int[] a, int i) {
    if (i == a.length) return i;
    int t = a[i + 1];
    do i += 4; while (i < a.length && a[i + 1] == t);
    return i;
  }

  static boolean canonical(int[] a) {
    int previous = -1;
    for (int i = 0; i < a.length;) {
      int t = a[i + 1], b = a[i + 3], stop = end(a, i);
      if (t >= b || b - t <= 0 || b == Integer.MAX_VALUE || (i != 0 && a[i - 1] > t) ||
          same(a, previous, i, stop)) return false;
      for (int j = i; j < stop; j += 4) {
        int l = a[j], r = a[j + 2];
        if (l >= r || r - l <= 0 || r == Integer.MAX_VALUE || a[j + 3] != b ||
            (j > i && a[j - 2] >= l)) return false;
      }
      previous = i;
      i = stop;
    }
    return true;
  }

  // Sweep the boundaries of two band lists. The low two bits of state
  // indicate membership in A and B. A set bit in mask selects that state.
  static boolean combine(int[] a, int[] b, Region.Op op, Region dst) {
    int mask = switch (op) {
      case DIFFERENCE -> 0b0010;
      case INTERSECT -> 0b1000;
      case UNION -> 0b1110;
      case XOR -> 0b0110;
      default -> throw new AssertionError(op);
    };
    int i = 0, j = 0, p = end(a, 0), q = end(b, 0);
    int y = Math.min(a[1], b[1]);
    RegionSpans result = new RegionSpans(Math.max(a.length, b.length));
    while (i < a.length || j < b.length) {
      boolean inA = i < a.length && a[i + 1] <= y;
      boolean inB = j < b.length && b[j + 1] <= y;
      int byA = i == a.length ? Integer.MAX_VALUE : a[inA ? i + 3 : i + 1];
      int byB = j == b.length ? Integer.MAX_VALUE : b[inB ? j + 3 : j + 1];
      int bottom = Math.min(byA, byB);
      int start = result.size;
      if (inA && inB) result.merge(a, i, p, b, j, q, mask, y, bottom);
      else if (inA && (mask & 2) != 0) result.append(a, i, p, y, bottom);
      else if (inB && (mask & 4) != 0) result.append(b, j, q, y, bottom);
      result.finishBand(start);
      if (inA && bottom == byA) { i = p; p = end(a, i); }
      if (inB && bottom == byB) { j = q; q = end(b, j); }
      y = bottom;
    }
    return result.finish(dst);
  }
  private void append(int[] a, int i, int stop, int t, int b) {
    reserve(stop - i);
    for (; i < stop; i += 4) add(a[i], t, a[i + 2], b);
  }
  private void merge(int[] a, int i, int p, int[] b, int j, int q, int mask, int t, int bot) {
    if (mask == 2 && p - i == 4) {
      int left = a[i], right = a[i + 2];
      for (; j < q && left < right; j += 4) {
        add(left, t, Math.min(b[j], right), bot);
        left = Math.max(left, b[j + 2]);
      }
      add(left, t, right, bot);
      return;
    }
    if (p - i == 4 && q - j == 4) {
      // Rounded shapes often have one interval from each operand per band.
      int l = a[i], r = a[i + 2], u = b[j], v = b[j + 2];
      if (mask == 8) add(Math.max(l, u), t, Math.min(r, v), bot);
      else {
        if (u < l) { int tmp = l; l = u; u = tmp; tmp = r; r = v; v = tmp; }
        if (r < u) {
          add(l, t, r, bot);
          add(u, t, v, bot);
        } else if (mask == 14) add(l, t, Math.max(r, v), bot);
        else {
          add(l, t, u, bot);
          add(Math.min(r, v), t, Math.max(r, v), bot);
        }
      }
      return;
    }
    int state = 0, left = 0;
    while (i < p || j < q) {
      int x = j == q || (i < p && a[i] < b[j]) ? a[i] : b[j];
      boolean before = (mask & (1 << state)) != 0;
      if (i < p && a[i] == x) { state ^= 1; i += 2; }
      if (j < q && b[j] == x) { state ^= 2; j += 2; }
      boolean after = (mask & (1 << state)) != 0;
      if (!before && after) left = x;
      if (before && !after) add(left, t, x, bot);
    }
  }

  // Left edges go up and right edges go down. At a shared row boundary,
  // merge the two sorted lists of x endpoints, linking them in pairs.
  // Touching edges at the same x continue without a horizontal step.
  static void trace(int[] a, Path out) {
    int n = a.length / 2;
    int[] next = new int[n];
    long[] order = new long[n];
    for (int e = 0; e < n; ++e) order[e] = ((long) a[e * 2] << 32) | e;
    Arrays.sort(order);
    int prev = 0;
    for (int i = 0; i < a.length;) {
      int stop = end(a, i);
      if (i > 0 && a[i - 1] != a[i + 1]) {
        link(a, next, prev, i, i);
        prev = i;
      }
      link(a, next, prev, i, stop);
      prev = i;
      i = stop;
    }
    link(a, next, prev, a.length, a.length);
    for (long key : order) {
      int first = (int) key;
      if (next[first] == -1) continue;
      int edge = first;
      out.moveTo(a[2 * first], a[(first & ~1) * 2 + ((first & 1) == 0 ? 3 : 1)]);
      for (;;) {
        int to = next[edge], x = a[edge * 2];
        next[edge] = -1;
        int y = a[(edge & ~1) * 2 + ((edge & 1) == 0 ? 1 : 3)];
        if (to == first) {
          out.lineTo(x, y);
          out.close();
          break;
        }
        int nx = a[to * 2];
        if (nx != x) {
          out.lineTo(x, y);
          out.lineTo(nx, y);
        }
        edge = to;
      }
    }
  }
  private static void link(int[] a, int[] next, int prev, int row, int end) {
    int i = prev, j = row, from = -1;
    while (i < row || j < end) {
      int edge;
      boolean above = j == end || (i < row && a[i] <= a[j]);
      if (above) { edge = i / 2; i += 2; }
      else { edge = j / 2; j += 2; }
      if (from == -1) from = edge;
      else {
        if (((edge & 1) == 1) == above) next[edge] = from;
        else next[from] = edge;
        from = -1;
      }
    }
  }
}
