package android.graphics.drawable;

import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.BlendMode;
import android.graphics.Shader.TileMode;
import android.util.AttributeSet;
import android.util.TypedValue;
import android.view.Gravity;
import com.venture.runtime.BinaryResources;
import com.venture.runtime.BinaryResources.Node;
import java.io.IOException;
import java.util.function.IntFunction;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** One inflater per resource tree. All nested references keep the selected theme. */
public final class DrawableInflater {
  private final Resources resources;
  private final IntFunction<Drawable> resolve;

  public DrawableInflater(Resources resources, ClassLoader loader) {
    this(resources, (IntFunction<Drawable>) null);
  }
  private DrawableInflater(Resources resources, IntFunction<Drawable> resolve) {
    this.resources = resources;
    this.resolve = resolve;
  }
  public static Drawable loadDrawable(Context context, int id) {
    return context.getResources().getDrawable(id, context.getTheme());
  }
  public static Drawable loadDrawable(Resources resources, Resources.Theme theme, int id) {
    return resources.getDrawable(id, theme);
  }
  public static Drawable inflateCompiled(Resources resources, Resources.Theme theme, Node root,
                                          IntFunction<Drawable> resolve) {
    return new DrawableInflater(resources, resolve).inflate(new DrawableAttrs(resources, theme, root));
  }
  // Retain the private resource XML, never an instance's editable definition.
  public static Drawable.ConstantState snapshotCompiled(Drawable drawable, Node root) {
    return drawable instanceof VectorDrawable vector ? vector.snapshotVector(root) : drawable.getConstantState();
  }
  public Drawable inflateFromXml(String name, XmlPullParser parser, AttributeSet attrs, Resources.Theme theme)
      throws XmlPullParserException, IOException {
    var node = BinaryResources.readElement(parser);
    try {
      return inflate(new DrawableAttrs(resources, theme, node));
    } catch (IllegalArgumentException e) {
      throw new XmlPullParserException("Invalid <" + name + "> drawable", parser, e);
    }
  }
  private Drawable inflate(DrawableAttrs a) {
    Drawable d = switch (a.node.name) {
      case "shape" -> new GradientDrawable();
      case "color" -> new ColorDrawable();
      case "bitmap" -> new BitmapDrawable(resources);
      case "nine-patch" -> new NinePatchDrawable();
      case "ripple" -> new RippleDrawable(ColorStateList.valueOf(0), null, null);
      case "layer-list" -> new LayerDrawable(new Drawable[0]);
      case "transition" -> new TransitionDrawable(new Drawable[0]);
      case "animated-selector" -> new AnimatedStateListDrawable();
      case "selector" -> colorSelector(a.node) ? new ColorStateListDrawable() : new StateListDrawable();
      case "level-list" -> new LevelListDrawable();
      case "com.android.internal.graphics.drawable.AnimationScaleListDrawable" -> new AnimationScaleListDrawable();
      case "animation-list" -> new AnimationDrawable();
      case "clip" -> new ClipDrawable(null, Gravity.LEFT, ClipDrawable.HORIZONTAL);
      case "inset" -> new InsetDrawable(null, 0);
      case "scale" -> new ScaleDrawable(null, Gravity.LEFT, -1, -1);
      case "rotate" -> new RotateDrawable();
      case "animated-rotate" -> new AnimatedRotateDrawable();
      case "adaptive-icon" -> new AdaptiveIconDrawable(null, null);
      case "animated-vector" -> new AnimatedVectorDrawable();
      case "vector" -> new VectorDrawable(resolve == null ? a.node : a.node.copy(), null);
      default -> new XmlDrawable(resolve == null ? a.node : a.node.copy());
    };
    apply(d, a);
    return d;
  }
  private boolean colorSelector(Node node) {
    for (Node child : node.children)
      if (child.name.equals("item")) return child.attributes.containsKey("color");
    return false;
  }
  Drawable child(DrawableAttrs item) {
    var source = item.reference("drawable");
    if (source != null && source.type() == TypedValue.TYPE_REFERENCE && source.data() != 0)
      return resource(source.data(), item.theme);
    if (source != null && source.type() != TypedValue.TYPE_REFERENCE && source.type() != TypedValue.TYPE_NULL)
      return new ColorDrawable(item.color("drawable", 0));
    for (Node tag : item.node.children)
      if (!tag.name.equals("attr")) return inflate(item.child(tag));
    throw new IllegalArgumentException("Missing drawable in <" + item.node.name + ">");
  }
  private Drawable resource(int id, Resources.Theme theme) {
    return resolve == null ? resources.getDrawable(id, theme) : resolve.apply(id);
  }
  void apply(Drawable d, DrawableAttrs a) {
    if (d instanceof GradientDrawable || d instanceof ColorDrawable || d instanceof BitmapDrawable
        || d instanceof NinePatchDrawable || d instanceof ColorStateListDrawable) d.themeSource = a.themed() ? a.node : null;
    if (a.has("visible")) d.setVisible(a.flag("visible", true), true);
    if (d instanceof GradientDrawable shape) shape.inflateShape(a);
    else if (d instanceof AdaptiveIconDrawable icon) icon.inflateIcon(a, this);
    else if (d instanceof AnimatedVectorDrawable animated) animated.inflateAnimated(a, this);
    else if (d instanceof VectorDrawable vector) vector.inflateVector(a);
    else if (d instanceof LayerDrawable layers) layers.inflateLayers(a, this);
    else if (d instanceof BitmapDrawable bitmap) bitmap(bitmap, a);
    else if (d instanceof NinePatchDrawable patch) {
      int id = a.id("src", 0);
      patch.inflatePatch(a, id == 0 ? null : resource(id, a.theme));
    } else if (d instanceof ColorDrawable solid) {
      if (a.has("color")) solid.setColor(a.color("color", solid.getColor()));
      else if (!a.node.text.isBlank()) solid.setColor(DrawableAttrs.parseColor(a.node.text));
    } else if (d instanceof ColorStateListDrawable colors) colors.setColorStateList(colors(a));
    else if (d instanceof DrawableContainer container) container.inflateItems(a, this);
    else if (d instanceof DrawableWrapper wrapper) wrap(wrapper, a);
    if (a.has("dither")) d.setDither(a.flag("dither", false));
    if (a.has("autoMirrored")) d.setAutoMirrored(a.flag("autoMirrored", false));
    if (a.has("tintMode")) d.setTintBlendMode(tint(a));
    if (a.has("tint")) d.setTintList(a.colors("tint"));
    if (a.has("alpha")) {
      float alpha = 255 * a.number("alpha", 1);
      d.setAlpha(Math.clamp(d instanceof VectorDrawable ? (int) alpha : Math.round(alpha), 0, 255));
    }
    if (a.has("level")) d.setLevel(a.integer("level", 0));
  }
  private static BlendMode tint(DrawableAttrs a) {
    var v = a.value("tintMode");
    int mode = v == null || v.type() != TypedValue.TYPE_STRING ? DrawableAttrs.integer(v, 5) : switch (v.text()) {
      case "src_over" -> 3;
      case "src_atop" -> 9;
      case "multiply" -> 14;
      case "screen" -> 15;
      case "add" -> 16;
      default -> DrawableAttrs.integer(v, 5);
    };
    return switch (mode) {
      case 3 -> BlendMode.SRC_OVER;
      case 9 -> BlendMode.SRC_ATOP;
      case 14 -> BlendMode.MODULATE;
      case 15 -> BlendMode.SCREEN;
      case 16 -> BlendMode.PLUS;
      default -> BlendMode.SRC_IN;
    };
  }
  static TileMode tile(DrawableAttrs a, String name, TileMode fallback) {
    if (!a.has(name)) return fallback;
    return switch (a.option(name, -1, "clamp", "repeat", "mirror", "decal")) {
      case 0 -> TileMode.CLAMP;
      case 1 -> TileMode.REPEAT;
      case 2 -> TileMode.MIRROR;
      case 3 -> TileMode.DECAL;
      default -> null;
    };
  }
  private void bitmap(BitmapDrawable d, DrawableAttrs a) {
    int id = a.id("src", 0);
    if (id != 0) {
      Drawable source = resource(id, a.theme);
      if (source instanceof BitmapDrawable bitmap) d.setBitmap(bitmap.getBitmap());
      else if (source instanceof NinePatchDrawable patch) d.setBitmap(patch.bitmap());
    }
    if (d.getBitmap() == null) throw new IllegalArgumentException("Missing bitmap source");
    d.setGravity(a.gravity("gravity", d.getGravity()));
    d.setAntiAlias(a.flag("antialias", d.hasAntiAlias()));
    d.setFilterBitmap(a.flag("filter", d.isFilterBitmap()));
    TileMode both = tile(a, "tileMode", null);
    d.setTileModeXY(tile(a, "tileModeX", both), tile(a, "tileModeY", both));
  }
  static ColorStateList colors(DrawableAttrs root) {
    int count = 0;
    for (Node n : root.node.children) if (n.name.equals("item")) ++count;
    int[] colors = new int[count];
    int[][] states = new int[count][];
    int i = 0;
    for (Node n : root.node.children) {
      if (!n.name.equals("item")) continue;
      DrawableAttrs a = root.child(n);
      states[i] = a.states();
      int c = a.color("color", 0xffff00ff);
      int alpha = Math.clamp(Math.round((c >>> 24) * a.number("alpha", 1)), 0, 255);
      colors[i++] = (c & 0xffffff) | alpha << 24;
    }
    return new ColorStateList(states, colors);
  }
  private void wrap(DrawableWrapper wrapper, DrawableAttrs a) {
    if (wrapper instanceof ClipDrawable clip) clip.inflateClip(a);
    else if (wrapper instanceof ScaleDrawable scale) scale.inflateScale(a);
    else if (wrapper instanceof InsetDrawable inset) inset.inflateInsets(a);
    else if (wrapper instanceof RotateDrawable rotate) {
      var x = a.value("pivotX");
      var y = a.value("pivotY");
      rotate.setPivotXRelative(x == null || DrawableAttrs.fraction(x));
      rotate.setPivotYRelative(y == null || DrawableAttrs.fraction(y));
      rotate.setPivotX(a.number(x, .5f));
      rotate.setPivotY(a.number(y, .5f));
      rotate.setFromDegrees(a.number("fromDegrees", 0));
      rotate.setToDegrees(a.number("toDegrees", 360));
    } else if (wrapper instanceof AnimatedRotateDrawable animated) {
      var x = a.value("pivotX");
      var y = a.value("pivotY");
      animated.setPivot(a.number(x, 0), a.number(y, 0), DrawableAttrs.fraction(x), DrawableAttrs.fraction(y));
      animated.setFramesCount(a.integer("framesCount", 12));
      animated.setFramesDuration(a.integer("frameDuration", 150));
    }
    wrapper.setDrawable(child(a));
  }
}
