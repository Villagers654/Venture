import android.R;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.VectorDrawable;
import android.util.TypedValue;
import android.util.Xml;
import android.view.View;
import java.io.StringReader;
import java.util.concurrent.FutureTask;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

public class VectorIconsTest {
  private static final Resources res = Resources.getSystem();
  private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
  private static final String START = "<vector xmlns:android='http://schemas.android.com/apk/res/android'"
      + " xmlns:aapt='http://schemas.android.com/aapt' android:width='40px' android:height='24px'"
      + " android:viewportWidth='20' android:viewportHeight='12' ";
  private static final String RECT = "M0,0H20V12H0z";
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("Vector check " + checks);
    ++checks;
  }
  private static XmlPullParser xml(String text) throws Exception {
    XmlPullParser p = Xml.newPullParser();
    p.setInput(new StringReader(text));
    return p;
  }
  private static VectorDrawable art(String attributes, String contents) throws Exception {
    var p = xml(START + attributes + ">" + contents + "</vector>");
    Drawable d = Drawable.createFromXml(res, p);
    check(p.getEventType() == XmlPullParser.END_TAG && p.getDepth() == 1);
    return (VectorDrawable) d;
  }
  private static Bitmap bitmap(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }
  private static Bitmap render(Drawable d, int w, int h) {
    Bitmap b = bitmap(w, h);
    Canvas canvas = new Canvas(b);
    d.setBounds(0, 0, w, h);
    int n = canvas.getSaveCount();
    d.draw(canvas);
    if (n != canvas.getSaveCount()) throw new AssertionError("Unbalanced save");
    return b;
  }
  private static void pixel(Bitmap b, int x, int y, int expected) {
    int actual = b.getPixel(x, y);
    if (actual != expected)
      throw new AssertionError(x + "," + y + " expected " + Integer.toHexString(expected)
          + " got " + Integer.toHexString(actual));
    ++checks;
  }
  private static void match(Bitmap actual, Bitmap reference) {
    for (int y = 0; y < actual.getHeight(); y++)
      for (int x = 0; x < actual.getWidth(); x++)
        pixel(actual, x, y, reference.getPixel(x, y));
  }
  private static String solid(String data, String color) {
    return "<path android:pathData='" + data + "' android:fillColor='" + color + "'/>";
  }

  private static void groups() throws Exception {
    VectorDrawable v = art("autoMirrored='true' opticalInsetLeft='2px' opticalInsetBottom='4px'", """
      <group translateX="1" translateY="1">
        <clip-path pathData="M0,0h10v9h-10z M4,3h3v3h-3z" fillType="evenOdd"/>
        <group scaleX="2">
          <path pathData="M0,0h8v12h-8z" fillColor="#f00"/>
        </group>
      </group>
      <group pivotX="15" pivotY="5" rotation="90">
        <path pathData="M12,4H18V6H12Z" fillColor="#00f"/>
      </group>
      <path pathData="M1,10H6V12H1Z" fillColor="#0f0"/>
      """);
    check(v.getIntrinsicWidth() == 40 && v.getIntrinsicHeight() == 24);
    check(v.getOpticalInsets().equals(Insets.of(2, 0, 0, 4)) && v.isAutoMirrored());
    for (int scale : new int[]{1, 2, 5, 1}) {
      int w = 20 * scale, h = 12 * scale;
      Bitmap expected = bitmap(w, h);
      for (int y = 0; y < h; ++y) {
        int j = y / scale;
        for (int x = 0; x < w; ++x) {
          int i = x / scale, color = 0;
          if (i >= 1 && i < 11 && j >= 1 && j < 10 && !(i >= 5 && i < 8 && j >= 4 && j < 7)) color = RED;
          if (i >= 14 && i < 16 && j >= 2 && j < 8) color = BLUE;
          if (i >= 1 && i < 6 && j >= 10) color = GREEN;
          expected.setPixel(x, y, color);
        }
      }
      v.setLayoutDirection(View.LAYOUT_DIRECTION_LTR);
      match(render(v, w, h), expected);
      v.setLayoutDirection(View.LAYOUT_DIRECTION_RTL);
      Bitmap rtl = render(v, w, h);
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) pixel(rtl, x, y, expected.getPixel(w - x - 1, y));
    }
    Bitmap large = bitmap(96, 60);
    Canvas c = new Canvas(large);
    c.translate(4, 2);
    c.scale(2, 2);
    v.setBounds(2, 1, 42, 25);
    v.draw(c);
    Bitmap control = render(v, 80, 48);
    for (int y = 0; y < 60; ++y)
      for (int x = 0; x < 96; ++x)
        pixel(large, x, y, x >= 8 && x < 88 && y >= 4 && y < 52 ? control.getPixel(x - 8, y - 4) : 0);
    check(c.getSaveCount() == 1);
  }

  private static void opacity() throws Exception {
    VectorDrawable v = art("alpha='0.5'", solid(RECT, "#f00") + solid("M8,0H20V12H8z", "#00f"));
    check(v.getAlpha() == 127 && v.getOpacity() == PixelFormat.TRANSLUCENT);
    Bitmap b = render(v, 20, 12);
    pixel(b, 2, 2, 0x7fff0000);
    pixel(b, 13, 4, 0x7f0000ff);
    v.setAlpha(0);
    pixel(render(v, 20, 12), 14, 5, 0);
    check(v.getOpacity() == PixelFormat.TRANSPARENT);
    v.setAlpha(255);
    v.setTintList(new ColorStateList(new int[][]{{R.attr.state_focused}, {}}, new int[]{RED, GREEN}));
    check(v.isStateful() && v.hasFocusStateSpecified());
    pixel(render(v, 32, 36), 5, 22, GREEN);
    v.setState(new int[]{R.attr.state_focused});
    pixel(render(v, 32, 36), 5, 22, RED);
    var filter = new PorterDuffColorFilter(BLUE, PorterDuff.Mode.SRC_IN);
    v.setColorFilter(filter);
    check(v.getColorFilter() == filter);
    pixel(render(v, 32, 36), 5, 22, BLUE);
    v.clearColorFilter();
    pixel(render(v, 32, 36), 5, 22, RED);
    v.setTintList(null);
    pixel(render(v, 32, 36), 28, 22, BLUE);
    v.setBounds(1, 1, 1, 1);
    v.draw(new Canvas());
  }

  private static void trims() throws Exception {
    String data = "M2,4H18 M0,9H20";
    String line = " strokeWidth='2' strokeColor='#f00' strokeLineCap='butt'";
    String interval = " trimPathStart='.25' trimPathEnd='.75' trimPathOffset='.5'";
    Bitmap out = render(art("", "<path pathData='" + data + "'" + line + interval + "/>"), 80, 48);
    for (int y = 0; y < 48; ++y)
      for (int x = 0; x < 80; ++x)
        pixel(out, x, y, y >= 12 && y < 20 && (x >= 8 && x < 24 || x >= 56 && x < 72) ? RED : 0);
    Bitmap empty = render(art("", "<path pathData='" + data + "'" + line
        + " trimPathStart='.2' trimPathEnd='.2'/>"), 80, 48);
    match(empty, bitmap(80, 48));
    Bitmap full = render(art("", "<path pathData='" + data + "'" + line
        + " trimPathOffset='.5'/>"), 80, 48);
    pixel(full, 30, 36, RED);
    pixel(full, 30, 16, RED);

    Path raw = new Path();
    raw.moveTo(1, 2);
    raw.cubicTo(2, 17, 17, -3, 18, 7);
    raw.lineTo(16, 10);
    raw.lineTo(2, 10);
    raw.close();
    PathMeasure measure = new PathMeasure(raw, false);
    for (int kind = 0; kind < 2; ++kind) {
      for (int i = 0; i < 32; ++i) {
        float start = (i % 8) / 8f, end = (i / 8 + 1) / 5f, shift = i / 32f;
        String style = kind == 0 ? "fillColor='#00f'" : "strokeColor='#00f' strokeWidth='1.5'"
            + " strokeLineCap='round' strokeLineJoin='bevel'";
        VectorDrawable v = art("", "<group translateX='2' scaleX='.75'><path pathData='M1,2 C2,17 17,-3 18,7 L16,10 2,10Z' "
            + style + " trimPathStart='" + start + "' trimPathEnd='" + end + "' trimPathOffset='" + shift
            + "'/></group>");
        float length = measure.getLength();
        float a = (start + shift) % 1 * length, b = (end + shift) % 1 * length;
        Path path = new Path();
        if (b < a) {
          measure.getSegment(a, length, path, true);
          a = 0;
        }
        measure.getSegment(a, b, path, true);
        Bitmap expected = bitmap(64, 32);
        Canvas canvas = new Canvas(expected);
        canvas.scale(64 / 20f, 32 / 12f);
        canvas.translate(2, 0);
        canvas.scale(.75f, 1);
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(BLUE);
        if (kind != 0) {
          paint.setStyle(Paint.Style.STROKE);
          paint.setStrokeCap(Paint.Cap.ROUND);
          paint.setStrokeJoin(Paint.Join.BEVEL);
          paint.setStrokeWidth(1.5f);
        }
        canvas.drawPath(path, paint);
        match(render(v, 64, 32), expected);
      }
    }
  }

  private static void paints() throws Exception {
    VectorDrawable gradient = art("", """
      <group scaleX="2">
        <path pathData="M0,0h10v12h-10z">
          <aapt:attr name="android:fillColor">
            <gradient startX="0" endX="10">
              <item color="#f00" offset="0"/>
              <item color="#0f0" offset=".3"/>
              <item color="#00f" offset="1"/>
            </gradient>
          </aapt:attr>
        </path>
      </group>
      <path pathData="M4,4h6v6h-6z M6,6h2v2h-2z" fillType="evenOdd" fillColor="#fff"/>
      """);
    Bitmap out = render(gradient, 80, 48);
    Bitmap expected = bitmap(80, 48);
    var c = new Canvas(expected);
    var paint = new Paint();
    paint.setShader(new LinearGradient(0, 0, 80, 0, new int[]{RED, GREEN, BLUE},
        new float[]{0, .3f, 1}, Shader.TileMode.CLAMP));
    c.drawRect(0, 0, 80, 48, paint);
    for (int y = 0; y < 48; ++y) {
      for (int x = 0; x < 80; ++x) {
        boolean white = x >= 16 && x < 40 && y >= 16 && y < 40 && !(x >= 24 && x < 32 && y >= 24 && y < 32);
        pixel(out, x, y, white ? -1 : expected.getPixel(x, y));
      }
    }
    VectorDrawable rings = art("", """
      <path pathData="M2,6h16" strokeWidth="2" strokeAlpha="0.5">
        <aapt:attr name="android:strokeColor">
          <gradient type="radial" centerX="10" centerY="6" gradientRadius="4"
              startColor="#f00" endColor="#00f"/>
        </aapt:attr>
      </path>
      """);
    out = render(rings, 100, 60);
    pixel(out, 16, 30, 0x7f0000ff);
    check(Color.red(out.getPixel(50, 30)) > 235);
    var sweep = art("", """
      <path pathData="M0,0H20V12H0Z">
        <aapt:attr name="android:fillColor">
          <gradient type="sweep" centerX="10" centerY="6" startColor="#f00" centerColor="#0f0" endColor="#00f"/>
        </aapt:attr>
      </path>
      """);
    out = render(sweep, 100, 60);
    check(Color.red(out.getPixel(90, 30)) > 248 && Color.blue(out.getPixel(90, 29)) > 248);
    check(Color.green(out.getPixel(10, 30)) > 248);
  }

  private static void states() throws Exception {
    VectorDrawable v = art("", """
      <path pathData="M0,0H20V12H0Z">
        <aapt:attr name="android:fillColor">
          <selector>
            <item android:state_pressed="true" android:color="#00f"/>
            <item android:state_focused="true" android:color="#0f0"/>
            <item android:color="#f00"/>
          </selector>
        </aapt:attr>
      </path>
      """);
    check(v.isStateful() && v.hasFocusStateSpecified());
    pixel(render(v, 32, 16), 21, 7, RED);
    check(v.setState(new int[]{R.attr.state_pressed}));
    pixel(render(v, 32, 16), 21, 7, BLUE);
    check(!v.setState(new int[]{R.attr.state_pressed}));
    v.setChangingConfigurations(123);
    v.setAlpha(201);
    Drawable.ConstantState shared = v.getConstantState();
    check(shared.getChangingConfigurations() == 123 && !shared.canApplyTheme());
    Drawable copy = shared.newDrawable(res);
    check(copy.getAlpha() == 201 && copy.getChangingConfigurations() == 123 && copy.mutate() == copy);
    copy.setAlpha(255);
    pixel(render(copy, 32, 16), 21, 7, RED);
    copy.setState(new int[]{R.attr.state_focused});
    pixel(render(copy, 32, 16), 21, 7, GREEN);
    pixel(render(v, 32, 16), 21, 7, 0xc90000ff);
    var tasks = new java.util.ArrayList<FutureTask<Boolean>>();
    for (int worker = 0; worker < 4; ++worker) {
      int index = worker;
      var task = new FutureTask<>(() -> {
        var other = shared.newDrawable(res);
        other.setAlpha(255);
        for (int k = 0; k < 70; ++k) {
          boolean pressed = ((k + index) & 1) != 0;
          other.setState(new int[]{pressed ? R.attr.state_pressed : R.attr.state_focused});
          if (render(other, 12 + index, 8 + index).getPixel(5, 4) != (pressed ? BLUE : GREEN)) return false;
        }
        return true;
      });
      tasks.add(task);
      new Thread(task).start();
    }
    for (var task : tasks) check(task.get());
  }

  private static int background(Resources.Theme theme) {
    var value = new TypedValue();
    check(theme.resolveAttribute(R.attr.colorBackground, value, true));
    return value.data;
  }
  private static void themes() throws Exception {
    Resources.Theme day = res.newTheme(), night = res.newTheme();
    day.applyStyle(R.style.Theme_Material_Light, true);
    night.applyStyle(R.style.Theme_Material, true);
    int light = background(day), dark = background(night);
    check(light != dark);
    var v = art("", "<group><group>" + solid(RECT, "?android:attr/colorBackground") + "</group></group>");
    check(v.canApplyTheme() && v.getConstantState().canApplyTheme());
    pixel(render(v, 26, 21), 5, 10, 0);
    v.applyTheme(day);
    pixel(render(v, 26, 21), 5, 10, light);
    var darkCopy = v.getConstantState().newDrawable(res, night);
    pixel(render(darkCopy, 26, 21), 5, 10, dark);
    pixel(render(v, 26, 21), 5, 10, light);
    v.applyTheme(night);
    pixel(render(v, 26, 21), 5, 10, dark);

    VectorDrawable fixed = art("opticalInsetLeft='3px' opticalInsetRight='4px'",
        solid(RECT, "@android:color/white"));
    var config = new android.content.res.Configuration(res.getConfiguration());
    config.densityDpi = 2 * res.getDisplayMetrics().densityDpi;
    var high = new Resources(res.getAssets(), res.getDisplayMetrics(), config);
    Drawable expanded = fixed.getConstantState().newDrawable(high);
    check(expanded.getIntrinsicWidth() == 80 && expanded.getIntrinsicHeight() == 48);
    check(expanded.getOpticalInsets().equals(Insets.of(6, 0, 8, 0)));
    check(fixed.getIntrinsicWidth() == 40 && fixed.getOpticalInsets().left == 3);
    pixel(render(expanded, 36, 36), 5, 5, -1);
    var p = xml(START + ">" + solid(RECT, "#0f0") + "</vector>");
    check(p.nextTag() == XmlPullParser.START_TAG);
    VectorDrawable fresh = new VectorDrawable();
    fresh.inflate(res, p, Xml.asAttributeSet(p), day);
    pixel(render(fresh, 8, 8), 4, 4, GREEN);
  }

  private static void packaged() throws Exception {
    var theme = res.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    for (String name : new String[]{"ic_settings_24dp", "ic_lock_open", "progress_static_material",
        "ic_menu_share_material", "btn_checkbox_checked_mtrl", "vector_drawable_progress_bar_large"}) {
      int id = res.getIdentifier(name, "drawable", "android");
      check(id != 0);
      Drawable direct = res.getDrawable(id, theme);
      check(direct instanceof VectorDrawable && direct.getIntrinsicWidth() > 0);
      try (var p = res.getXml(id)) {
        var b = render(direct, 72, 72);
        match(render(Drawable.createFromXml(res, p, theme), 72, 72), b);
        check(b.sameAs(bitmap(72, 72)) == name.startsWith("vector_drawable_progress"));
        match(render(direct.getConstantState().newDrawable(res, theme), 72, 72), b);
      }
    }
  }

  private static void invalidXml() throws Exception {
    for (String source : new String[]{
        START + "></vector>", START + "><group/></vector>",
        START.replace("viewportWidth='20'", "viewportWidth='0'") + "><path/></vector>",
        START.replace("width='40px'", "width='-1px'") + "><path/></vector>",
        START + "><path pathData='M1 1Z0' fillColor='#f00'/></vector>",
        START + "><path pathData='M1 2'><aapt:attr name='android:fillColor'><gradient type='radial'/>"
            + "</aapt:attr></path></vector>"}) {
      try {
        Drawable.createFromXml(res, xml(source));
        throw new AssertionError("Accepted " + source);
      } catch (XmlPullParserException expected) {
        ++checks;
      }
    }
  }

  private static void repeatDraws() throws Exception {
    Path path = new Path();
    path.moveTo(14, 22);
    path.cubicTo(20, 2, 27, 47, 36, 23);
    path.lineTo(40, 8);
    Paint pen = new Paint(Paint.ANTI_ALIAS_FLAG);
    pen.setColor(0xff306bbe);
    pen.setStyle(Paint.Style.STROKE);
    pen.setStrokeWidth(3);
    Bitmap a = bitmap(64, 56), b = bitmap(64, 56);
    Canvas reusable = new Canvas(a);
    for (int i = 0; i < 100; ++i) {
      int background = i % 3 == 0 ? 0 : i % 3 == 1 ? 0xff772244 : 0x803322aa;
      a.eraseColor(background);
      b.eraseColor(background);
      if (i == 19) path.offset(1, 0);
      if (i == 36) pen.setStrokeCap(Paint.Cap.SQUARE);
      if (i == 50) pen.setColor(0xff115588);
      if (i == 82) pen.setPathEffect(new DashPathEffect(new float[]{8, 6}, 1));
      for (Canvas c : new Canvas[]{reusable, new Canvas(b)}) {
        c.save();
        if (i >= 20 && i < 35) c.translate(.5f, .25f);
        if (i >= 37 && i < 49) c.translate(-19, 0);
        c.translate(i % 3, i % 5);
        if (i >= 55 && i < 73) c.rotate(i < 64 ? 23 : -15, 32, 28);
        if (i == 16 || i == 74) c.clipRect(10, 3, 22, 38);
        c.drawPath(path, pen);
        c.restore();
      }
      check(a.sameAs(b));
    }
    var source = bitmap(16, 16);
    for (int k = 0; k < 256; ++k) source.setPixel(k % 16, k / 16, k << 24 | 0x225577);
    Paint tint = new Paint(Paint.FILTER_BITMAP_FLAG);
    for (int i = 0; i < 64; ++i) {
      a.eraseColor(i * 37146891);
      b.eraseColor(i * 37146891);
      tint.setAlpha(i * 37 & 255);
      int color = (i * 317 << 24) | 0x6ea032;
      tint.setColorFilter((i & 1) == 0
          ? new BlendModeColorFilter(color, i % 4 == 0 ? BlendMode.SRC_IN : BlendMode.SRC_ATOP)
          : new PorterDuffColorFilter(color, i % 4 == 1 ? PorterDuff.Mode.SRC_IN : PorterDuff.Mode.SRC_ATOP));
      int x = i - 9, y = 2 * i % 51;
      Canvas fresh = new Canvas(b);
      for (Canvas c : new Canvas[]{reusable, fresh}) {
        c.save();
        if (i % 3 == 1) c.clipRect(7, 3, 42, 39);
        if (c == reusable) c.drawBitmap(source, x, y, tint);
        else c.drawBitmap(source, null, new Rect(x, y, x + 16, y + 16), tint);
        c.restore();
      }
      check(a.sameAs(b));
    }
    var badge = art("", solid("M4 3L16 3 12 10 4 7Z", "#89ab"));
    for (int i = 0; i < 96; ++i) {
      int size = i >= 80 || i < 64 ? 48 : 28;
      int x = i % 21 - 6;
      a.eraseColor(i * 37146891);
      b.eraseColor(i * 37146891);
      for (var dest : new Bitmap[]{a, b}) {
        Drawable d = dest == a ? badge : badge.getConstantState().newDrawable(res);
        d.setBounds(x, 1, x + size, 1 + size);
        d.setAlpha(i * 73 & 255);
        d.setColorFilter(i >= 27 && i < 39
            ? new PorterDuffColorFilter(RED, PorterDuff.Mode.SRC) : null);
        var c = new Canvas(dest);
        if (i % 8 == 5) c.rotate(14, 10, 16);
        if (i % 8 == 6) c.translate(.5f, .25f);
        if (i % 8 == 7) c.clipRect(12, 13, 37, 46);
        d.draw(c);
      }
      check(a.sameAs(b));
    }
    VectorDrawable v = art("", solid(RECT, "#f00"));
    for (int size : new int[]{24, 48, 24}) pixel(render(v, size, size), 9, 10, RED);
    var p = xml(START + ">" + solid(RECT, "#0f0") + "</vector>");
    p.nextTag();
    v.inflate(res, p, Xml.asAttributeSet(p), null);
    for (int size : new int[]{48, 24, 48}) pixel(render(v, size, size), 9, 10, GREEN);
  }

  public static void main(String[] args) throws Exception {
    groups();
    opacity();
    trims();
    paints();
    states();
    themes();
    packaged();
    invalidXml();
    repeatDraws();
    System.out.println("CASES vector checks " + checks);
  }
}
