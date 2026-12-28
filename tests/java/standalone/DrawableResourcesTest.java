import android.R;
import android.content.ContextWrapper;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.*;
import android.graphics.drawable.*;
import android.util.AttributeSet;
import android.util.TypedValue;
import android.util.Xml;
import android.view.Gravity;
import android.view.View;
import android.widget.ProgressBar;
import java.io.StringReader;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

public class DrawableResourcesTest {
  private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
  private static final Resources resources = Resources.getSystem();
  private static final String ANDROID = "http://schemas.android.com/apk/res/android";
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("drawable XML check " + checks);
    ++checks;
  }
  private static XmlPullParser parser(String document) throws Exception {
    XmlPullParser p = Xml.newPullParser();
    p.setInput(new StringReader(document));
    return p;
  }
  private static Drawable inflate(String xml) throws Exception {
    XmlPullParser p = parser(xml);
    Drawable d = Drawable.createFromXml(resources, p);
    check(p.getEventType() == XmlPullParser.END_TAG && p.getDepth() == 1);
    return d;
  }
  private static Bitmap image(int w, int h) { return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888); }
  private static Bitmap render(Drawable d, int w, int h) {
    Bitmap b = image(w, h);
    Canvas c = new Canvas(b);
    d.setBounds(0, 0, w, h);
    int count = c.getSaveCount();
    d.draw(c);
    check(c.getSaveCount() == count);
    return b;
  }
  private static void pixel(Bitmap out, int x, int y, int expected) {
    int actual = out.getPixel(x, y);
    if (actual != expected) throw new AssertionError("pixel " + x + "," + y + " was "
        + Integer.toHexString(actual) + ", expected " + Integer.toHexString(expected));
    ++checks;
  }

  private static void shapes() throws Exception {
    GradientDrawable g = (GradientDrawable) inflate("""
        <shape xmlns:android="http://schemas.android.com/apk/res/android"
            android:shape="rectangle" android:opticalInsetTop="2px">
          <size android:width="56px" android:height="44px"/>
          <padding android:left="3px" android:top="4px" android:right="8px" android:bottom="9px"/>
          <corners android:radius="6px" android:topLeftRadius="12px" android:bottomRightRadius="8px"/>
          <solid android:color="#0F0"/>
          <stroke android:width="4px" android:color="#ffff0000" android:dashWidth="8px" android:dashGap="4px"/>
        </shape>""");
    check(g.getShape() == GradientDrawable.RECTANGLE && g.getColor().getDefaultColor() == GREEN);
    check(g.getIntrinsicWidth() == 56 && g.getIntrinsicHeight() == 44 && g.getOpticalInsets().top == 2);
    Rect padding = new Rect();
    check(g.getPadding(padding) && padding.equals(new Rect(3, 4, 8, 9)));
    check(java.util.Arrays.equals(new float[]{12, 12, 6, 6, 8, 8, 6, 6}, g.getCornerRadii()));
    GradientDrawable manual = new GradientDrawable();
    manual.setCornerRadii(g.getCornerRadii());
    manual.setStroke(4, RED, 8, 4);
    manual.setColor(GREEN);
    check(render(g, 71, 56).sameAs(render(manual, 71, 56)));

    for (int i = -8; i < 16; ++i) {
      GradientDrawable d = (GradientDrawable) inflate("<shape><gradient angle='" + (45 * i)
          + "' startColor='#F00' centerColor='#0F0' endColor='#00F' centerX='25%' useLevel='true'/></shape>");
      GradientDrawable.Orientation o = GradientDrawable.Orientation.values()[Math.floorMod(6 - i, 8)];
      check(d.getOrientation() == o && d.getGradientCenterX() == .25f && d.getUseLevel());
      manual = new GradientDrawable();
      manual.setOrientation(o);
      manual.setColors(new int[]{RED, GREEN, BLUE}, new float[]{0, .25f, 1});
      manual.setUseLevel(true);
      for (int level : new int[]{0, 1789, 5000, 10000}) {
        manual.setLevel(level);
        d.setLevel(level);
        check(render(d, 64, 47).sameAs(render(manual, 64, 47)));
      }
    }
    for (String suffix : new String[]{"%", "%p"}) {
      GradientDrawable d = (GradientDrawable) inflate("<shape shape='oval'><size width='40px' height='32px'/>"
          + "<gradient type='radial' gradientRadius='50" + suffix + "' startColor='#F00' endColor='#00F'/>"
          + "<stroke width='4px' color='#0f0'/></shape>");
      check(d.getGradientType() == GradientDrawable.RADIAL_GRADIENT);
      for (int size : new int[]{35, 80, 140}) {
        d.setBounds(0, 0, size, size + 10);
        check(d.getGradientRadius() == (suffix.equals("%") ? 16f : (size - 4) * .5f));
      }
      d.setGradientRadius(52);
      check(d.getGradientRadius() == 52);
    }
    GradientDrawable ring = (GradientDrawable) inflate("""
        <shape shape="ring" useLevel="false" innerRadius="15px" thickness="5px">
          <gradient type="sweep" startColor="#f00" endColor="#00f"/>
        </shape>""");
    check(ring.getShape() == GradientDrawable.RING && ring.getGradientType() == GradientDrawable.SWEEP_GRADIENT);
    Bitmap full = render(ring, 48, 48);
    pixel(full, 24, 24, 0);
    check((full.getPixel(7, 24) >>> 24) == 255);
    ring.setLevel(3300);
    check(full.sameAs(render(ring, 48, 48)));
  }

  private static void tracks() throws Exception {
    LayerDrawable d = (LayerDrawable) inflate("""
        <layer-list paddingMode="stack">
          <item id="@android:id/background" drawable="#00f"/>
          <item id="@android:id/secondaryProgress" left="1px" right="3px" top="2px" bottom="1px">
            <scale scaleWidth="100%" scaleGravity="end" drawable="#0f0"/>
          </item>
          <item id="@android:id/progress">
            <clip clipOrientation="horizontal" gravity="start"><color color="#f00"/></clip>
          </item>
        </layer-list>""");
    check(d.getNumberOfLayers() == 3 && d.getPaddingMode() == LayerDrawable.PADDING_MODE_STACK);
    check(d.getId(0) == R.id.background && d.getId(1) == R.id.secondaryProgress && d.getId(2) == R.id.progress);
    ScaleDrawable secondary = (ScaleDrawable) d.getDrawable(1);
    ClipDrawable foreground = (ClipDrawable) d.findDrawableByLayerId(R.id.progress);
    check(d.getLayerInsetLeft(1) == 1 && d.getLayerInsetBottom(1) == 1);
    for (int direction : new int[]{View.LAYOUT_DIRECTION_LTR, View.LAYOUT_DIRECTION_RTL}) {
      d.setLayoutDirection(direction);
      boolean rtl = direction == View.LAYOUT_DIRECTION_RTL;
      for (int level : new int[]{0, 1, 2500, 5000, 9999, 10000}) {
        secondary.setLevel(5000);
        foreground.setLevel(level);
        Bitmap b = render(d, 64, 12);
        int width = 64 - 64 * (10000 - level) / 10000;
        for (int y = 0; y < 12; ++y) for (int x = 0; x < 64; ++x) {
          boolean red = rtl ? x >= 64 - width : x < width;
          boolean green = y >= 2 && y < 11 && (rtl ? x >= 1 && x < 31 : x >= 31 && x < 61);
          pixel(b, x, y, red ? RED : green ? GREEN : BLUE);
        }
      }
    }
    LayerDrawable copy = (LayerDrawable) d.getConstantState().newDrawable(resources);
    check(copy.getDrawable(0) != d.getDrawable(0) && copy.getId(2) == d.getId(2));
    ((ColorDrawable) d.getDrawable(0)).setColor(RED);
    pixel(render(copy, 20, 10), 5, 5, BLUE);

    InsetDrawable inset = (InsetDrawable) inflate("""
        <inset inset="10%" insetLeft="5px" insetBottom="25%">
          <rotate pivotX="25%" pivotY="3px" fromDegrees="-45" toDegrees="45" drawable="#0f0"/>
        </inset>""");
    inset.setBounds(10, 20, 90, 60);
    RotateDrawable rotate = (RotateDrawable) inset.getDrawable();
    check(rotate.getBounds().equals(new Rect(15, 24, 82, 50)));
    check(rotate.getPivotX() == .25f && rotate.isPivotXRelative());
    check(rotate.getPivotY() == 3 && !rotate.isPivotYRelative());
    check(rotate.getFromDegrees() == -45 && rotate.getToDegrees() == 45);
  }

  private static void selectors() throws Exception {
    int[] pressed = {R.attr.state_pressed}, focus = {R.attr.state_focused};
    StateListDrawable selector = (StateListDrawable) inflate("""
        <selector constantSize="true">
          <item state_pressed="true"><shape><size width="17px" height="7px"/><solid color="#f00"/></shape></item>
          <item state_focused="true" drawable="#0f0"/>
          <item drawable="#00f"/>
        </selector>""");
    check(selector.getStateCount() == 3 && selector.getIntrinsicWidth() == 17);
    check(selector.hasFocusStateSpecified() && selector.findStateDrawableIndex(pressed) == 0);
    pixel(render(selector, 14, 9), 5, 3, BLUE);
    selector.setState(focus);
    pixel(render(selector, 14, 9), 5, 3, GREEN);
    selector.setState(new int[]{R.attr.state_pressed, R.attr.state_focused});
    pixel(render(selector, 14, 9), 5, 3, RED);
    ColorStateListDrawable color = (ColorStateListDrawable) inflate("""
        <selector>
          <item state_pressed="true" color="#0F0" alpha=".5"/>
          <item state_focused="false" color="#B00F"/>
          <item color="#f00"/>
        </selector>""");
    check(color.isStateful() && color.hasFocusStateSpecified() && color.getAlpha() == 187);
    color.setState(pressed);
    check(color.getAlpha() == 128);
    color.setAlpha(42);
    check(color.getAlpha() == 42);
    color.setState(focus);
    check(color.getAlpha() == 42 && color.getCurrent() instanceof ColorDrawable);
    color.clearAlpha();
    pixel(render(color, 18, 12), 7, 4, RED);
    color.setTint(BLUE);
    pixel(render(color, 18, 12), 7, 4, BLUE);
    ColorStateListDrawable fresh = (ColorStateListDrawable) color.getConstantState().newDrawable();
    fresh.setColorStateList(ColorStateList.valueOf(RED));
    check(color.getColorStateList() != fresh.getColorStateList());

    LevelListDrawable levels = (LevelListDrawable) inflate("""
        <level-list>
          <item minLevel="0" maxLevel="120" drawable="#f00"/>
          <item minLevel="100" maxLevel="250" drawable="#0f0"/>
          <item minLevel="252" maxLevel="300" drawable="#00f"/>
        </level-list>""");
    for (int i = 0; i < 310; ++i) {
      levels.setLevel(i);
      pixel(render(levels, 5, 4), 1, 1, i <= 120 ? RED : i <= 250 ? GREEN : i == 251 || i > 300 ? 0 : BLUE);
    }
    AnimationDrawable animation = (AnimationDrawable) inflate("""
        <animation-list oneshot="true">
          <item duration="32" drawable="#f00"/>
          <item duration="96"><color color="#0f0"/></item>
        </animation-list>""");
    check(animation.isOneShot() && animation.getNumberOfFrames() == 2);
    check(animation.getDuration(0) == 32 && animation.getDuration(1) == 96);
    pixel(render(animation, 12, 12), 0, 0, RED);
    animation.start();
    animation.run();
    pixel(render(animation, 12, 12), 0, 0, GREEN);
    Drawable rotating = inflate("<animated-rotate pivotX='50%' pivotY='50%' drawable='#F00'/>");
    check(rotating instanceof Animatable && rotating instanceof DrawableWrapper);
  }

  private static void cursor() throws Exception {
    XmlPullParser p = parser("""
        <parent xmlns:a="http://schemas.android.com/apk/res/android">
          <shape a:shape="oval"><solid a:color="#00f"/></shape>
          <color a:color="#f00"/>
        </parent>""");
    AttributeSet attrs = Xml.asAttributeSet(p);
    p.nextTag();
    p.nextTag();
    check(attrs.getAttributeValue(ANDROID, "shape").equals("oval"));
    GradientDrawable oval = (GradientDrawable) Drawable.createFromXmlInner(resources, p, attrs);
    check(oval.getShape() == GradientDrawable.OVAL && p.getName().equals("shape"));
    check(p.nextTag() == XmlPullParser.START_TAG && attrs.getAttributeValue(ANDROID, "color").equals("#f00"));
    ColorDrawable red = new ColorDrawable(BLUE);
    red.inflate(resources, p, attrs, resources.newTheme());
    check(red.getColor() == RED && p.nextTag() == XmlPullParser.END_TAG);
    for (String invalid : new String[]{"<clip/>", "<animation-list><item drawable='#f00'/></animation-list>",
        "<level-list><item drawable='#0f0'/></level-list>", "<inset inset='110%' drawable='#00f'/>"}) {
      boolean rejected = false;
      try { inflate(invalid); } catch (XmlPullParserException expected) { rejected = true; }
      check(rejected);
    }
  }

  private static void themes() throws Exception {
    Resources.Theme light = resources.newTheme(), dark = resources.newTheme();
    light.applyStyle(R.style.Theme_Material_Light, true);
    dark.applyStyle(R.style.Theme_Material, true);
    String shape = "<shape><solid color='?android:attr/colorBackground'/></shape>";
    GradientDrawable color = (GradientDrawable) inflate(shape);
    check(color.canApplyTheme() && color.getConstantState().canApplyTheme());
    color.applyTheme(light);
    TypedValue a = new TypedValue(), b = new TypedValue();
    check(light.resolveAttribute(R.attr.colorBackground, a, true));
    check(dark.resolveAttribute(R.attr.colorBackground, b, true));
    check(a.data != b.data && a.data == color.getColor().getDefaultColor());
    GradientDrawable other = (GradientDrawable) color.getConstantState().newDrawable(resources, dark);
    check(other.getColor().getDefaultColor() == b.data);
    pixel(render(color, 6, 6), 4, 3, a.data);
    pixel(render(other, 6, 6), 4, 3, b.data);
    LayerDrawable layers = (LayerDrawable) inflate("<layer-list><item><inset inset='1px'>" + shape
        + "</inset></item></layer-list>");
    check(layers.canApplyTheme() && layers.getConstantState().canApplyTheme());
    layers.applyTheme(dark);
    pixel(render(layers, 12, 12), 4, 3, b.data);
    pixel(render(layers.getConstantState().newDrawable(resources, light), 12, 12), 4, 3, a.data);
  }

  private static Bitmap materialStar(Resources.Theme theme) {
    try (var attrs = theme.obtainStyledAttributes(null, new int[]{R.attr.progressDrawable}, R.attr.ratingBarStyle, 0)) {
      LayerDrawable track = (LayerDrawable) attrs.getDrawable(0);
      return ((BitmapDrawable) track.getDrawable(0)).getBitmap();
    }
  }
  // A decoded system image may be reused, but a caller can still modify
  // its own copy, draw into it or recycle it without touching later loads.
  private static void independentImages() throws Exception {
    var theme = resources.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    Bitmap image = materialStar(theme);
    int w = image.getWidth(), h = image.getHeight(), density = image.getDensity();
    boolean alpha = image.hasAlpha();
    int[] expected = new int[w * h];
    image.getPixels(expected, 0, w, 0, 0, w, h);
    Bitmap original = materialStar(theme);
    check(original != image && original.sameAs(image) && original.isMutable());
    image.setDensity(321);
    image.setHasAlpha(!alpha);
    check(original.getDensity() == density && original.hasAlpha() == alpha);
    image.recycle();
    check(image.isRecycled() && !original.isRecycled());
    // Reuse the same shader after the source detaches. Both the live
    // image and a second load must still supply the right pixels.
    image = materialStar(theme);
    var shader = new BitmapShader(image, Shader.TileMode.REPEAT, Shader.TileMode.MIRROR);
    var brush = new Paint();
    brush.setShader(shader);
    Bitmap tile = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(tile);
    canvas.drawRect(0, 0, w, h, brush);
    check(tile.getPixel(0, 0) == 0);
    image.setPixel(0, 0, RED);
    canvas.drawRect(0, 0, w, h, brush);
    check(tile.getPixel(0, 0) == image.getPixel(0, 0) && tile.getPixel(0, 0) != 0);
    check(materialStar(theme).getPixel(0, 0) == expected[0]);
    int[] target = new int[w * h];
    java.util.Arrays.fill(target, RED);
    for (int op = 0; op < 8; ++op) {
      image = materialStar(theme);
      check(image != original && image.sameAs(original));
      switch (op) {
        case 0 -> image.setPixel(0, 0, RED);
        case 1 -> image.setPixels(target, 0, w, 0, 0, w, h);
        case 2 -> image.eraseColor(BLUE);
        case 3 -> new Canvas(image).drawColor(GREEN);
        case 4 -> {
          var paint = new Paint();
          paint.setColor(RED);
          new Canvas(image).drawCircle(w / 2f, h / 2f, w / 3f, paint);
        }
        case 5 -> image.copyPixelsFromBuffer(java.nio.IntBuffer.wrap(target));
        case 6 -> {
          var c = new Canvas(image);
          c.clipRect(0, 0, w / 2, h / 2);
          c.drawColor(GREEN);
        }
        case 7 -> new Canvas(image).drawBitmap(Bitmap.createBitmap(target, w, h, Bitmap.Config.ARGB_8888), 0, 0, null);
      }
      check(!image.sameAs(original));
      image.recycle();
      Bitmap again = materialStar(theme);
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          check(original.getPixel(x, y) == expected[y * w + x] && again.getPixel(x, y) == expected[y * w + x]);
    }
    var jobs = new java.util.ArrayList<java.util.concurrent.FutureTask<Boolean>>();
    for (int i = 0; i < 6; ++i) {
      var task = new java.util.concurrent.FutureTask<>(() -> {
        for (int j = 0; j < 60; ++j) {
          Bitmap local = materialStar(theme);
          if (!local.sameAs(original)) return false;
          new Canvas(local).drawColor(BLUE);
          if (local.sameAs(original)) return false;
          local.recycle();
        }
        return true;
      });
      jobs.add(task);
      new Thread(task).start();
    }
    for (var job : jobs) check(job.get());
    check(materialStar(theme).sameAs(original));
  }

  private static void packaged() throws Exception {
    int id = R.drawable.progress_horizontal;
    Resources.Theme theme = resources.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    LayerDrawable direct = (LayerDrawable) resources.getDrawable(id, theme);
    check(direct.getNumberOfLayers() == 3);
    check(direct.findDrawableByLayerId(R.id.background) instanceof GradientDrawable);
    check(direct.findDrawableByLayerId(R.id.progress) instanceof ClipDrawable);
    try (var parser = resources.getXml(id)) {
      LayerDrawable parsed = (LayerDrawable) Drawable.createFromXml(resources, parser, theme);
      check(parser.getEventType() == XmlPullParser.END_TAG && parser.getName().equals("layer-list"));
      for (int level = 0; level <= 10000; level += 250) {
        direct.findDrawableByLayerId(R.id.progress).setLevel(level);
        parsed.findDrawableByLayerId(R.id.progress).setLevel(level);
        check(render(direct, 96, 12).sameAs(render(parsed, 96, 12)));
      }
    }
    try (var parser = resources.getXml(id)) {
      parser.nextToken();
      parser.nextTag();
      check(parser.getName().equals("item") && parser.getAttributeNameResource(0) == R.attr.id);
      check(parser.getAttributeResourceValue(0, -1) == R.id.background);
      parser.nextTag();
      parser.nextTag();
      check(parser.getName().equals("corners"));
      int[] ids = {R.attr.radius};
      try (TypedArray plain = resources.obtainAttributes(parser, ids);
          TypedArray styled = theme.obtainStyledAttributes(parser, ids, 0, 0)) {
        check(plain.getType(0) == TypedValue.TYPE_DIMENSION);
        check(plain.getDimension(0, 0) == styled.getDimension(0, 0) && plain.getDimensionPixelSize(0, 0) > 0);
      }
      parser.nextTag();
      parser.nextTag();
      check(parser.getName().equals("gradient"));
      try (TypedArray typed = resources.obtainAttributes(parser, new int[]{R.attr.centerY, R.attr.angle})) {
        check(typed.getFloat(0, -1) == .75f && typed.getFloat(1, -1) == 270);
      }
    }
    AnimationDrawable frames = (AnimationDrawable) resources.getDrawable(R.drawable.progress_indeterminate_horizontal);
    check(!frames.isOneShot() && frames.getNumberOfFrames() == 3);
    check(frames.getDuration(2) == 200 && frames.getFrame(1) instanceof BitmapDrawable);
    LayerDrawable next = (LayerDrawable) resources.getDrawable(id, theme);
    check(next.getDrawable(2) != direct.getDrawable(2) && next.getDrawable(2).getLevel() == 0);
    ProgressBar bar = new ProgressBar(new ContextWrapper(null) {
      @Override public Resources getResources() { return resources; }
    });
    bar.setIndeterminate(false);
    bar.setProgressDrawable(next);
    bar.layout(0, 0, 104, 20);
    bar.setProgress(35);
    check(next.findDrawableByLayerId(R.id.progress).getLevel() == 3500);
    Bitmap b = image(104, 20);
    bar.draw(new Canvas(b));
    check(b.getPixel(20, 10) != b.getPixel(70, 10));
  }

  private static void inputBoundaries() throws Exception {
    // Exercise CRLF, surrogate pairs, entities and namespace declarations
    // before, on and after the two read-buffer boundaries.
    for (int length : new int[]{0, 1, 930, 981, 1023, 1024, 1025, 8137, 8191, 8192, 8193, 17001}) {
      String pad = "x".repeat(length);
      String text = pad + "あ😃\r\n&amp;Z";
      String xml = "<root xmlns='urn:first' xmlns:a='urn:a'><a:child a:name='é'>" + text
          + "</a:child><child xmlns='urn:second' a:v='A' b:k='B' xmlns:b='urn:b'/></root>";
      for (int i = 0; i < 4; ++i) {
        XmlPullParser p = Xml.newPullParser();
        if (i == 0) p.setInput(new StringReader(xml));
        else {
          String charset = i == 3 ? "UTF-16" : "UTF-8";
          p.setInput(new java.io.ByteArrayInputStream(xml.getBytes(charset)), i == 1 ? charset : null);
        }
        check(p.nextTag() == XmlPullParser.START_TAG && p.getNamespace().equals("urn:first"));
        check(p.nextTag() == XmlPullParser.START_TAG && p.getNamespace().equals("urn:a"));
        check(p.getAttributeCount() == 1 && p.getAttributeValue("urn:a", "name").equals("é"));
        check(p.nextText().equals(pad + "あ😃\n&Z"));
        check(p.nextTag() == XmlPullParser.START_TAG && p.getNamespace().equals("urn:second"));
        check(p.getAttributeCount() == 2 && p.getAttributeValue("urn:b", "k").equals("B"));
        check(p.getAttributeValue("urn:a", "v").equals("A"));
        check(p.nextTag() == XmlPullParser.END_TAG && p.nextTag() == XmlPullParser.END_TAG);
        check(p.getNamespace().equals("urn:first") && p.next() == XmlPullParser.END_DOCUMENT);
      }
    }
  }

  private static void parallelLoads() throws Exception {
    var jobs = new java.util.ArrayList<java.util.concurrent.FutureTask<Boolean>>();
    for (int index = 0; index < 6; ++index) {
      int worker = index;
      var task = new java.util.concurrent.FutureTask<>(() -> {
        Resources.Theme theme = resources.newTheme();
        theme.applyStyle((worker & 1) == 0 ? R.style.Theme_Material_Light : R.style.Theme_Material, true);
        for (int i = 0; i < 100; ++i) {
          LayerDrawable d = (LayerDrawable) resources.getDrawable(R.drawable.progress_horizontal, theme);
          if (d.getBounds().width() != 0 || d.getNumberOfLayers() != 3 || d.getCallback() != null) return false;
          if (d.getDrawable(2).getLevel() != 0 || d.getDrawable(2).getCallback() != d) return false;
          GradientDrawable shape = (GradientDrawable) d.getDrawable(0);
          if (shape.getColors() == null) return false;
          shape.setColor(RED + worker);
          d.setBounds(1, 2, 103, 19);
          d.getDrawable(2).setLevel(1 + i);
          if (shape.getColor().getDefaultColor() != RED + worker || d.getDrawable(2).getLevel() != 1 + i) return false;
        }
        return true;
      });
      jobs.add(task);
      new Thread(task).start();
    }
    for (var job : jobs) check(job.get());
  }

  public static void main(String[] args) throws Exception {
    shapes();
    tracks();
    selectors();
    cursor();
    themes();
    inputBoundaries();
    parallelLoads();
    packaged();
    independentImages();
    System.out.println("CASES drawable resource checks " + checks);
  }
}
