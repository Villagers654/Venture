package android.widget;

import android.R;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;
import android.graphics.drawable.*;
import android.graphics.drawable.shapes.OvalShape;
import android.graphics.drawable.shapes.Shape;
import android.view.Gravity;

/** Fallback artwork for themes without progress resources and bitmap tiling for app artwork. */
final class ProgressDrawables {
  private ProgressDrawables() {}
  private static final int ACCENT = 0xff008577, MUTED = 0xff80cbc4, TRACK = 0xffcfd8dc;

  private static LayerDrawable layers(Drawable track, Drawable secondary, Drawable progress) {
    LayerDrawable d = new LayerDrawable(new Drawable[]{track, clip(secondary), clip(progress)});
    d.setId(0, R.id.background);
    d.setId(1, R.id.secondaryProgress);
    d.setId(2, R.id.progress);
    d.setPaddingMode(LayerDrawable.PADDING_MODE_STACK);
    return d;
  }
  private static ClipDrawable clip(Drawable d) {
    return new ClipDrawable(d, Gravity.LEFT, ClipDrawable.HORIZONTAL);
  }
  static Drawable track(int height) {
    LayerDrawable d = layers(new ColorDrawable(TRACK), new ColorDrawable(MUTED), new ColorDrawable(ACCENT));
    for (int i = 0; i < 3; ++i) {
      d.setLayerHeight(i, height);
      d.setLayerGravity(i, Gravity.FILL_HORIZONTAL | Gravity.CENTER_VERTICAL);
    }
    return d;
  }
  // The plain, opaque track has no overlap to blend. Paint each visible
  // span once, using the same level rounding as ClipDrawable.
  static void drawTrack(Canvas canvas, Paint paint, int x, int y, int width, int height,
      int primary, int secondary, boolean mirror) {
    if (width <= 0) return;
    int filled = width - (int) ((long) width * (10000 - primary) / 10000);
    int buffered = Math.max(filled, width - (int) ((long) width * (10000 - secondary) / 10000));
    if (mirror) {
      if (width > buffered) span(canvas, paint, TRACK, x, x + width - buffered, y, height);
      if (buffered > filled) span(canvas, paint, MUTED, x + width - buffered, x + width - filled, y, height);
      if (filled > 0) span(canvas, paint, ACCENT, x + width - filled, x + width, y, height);
    } else {
      if (filled > 0) span(canvas, paint, ACCENT, x, x + filled, y, height);
      if (buffered > filled) span(canvas, paint, MUTED, x + filled, x + buffered, y, height);
      if (width > buffered) span(canvas, paint, TRACK, x + buffered, x + width, y, height);
    }
  }
  private static void span(Canvas canvas, Paint paint, int color, int left, int right, int y, int height) {
    paint.setColor(color);
    canvas.drawRect(left, y, right, y + height, paint);
  }
  private static ShapeDrawable shape(Shape shape, int size, int color) {
    ShapeDrawable result = new ShapeDrawable(shape);
    result.getPaint().setColor(color);
    result.setIntrinsicWidth(size);
    result.setIntrinsicHeight(size);
    return result;
  }
  static Drawable thumb(int size) { return shape(new OvalShape(), size, ACCENT); }
  static Drawable ring(int size) {
    ShapeDrawable stroke = shape(new Shape() {
      @Override public void draw(Canvas c, Paint p) {
        float diameter = Math.min(getWidth(), getHeight());
        if (diameter <= 0) return;
        float radius = diameter * .4f;
        float cx = getWidth() * .5f, cy = getHeight() * .5f;
        p.setStrokeWidth(Math.max(1f, diameter * .1f));
        c.drawArc(cx - radius, cy - radius, cx + radius, cy + radius, -90, 260, false, p);
      }
    }, size, ACCENT);
    stroke.getPaint().setStrokeCap(Paint.Cap.ROUND);
    stroke.getPaint().setStyle(Paint.Style.STROKE);
    RotateDrawable ring = new RotateDrawable();
    ring.setDrawable(stroke);
    return ring;
  }
  static Drawable stars(int count, int size) {
    return layers(stars(count, size, TRACK), stars(count, size, MUTED), stars(count, size, ACCENT));
  }
  private static Drawable stars(int count, int size, int color) {
    ShapeDrawable d = shape(new StarStrip(count), size, color);
    d.setIntrinsicWidth((int) Math.min(Integer.MAX_VALUE, (long) size * count));
    return d;
  }
  private static final class StarStrip extends Shape {
    private final int count;
    private Path outline;
    StarStrip(int count) { this.count = count; }
    @Override protected void onResize(float w, float h) {
      outline = new Path();
      if (w <= 0 || h <= 0) return;
      int visible = Math.min(count, (int) Math.ceil(w));
      float step = w / visible;
      float outer = .46f * Math.min(step, h);
      for (int i = 0; i < visible; ++i) {
        for (int point = 0; point < 10; ++point) {
          double angle = Math.PI * (.2 * point - .5);
          float radius = point % 2 == 0 ? outer : outer * .46f;
          float x = (i + .5f) * step + (float) Math.cos(angle) * radius;
          float y = h * .5f + (float) Math.sin(angle) * radius;
          if (point == 0) outline.moveTo(x, y);
          else outline.lineTo(x, y);
        }
        outline.close();
      }
    }
    @Override public void draw(Canvas canvas, Paint paint) {
      if (outline != null) canvas.drawPath(outline, paint);
    }
  }

