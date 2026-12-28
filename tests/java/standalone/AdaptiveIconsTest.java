import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.*;
import android.util.Xml;
import java.io.StringReader;

/** SDK-only tests for the separate layer viewport and display mask. */
public final class AdaptiveIconsTest {
  static final int RED = 0xffeb2468, BLUE = 0xff1563da;
  static int checks;
  static void check(boolean value) {
    if (!value) throw new AssertionError("adaptive icon " + checks);
    ++checks;
  }
  static Bitmap draw(Drawable d) {
    Bitmap bitmap = Bitmap.createBitmap(96, 89, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(bitmap);
    int count = canvas.getSaveCount();
    d.draw(canvas);
    check(canvas.getSaveCount() == count);
    return bitmap;
  }
  static class Probe extends ColorDrawable {
    int draws;
    boolean change;
    Probe(int color) { super(color); }
    @Override public int getIntrinsicWidth() { return 108; }
    @Override public int getIntrinsicHeight() { return 54; }
    @Override public void draw(Canvas c) {
      ++draws;
      super.draw(c);
      if (change) { change = false; setColor(BLUE); }
    }
  }
  static void bounds() {
    Probe back = new Probe(RED);
    ColorDrawable mono = new ColorDrawable(BLUE);
    var d = new AdaptiveIconDrawable(back, null, mono);
    check(d.getBackground() == back && d.getForeground() == null && d.getMonochrome() == mono);
    check(d.getIntrinsicWidth() == 72 && d.getIntrinsicHeight() == 36);
    check(AdaptiveIconDrawable.getExtraInsetFraction() == .25f);
    check(back.getCallback() == d);
    check(draw(d).getPixel(40, 40) == 0 && back.draws == 0);
    d.setBounds(8, 16, 80, 52);
    check(back.getBounds().equals(new Rect(-18, -9, 90, 45)));
    RectF box = new RectF();
    d.getIconMask().computeBounds(box, true);
    check(Math.abs(box.centerX() - 44) < 1 && Math.abs(box.centerY() - 34) < 1);
    d.getIconMask().reset();
    check(!d.getIconMask().isEmpty());
    Outline outline = new Outline();
    d.getOutline(outline);
    check(!outline.isEmpty() && outline.getAlpha() == 1);
    Region outside = d.getTransparentRegion();
    check(d.getOpacity() == PixelFormat.TRANSLUCENT);
    check(outside.contains(8, 16) && !outside.contains(44, 34));
    Bitmap b = draw(d);
    check(b.getPixel(44, 34) == RED && b.getPixel(8, 16) == 0);
    int partial = 0;
    for (int y = 0; y < 89; y++) for (int x = 0; x < 96; x++) {
      if (!d.getBounds().contains(x, y)) check(b.getPixel(x, y) == 0);
      int a = Color.alpha(b.getPixel(x, y));
      if (a > 0 && a < 255) ++partial;
    }
    check(partial > 20);
    check(b.sameAs(draw(d)) && back.draws == 1);
    d.setAlpha(0);
    check(d.getOpacity() == PixelFormat.TRANSPARENT && draw(d).getPixel(44, 34) == 0);
    d.setAlpha(103);
    check(d.getAlpha() == 103 && Color.alpha(draw(d).getPixel(44, 34)) == 103);
    check(back.draws == 1 && back.getAlpha() == 255);
    d.setAlpha(255);
    back.change = true;
    back.invalidateSelf();
    check(draw(d).getPixel(44, 34) == RED);
    check(draw(d).getPixel(44, 34) == BLUE && back.draws == 3);
    d.setBounds(24, 28, 88, 76);
    check(draw(d).getPixel(80, 52) == BLUE && draw(d).getPixel(20, 34) == 0);
    d.setBounds(0, 0, 0, 0);
    check(d.getIconMask().isEmpty() && draw(d).getPixel(44, 34) == 0);
    d.setBounds(-1000, -1000, 1100, 1100);
    check(draw(d).getPixel(44, 34) == BLUE);
  }
  static void moves() {
    Probe back = new Probe(RED);
    var icon = new AdaptiveIconDrawable(back, null);
    icon.setBounds(0, 0, 48, 48);
    Bitmap initial = draw(icon);
    check(initial.sameAs(draw(icon)) && initial.sameAs(draw(icon)));
    int[] invalidations = {0};
    Drawable.Callback callback = new Drawable.Callback() {
      @Override public void invalidateDrawable(Drawable who) {
        check(who == icon);
        ++invalidations[0];
      }
      @Override public void scheduleDrawable(Drawable who, Runnable work, long when) {}
      @Override public void unscheduleDrawable(Drawable who, Runnable work) {}
    };
    icon.setCallback(callback);
    for (int i = 1; i <= 30; ++i) {
      icon.setBounds(i, 2, i + 48, 50);
      Bitmap moved = draw(icon);
      check(invalidations[0] == i);
      RectF box = new RectF();
      icon.getIconMask().computeBounds(box, true);
      check(Math.abs(box.centerX() - (i + 24)) < 1 && Math.abs(box.centerY() - 26) < 1);
      for (int y = 0; y < 48; ++y) for (int x = 0; x < 48; ++x)
        check(moved.getPixel(i + x, y + 2) == initial.getPixel(x, y));
      check(moved.getPixel(i - 1, 25) == 0 && moved.getPixel(i + 48, 25) == 0);
    }
    check(back.draws == 1 && icon.getCallback() == callback);
    for (int color : new int[] {BLUE, 0, RED, 0x40663311, 0, BLUE}) {
      back.setColor(color);
      icon.setBounds(10, 4, 58, 52);
      Bitmap changed = draw(icon);
      check(changed.getPixel(34, 28) == color || color == 0x40663311 && Color.alpha(changed.getPixel(34, 28)) == 64);
      for (int i = 0; i < 5; ++i) check(changed.sameAs(draw(icon)));
    }
    // Drawable holds the owner weakly. Keep it alive through all six
    // color changes and the move to (10, 4) that accompanies the first.
    java.lang.ref.Reference.reachabilityFence(callback);
    check(back.draws == 7 && invalidations[0] == 37);
    Drawable.Callback resize = new Drawable.Callback() {
      @Override public void invalidateDrawable(Drawable who) {
        ++invalidations[0];
        who.setCallback(null);
        who.setBounds(0, 0, 8, 8);
      }
      @Override public void scheduleDrawable(Drawable who, Runnable work, long when) {}
      @Override public void unscheduleDrawable(Drawable who, Runnable work) {}
    };
    invalidations[0] = 0;
    icon.setCallback(resize);
    icon.setBounds(16, 4, 64, 52);
    java.lang.ref.Reference.reachabilityFence(resize);
    check(invalidations[0] == 1);
    check(icon.getBounds().equals(new Rect(16, 4, 64, 52)));
    check(back.getBounds().equals(new Rect(-12, -12, 60, 60)));
    check(draw(icon).getPixel(40, 28) == BLUE);
    // A subclass may use screen coordinates in its own bounds handling.
    class Custom extends AdaptiveIconDrawable {
      int changes;
      Custom() { super(new ColorDrawable(BLUE), null); }
      @Override protected void onBoundsChange(Rect bounds) { ++changes; super.onBoundsChange(bounds); }
    }
    Custom custom = new Custom();
    custom.setBounds(0, 2, 48, 50);
    draw(custom);
    int prior = custom.changes;
    custom.setBounds(2, 2, 50, 50);
    check(custom.changes == prior + 1);
  }
  static void resizeFromLayerCallback() {
    var back = new ColorDrawable(BLUE);
    var front = new ColorDrawable(0x55881122);
    var icon = new AdaptiveIconDrawable(back, front);
    icon.setBounds(0, 0, 24, 24);
    draw(icon);
    Drawable.Callback owner = new Drawable.Callback() {
      @Override public void invalidateDrawable(Drawable who) {
        if (who.getBounds().width() == 64) {
          who.setCallback(null);
          who.setBounds(4, 5, 44, 45);
        }
      }
      @Override public void scheduleDrawable(Drawable who, Runnable r, long when) {}
      @Override public void unscheduleDrawable(Drawable who, Runnable r) {}
    };
    icon.setCallback(owner);
    icon.setBounds(0, 0, 64, 64);
    java.lang.ref.Reference.reachabilityFence(owner);
    // An owner can resize the icon when it hears of a layer invalidation.
    // Both children and the mask must use the final bounds.
    var reference = new AdaptiveIconDrawable(new ColorDrawable(BLUE), new ColorDrawable(0x55881122));
    check(icon.getBounds().equals(new Rect(4, 5, 44, 45)));
    reference.setBounds(icon.getBounds());
    check(back.getBounds().equals(reference.getBackground().getBounds()));
    check(front.getBounds().equals(reference.getForeground().getBounds()));
    for (int i = 0; i < 5; ++i) check(draw(icon).sameAs(draw(reference)));
  }
  static void resizeFromChildBounds() {
    class Layer extends ColorDrawable {
      Layer() { super(RED); }
      @Override protected void onBoundsChange(Rect bounds) {
        super.onBoundsChange(bounds);
        if (bounds.width() == 96) ((Drawable) getCallback()).setBounds(8, 6, 40, 38);
      }
    }
    var back = new Layer();
    var icon = new AdaptiveIconDrawable(back, new ColorDrawable(0x44993355));
    icon.setBounds(0, 0, 64, 64);
    var reference = new AdaptiveIconDrawable(new ColorDrawable(RED), new ColorDrawable(0x44993355));
    reference.setBounds(8, 6, 40, 38);
    check(icon.getBounds().equals(reference.getBounds()));
    check(back.getBounds().equals(reference.getBackground().getBounds()));
    check(icon.getForeground().getBounds().equals(reference.getForeground().getBounds()));
    check(draw(icon).sameAs(draw(reference)));
  }
  static void resizeDuringDraw() {
    class Changing extends ColorDrawable {
      boolean first = true;
      Changing() { super(RED); }
      @Override public void draw(Canvas canvas) {
        super.draw(canvas);
        if (first) {
          first = false;
          ((Drawable) getCallback()).setBounds(36, 31, 76, 71);
        }
      }
    }
    var icon = new AdaptiveIconDrawable(new Changing(), null);
    icon.setBounds(2, 3, 66, 67);
    // A resize discarded the old buffer. No untextured mask should be drawn.
    check(draw(icon).getPixel(56, 51) == 0);
    var reference = new AdaptiveIconDrawable(new ColorDrawable(RED), null);
    reference.setBounds(36, 31, 76, 71);
    Bitmap expected = draw(reference);
    for (int i = 0; i < 5; ++i) check(draw(icon).sameAs(expected));
  }
  static void density() {
    var layer = new ColorDrawable() {
      int draws;
      @Override public void draw(Canvas c) {
        ++draws;
        c.drawColor(c.getDensity() == 160 ? RED : BLUE);
      }
    };
    var icon = new AdaptiveIconDrawable(layer, null);
    icon.setBounds(4, 4, 52, 52);
    int changes = 0;
    for (int dpi : new int[] {160, 320, 160, 480, 160}) {
      ++changes;
      Bitmap output = Bitmap.createBitmap(60, 60, Bitmap.Config.ARGB_8888);
      output.setDensity(dpi);
      Canvas canvas = new Canvas(output);
      for (int i = 0; i < 6; ++i) {
        output.eraseColor(0);
        icon.draw(canvas);
        check(output.getPixel(28, 28) == (dpi == 160 ? RED : BLUE));
        check(output.getPixel(4, 4) == 0 && layer.draws == changes);
      }
    }
  }
  static void states() {
    ColorDrawable back = new ColorDrawable(BLUE);
    ColorDrawable front = new ColorDrawable(RED);
    var d = new AdaptiveIconDrawable(back, front, new ColorDrawable(BLUE));
    d.setBounds(10, 10, 70, 70);
    check(draw(d).getPixel(40, 40) == RED);
    d.setTintList(new ColorStateList(new int[][] {{android.R.attr.state_focused}, {}}, new int[] {BLUE, RED}));
    check(d.isStateful() && d.hasFocusStateSpecified());
    check(d.setState(new int[] {android.R.attr.state_focused}));
    check(draw(d).getPixel(40, 40) == BLUE);
    d.setLevel(901);
    d.setLayoutDirection(1);
    d.setVisible(false, false);
    d.setAutoMirrored(true);
    d.setHotspotBounds(2, 4, 6, 8);
    Rect out = new Rect();
    back.getHotspotBounds(out);
    check(out.equals(new Rect(2, 4, 6, 8)));
    check(!front.isVisible() && back.getLevel() == 901 && front.getLayoutDirection() == 1);
    d.setOpacity(PixelFormat.TRANSLUCENT);
    var clone = (AdaptiveIconDrawable) d.getConstantState().newDrawable().mutate();
    check(clone.getForeground() != front && clone.getBackground() != back);
    check(clone.isAutoMirrored() && clone.getOpacity() == PixelFormat.TRANSLUCENT);
    check(clone.getMonochrome() != d.getMonochrome() && clone.getMonochrome() != null);
    clone.setBounds(0, 0, 80, 80);
    clone.setTint(0xff00ff00);
    check(draw(clone).getPixel(40, 40) == 0xff00ff00);
    check(draw(d).getPixel(40, 40) == BLUE && front.getCallback() == d);
  }
  static void transformedLayers() {
    var layer = new ColorDrawable(RED);
    var icon = new AdaptiveIconDrawable(layer, null);
    icon.setBounds(8, 7, 72, 68);
    Bitmap[] images = {Bitmap.createBitmap(97, 93, Bitmap.Config.ARGB_8888),
        Bitmap.createBitmap(97, 93, Bitmap.Config.ARGB_8888)};
    Canvas[] canvases = {new Canvas(images[0]), new Canvas(images[1])};
    for (int i = 0; i < 48; ++i) {
      int slot = (i / 4) % 2;
      images[slot].eraseColor(0x57412731);
      if (i % 10 == 0) layer.setColor(layer.getColor() == RED ? BLUE : RED);
      icon.setAlpha(88 + i % 40);
      var fresh = new AdaptiveIconDrawable(new ColorDrawable(layer.getColor()), null);
      fresh.setAlpha(icon.getAlpha());
      fresh.setBounds(icon.getBounds());
      var expected = Bitmap.createBitmap(97, 93, Bitmap.Config.ARGB_8888);
      expected.eraseColor(0x57412731);
      Canvas reference = new Canvas(expected);
      for (Canvas c : new Canvas[]{canvases[slot], reference}) {
        int saved = c.save();
        if (slot == 0) c.rotate(17, 40, 40);
        else c.scale(1.16f, 1.08f);
        if (i % 3 == 0) c.clipRect(11, 19, 68, 62);
        (c == reference ? fresh : icon).draw(c);
        c.restoreToCount(saved);
      }
      check(images[slot].sameAs(expected));
    }
  }
  static Bitmap scaled(Bitmap image) {
    Bitmap out = Bitmap.createBitmap(73, 71, Bitmap.Config.ARGB_8888);
    new Canvas(out).drawBitmap(image, null, new Rect(1, 3, 70, 66), new Paint(Paint.FILTER_BITMAP_FLAG));
    return out;
  }
  static void editableArtwork(String name, String type, int dpi, int orientation, int sourceDpi) {
    Resources system = Resources.getSystem();
    var metrics = new android.util.DisplayMetrics();
    metrics.setTo(system.getDisplayMetrics());
    var config = new Configuration(system.getConfiguration());
    config.orientation = orientation;
    metrics.densityDpi = config.densityDpi = dpi;
    metrics.density = dpi / 160f;
    var r = new Resources(system.getAssets(), metrics, config);
    int id = r.getIdentifier(name, type, "android");
    check(id != 0);
    Bitmap image = ((BitmapDrawable) r.getDrawable(id, null)).getBitmap();
    Bitmap sibling = ((BitmapDrawable) r.getDrawable(id, null)).getBitmap();
    // A landscape-specific 120 dpi resource wins even over an exact
    // density match. Keep the selected raster and scale only during draw.
    var options = new BitmapFactory.Options();
    options.inScaled = false;
    Bitmap reference = BitmapFactory.decodeResource(r, id, options);
    check(image.getDensity() == sourceDpi && reference.getDensity() == sourceDpi);
    check(reference.sameAs(image));
    Matrix rotation = new Matrix();
    rotation.setRotate(27);
    int w = image.getWidth(), h = image.getHeight();
    check(Bitmap.createBitmap(image, 0, 0, w, h, rotation, true)
        .sameAs(Bitmap.createBitmap(reference, 0, 0, w, h, rotation, true)));
    check(Bitmap.createScaledBitmap(image, 51, 47, false).sameAs(Bitmap.createScaledBitmap(reference, 51, 47, false)));
    int stride = w + 2;
    int[] rows = new int[stride * h];
    int[] compare = new int[rows.length];
    int offset = stride * (h - 1) + 1;
    image.getPixels(rows, offset, -stride, 1, 0, w - 2, h);
    reference.getPixels(compare, offset, -stride, 1, 0, w - 2, h);
    check(java.util.Arrays.equals(rows, compare));
    sibling.getPixels(rows, offset, -stride, 1, 0, w - 2, h);
    check(java.util.Arrays.equals(rows, compare));
    Bitmap original = scaled(reference);
    check(original.sameAs(scaled(image)));
    // A canvas can outlive several reads of its bitmap. Every draw has
    // to see the latest writes, while a second resource stays unchanged.
    Canvas edit = new Canvas(image), other = new Canvas(reference);
    for (int color : new int[]{0x804080ff, 0xffa04020, 0x60000000}) {
      edit.drawColor(color);
      other.drawColor(color);
      check(image.sameAs(reference) && scaled(image).sameAs(scaled(reference)));
      check(!original.sameAs(scaled(image)) && original.sameAs(scaled(sibling)));
    }
  }
  static void xml() throws Exception {
    Resources r = Resources.getSystem();
    var xml = Xml.newPullParser();
    xml.setInput(new StringReader("""
        <adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
          <background android:drawable="#ff0000"/>
          <foreground><inset android:inset="40%"><color android:color="#0000ff"/></inset></foreground>
          <monochrome android:drawable="#ffffff"/>
        </adaptive-icon>"""));
    AdaptiveIconDrawable d = (AdaptiveIconDrawable) Drawable.createFromXml(r, xml);
    d.setBounds(8, 8, 80, 80);
    check(d.getForeground() instanceof InsetDrawable && d.getMonochrome() instanceof ColorDrawable);
    Bitmap b = draw(d);
    check(b.getPixel(44, 44) == 0xff0000ff && b.getPixel(22, 44) == 0xffff0000);
    int count = 0;
    for (String name : new String[] {"sym_def_app_icon", "sym_app_on_sd_unavailable_icon",
        "ic_accessibility_color_correction", "ic_accessibility_color_inversion",
        "ic_accessibility_magnification", "ic_accessibility_one_handed", "ic_accessibility_reduce_bright_colors"}) {
      int id = r.getIdentifier(name, "drawable", "android");
      if (id == 0) continue;
      Drawable loaded = r.getDrawable(id, null);
      if (!(loaded instanceof AdaptiveIconDrawable icon)) continue;
      ++count;
      check(icon.getForeground() != null && icon.getBackground() != null);
      icon.setBounds(4, 4, 84, 84);
      Bitmap image = draw(icon);
      check(image.getPixel(4, 4) == 0 && Color.alpha(image.getPixel(44, 44)) != 0);
      try (var parser = r.getXml(id)) {
        Drawable parsed = Drawable.createFromXml(r, parser);
        parsed.setBounds(icon.getBounds());
        check(draw(parsed).sameAs(image));
      }
    }
    check(count >= 6);
  }
  public static void main(String[] args) throws Exception {
    bounds();
    moves();
    resizeDuringDraw();
    resizeFromLayerCallback();
    resizeFromChildBounds();
    density();
    states();
    xml();
    transformedLayers();
    editableArtwork("sym_def_app_icon_foreground", "mipmap", 320, Configuration.ORIENTATION_PORTRAIT, 320);
    // aapt2 keeps the generic xhdpi raster on x64 hosts. The full
    // framework also contains mdpi. Check the packaged file directly,
    // independently of the density selector under test.
    boolean mdpi = AdaptiveIconsTest.class.getResource(
        "/venture/android-32/res/drawable-mdpi-v4/ic_jog_dial_sound_on.png") != null;
    editableArtwork("ic_jog_dial_sound_on", "drawable", 160, Configuration.ORIENTATION_PORTRAIT, mdpi ? 160 : 320);
    editableArtwork("ic_jog_dial_sound_on", "drawable", 160, Configuration.ORIENTATION_LANDSCAPE, 120);
    editableArtwork("ic_jog_dial_sound_on", "drawable", 320, Configuration.ORIENTATION_PORTRAIT, 320);
    editableArtwork("ic_jog_dial_sound_on", "drawable", 320, Configuration.ORIENTATION_LANDSCAPE, 120);
    System.out.println("CASES adaptive icons " + checks);
  }
}
