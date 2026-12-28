package android.graphics.drawable;

import android.graphics.*;
import android.graphics.drawable.VectorPicture.Part;
import android.util.PathParser;
import android.util.PathParser.PathData;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;

/** Parsed once per animated vector. Only named animation targets need mutable instances. */
final class VectorScene {
  private interface Command {
    Part bind(VectorDrawable vector, Map<String, Object> targets);
  }
  private final String rootName;
  private final Group root;

  VectorScene(DrawableAttrs vector, Set<String> names) {
    rootName = name(vector, names);
    root = new Group(vector, names, null, true);
  }

  // ObjectAnimator holds targets weakly. The drawable owns the returned bindings
  // for the lifetime of this particular animation, including the root alpha.
  Map<String, Object> bind(VectorDrawable vector) {
    var targets = new HashMap<String, Object>();
    if (rootName != null) targets.put(rootName, new RootTarget(vector));
    vector.bindAnimation(new VectorPicture.Group(null, root.parts(vector, targets)));
    return targets;
  }

  private static String name(DrawableAttrs a, Set<String> names) {
    var value = a.value("name");
    return value != null && value.text() != null && names.contains(value.text()) ? value.text() : null;
  }

  public static final class RootTarget {
    private final VectorDrawable vector;
    RootTarget(VectorDrawable vector) { this.vector = vector; }
    public float getAlpha() { return vector.getAlpha() / 255f; }
    public void setAlpha(float alpha) { vector.setAlpha((int) (255 * alpha)); }
  }

  private record Transform(float px, float py, float sx, float sy, float tx, float ty, float rotation) {
    Transform(DrawableAttrs a) {
      this(a.number("pivotX", 0), a.number("pivotY", 0), a.number("scaleX", 1), a.number("scaleY", 1),
          a.number("translateX", 0), a.number("translateY", 0), a.number("rotation", 0));
    }
  }

  private static final class Group implements Command {
    final String name;
    final Matrix fixed;
    final Transform initial;
    final Command[] children;

    Group(DrawableAttrs a, Set<String> names, String name, boolean root) {
      this.name = name;
      fixed = root || name != null ? null : VectorPicture.matrix(a);
      initial = name == null ? null : new Transform(a);
      var commands = new ArrayList<Command>(a.node.children.size());
      for (var node : a.node.children) {
        DrawableAttrs child = a.child(node);
        String target = name(child, names);
        switch (node.name) {
          case "group" -> commands.add(new Group(child, names, target, false));
          case "path", "clip-path" -> {
            boolean clip = node.name.equals("clip-path");
            if (target != null) {
              commands.add(new Drawing(child, target, clip));
            } else {
              Part part = clip ? new VectorPicture.Clip(VectorPicture.geometry(child, false))
                  : new VectorPicture.Shape(VectorPicture.geometry(child, true),
                      VectorPaint.read(child, "fillColor", "fillAlpha"),
                      VectorPaint.read(child, "strokeColor", "strokeAlpha"), VectorPicture.line(child));
              commands.add((v, t) -> part);
            }
          }
        }
      }
      children = commands.toArray(Command[]::new);
    }

    Part[] parts(VectorDrawable vector, Map<String, Object> targets) {
      Part[] parts = new Part[children.length];
      for (int i = 0; i < parts.length; ++i) parts[i] = children[i].bind(vector, targets);
      return parts;
    }

    @Override public Part bind(VectorDrawable vector, Map<String, Object> targets) {
      Part[] parts = parts(vector, targets);
      if (name == null) return new VectorPicture.Group(fixed, parts);
      GroupTarget target = new GroupTarget(vector, initial, parts);
      targets.put(name, target);
      return target;
    }
  }

  // Public bean accessors let the same property animator drive both framework
  // vectors and app-defined animations without a second interpolation engine.
  public static final class GroupTarget implements Part {
    private final VectorDrawable vector;
    private final VectorPicture.Group group;
    private boolean dirty = true;
    private float px, py, sx, sy, tx, ty, angle;
    GroupTarget(VectorDrawable vector, Transform t, Part[] parts) {
      this.vector = vector;
      group = new VectorPicture.Group(new Matrix(), parts);
      px = t.px;
      py = t.py;
      sx = t.sx;
      sy = t.sy;
      tx = t.tx;
      ty = t.ty;
      angle = t.rotation;
    }
    private void update() {
      dirty = true;
      vector.animationChanged();
    }
    @Override public void draw(Canvas canvas, Paint paint, int[] state) {
      // Several properties may advance together. Compose the matrix just
      // once for the frame that is actually drawn.
      if (dirty) {
        Matrix m = group.transform();
        m.setTranslate(px + tx, py + ty);
        m.preRotate(angle);
        m.preScale(sx, sy);
        m.preTranslate(-px, -py);
        dirty = false;
      }
      group.draw(canvas, paint, state);
    }
    public float getRotation() { return angle; }
    public float getPivotX() { return px; }
    public float getPivotY() { return py; }
    public float getScaleX() { return sx; }
    public float getScaleY() { return sy; }
    public float getTranslateX() { return tx; }
    public float getTranslateY() { return ty; }
    public void setRotation(float value) { if (angle != value) { angle = value; update(); } }
    public void setPivotX(float value) { if (px != value) { px = value; update(); } }
    public void setPivotY(float value) { if (py != value) { py = value; update(); } }
    public void setScaleX(float value) { if (sx != value) { sx = value; update(); } }
    public void setScaleY(float value) { if (sy != value) { sy = value; update(); } }
    public void setTranslateX(float value) { if (tx != value) { tx = value; update(); } }
    public void setTranslateY(float value) { if (ty != value) { ty = value; update(); } }
  }