  static int sampleWidth(Drawable d) {
    if (d instanceof BitmapDrawable bitmap) return bitmap.getIntrinsicWidth();
    if (d instanceof LayerDrawable layers) {
      for (int i = 0; i < layers.getNumberOfLayers(); ++i) {
        int width = sampleWidth(layers.getDrawable(i));
        if (width > 0) return width;
      }
    }
    if (d instanceof StateListDrawable states) {
      for (int i = 0; i < states.getStateCount(); ++i) {
        int width = sampleWidth(states.getStateDrawable(i));
        if (width > 0) return width;
      }
    }
    return 0;
  }

  static Drawable tiledFrames(Drawable d) {
    if (!(d instanceof AnimationDrawable animation)) return d;
    AnimationDrawable result = new AnimationDrawable();
    result.setOneShot(animation.isOneShot());
    for (int i = 0; i < animation.getNumberOfFrames(); ++i) {
      Drawable frame = tiled(animation.getFrame(i), true);
      frame.setLevel(10000);
      result.addFrame(frame, animation.getDuration(i));
    }
    result.setLevel(10000);
    return result;
  }

  static Drawable tiled(Drawable d, boolean clip) {
    if (d instanceof BitmapDrawable bitmap) {
      BitmapDrawable tile = (BitmapDrawable) bitmap.getConstantState().newDrawable();
      tile.setTileModeXY(Shader.TileMode.REPEAT, Shader.TileMode.CLAMP);
      return clip ? clip(tile) : tile;
    }
    if (d instanceof LayerDrawable layers) {
      Drawable[] children = new Drawable[layers.getNumberOfLayers()];
      for (int i = 0; i < children.length; ++i) {
        int id = layers.getId(i);
        children[i] = tiled(layers.getDrawable(i), id == R.id.progress || id == R.id.secondaryProgress);
      }
      LayerDrawable result = new LayerDrawable(children);
      result.setPaddingMode(layers.getPaddingMode());
      for (int i = 0; i < children.length; ++i) {
        result.setId(i, layers.getId(i));
        result.setLayerSize(i, layers.getLayerWidth(i), layers.getLayerHeight(i));
        result.setLayerGravity(i, layers.getLayerGravity(i));
        result.setLayerInset(i, layers.getLayerInsetLeft(i), layers.getLayerInsetTop(i),
            layers.getLayerInsetRight(i), layers.getLayerInsetBottom(i));
        result.setLayerInsetStart(i, layers.getLayerInsetStart(i));
        result.setLayerInsetEnd(i, layers.getLayerInsetEnd(i));
      }
      return result;
    }
    if (d instanceof StateListDrawable selector) {
      StateListDrawable result = new StateListDrawable();
      for (int i = 0; i < selector.getStateCount(); ++i)
        result.addState(selector.getStateSet(i), tiled(selector.getStateDrawable(i), clip));
      return result;
    }
    if (d == null) return null;
    Drawable.ConstantState state = d.getConstantState();
    if (state == null) return d;
    Drawable copy = state.newDrawable();
    // A subclass can inherit the constant state of a plain platform drawable.
    return copy.getClass() == d.getClass() ? copy : d;
  }
}
