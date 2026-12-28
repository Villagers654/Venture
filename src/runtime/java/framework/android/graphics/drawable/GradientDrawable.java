package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.graphics.*;
import java.util.Arrays;

/** A shape with an optional solid or gradient fill and an independent stroke. */
public class GradientDrawable extends Drawable {
  public static final int RECTANGLE = 0, OVAL = 1, LINE = 2, RING = 3;
  public static final int LINEAR_GRADIENT = 0, RADIAL_GRADIENT = 1, SWEEP_GRADIENT = 2;
  public enum Orientation {
    TOP_BOTTOM(0, 0, 0, 1), TR_BL(1, 0, 0, 1), RIGHT_LEFT(1, 0, 0, 0), BR_TL(1, 1, 0, 0),
    BOTTOM_TOP(0, 1, 0, 0), BL_TR(0, 1, 1, 0), LEFT_RIGHT(0, 0, 1, 0), TL_BR(0, 0, 1, 1);

    final int startX, startY, endX, endY;
    Orientation(int startX, int startY, int endX, int endY) {
      this.startX = startX;
      this.startY = startY;
      this.endX = endX;
      this.endY = endY;
    }
  }

  // Values passed to this object are copied on entry. A constant state can
  // share the arrays because each setter replaces, rather than edits, them.
  private static final class Spec implements Cloneable {
    int shape = RECTANGLE, gradient = LINEAR_GRADIENT, width = -1, height = -1;
    int innerRadius = -1, thickness = -1, strokeWidth = -1;
    float innerRatio = 3, thicknessRatio = 9, centerX = .5f, centerY = .5f;
    float radius = .5f, corner;
    boolean relativeRadius, parentRadius;
    boolean useLevel, levelRing = true, dither;
    Orientation orientation = Orientation.TOP_BOTTOM;
    int[] colors;
    float[] offsets, corners;
    ColorStateList solid, border;
    DashPathEffect dash;
    Rect padding;
    Insets optical = Insets.NONE;

    Spec copy() {
      try {
        return (Spec) super.clone();
      } catch (CloneNotSupportedException impossible) {
        throw new AssertionError(impossible);
      }
    }
  }
  private final Spec spec;
  private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
  private Paint stroke, layer;
  private final RectF area = new RectF();
  private Path path;
  private boolean dirty = true, shaderDirty = true;
  private int alpha = 255, fillColor, strokeColor;
  private ColorFilter filter;

  public GradientDrawable() { this(new Spec()); }
  public GradientDrawable(Orientation orientation, int[] colors) {
    this();
    spec.orientation = orientation;
    setColors(colors);
  }
  private GradientDrawable(Spec spec) {
    this.spec = spec;
    if (spec.strokeWidth >= 0) prepareStroke();
    updateColors(getState());
  }
  @Override public ConstantState getConstantState() {
    Spec saved = spec.copy();
    return snapshot(() -> new GradientDrawable(saved.copy()));
  }
  private void changed() {
    dirty = shaderDirty = true;
    invalidateSelf();
  }
  @Override protected void onBoundsChange(Rect bounds) { dirty = shaderDirty = true; }
  @Override protected boolean onLevelChange(int level) {
    if (spec.useLevel || spec.shape == RING && spec.levelRing) {
      dirty = true;
      shaderDirty |= spec.useLevel;
      invalidateSelf();
    }
    return true;
  }

  public void setSize(int width, int height) {
    if (spec.width == width && spec.height == height) return;
    spec.width = width;
    spec.height = height;
    changed();
  }
  @Override public int getIntrinsicWidth() { return spec.width; }
  @Override public int getIntrinsicHeight() { return spec.height; }
  public void setPadding(int left, int top, int right, int bottom) {
    spec.padding = new Rect(left, top, right, bottom);
    invalidateSelf();
  }
  @Override public boolean getPadding(Rect out) {
    if (spec.padding == null) return super.getPadding(out);
    out.set(spec.padding);
    return true;
  }
  @Override public Insets getOpticalInsets() { return spec.optical; }
  public void setShape(int shape) {
    if (shape == spec.shape) return;
    spec.shape = shape;
    changed();
  }
  public int getShape() { return spec.shape; }
  public void setCornerRadius(float value) {
    spec.corner = Math.max(value, 0);
    spec.corners = null;
    changed();
  }
  public float getCornerRadius() { return spec.corner; }
  public void setCornerRadii(float[] values) {
    if (values != null && values.length < 8) throw new ArrayIndexOutOfBoundsException();
    spec.corners = values == null ? null : values.clone();
    if (values == null) spec.corner = 0;
    changed();
  }
  public float[] getCornerRadii() { return spec.corners == null ? null : spec.corners.clone(); }