  private record Drawing(String name, boolean clip, Path path, PathData data, VectorPaint fill,
                         VectorPaint stroke, VectorPicture.Line line, float start, float end, float offset)
      implements Command {
    Drawing(DrawableAttrs a, String name, boolean clip) {
      this(name, clip, VectorPicture.geometry(a, false), pathData(a),
          clip ? null : ink(a, "fillColor", "fillAlpha"),
          clip ? null : ink(a, "strokeColor", "strokeAlpha"), VectorPicture.line(a),
          a.number("trimPathStart", 0), a.number("trimPathEnd", 1), a.number("trimPathOffset", 0));
    }
    private static VectorPaint ink(DrawableAttrs a, String color, String alpha) {
      VectorPaint paint = VectorPaint.read(a, color, alpha);
      // The first animator frame can supply a missing color.
      if (paint == null && a.has(alpha)) return new VectorPaint(0, null, null, a.number(alpha, 1), false);
      return paint;
    }
    private static PathData pathData(DrawableAttrs a) {
      var text = a.value("pathData");
      return text == null || text.text() == null ? new PathData() : new PathData(text.text());
    }
    @Override public Part bind(VectorDrawable vector, Map<String, Object> targets) {
      PathTarget target = new PathTarget(vector, this);
      targets.put(name, target);
      return target;
    }
  }

  private static final class Ink {
    final VectorPaint original;
    boolean overridden;
    int color;
    float alpha;
    Ink(VectorPaint source) {
      original = source;
      color = source == null ? 0 : source.color();
      alpha = source == null ? 1 : source.alpha();
    }
    int color(int[] state) {
      return overridden || original == null || original.colors() == null ? color
          : original.colors().getColorForState(state, color);
    }
    boolean apply(Paint paint, int[] state) {
      Shader shader = overridden || original == null ? null : original.shader();
      return VectorPaint.apply(paint, color(state), shader, alpha);
    }
  }

  public static final class PathTarget implements Part {
    private final VectorDrawable vector;
    private final Drawing source;
    private final Path path;
    private final PathData data;
    private final Ink fill, stroke;
    private float width, start, end, offset;
    private boolean morph, trim = true;
    private PathMeasure measure;
    private Path segment;

    PathTarget(VectorDrawable vector, Drawing d) {
      this.vector = vector;
      source = d;
      path = new Path(d.path);
      data = new PathData(d.data);
      fill = new Ink(d.fill);
      stroke = new Ink(d.stroke);
      width = d.line.width();
      start = d.start;
      end = d.end;
      offset = d.offset;
    }

    public PathData getPathData() { return new PathData(data); }
    public void setPathData(PathData value) {
      // The evaluator reuses its output on the next frame.
      data.setPathData(value);
      morph = true;
      vector.animationChanged();
    }
    public float getTrimPathStart() { return start; }
    public float getTrimPathEnd() { return end; }
    public float getTrimPathOffset() { return offset; }
    private void trimmed() { trim = true; vector.animationChanged(); }
    public void setTrimPathStart(float value) { if (start != value) { start = value; trimmed(); } }
    public void setTrimPathEnd(float value) { if (end != value) { end = value; trimmed(); } }
    public void setTrimPathOffset(float value) { if (offset != value) { offset = value; trimmed(); } }

    public int getFillColor() { return fill.color(vector.getState()); }
    public int getStrokeColor() { return stroke.color(vector.getState()); }
    private void color(Ink ink, int value) {
      if (ink.overridden && ink.color == value) return;
      ink.color = value;
      ink.overridden = true;
      vector.animationChanged();
    }
    public void setFillColor(int value) { color(fill, value); }
    public void setStrokeColor(int value) { color(stroke, value); }
    public float getFillAlpha() { return fill.alpha; }
    public float getStrokeAlpha() { return stroke.alpha; }
    public float getStrokeWidth() { return width; }
    public void setFillAlpha(float value) {
      if (fill.alpha != value) { fill.alpha = value; vector.animationChanged(); }
    }
    public void setStrokeAlpha(float value) {
      if (stroke.alpha != value) { stroke.alpha = value; vector.animationChanged(); }
    }
    public void setStrokeWidth(float value) {
      if (width != value) { width = value; vector.animationChanged(); }
    }

    // Rebuild just the changing contour, once per draw. A trim-only animation
    // keeps its distance table across frames. Paint changes reuse both paths.
    private Path geometry() {
      if (morph) {
        PathParser.createPathFromPathData(path, data);
        if (measure != null) measure.setPath(path, false);
        morph = false;
        trim = true;
      }
      if (source.clip || start == 0 && end == 1) return path;
      if (trim) {
        if (segment == null) segment = new Path();
        else segment.rewind();
        segment.setFillType(path.getFillType());
        if (start != end) {
          if (measure == null) measure = new PathMeasure(path, false);
          VectorPicture.trim(measure, segment, start, end, offset);
        }
        trim = false;
      }
      return segment;
    }

    @Override public void draw(Canvas canvas, Paint paint, int[] state) {
      Path p = geometry();
      if (source.clip) {
        canvas.clipPath(p);
        return;
      }
      if (fill.apply(paint, state)) {
        paint.setStyle(Paint.Style.FILL);
        canvas.drawPath(p, paint);
      }
      if (stroke.apply(paint, state)) {
        source.line.apply(paint);
        paint.setStrokeWidth(width);
        canvas.drawPath(p, paint);
      }
    }
  }
}
