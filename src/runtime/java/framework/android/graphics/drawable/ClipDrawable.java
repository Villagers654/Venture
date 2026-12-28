package android.graphics.drawable;

import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.view.Gravity;

public class ClipDrawable extends DrawableWrapper {
  public static final int HORIZONTAL = 1, VERTICAL = 2;
  private int gravity, orientation;
  private final Rect clip = new Rect();

  public ClipDrawable(Drawable drawable, int gravity, int orientation) {
    super(drawable);
    this.gravity = gravity;
    this.orientation = orientation;
  }
  void inflateClip(DrawableAttrs a) {
    gravity = a.gravity("gravity", gravity);
    var v = a.value("clipOrientation");
    if (v != null && v.type() == android.util.TypedValue.TYPE_STRING && v.text().contains("|"))
      orientation = HORIZONTAL | VERTICAL;
    else orientation = a.option("clipOrientation", orientation, null, "horizontal", "vertical");
  }
  @Override protected boolean onLevelChange(int level) {
    super.onLevelChange(level);
    invalidateSelf();
    return true;
  }
  @Override public void draw(Canvas canvas) {
    Drawable child = getDrawable();
    if (child == null || child.getLevel() == 0) return;
    Rect box = getBounds();
    int w = box.width(), h = box.height();
    // Android rounds the hidden part down, so the first pixel appears
    // as soon as the progress becomes positive.
    long remaining = MAX_LEVEL - (long) getLevel();
    if ((orientation & HORIZONTAL) != 0) w -= (int) (w * remaining / MAX_LEVEL);
    if ((orientation & VERTICAL) != 0) h -= (int) (h * remaining / MAX_LEVEL);
    if (w <= 0 || h <= 0) return;
    Gravity.apply(gravity, w, h, box, clip, getLayoutDirection());
    // Plain progress tracks commonly fill one aligned rectangle. Draw
    // the visible part directly without allocating a saved clip or
    // changing the child's bounds. Subclasses still get their own draw.
    if (child.getClass() == ColorDrawable.class && canvas.ventureIsPixelAligned()
        && child.getBounds().equals(box) && getLevel() <= MAX_LEVEL) {
      ((ColorDrawable) child).drawColor(canvas, clip);
      return;
    }
    int save = canvas.save();
    try {
      if (canvas.clipRect(clip)) child.draw(canvas);
    } finally {
      canvas.restoreToCount(save);
    }
  }
  @Override public int getOpacity() {
    int opacity = super.getOpacity();
    if (opacity == PixelFormat.TRANSPARENT || getDrawable().getLevel() == 0) return PixelFormat.TRANSPARENT;
    return getLevel() < MAX_LEVEL ? PixelFormat.TRANSLUCENT : opacity;
  }
  @Override public ConstantState getConstantState() {
    ConstantState child = getDrawable() == null ? null : getDrawable().getConstantState();
    int g = gravity, o = orientation;
    return child == null ? null : snapshot(() -> new ClipDrawable(child.newDrawable(), g, o));
  }
}