  public void setInnerRadius(int pixels) { spec.innerRadius = pixels; changed(); }
  public int getInnerRadius() { return spec.innerRadius; }
  public void setThickness(int pixels) { spec.thickness = pixels; changed(); }
  public int getThickness() { return spec.thickness; }
  public void setInnerRadiusRatio(float ratio) {
    if (ratio <= 0) throw new IllegalArgumentException("Inner radius ratio must be positive");
    spec.innerRatio = ratio;
    changed();
  }
  public float getInnerRadiusRatio() { return spec.innerRatio; }
  public void setThicknessRatio(float ratio) {
    if (ratio <= 0) throw new IllegalArgumentException("Thickness ratio must be positive");
    spec.thicknessRatio = ratio;
    changed();
  }
  public float getThicknessRatio() { return spec.thicknessRatio; }

  public void setGradientType(int value) { spec.gradient = value; changed(); }
  public int getGradientType() { return spec.gradient; }
  public void setGradientCenter(float x, float y) {
    spec.centerX = x;
    spec.centerY = y;
    changed();
  }
  public float getGradientCenterX() { return spec.centerX; }
  public float getGradientCenterY() { return spec.centerY; }
  public void setGradientRadius(float radius) {
    spec.radius = radius;
    spec.relativeRadius = spec.parentRadius = false;
    changed();
  }
  public float getGradientRadius() {
    if (spec.gradient != RADIAL_GRADIENT) return 0;
    float radius = spec.radius;
    if (spec.relativeRadius) {
      float strokeWidth = stroke == null ? 0 : stroke.getStrokeWidth();
      float w = spec.parentRadius || spec.width < 0 ? getBounds().width() - strokeWidth : spec.width;
      float h = spec.parentRadius || spec.height < 0 ? getBounds().height() - strokeWidth : spec.height;
      radius *= Math.max(0, Math.min(w, h));
    }
    return spec.useLevel ? radius * getLevel() / MAX_LEVEL : radius;
  }
  public void setUseLevel(boolean value) {
    if (spec.useLevel == value) return;
    spec.useLevel = value;
    changed();
  }
  public boolean getUseLevel() { return spec.useLevel; }
  public void setOrientation(Orientation value) { spec.orientation = value; changed(); }
  public Orientation getOrientation() { return spec.orientation; }
  public void setColors(int[] colors) { setColors(colors, null); }
  public void setColors(int[] colors, float[] offsets) {
    if (colors != null && offsets != null && offsets.length != colors.length)
      throw new IllegalArgumentException("A position is required for each color");
    spec.colors = colors == null ? null : colors.clone();
    spec.offsets = offsets == null ? null : offsets.clone();
    spec.solid = null;
    updateColors(getState());
    changed();
  }
  public int[] getColors() { return spec.colors == null ? null : spec.colors.clone(); }
  public void setColor(int color) { setColor(ColorStateList.valueOf(color)); }
  public void setColor(ColorStateList colors) {
    spec.solid = colors;
    spec.colors = null;
    spec.offsets = null;
    updateColors(getState());
    changed();
  }
  public ColorStateList getColor() { return spec.solid; }

