package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.Color;
import android.util.TypedValue;
import android.view.Gravity;
import com.venture.runtime.BinaryResources.Node;
import com.venture.runtime.BinaryResources.Value;
import static android.util.TypedValue.*;

/** Typed attributes shared by drawable tags, including children of a shape. */
final class DrawableAttrs {
  final Resources resources;
  final Resources.Theme theme;
  final Node node;

  DrawableAttrs(Resources resources, Resources.Theme theme, Node node) {
    this.resources = resources;
    this.theme = theme;
    this.node = node;
  }
  DrawableAttrs child(Node child) { return new DrawableAttrs(resources, theme, child); }
  boolean has(String name) { return node.attributes.containsKey(name); }

  private static boolean themed(Node node) {
    for (var attr : node.orderedAttributes) {
      Value v = attr.value();
      if (v.type() == TYPE_ATTRIBUTE || v.type() == TYPE_STRING && v.text().startsWith("?")) return true;
    }
    return false;
  }
  boolean themed() {
    if (themed(node)) return true;
    for (Node child : node.children) if (themed(child)) return true;
    return false;
  }

  private static Value copy(TypedValue value) {
    return new Value(value.type, value.data, value.string == null ? null : value.string.toString());
  }
  private int identifier(String name, String type) {
    if (name.equals("null")) return 0;
    if (name.startsWith("+")) name = name.substring(1);
    if (!name.isEmpty() && Character.isDigit(name.charAt(0))) {
      try { return (int) (name.startsWith("0x") ? Long.parseLong(name.substring(2), 16) : Long.parseLong(name)); }
      catch (NumberFormatException ignored) {}
    }
    return resources.getIdentifier(name, type, null);
  }
  // Keep references intact where the caller needs the resource ID itself,
  // especially for layer IDs, nested drawables and stateful colors.
  Value reference(String name) {
    Value v = node.attributes.get(name);
    if (v == null) return null;
    if (v.type() == TYPE_STRING) {
      String s = v.text();
      if (s.startsWith("@")) return new Value(TYPE_REFERENCE, identifier(s.substring(1), null), null);
      if (s.startsWith("?")) v = new Value(TYPE_ATTRIBUTE, identifier(s.substring(1), "attr"), null);
    }
    if (v.type() != TYPE_ATTRIBUTE) return v;
    TypedValue t = new TypedValue();
    return theme != null && theme.resolveAttribute(v.data(), t, false) ? copy(t) : null;
  }
  Value value(String name) {
    Value v = reference(name);
    if (v == null || v.type() != TYPE_REFERENCE) return v;
    if (v.data() == 0) return null;
    TypedValue t = new TypedValue();
    resources.getValue(v.data(), t, true);
    return copy(t);
  }
  int id(String name, int fallback) {
    Value v = reference(name);
    return v != null && v.type() == TYPE_REFERENCE ? v.data() : fallback;
  }
  static int integer(Value v, int fallback) {
    if (v == null) return fallback;
    if (v.type() == TYPE_FLOAT) return (int) Float.intBitsToFloat(v.data());
    if (v.type() != TYPE_STRING) return v.data();
    try { return v.text().startsWith("0x") ? (int) Long.parseLong(v.text().substring(2), 16) : Integer.parseInt(v.text()); }
    catch (NumberFormatException ignored) { return fallback; }
  }
  int integer(String name, int fallback) { return integer(value(name), fallback); }
  int option(String name, int fallback, String... names) {
    Value v = value(name);
    if (v != null && v.type() == TYPE_STRING)
      for (int i = 0; i < names.length; ++i) if (v.text().equals(names[i])) return i;
    return integer(v, fallback);
  }
  boolean flag(String name, boolean fallback) {
    Value v = value(name);
    if (v != null && v.type() == TYPE_STRING) {
      if (v.text().equalsIgnoreCase("true")) return true;
      if (v.text().equalsIgnoreCase("false")) return false;
    }
    return integer(v, fallback ? 1 : 0) != 0;
  }

