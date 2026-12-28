package android.widget;

import android.content.res.ColorStateList;
import android.content.res.TypedArray;
import android.graphics.BlendMode;
import android.graphics.PorterDuff;
import android.graphics.drawable.Drawable;

/** An explicit null clears a drawable's tint. An omitted attribute leaves it alone. */
final class DrawableTint {
  static final DrawableTint NONE = new DrawableTint(null, false, null, false);
  private final boolean hasList, hasMode;
  final ColorStateList list;
  final BlendMode mode;

  private DrawableTint(ColorStateList list, boolean hasList, BlendMode mode, boolean hasMode) {
    this.list = list;
    this.hasList = hasList;
    this.mode = mode;
    this.hasMode = hasMode;
  }
  static DrawableTint read(TypedArray attrs, int color, int blend) {
    DrawableTint tint = NONE;
    if (attrs.hasValue(color)) tint = tint.withList(attrs.getColorStateList(color));
    if (attrs.hasValue(blend)) {
      tint = tint.withMode(switch (attrs.getInt(blend, -1)) {
        case 3 -> BlendMode.SRC_OVER;
        case 5 -> BlendMode.SRC_IN;
        case 9 -> BlendMode.SRC_ATOP;
        case 14 -> BlendMode.MODULATE;
        case 15 -> BlendMode.SCREEN;
        case 16 -> BlendMode.PLUS;
        default -> null;
      });
    }
    return tint;
  }
  DrawableTint withList(ColorStateList value) { return new DrawableTint(value, true, mode, hasMode); }
  DrawableTint withMode(BlendMode value) { return new DrawableTint(list, hasList, value, true); }
  DrawableTint withLegacy(PorterDuff.Mode value) {
    return withMode(value == null ? null : switch (value) {
      case MULTIPLY -> BlendMode.MODULATE;
      case ADD -> BlendMode.PLUS;
      default -> BlendMode.valueOf(value.name());
    });
  }
  PorterDuff.Mode legacy() {
    if (mode == null) return null;
    return switch (mode) {
      case PLUS -> PorterDuff.Mode.ADD;
      case MODULATE -> PorterDuff.Mode.MULTIPLY;
      case CLEAR, SRC, DST, SRC_OVER, DST_OVER, SRC_IN, DST_IN, SRC_OUT, DST_OUT, SRC_ATOP,
           DST_ATOP, XOR, SCREEN, OVERLAY, DARKEN, LIGHTEN -> PorterDuff.Mode.valueOf(mode.name());
      default -> null;
    };
  }
  void apply(Drawable d, android.view.View owner) {
    if (this == NONE || d == null) return;
    d.mutate();
    if (hasList) d.setTintList(list);
    if (hasMode) d.setTintBlendMode(mode);
    if (d.isStateful()) d.setState(owner.getDrawableState());
  }
}
