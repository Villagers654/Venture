package android.graphics.drawable;

import android.graphics.*;
import android.util.PathParser;
import com.venture.runtime.BinaryResources.Node;
import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicReferenceArray;

/** Immutable drawing commands. A copy of a vector shares geometry, never render state. */
final class VectorPicture {
  final int width, height, density;
  final float viewportWidth, viewportHeight;
  final Insets insets;
  final boolean stateful, focus, themed;
  private final Group root;

  VectorPicture(DrawableAttrs a) {
    density = Math.max(1, a.resources.getDisplayMetrics().densityDpi);
    width = a.size("width", 0);
    height = a.size("height", 0);
    viewportWidth = a.number("viewportWidth", 0);
    viewportHeight = a.number("viewportHeight", 0);
    if (width <= 0 || height <= 0 || !(viewportWidth > 0) || !(viewportHeight > 0)
        || !Float.isFinite(viewportWidth) || !Float.isFinite(viewportHeight))
      throw new IllegalArgumentException("Vector requires positive dimensions and viewport");
    insets = Insets.of(a.offset("opticalInsetLeft", 0), a.offset("opticalInsetTop", 0),
        a.offset("opticalInsetRight", 0), a.offset("opticalInsetBottom", 0));
    Builder b = new Builder();
    root = b.group(a, null);
    // The Android framework includes a compiled, empty vector (platlogo_m).
    // Keep its size and transparent image. Reject missing paths in source XML.
    if (!b.hasPath && (!a.node.children.isEmpty()
        || a.node.attributes.get("width").type() != android.util.TypedValue.TYPE_DIMENSION))
      throw new IllegalArgumentException("Vector requires a path");
    stateful = b.stateful;
    focus = b.focus;
    themed = b.themed;
  }

  VectorPicture(VectorPicture original, Group root) {
    width = original.width;
    height = original.height;
    density = original.density;
    viewportWidth = original.viewportWidth;
    viewportHeight = original.viewportHeight;
    insets = original.insets;
    stateful = original.stateful;
    focus = original.focus;
    themed = original.themed;
    this.root = root;
  }

  void draw(Bitmap target, int[] state) {
    Canvas canvas = new Canvas(target);
    canvas.scale(target.getWidth() / viewportWidth, target.getHeight() / viewportHeight);
    root.draw(canvas, new Paint(Paint.ANTI_ALIAS_FLAG), state);
  }

  interface Part {
    void draw(Canvas canvas, Paint paint, int[] state);
  }

  record Group(Matrix transform, Part[] parts) implements Part {
    public void draw(Canvas canvas, Paint paint, int[] state) {
      int save = canvas.save();
      if (transform != null) canvas.concat(transform);
      for (Part part : parts) part.draw(canvas, paint, state);
      canvas.restoreToCount(save);
    }
  }

  record Clip(Path path) implements Part {
    public void draw(Canvas canvas, Paint paint, int[] state) {
      canvas.clipPath(new Path(path));
    }
  }

  record Line(float width, Paint.Cap cap, Paint.Join join, float miter) {
    void apply(Paint paint) {
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(width);
      paint.setStrokeCap(cap);
      paint.setStrokeJoin(join);
      paint.setStrokeMiter(miter);
    }
  }

  record Shape(Path path, VectorPaint fill, VectorPaint stroke, Line line) implements Part {
    public void draw(Canvas canvas, Paint paint, int[] state) {
      // Copy the handle so Path's lazy Java2D shape stays local to this draw.
      Path local = new Path(path);
      if (fill != null && fill.apply(paint, state)) {
        paint.setStyle(Paint.Style.FILL);
        canvas.drawPath(local, paint);
      }
      if (stroke != null && stroke.apply(paint, state)) {
        line.apply(paint);
        canvas.drawPath(local, paint);
      }
    }
  }

  private static final class Builder {
    boolean hasPath, themed, stateful, focus;