  public void setStroke(int width, int color) { setStroke(width, ColorStateList.valueOf(color)); }
  public void setStroke(int width, ColorStateList color) { setStroke(width, color, 0, 0); }
  public void setStroke(int width, int color, float dashWidth, float dashGap) {
    setStroke(width, ColorStateList.valueOf(color), dashWidth, dashGap);
  }
  public void setStroke(int width, ColorStateList color, float dashWidth, float dashGap) {
    spec.strokeWidth = width;
    spec.border = color;
    spec.dash = dashWidth > 0 ? new DashPathEffect(new float[]{dashWidth, dashGap}, 0) : null;
    prepareStroke();
    updateColors(getState());
    changed();
  }
  private void prepareStroke() {
    if (spec.strokeWidth < 0) {
      stroke = null;
      return;
    }
    if (stroke == null) {
      stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
      stroke.setStyle(Paint.Style.STROKE);
    }
    stroke.setStrokeWidth(spec.strokeWidth);
    stroke.setPathEffect(spec.dash);
  }
  @Override public void setDither(boolean value) { spec.dither = value; invalidateSelf(); }
  @Override public void setAlpha(int value) {
    int a = Math.clamp(value, 0, 255);
    if (a != alpha) { alpha = a; invalidateSelf(); }
  }
  @Override public int getAlpha() { return alpha; }
  @Override public void setColorFilter(ColorFilter colorFilter) {
    if (filter == colorFilter) return;
    filter = colorFilter;
    invalidateSelf();
  }
  @Override public ColorFilter getColorFilter() { return filter; }
  @Override public boolean isStateful() {
    return super.isStateful() || spec.solid != null && spec.solid.isStateful()
        || spec.border != null && spec.border.isStateful();
  }
  @Override public boolean hasFocusStateSpecified() {
    return super.hasFocusStateSpecified() || spec.solid != null && spec.solid.hasFocusStateSpecified()
        || spec.border != null && spec.border.hasFocusStateSpecified();
  }
  private boolean updateColors(int[] state) {
    int color = spec.solid == null ? 0 : spec.solid.getColorForState(state, spec.solid.getDefaultColor());
    if (spec.colors != null && spec.colors.length > 0)
      color = spec.colors.length == 1 ? spec.colors[0] : Color.BLACK;
    int edge = spec.border == null ? 0 : spec.border.getColorForState(state, spec.border.getDefaultColor());
    if (fillColor == color && strokeColor == edge) return false;
    fillColor = color;
    strokeColor = edge;
    return true;
  }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = super.onStateChange(state) | updateColors(state);
    if (changed) invalidateSelf();
    return changed;
  }

  void inflateShape(DrawableAttrs root) {
    spec.shape = root.option("shape", spec.shape, "rectangle", "oval", "line", "ring");
    if (spec.shape == RING) {
      spec.innerRadius = root.size("innerRadius", spec.innerRadius);
      spec.thickness = root.size("thickness", spec.thickness);
      spec.innerRatio = root.number("innerRadiusRatio", spec.innerRatio);
      spec.thicknessRatio = root.number("thicknessRatio", spec.thicknessRatio);
      spec.levelRing = root.flag("useLevel", spec.levelRing);
    }
    spec.optical = Insets.of(root.size("opticalInsetLeft", 0), root.size("opticalInsetTop", 0),
        root.size("opticalInsetRight", 0), root.size("opticalInsetBottom", 0));
    for (var child : root.node.children) {
      DrawableAttrs a = root.child(child);
      switch (child.name) {
        case "solid" -> setColor(a.colors("color"));
        case "gradient" -> inflateGradient(a);
        case "size" -> setSize(a.size("width", spec.width), a.size("height", spec.height));
        case "stroke" -> setStroke(a.size("width", 0), a.colors("color"),
            a.number("dashWidth", 0), a.number("dashGap", 0));
        case "padding" -> setPadding(a.offset("left", 0), a.offset("top", 0),
            a.offset("right", 0), a.offset("bottom", 0));
        case "corners" -> {
          int radius = a.size("radius", 0);
          setCornerRadius(radius);
          float tl = a.size("topLeftRadius", radius), tr = a.size("topRightRadius", radius);
          float bl = a.size("bottomLeftRadius", radius), br = a.size("bottomRightRadius", radius);
          if (tl != radius || tr != radius || bl != radius || br != radius)
            setCornerRadii(new float[]{tl, tl, tr, tr, br, br, bl, bl});
        }
      }
    }
    changed();
  }
  private void inflateGradient(DrawableAttrs a) {
    spec.gradient = a.option("type", spec.gradient, "linear", "radial", "sweep");
    spec.useLevel = a.flag("useLevel", spec.useLevel);
    spec.centerX = a.number("centerX", spec.centerX);
    spec.centerY = a.number("centerY", spec.centerY);
    int start = a.color("startColor", 0), end = a.color("endColor", 0);
    if (a.has("centerColor")) {
      int middle = a.color("centerColor", 0);
      float position = spec.centerX == .5f ? spec.centerY : spec.centerX;
      setColors(new int[]{start, middle, end}, new float[]{0, position, 1});
    } else {
      setColors(new int[]{start, end});
    }
    spec.orientation = switch (Math.floorMod((int) a.number("angle", 0), 360)) {
      case 0 -> Orientation.LEFT_RIGHT;
      case 45 -> Orientation.BL_TR;
      case 90 -> Orientation.BOTTOM_TOP;
      case 135 -> Orientation.BR_TL;
      case 180 -> Orientation.RIGHT_LEFT;
      case 225 -> Orientation.TR_BL;
      case 270 -> Orientation.TOP_BOTTOM;
      case 315 -> Orientation.TL_BR;
      default -> spec.orientation;
    };
    var radius = a.value("gradientRadius");
    if (radius != null) {
      spec.radius = a.number(radius, spec.radius);
      spec.relativeRadius = DrawableAttrs.fraction(radius);
      spec.parentRadius = DrawableAttrs.parentFraction(radius);
    }
  }

  private Shader shader() {
    int[] colors = spec.colors;
    if (colors == null || colors.length < 2) return null;
    float level = spec.useLevel ? getLevel() / (float) MAX_LEVEL : 1;
    float cx = area.left + area.width() * spec.centerX, cy = area.top + area.height() * spec.centerY;
    if (spec.gradient == RADIAL_GRADIENT) {
      return new RadialGradient(cx, cy, Math.max(.001f, getGradientRadius()), colors,
          spec.offsets, Shader.TileMode.CLAMP);
    }
    if (spec.gradient == SWEEP_GRADIENT) {
      if (!spec.useLevel) return new SweepGradient(cx, cy, colors, spec.offsets);
      int n = colors.length;
      int[] extended = Arrays.copyOf(colors, n + 1);
      extended[n] = colors[n - 1];
      float[] stops = new float[n + 1];
      for (int i = 0; i < n; ++i) stops[i] = i * level / (n - 1);
      stops[n] = 1;
      return new SweepGradient(cx, cy, extended, stops);
    }
    Orientation o = spec.orientation;
    float x0 = o.startX == 0 ? area.left : area.right;
    float y0 = o.startY == 0 ? area.top : area.bottom;
    float x1 = o.startX == o.endX ? x0 : level * (o.endX == 0 ? area.left : area.right);
    float y1 = o.startY == o.endY ? y0 : level * (o.endY == 0 ? area.top : area.bottom);
    return new LinearGradient(x0, y0, x1, y1, colors, spec.offsets, Shader.TileMode.CLAMP);
  }

  private void buildRing() {
    float cx = area.centerX(), cy = area.centerY();
    float inner = spec.innerRadius >= 0 ? spec.innerRadius : area.width() / spec.innerRatio;
    float outer = inner + (spec.thickness >= 0 ? spec.thickness : area.width() / spec.thicknessRatio);
    float angle = spec.levelRing ? getLevel() * 360f / MAX_LEVEL : 360;
    if (outer <= inner || angle == 0) return;
    path.setFillType(Path.FillType.EVEN_ODD);
    if (Math.abs(angle) >= 360) {
      path.addCircle(cx, cy, outer, Path.Direction.CW);
      path.addCircle(cx, cy, inner, Path.Direction.CCW);
    } else {
      path.moveTo(cx + inner, cy);
      path.lineTo(cx + outer, cy);
      path.arcTo(cx - outer, cy - outer, cx + outer, cy + outer, 0, angle, false);
      if (inner != 0)
        path.arcTo(cx - inner, cy - inner, cx + inner, cy + inner, angle, -angle, false);
      path.close();
    }
  }

  private void prepareGeometry() {
    if (!dirty) return;
    area.set(getBounds());
    if (stroke != null) {
      float inset = stroke.getStrokeWidth() * .5f;
      area.inset(inset, inset);
    }
    if (area.isEmpty()) return;
    if (shaderDirty) {
      fill.setShader(shader());
      shaderDirty = false;
    }
    if (spec.shape == RING || spec.shape == RECTANGLE && spec.corners != null) {
      if (path == null) path = new Path();
      else path.rewind();
      if (spec.shape == RING) buildRing();
      else path.addRoundRect(area, spec.corners, Path.Direction.CW);
    }
    dirty = false;
  }

  private void paintShape(Canvas canvas, Paint paint) {
    switch (spec.shape) {
      case RECTANGLE -> {
        if (spec.corners != null) canvas.drawPath(path, paint);
        else if (spec.corner > 0) canvas.drawRoundRect(area, spec.corner, spec.corner, paint);
        else canvas.drawRect(area, paint);
      }
      case LINE -> canvas.drawLine(area.left, area.centerY(), area.right, area.centerY(), paint);
      case OVAL -> canvas.drawOval(area, paint);
      case RING -> { if (!path.isEmpty()) canvas.drawPath(path, paint); }
    }
  }
  private void preparePaint(Paint paint, int color, ColorFilter colorFilter, int opacity) {
    int a = (color >>> 24) * (opacity + (opacity >> 7)) >> 8;
    paint.setColor((color & 0xffffff) | a << 24);
    paint.setColorFilter(colorFilter);
    paint.setDither(spec.dither);
  }
  @Override public void draw(Canvas canvas) {
    prepareGeometry();
    if (area.isEmpty() || alpha == 0) return;
    ColorFilter effect = filter != null ? filter : tintFilter();
    boolean inside = spec.shape != LINE && ((fillColor >>> 24) != 0 || effect != null && spec.solid != null);
    boolean edge = stroke != null && stroke.getStrokeWidth() > 0 && (strokeColor >>> 24) != 0;
    int save = 0;
    // Apply group opacity after the stroke covers the fill. Modulating both
    // separately would leave a darker band along their shared edge.
    if (inside && edge && (alpha < 255 || effect != null && strokeColor >>> 24 < 255)) {
      if (layer == null) layer = new Paint();
      layer.setColorFilter(effect);
      layer.setAlpha(alpha);
      Rect bounds = getBounds();
      save = canvas.saveLayer(bounds.left, bounds.top, bounds.right, bounds.bottom, layer);
    }
    try {
      if (inside) {
        preparePaint(fill, fillColor, save == 0 ? effect : null, save == 0 ? alpha : 255);
        paintShape(canvas, fill);
      }
      if (edge) {
        preparePaint(stroke, strokeColor, save == 0 ? effect : null, save == 0 ? alpha : 255);
        paintShape(canvas, stroke);
      }
    } finally {
      if (save != 0) canvas.restoreToCount(save);
    }
  }
  private boolean opaqueFill() {
    if (fillColor >>> 24 != 255) return false;
    if (spec.colors != null) for (int color : spec.colors) if (color >>> 24 != 255) return false;
    return true;
  }
  @Override public int getOpacity() {
    boolean opaque = alpha == 255 && spec.shape == RECTANGLE && spec.corner == 0 && spec.corners == null
        && opaqueFill() && (stroke == null || strokeColor >>> 24 == 255)
        && filter == null && tintFilter() == null;
    return opaque ? PixelFormat.OPAQUE : PixelFormat.TRANSLUCENT;
  }
  @Override public void getOutline(Outline out) {
    Rect b = getBounds();
    if (b.isEmpty()) { out.setEmpty(); return; }
    switch (spec.shape) {
      case RECTANGLE -> {
        if (spec.corners != null) {
          prepareGeometry();
          if (area.isEmpty()) { out.setEmpty(); return; }
          out.setPath(path);
        } else out.setRoundRect(b, Math.min(spec.corner, Math.min(b.width(), b.height()) * .5f));
      }
      case OVAL -> out.setOval(b);
      case LINE -> {
        float half = Math.max(.0001f, spec.strokeWidth * .5f);
        int center = (b.top + b.bottom) >> 1;
        out.setRect(b.left, (int) Math.floor(center - half), b.right, (int) Math.ceil(center + half));
      }
      default -> { out.setEmpty(); return; }
    }
    out.setAlpha(opaqueFill() && (spec.strokeWidth <= 0 || strokeColor >>> 24 == 255) ? alpha / 255f : 0);
  }
}
