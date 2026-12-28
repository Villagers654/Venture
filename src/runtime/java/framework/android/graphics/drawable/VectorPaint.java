package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.graphics.*;
import android.util.TypedValue;
import com.venture.runtime.BinaryResources;
import com.venture.runtime.BinaryResources.Node;
import java.io.IOException;
import org.xmlpull.v1.XmlPullParserException;

/** Fill and stroke sources including aapt inline complex colors. */
record VectorPaint(int color, ColorStateList colors, Shader shader, float alpha, boolean themed) {
  boolean apply(Paint paint, int[] state) {
    int argb = colors == null ? color : colors.getColorForState(state, color);
    return apply(paint, argb, shader, alpha);
  }

  static boolean apply(Paint paint, int argb, Shader shader, float alpha) {
    int opacity = Math.clamp((int) ((argb >>> 24) * alpha), 0, 255);
    if (opacity == 0) return false;
    paint.setShader(shader);
    paint.setColor(opacity << 24 | (argb & 0xffffff));
    return true;
  }

  static VectorPaint read(DrawableAttrs a, String name, String alphaName) {
    DrawableAttrs complex = null;
    for (Node child : a.node.children) {
      if (!child.name.equals("attr") || child.children.isEmpty()) continue;
      String key = child.text("name", "");
      if (key.equals(name) || key.equals("android:" + name)) {
        complex = a.child(child.children.get(0));
        break;
      }
    }
    float alpha = a.number(alphaName, 1);
    if (complex == null) {
      var source = a.reference(name);
      if (source == null || source.type() == TypedValue.TYPE_NULL) return null;
      if (source.type() != TypedValue.TYPE_REFERENCE) {
        int color = source.type() == TypedValue.TYPE_STRING
            ? DrawableAttrs.parseColor(source.text()) : source.data();
        return new VectorPaint(color, null, null, alpha, false);
      }
      int id = source.data();
      if (id == 0) return null;
      TypedValue value = new TypedValue();
      a.resources.getValue(id, value, true);
      if (value.type != TypedValue.TYPE_STRING) {
        return new VectorPaint(a.resources.getColor(id, a.theme), null, null, alpha, false);
      }
      try (var input = a.resources.getXml(id)) {
        input.nextTag();
        complex = a.child(BinaryResources.readElement(input));
      } catch (XmlPullParserException | IOException e) {
        throw new IllegalArgumentException("Invalid vector color", e);
      }
    }
    boolean themed = complex.themed();
    if (complex.node.name.equals("selector")) {
      ColorStateList colors = DrawableInflater.colors(complex);
      return new VectorPaint(colors.getDefaultColor(), colors, null, alpha, themed);
    }
    if (!complex.node.name.equals("gradient"))
      throw new IllegalArgumentException("Unsupported vector color " + complex.node.name);
    return new VectorPaint(Color.BLACK, null, gradient(complex), alpha, themed);
  }

  private static Shader gradient(DrawableAttrs a) {
    int count = 0;
    for (Node node : a.node.children) if (node.name.equals("item")) ++count;
    int[] colors;
    float[] offsets = null;
    if (count == 0) {
      int first = a.color("startColor", 0), last = a.color("endColor", 0);
      colors = a.has("centerColor") ? new int[]{first, a.color("centerColor", 0), last}
          : new int[]{first, last};
    } else {
      colors = new int[count];
      offsets = new float[count];
      int i = 0;
      for (Node node : a.node.children) {
        if (!node.name.equals("item")) continue;
        DrawableAttrs stop = a.child(node);
        if (!stop.has("color") || !stop.has("offset"))
          throw new IllegalArgumentException("Gradient stop requires color and offset");
        colors[i] = stop.color("color", 0);
        offsets[i++] = stop.number("offset", 0);
      }
    }
    float x = a.number("centerX", 0), y = a.number("centerY", 0);
    Shader.TileMode tile = DrawableInflater.tile(a, "tileMode", Shader.TileMode.CLAMP);
    if (tile == null) tile = Shader.TileMode.CLAMP;
    return switch (a.option("type", 0, "linear", "radial", "sweep")) {
      case 1 -> new RadialGradient(x, y, a.number("gradientRadius", 0), colors, offsets, tile);
      case 2 -> new SweepGradient(x, y, colors, offsets);
      default -> new LinearGradient(a.number("startX", 0), a.number("startY", 0),
          a.number("endX", 0), a.number("endY", 0), colors, offsets, tile);
    };
  }
}