    Group group(DrawableAttrs a, Matrix transform) {
      themed |= a.themed();
      var parts = new ArrayList<Part>(a.node.children.size());
      for (Node node : a.node.children) {
        DrawableAttrs child = a.child(node);
        switch (node.name) {
          case "group" -> parts.add(group(child, matrix(child)));
          case "clip-path" -> parts.add(new Clip(geometry(child, false)));
          case "path" -> {
            hasPath = true;
            Path path = geometry(child, true);
            VectorPaint fill = color(child, "fillColor", "fillAlpha");
            VectorPaint stroke = color(child, "strokeColor", "strokeAlpha");
            if (fill != null || stroke != null)
              parts.add(new Shape(path, fill, stroke, stroke == null ? null : line(child)));
          }
        }
      }
      return new Group(transform, parts.toArray(Part[]::new));
    }

    private VectorPaint color(DrawableAttrs a, String name, String alpha) {
      VectorPaint paint = VectorPaint.read(a, name, alpha);
      if (paint != null) {
        themed |= paint.themed();
        if (paint.colors() != null) {
          stateful |= paint.colors().isStateful();
          focus |= paint.colors().hasFocusStateSpecified();
        }
      }
      return paint;
    }
  }

  static Matrix matrix(DrawableAttrs a) {
    float px = a.number("pivotX", 0), py = a.number("pivotY", 0);
    Matrix m = new Matrix();
    m.setTranslate(px + a.number("translateX", 0), py + a.number("translateY", 0));
    m.preRotate(a.number("rotation", 0));
    m.preScale(a.number("scaleX", 1), a.number("scaleY", 1));
    m.preTranslate(-px, -py);
    return m.isIdentity() ? null : m;
  }

  static Line line(DrawableAttrs a) {
    Paint.Cap cap = switch (a.option("strokeLineCap", 0, "butt", "round", "square")) {
      case 1 -> Paint.Cap.ROUND;
      case 2 -> Paint.Cap.SQUARE;
      default -> Paint.Cap.BUTT;
    };
    Paint.Join join = switch (a.option("strokeLineJoin", 0, "miter", "round", "bevel")) {
      case 1 -> Paint.Join.ROUND;
      case 2 -> Paint.Join.BEVEL;
      default -> Paint.Join.MITER;
    };
    return new Line(a.number("strokeWidth", 0), cap, join, a.number("strokeMiterLimit", 4));
  }

  private record Geometry(String text, Path path) {}
  private static final AtomicReferenceArray<Geometry> paths = new AtomicReferenceArray<>(64);

  // Keep common icons' unscaled path data. Path copies initially share
  // the verbs and points, but trimming and fill rules stay local.
  private static Path parse(String text) {
    if (text.length() > 4096) return PathParser.createPathFromPathData(text);
    int hash = text.hashCode();
    int index = (hash ^ (hash >>> 16)) & (paths.length() - 1);
    Geometry saved = paths.get(index);
    if (saved != null && text.equals(saved.text)) return new Path(saved.path);
    Path path = PathParser.createPathFromPathData(text);
    paths.set(index, new Geometry(text, new Path(path)));
    return path;
  }

  static Path geometry(DrawableAttrs a, boolean trim) {
    var data = a.value("pathData");
    Path path = data == null || data.text() == null || data.text().isEmpty()
        ? new Path() : parse(data.text());
    if (trim) path = trimmed(path, a.number("trimPathStart", 0),
        a.number("trimPathEnd", 1), a.number("trimPathOffset", 0));
    if (a.option("fillType", 0, "nonZero", "evenOdd") == 1) path.setFillType(Path.FillType.EVEN_ODD);
    return path;
  }

  // Length is measured in local coordinates on the first contour. With a
  // wrapped range the two pieces must remain separate subpaths.
  private static Path trimmed(Path path, float from, float to, float offset) {
    if (from == 0 && to == 1) return path;
    Path result = new Path();
    if (from == to) return result;
    trim(new PathMeasure(path, false), result, from, to, offset);
    return result;
  }

  static void trim(PathMeasure measure, Path result, float from, float to, float offset) {
    float length = measure.getLength();
    float start = length * ((from + offset) % 1);
    float end = length * ((to + offset) % 1);
    if (start > end) {
      measure.getSegment(start, length, result, true);
      measure.getSegment(0, end, result, true);
    } else measure.getSegment(start, end, result, true);
  }
}
