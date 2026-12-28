import android.R;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Animatable2;
import android.graphics.drawable.AnimatedVectorDrawable;
import android.graphics.drawable.Drawable;
import android.util.Xml;
import java.io.ByteArrayInputStream;
import java.io.InputStream;
import java.io.StringReader;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import static android.util.TypedValue.*;

/** SDK client covering independent copies, initial poses and Android's packaged artwork. */
public final class AnimatedVectorsTest {
  private static int checks;
  static void check(boolean ok) {
    if (!ok) throw new AssertionError("animated vector " + checks);
    ++checks;
  }

  // A compiled objectAnimator. Keep the platform attribute IDs and types so
  // this exercises the same resource path as a packaged animation.
  static byte[] animator(String name, int kind, int from, int to, String first, String last, int delay, int repeat) {
    String[] strings = {"propertyName", "duration", "interpolator", "valueType", "valueFrom",
        "valueTo", "startOffset", "repeatCount", "objectAnimator", name, first, last,
        "http://schemas.android.com/apk/res/android"};
    int[] ids = {R.attr.propertyName, R.attr.duration, R.attr.interpolator, R.attr.valueType,
        R.attr.valueFrom, R.attr.valueTo, R.attr.startOffset, R.attr.repeatCount};
    int type = kind == 2 ? TYPE_STRING : kind == 3 ? TYPE_INT_COLOR_ARGB8 : TYPE_FLOAT;
    int[] types = {TYPE_STRING, TYPE_INT_DEC, TYPE_REFERENCE, TYPE_INT_DEC, type, type, TYPE_INT_DEC, TYPE_INT_DEC};
    int[] values = {9, 100, R.interpolator.linear, kind, kind == 2 ? 10 : from, kind == 2 ? 11 : to, delay, repeat};
    ByteBuffer b = ByteBuffer.allocate(4096).order(ByteOrder.LITTLE_ENDIAN);
    b.putInt(0x00080003).putInt(0);
    int pool = b.position(), base = pool + 28 + 4 * strings.length;
    b.putInt(0x001c0001).putInt(0).putInt(strings.length).putInt(0).putInt(0).putInt(base - pool).putInt(0);
    b.position(base);
    for (int i = 0; i < strings.length; i++) {
      b.putInt(pool + 28 + i * 4, b.position() - base);
      b.putShort((short) strings[i].length());
      for (char c : strings[i].toCharArray()) b.putChar(c);
      b.putChar((char) 0);
    }
    while (b.position() % 4 != 0) b.put((byte) 0);
    b.putInt(pool + 4, b.position() - pool);
    b.putInt(0x00080180).putInt(8 + 4 * ids.length);
    for (int id : ids) b.putInt(id);
    b.putInt(0x00100102).putInt(36 + ids.length * 20).putInt(1).putInt(-1);
    b.putInt(-1).putInt(8).putInt(0x00140014).putInt(ids.length).putInt(0);
    for (int i = 0; i < ids.length; ++i)
      b.putInt(12).putInt(i).putInt(-1).putInt(8 | types[i] << 24).putInt(values[i]);
    b.putInt(0x00100103).putInt(24).putInt(1).putInt(-1).putInt(-1).putInt(8);
    b.putInt(4, b.position());
    return Arrays.copyOf(b.array(), b.position());
  }

  static byte[] motion(String name, float from, float to) {
    return animator(name, 0, Float.floatToIntBits(from), Float.floatToIntBits(to), "", "", 0, 0);
  }
  static final String PATH = "M1,2H7V9H1Z", OTHER = "M9,2H15V9H9Z";
  static final String PICTURE = "<vector android:name='root' android:width='24px' android:height='12px' "
      + "android:viewportWidth='24' android:viewportHeight='12'><group android:name='row'>"
      + "<path android:name='mark' android:fillColor='#ff0000' android:pathData='" + PATH + "'/>"
      + "</group></vector>";
  static final int BASE = 0x7f0b1000;

  static AnimatedVectorDrawable icon(String picture, String[] names, byte[]... animations) throws Exception {
    Resources resources = new Resources(Resources.getSystem().getAssets(), null, null) {
      @Override public InputStream openRawResource(int id) {
        int n = id - BASE;
        if (n >= 0 && n < animations.length) return new ByteArrayInputStream(animations[n]);
        return super.openRawResource(id);
      }
    };
    StringBuilder xml = new StringBuilder("<animated-vector xmlns:android='http://schemas.android.com/apk/res/android'>");
    xml.append(picture);
    for (int i = 0; i < names.length; ++i)
      xml.append("<target android:name='").append(names[i]).append("' android:animation='@")
          .append(BASE+i).append("'/>");
    xml.append("</animated-vector>");
    XmlPullParser parser = Xml.newPullParser();
    parser.setInput(new StringReader(xml.toString()));
    var result = (AnimatedVectorDrawable) Drawable.createFromXml(resources, parser);
    check(parser.getEventType() == XmlPullParser.END_TAG && parser.getDepth() == 1);
    return result;
  }

  static Bitmap render(Drawable d, int scale) {
    Bitmap picture = Bitmap.createBitmap(24 * scale, 12 * scale, Bitmap.Config.ARGB_8888);
    d.setBounds(0, 0, picture.getWidth(), picture.getHeight());
    Canvas canvas = new Canvas(picture);
    int before = canvas.getSaveCount();
    d.draw(canvas);
    check(before == canvas.getSaveCount());
    return picture;
  }
  static void rect(Drawable d, int x0, int x1, int color) {
    for (int s : new int[]{1, 2, 3, 1}) {
      Bitmap b = render(d, s);
      for (int y = 0; y < b.getHeight(); ++y)
        for (int x = 0; x < b.getWidth(); ++x)
          check(b.getPixel(x, y) == (x / s >= x0 && x / s < x1 && y / s >= 2 && y / s < 9 ? color : 0));
    }
  }

