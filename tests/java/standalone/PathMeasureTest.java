import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PathIterator;
import android.graphics.PathMeasure;
import android.graphics.RectF;
import java.util.Arrays;
import java.util.ConcurrentModificationException;

import static android.graphics.Path.Direction.*;
import static android.graphics.PathIterator.*;

public final class PathMeasureTest {
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("check " + checks);
    ++checks;
  }
  private static void near(float actual, float expected) {
    if (!(Math.abs(actual - expected) < .0005f)) throw new AssertionError(actual + " vs " + expected);
    ++checks;
  }
  private static void fails(Class<? extends Exception> type, Runnable operation) {
    try {
      operation.run();
      throw new AssertionError("expected " + type.getName());
    } catch (Exception e) {
      if (!type.isInstance(e)) throw e;
      ++checks;
    }
  }
  private static void position(PathMeasure m, float d, float x, float y, float dx, float dy) {
    float[] p = new float[2], t = new float[2];
    check(m.getPosTan(d, p, t));
    near(p[0], x);
    near(p[1], y);
    near(t[0], dx);
    near(t[1], dy);
  }

  private static void linesAndContours() {
    var m = new PathMeasure();
    float[] untouched = {11, 12};
    check(!m.getPosTan(0, untouched, null) && untouched[0] == 11);
    check(!m.isClosed() && !m.nextContour());
    fails(ArrayIndexOutOfBoundsException.class, () -> m.getPosTan(0, new float[1], null));
    fails(ArrayIndexOutOfBoundsException.class, () -> m.getPosTan(0, null, new float[0]));
    var path = new Path();
    path.moveTo(-2, -3);
    path.rLineTo(0, 0);
    path.moveTo(2, 4);
    path.rLineTo(3, 0);
    path.rLineTo(0, 4);
    path.close();
    path.lineTo(2, 8);
    path.moveTo(90, 90);
    m.setPath(path, false);
    path.reset();
    near(m.getLength(), 12);
    check(m.isClosed());
    position(m, Float.NEGATIVE_INFINITY, 2, 4, 1, 0);
    position(m, 3, 5, 4, 1, 0);
    position(m, 6, 5, 7, 0, 1);
    position(m, 9.5f, 3.5f, 6, -.6f, -.8f);
    position(m, Float.POSITIVE_INFINITY, 2, 4, -.6f, -.8f);
    check(!m.getPosTan(Float.NaN, untouched, null) && untouched[1] == 12);
    check(m.getPosTan(5, null, null));
    var matrix = new Matrix();
    for (int flags = 0; flags < 4; ++flags) {
      matrix.setScale(2, 2);
      check(m.getMatrix(6, matrix, flags));
      float[] p = {0, 0, 1, 0};
      matrix.mapPoints(p);
      near(p[0], (flags & 1) == 0 ? 0 : 5);
      near(p[1], (flags & 1) == 0 ? 0 : 7);
      near(p[2] - p[0], (flags & 2) == 0 ? 1 : 0);
      near(p[3] - p[1], (flags & 2) == 0 ? 0 : 1);
    }
    check(m.nextContour() && !m.isClosed());
    near(m.getLength(), 4);
    position(m, 0, 2, 4, 0, 1);
    check(!m.nextContour() && !m.nextContour() && !m.isClosed());
    near(m.getLength(), 0);
    matrix.setTranslate(1, 2);
    check(!m.getMatrix(0, matrix, 0) && !matrix.isIdentity());
    path.lineTo(3, 4);
    m.setPath(path, true);
    near(m.getLength(), 10);
    check(m.isClosed());
    path.rLineTo(6, 8);
    near(m.getLength(), 10);
    m.setPath(null, true);
    check(!m.isClosed() && m.getLength() == 0);
  }

  private static void curves() {
    var p = new Path();
    p.rQuadTo(0, 0, 24, 0);
    p.rCubicTo(0, 0, 0, 24, 0, 24);
    var m = new PathMeasure(p, false);
    near(m.getLength(), 48);
    position(m, 0, 0, 0, 1, 0);
    position(m, 48, 24, 24, 0, 1);
    var part = new Path();
    part.lineTo(3, 4);
    check(!m.getSegment(11, 11, part, true));
    check(!m.getSegment(Float.NaN, 11, part, true));
    near(new PathMeasure(part, false).getLength(), 5);
    check(m.getSegment(-1, 50, part, true));
    var span = new PathMeasure(part, false);
    near(span.getLength(), 5);
    check(span.nextContour());
    near(span.getLength(), 48);
    check(!span.nextContour());
    part.rewind();
    check(m.getSegment(8, 32, part, true));
    var it = part.getPathIterator();
    check(it.next().getVerb() == VERB_MOVE);
    check(it.next().getVerb() == VERB_QUAD);
    check(it.next().getVerb() == VERB_CUBIC);
    check(it.next().getVerb() == VERB_DONE);

    p.rewind();
    p.addCircle(0, 0, 100, CW);
    m.setPath(p, false);
    near(m.getLength(), 627.30347f);
    position(m, 0, 100, 0, 0, 1);
    float d = m.getLength() / 8;
    position(m, d, 70.71068f, 70.71068f, -.707107f, .707107f);
    part.reset();
    check(m.getSegment(d, d * 1.5f, part, true));
    it = part.getPathIterator();
    check(it.next().getVerb() == VERB_MOVE);
    var conic = it.next();
    check(conic.getVerb() == VERB_CONIC && conic.getConicWeight() > .9f);
    check(!it.hasNext());
    float[] pos = new float[2];
    check(m.getPosTan(d * 1.5f, pos, null));
    near(conic.getPoints()[4], pos[0]);
    near(conic.getPoints()[5], pos[1]);

    p.reset();
    p.addRoundRect(10, 20, 80, 50, 3, 5, CW);
    position(new PathMeasure(p, false), 0, 10, 45, 0, -1);
    p.reset();
    p.addRoundRect(10, 20, 80, 50, 3, 5, CCW);
    position(new PathMeasure(p, false), 0, 10, 25, 0, 1);
    p.reset();
    p.addArc(0, 0, 20, 20, 90, -180);
    m.setPath(p, false);
    position(m, 0, 10, 20, 1, 0);
    position(m, m.getLength(), 10, 0, -1, 0);
    check(!m.isClosed());
    p.reset();
    p.addArc(0, 0, 20, 20, 180, 360);
    m.setPath(p, false);
    check(m.isClosed());
    position(m, 0, 0, 10, 0, -1);
  }

  private static void iterationAndCopies() {
    Path p = new Path();
    p.moveTo(1, 2);
    p.rMoveTo(3, 4);
    p.rConicTo(2, 3, 4, 6, .6f);
    p.lineTo(0, 0);
    p.close();
    float[] points = new float[10];
    Arrays.fill(points, -1);
    PathIterator it = p.getPathIterator();
    check(it.hasNext() && it.peek() == VERB_MOVE);
    fails(ArrayIndexOutOfBoundsException.class, () -> it.next(points, -1));
    fails(ArrayIndexOutOfBoundsException.class, () -> it.next(points, 3));
    check(it.next(points, 1) == VERB_MOVE && points[1] == 4 && points[2] == 6);
    check(points[0] == -1 && points[9] == -1);
    check(it.next(points, 1) == VERB_CONIC);
    check(Arrays.equals(points, 1, 8, new float[] {4, 6, 6, 9, 8, 12, .6f}, 0, 7));
    check(it.peek() == VERB_LINE);
    var copy = new Path(p);
    p.offset(1, 2);
    fails(ConcurrentModificationException.class, it::hasNext);
    fails(ConcurrentModificationException.class, it::next);
    fails(ConcurrentModificationException.class, it::peek);
    check(copy.isInterpolatable(p));
    var mid = new Path();
    check(copy.interpolate(p, .25f, mid));
    float[] start = mid.getPathIterator().next().getPoints();
    near(start[0], 4.75f);
    near(start[1], 7.5f);
    check(p.interpolate(copy, 0, p));
    p.set(p);
    var r = new RectF();
    p.computeBounds(r);
    check(r.equals(new RectF(0, 0, 8, 12)));
    p.setFillType(Path.FillType.INVERSE_EVEN_ODD);
    p.reset();
    check(p.isEmpty() && p.isInverseFillType());
    p.toggleInverseFillType();
    check(p.getFillType() == Path.FillType.EVEN_ODD);
    p.addRect(0, 0, 6, 8, CW);
    check(p.isRect(r) && r.equals(new RectF(0, 0, 6, 8)) && p.isConvex());
    p.offset(3, 5, copy);
    check(copy.isRect(r) && r.equals(new RectF(3, 5, 9, 13)));
    var matrix = new Matrix();
    matrix.setScale(3, 2);
    copy.transform(matrix, mid);
    check(mid.isRect(r) && r.equals(new RectF(9, 10, 27, 26)));
    p.addPath(p, matrix);
    var m = new PathMeasure(p, false);
    near(m.getLength(), 28);
    check(m.nextContour());
    near(m.getLength(), 68);
    check(!p.isInterpolatable(copy) && !p.interpolate(copy, .5f, mid));
    check(!p.isRect(null) && !p.isConvex());
    p.rewind();
    check(p.getFillType() == Path.FillType.WINDING);
  }

  private static void outlines() {
    Path a = new Path(), b = new Path(), c = new Path();
    a.addRect(0, 0, 12, 12, CW);
    b.addRect(4, 4, 16, 16, CCW);
    check(c.op(a, b, Path.Op.INTERSECT));
    var r = new RectF();
    check(c.isRect(r) && r.equals(new RectF(4, 4, 12, 12)));
    check(a.op(b, Path.Op.DIFFERENCE));
    check(!a.isConvex());
    var bitmap = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
    Paint paint = new Paint();
    paint.setColor(0xff543210);
    Canvas canvas = new Canvas(bitmap);
    canvas.drawPath(a, paint);
    check(bitmap.getPixel(3, 3) == 0xff543210 && bitmap.getPixel(6, 6) == 0);
    a.rewind();
    a.addCircle(8, 8, 6, CW);
    a.addCircle(8, 8, 3, CCW);
    canvas.drawPath(a, paint);
    check(bitmap.getPixel(12, 8) == 0xff543210 && bitmap.getPixel(8, 8) == 0);

    var p = new Path();
    check(Arrays.equals(p.approximate(1), new float[] {0, 0, 0, 1, 0, 0}));
    p.moveTo(3, 4);
    check(Arrays.equals(p.approximate(.5f), new float[] {0, 3, 4, 1, 3, 4}));
    p.lineTo(6, 8);
    p.moveTo(10, 0);
    p.lineTo(15, 0);
    check(Arrays.equals(p.approximate(0), new float[] {0, 3, 4, .5f, 6, 8, .5f, 10, 0, 1, 15, 0}));
    fails(IllegalArgumentException.class, () -> p.approximate(-1));
    p.rewind();
    p.cubicTo(0, 100, 100, -100, 100, 0);
    float[] triples = p.approximate(.25f);
    check(triples.length > 12 && triples[0] == 0 && triples[triples.length - 3] == 1);
    for (int i = 3; i < triples.length; i += 3) check(triples[i] >= triples[i - 3]);
  }

  private static void cachedOutlines() {
    var outer = new Path();
    outer.addCircle(8, 8, 7, CW);
    var inner = new Path();
    inner.addCircle(8, 8, 2, CW);
    var result = new Path();
    check(result.op(outer, inner, Path.Op.INTERSECT));
    check(!result.isEmpty());
    // The destination can also be either operand. Move a previously
    // combined outline and check the cached edges are no longer used.
    var copy = new Path(outer);
    check(inner.op(outer, inner, Path.Op.DIFFERENCE));
    var bitmap = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(bitmap);
    canvas.drawPath(inner, new Paint());
    check(bitmap.getPixel(8, 8) == 0 && bitmap.getPixel(4, 8) != 0);
    outer.offset(24, 0);
    check(outer.op(copy, Path.Op.INTERSECT));
    check(outer.isEmpty() && !copy.isEmpty());
    copy.toggleInverseFillType();
    check(result.op(copy, Path.Op.INTERSECT));
    check(result.isEmpty() && !result.isInverseFillType());
  }

  private static void roundingAndOwnership() {
    // After uniform scaling an almost zero-length first edge can reverse
    // the start tangent if the two radii are rounded independently.
    Path p = new Path();
    p.addRoundRect(45.9462f, 1.9771193f, 146.58723f, 147.71596f,
        new float[] {27.586687f, 91.341805f, 4.4273033f, 81.353226f, 31.382366f, 32.83809f,
                     40.563503f, 63.44197f}, CCW);
    position(new PathMeasure(p, false), 0, 45.9462f, 87.98128f, 0, 1);
    p.rewind();
    p.incReserve(64);
    p.moveTo(0, 0);
    p.conicTo(4, 4, 6, 7, 0);
    p.conicTo(9, 4, 10, 12, Float.POSITIVE_INFINITY);
    p.conicTo(12, 11, 14, 10, 1);
    PathIterator it = p.getPathIterator();
    for (int kind : new int[] {VERB_MOVE, VERB_LINE, VERB_LINE, VERB_LINE, VERB_QUAD, VERB_DONE})
      check(it.next().getVerb() == kind);
    p.reset();
    p.addRect(0, 0, 2, 2, CW);
    var keep = new Path(p);
    var frozen = new PathMeasure(p, false);
    int id = p.getGenerationId();
    p.addPath(p, 10, 0);
    check(p.getGenerationId() != id);
    RectF r = new RectF();
    keep.computeBounds(r);
    check(r.equals(new RectF(0, 0, 2, 2)));
    p.computeBounds(r);
    check(r.equals(new RectF(0, 0, 12, 2)));
    check(frozen.getLength() == 8 && !frozen.nextContour());
    var snapshot = new PathMeasure(p, false);
    p.setLastPoint(36, 36);
    check(snapshot.nextContour() && snapshot.getLength() == 8);
  }

  public static void main(String[] args) {
    linesAndContours();
    curves();
    iterationAndCopies();
    outlines();
    cachedOutlines();
    roundingAndOwnership();
    System.out.println("CASES path checks " + checks);
  }
}