  static boolean fraction(Value v) {
    return v != null && (v.type() == TYPE_FRACTION || v.type() == TYPE_STRING
        && (v.text().endsWith("%") || v.text().endsWith("%p")));
  }
  static boolean parentFraction(Value v) {
    return v.type() == TYPE_FRACTION ? (v.data() & 15) == COMPLEX_UNIT_FRACTION_PARENT
        : v.type() == TYPE_STRING && v.text().endsWith("%p");
  }
  float number(String name, float fallback) { return number(value(name), fallback); }
  float number(Value v, float fallback) {
    if (v == null) return fallback;
    return switch (v.type()) {
      case TYPE_FLOAT -> Float.intBitsToFloat(v.data());
      case TYPE_DIMENSION -> complexToDimension(v.data(), resources.getDisplayMetrics());
      case TYPE_FRACTION -> complexToFloat(v.data());
      case TYPE_STRING -> dimension(v.text(), fallback);
      default -> v.data();
    };
  }
  private float dimension(String s, float fallback) {
    try {
      int percent = s.indexOf('%');
      if (percent > 0) return Float.parseFloat(s.substring(0, percent)) / 100;
      int suffix = s.length() - 2;
      int unit = suffix < 1 ? -1 : switch (s.substring(suffix)) {
        case "px" -> COMPLEX_UNIT_PX;
        case "dp" -> COMPLEX_UNIT_DIP;
        case "sp" -> COMPLEX_UNIT_SP;
        case "pt" -> COMPLEX_UNIT_PT;
        case "in" -> COMPLEX_UNIT_IN;
        case "mm" -> COMPLEX_UNIT_MM;
        default -> -1;
      };
      if (unit < 0 && s.endsWith("dip")) {
        unit = COMPLEX_UNIT_DIP;
        --suffix;
      }
      if (unit < 0) return Float.parseFloat(s);
      return applyDimension(unit, Float.parseFloat(s.substring(0, suffix)), resources.getDisplayMetrics());
    } catch (NumberFormatException ignored) {
      return fallback;
    }
  }
  int size(String name, int fallback) {
    Value v = value(name);
    if (v == null) return fallback;
    if (v.type() == TYPE_DIMENSION)
      return complexToDimensionPixelSize(v.data(), resources.getDisplayMetrics());
    float f = number(v, fallback);
    int rounded = (int) (f < 0 ? f - .5f : f + .5f);
    return rounded != 0 || f == 0 ? rounded : f > 0 ? 1 : -1;
  }
  int offset(String name, int fallback) { return (int) number(name, fallback); }

  static int parseColor(String text) {
    String s = text.trim();
    if (s.startsWith("#") && (s.length() == 4 || s.length() == 5)) {
      int result = s.length() == 4 ? 255 : 0;
      for (int i = 1; i < s.length(); ++i) {
        int component = Character.digit(s.charAt(i), 16);
        if (component < 0) throw new IllegalArgumentException("Invalid color " + text);
        result = (result << 8) | component * 17;
      }
      return result;
    }
    return Color.parseColor(s);
  }
  ColorStateList colors(String name) {
    Value v = reference(name);
    if (v == null || v.type() == TYPE_NULL) return null;
    if (v.type() == TYPE_REFERENCE)
      return v.data() == 0 ? null : resources.getColorStateList(v.data(), theme);
    return ColorStateList.valueOf(v.type() == TYPE_STRING ? parseColor(v.text()) : v.data());
  }
  int color(String name, int fallback) {
    ColorStateList c = colors(name);
    return c == null ? fallback : c.getDefaultColor();
  }
  int gravity(String name, int fallback) {
    Value v = value(name);
    if (v == null) return fallback;
    if (v.type() != TYPE_STRING) return v.data();
    int gravity = 0;
    for (String part : v.text().split("\\|")) {
      gravity |= switch (part.trim()) {
        case "left" -> Gravity.LEFT;
        case "right" -> Gravity.RIGHT;
        case "top" -> Gravity.TOP;
        case "bottom" -> Gravity.BOTTOM;
        case "start" -> Gravity.START;
        case "end" -> Gravity.END;
        case "center" -> Gravity.CENTER;
        case "center_horizontal" -> Gravity.CENTER_HORIZONTAL;
        case "center_vertical" -> Gravity.CENTER_VERTICAL;
        case "fill" -> Gravity.FILL;
        case "fill_horizontal" -> Gravity.FILL_HORIZONTAL;
        case "fill_vertical" -> Gravity.FILL_VERTICAL;
        case "clip_horizontal" -> Gravity.CLIP_HORIZONTAL;
        case "clip_vertical" -> Gravity.CLIP_VERTICAL;
        default -> integer(v, fallback);
      };
    }
    return gravity;
  }
  int[] states() {
    int[] spec = new int[node.orderedAttributes.size()];
    int count = 0;
    for (var a : node.orderedAttributes) {
      if (a.name().equals("drawable") || a.name().equals("id") || a.name().equals("color")
          || a.name().equals("alpha") || a.name().equals("lStar")) continue;
      int id = a.resourceId();
      if (id == 0 && a.name().startsWith("state_"))
        id = resources.getIdentifier(a.name(), "attr", "android");
      if (id != 0) spec[count++] = flag(a.name(), false) ? id : -id;
    }
    return java.util.Arrays.copyOf(spec, count);
  }
}