  static AnimatedVectorDrawable moving() throws Exception {
    return icon(PICTURE, new String[]{"row", "mark", "mark"}, motion("translateX", 3, 7),
        animator("pathData", 2, 0, 0, OTHER, PATH, 0, 0),
        animator("fillColor", 3, 0xff00ff00, 0xff0000ff, "", "", 0, 0));
  }

  private static void copies() throws Exception {
    var a = moving();
    check(a.getIntrinsicWidth() == 24 && a.getIntrinsicHeight() == 12 && !a.isRunning());
    var copy = (AnimatedVectorDrawable) a.getConstantState().newDrawable(Resources.getSystem());
    Animatable2 callbacks = a;
    var events = new Animatable2.AnimationCallback() {
      @Override public void onAnimationStart(Drawable d) { throw new AssertionError("reset started"); }
      @Override public void onAnimationEnd(Drawable d) { throw new AssertionError("reset ended"); }
    };
    callbacks.registerAnimationCallback(events);
    callbacks.registerAnimationCallback(events);
    rect(a, 1, 7, 0xffff0000);
    a.reset();
    rect(a, 12, 18, 0xff00ff00);
    rect(copy, 1, 7, 0xffff0000);
    rect(a.getConstantState().newDrawable(), 1, 7, 0xffff0000);
    check(callbacks.unregisterAnimationCallback(events) && !callbacks.unregisterAnimationCallback(events));
    copy.reset();
    copy.setTint(0xffff00ff);
    rect(copy, 12, 18, 0xffff00ff);
    rect(a, 12, 18, 0xff00ff00);
    a.setAutoMirrored(true);
    check(a.isAutoMirrored() && !copy.isAutoMirrored());
    a.setLayoutDirection(android.view.View.LAYOUT_DIRECTION_RTL);
    rect(a, 6, 12, 0xff00ff00);
    check(!a.isRunning() && a.mutate() == a);
    check(a.setVisible(false, false) && !a.setVisible(false, false));
    check(a.setVisible(true, true));
    callbacks.clearAnimationCallbacks();
  }

  private static void trims() throws Exception {
    String line = PICTURE.replace("android:fillColor='#ff0000'",
        "android:strokeColor='#0000ff' android:strokeWidth='2'").replace(PATH, "M0,6H24");
    var d = icon(line, new String[]{"mark", "mark", "mark"},
        motion("trimPathStart", .75f, .25f), motion("trimPathEnd", .25f, .75f), motion("strokeWidth", 4, 2));
    d.reset();
    var b = render(d, 2);
    for (int y = 0; y < 24; y++)
      for (int x = 0; x < 48; x++)
        check(b.getPixel(x, y) == (y >= 8 && y < 16 && (x < 12 || x >= 36) ? 0xff0000ff : 0));
    var transparent = icon(PICTURE, new String[]{"root"}, motion("alpha", .5f, 1));
    transparent.reset();
    check(transparent.getAlpha() == 127);
    rect(transparent, 1, 7, 0x7fff0000);
  }

  // Until the animator supplies a color a path can be invisible. Its
  // independently specified opacity still participates in the first frame.
  private static void hiddenColors() throws Exception {
    String empty = PICTURE.replace("android:fillColor='#ff0000'", "android:fillAlpha='0.5'");
    var fill = icon(empty, new String[]{"mark"},
        animator("fillColor", 3, 0xff00ff00, 0xff0000ff, "", "", 0, 0));
    rect(fill, 1, 7, 0);
    fill.reset();
    rect(fill, 1, 7, 0x7f00ff00);
    String line = empty.replace(PATH, "M0,6H24").replace("fillAlpha='0.5'", "strokeAlpha='0.25' android:strokeWidth='2'");
    var stroke = icon(line, new String[]{"mark"},
        animator("strokeColor", 3, 0xff0000ff, 0xff00ff00, "", "", 0, 0));
    stroke.reset();
    var pixels = render(stroke, 2);
    for (int y = 0; y < 24; ++y)
      for (int x = 0; x < 48; ++x)
        check(pixels.getPixel(x, y) == (y >= 10 && y < 14 ? 0x3f0000ff : 0));
  }

  private static void resources() throws Exception {
    Resources r = Resources.getSystem();
    for (String name : new String[]{"ft_avd_toarrow_animation", "ft_avd_tooverflow_animation"}) {
      int id = r.getIdentifier(name, "drawable", "android");
      check(id != 0);
      Drawable icon = r.getDrawable(id, r.newTheme());
      check(icon instanceof AnimatedVectorDrawable);
      AnimatedVectorDrawable art = (AnimatedVectorDrawable) icon;
      art.reset();
      check(art.getIntrinsicWidth() > 0 && art.getIntrinsicHeight() > 0);
      render(art, 2);
      var other = new AnimatedVectorDrawable();
      try (var parser = r.getXml(id)) {
        parser.nextTag();
        other.inflate(r, parser, parser, r.newTheme());
      }
      other.reset();
      check(render(other, 2).sameAs(render(art, 2)));
    }
    try {
      icon("<color android:color='#ff0000'/>", new String[]{});
      throw new AssertionError("accepted a non-vector");
    } catch (XmlPullParserException expected) { ++checks; }
  }

  public static void main(String[] args) throws Exception {
    copies();
    trims();
    hiddenColors();
    resources();
    System.out.println("CASES animated vector " + checks);
  }
}
