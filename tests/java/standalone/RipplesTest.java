import android.R;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.*;
import android.util.Xml;
import java.io.StringReader;

/** Public SDK coverage for bounds, masks, state propagation and ripple resources. */
public final class RipplesTest {
  private static final int TINT = 0x603399cc, BASE = 0xffc93208;
  private static final int[] DOWN = {R.attr.state_enabled, R.attr.state_pressed};
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("ripple " + checks);
    ++checks;
  }
  static Bitmap frame(RippleDrawable d) {
    Bitmap b = Bitmap.createBitmap(84, 65, Bitmap.Config.ARGB_8888);
    Canvas c = new Canvas(b);
    int n = c.getSaveCount();
    d.draw(c);
    check(c.getSaveCount() == n);
    return b;
  }
  private static Bitmap state(RippleDrawable d, int... flags) {
    d.setState(flags);
    d.jumpToCurrentState();
    return frame(d);
  }
  private static void borderless() {
    var r = new RippleDrawable(ColorStateList.valueOf(TINT), null, null);
    check(r.getNumberOfLayers() == 0 && r.getRadius() == RippleDrawable.RADIUS_AUTO);
    r.setBounds(22, 15, 62, 45);
    check(r.isStateful() && r.hasFocusStateSpecified() && r.isProjected());
    check(r.getDirtyBounds().contains(42, 8));
    check(state(r, R.attr.state_pressed).getPixel(42, 30) == 0);
    Bitmap press = state(r, DOWN);
    check(Color.alpha(press.getPixel(42, 30)) == 96);
    check(Color.alpha(press.getPixel(42, 9)) == 96);
    check(press.getPixel(5, 30) == 0);
    r.setRadius(9);
    check(r.getRadius() == 9 && !r.isProjected());
    check(frame(r).getPixel(42, 9) == 0);
    r.setHotspotBounds(24, 20, 36, 40);
    Rect out = new Rect();
    r.getHotspotBounds(out);
    check(out.equals(new Rect(24, 20, 36, 40)));
    check(r.isProjected());
    check(Color.alpha(frame(r).getPixel(30, 30)) == 96 && frame(r).getPixel(45, 30) == 0);
    check(state(r).getPixel(30, 30) == 0);
    int hover = Color.alpha(state(r, R.attr.state_enabled, R.attr.state_hovered).getPixel(30, 30));
    int focus = Color.alpha(state(r, R.attr.state_enabled, R.attr.state_focused).getPixel(30, 30));
    check(hover > 0 && focus > hover && focus < 96);
    r.setColor(new ColorStateList(new int[][]{DOWN, {}}, new int[]{0x5000ff00, TINT}));
    check(state(r, DOWN).getPixel(30, 30) == 0x5000ff00);
    r.setVisible(false, false);
    check(frame(r).getPixel(30, 30) == 0);
    r.setVisible(true, true);
    check(frame(r).getPixel(30, 30) == 0x5000ff00);
  }
  private static void masks() {
    var mask = new ColorDrawable(0x80ffffff);
    var d = new RippleDrawable(ColorStateList.valueOf(0x6000ff00), null, new InsetDrawable(mask, 7));
    check(d.getNumberOfLayers() == 1 && d.getId(0) == R.id.mask);
    d.setBounds(6, 5, 78, 58);
    check(state(d).getPixel(40, 33) == 0);
    Outline out = new Outline();
    d.getOutline(out);
    check(out.isEmpty() && !d.isProjected());
    Bitmap b = state(d, DOWN);
    for (int y = 0; y < b.getHeight(); ++y) for (int x = 0; x < b.getWidth(); ++x) {
      int expected = x >= 13 && x < 71 && y >= 12 && y < 51 ? 0x3000ff00 : 0;
      check(b.getPixel(x, y) == expected);
    }
    mask.setAlpha(0);
    check(frame(d).getPixel(40, 30) == 0);
    var full = new ColorDrawable(Color.WHITE);
    check(d.setDrawableByLayerId(R.id.mask, full));
    check(frame(d).getPixel(10, 10) == 0x6000ff00);
    check(d.findDrawableByLayerId(R.id.mask) == full);
    d.setBounds(10, 9, 82, 62);
    check(frame(d).getPixel(7, 8) == 0 && frame(d).getPixel(12, 15) == 0x6000ff00);
    d.setBounds(-1000, -1000, 1100, 1100);
    d.setDrawableByLayerId(R.id.mask, new ColorDrawable(0x80ff0000));
    check(frame(d).getPixel(30, 32) == 0x3000ff00);
    var shape = new GradientDrawable();
    shape.setShape(GradientDrawable.OVAL);
    shape.setColor(BASE);
    var content = new RippleDrawable(ColorStateList.valueOf(TINT), shape, null);
    content.setBounds(12, 7, 72, 55);
    Bitmap up = state(content);
    Bitmap down = state(content, DOWN);
    check(up.getPixel(42, 31) == BASE && down.getPixel(42, 31) != BASE);
    check(up.getPixel(13, 8) == 0 && down.getPixel(13, 8) == 0);
    content.getOutline(out);
    check(!out.isEmpty());
    check(up.sameAs(state(content)));
  }
  private static void iconMask() {
    var icon = new AdaptiveIconDrawable(new ColorDrawable(Color.WHITE), null);
    var d = new RippleDrawable(ColorStateList.valueOf(0x6000ff00), null, icon);
    d.setBounds(6, 5, 70, 61);
    d.setRadius(90);
    Bitmap pressed = state(d, DOWN);
    Bitmap coverage = Bitmap.createBitmap(84, 65, Bitmap.Config.ARGB_8888);
    icon.draw(new Canvas(coverage));
    for (int y = 0; y < 65; ++y) for (int x = 0; x < 84; ++x) {
      int expected = Math.round(Color.alpha(coverage.getPixel(x, y)) * (96f / 255));
      check(Math.abs(Color.alpha(pressed.getPixel(x, y)) - expected) <= 1);
    }
    check(pressed.getPixel(38, 33) == 0x6000ff00);
    icon.setAlpha(128);
    check(frame(d).getPixel(38, 33) == 0x3000ff00);
    icon.setAlpha(0);
    check(frame(d).getPixel(38, 33) == 0);
    var content = new AdaptiveIconDrawable(new ColorDrawable(Color.WHITE), new ColorDrawable(BASE));
    var feedback = new RippleDrawable(ColorStateList.valueOf(TINT), content, null);
    feedback.setBounds(6, 5, 70, 61);
    feedback.setRadius(90);
    Bitmap visible = state(feedback, DOWN);
    check(visible.getPixel(6, 5) == 0 && visible.getPixel(38, 33) != BASE);
  }

  private static void maskChanges() {
    class Mask extends ColorDrawable {
      int draws;
      boolean changes, focused;
      Mask() { super(0x80ffffff); }
      @Override public boolean isStateful() { return true; }
      @Override protected boolean onStateChange(int[] flags) {
        boolean next = false;
        for (int flag : flags) if (flag == R.attr.state_focused) next = true;
        if (!changes || next == focused) return false;
        focused = next;
        return true;
      }
      @Override public void draw(Canvas canvas) {
        ++draws;
        if (!focused) super.draw(canvas);
      }
    }
    Mask mask = new Mask();
    var d = new RippleDrawable(ColorStateList.valueOf(TINT), null, mask);
    d.setBounds(12, 5, 74, 55);
    check(Color.alpha(state(d, DOWN).getPixel(42, 30)) == 48 && mask.draws == 1);
    int[] focused = {R.attr.state_enabled, R.attr.state_pressed, R.attr.state_focused};
    d.setState(focused);
    frame(d);
    check(mask.draws == 1);
    d.setState(DOWN);
    frame(d);
    check(mask.draws == 1);
    mask.changes = true;
    d.setState(focused);
    check(frame(d).getPixel(42, 30) == 0 && mask.draws == 2);
    d.setState(DOWN);
    check(frame(d).getPixel(42, 30) != 0 && mask.draws == 3);
  }

  private static void animatedContent() {
    class Mask extends ColorDrawable {
      int draws;
      Mask() { super(0x80ffffff); }
      @Override public void draw(Canvas canvas) { ++draws; super.draw(canvas); }
    }
    Mask mask = new Mask();
    ColorDrawable content = new ColorDrawable(BASE);
    var d = new RippleDrawable(ColorStateList.valueOf(TINT), content, mask);
    d.setBounds(12, 5, 74, 55);
    state(d, DOWN);
    int[] updates = {0};
    Drawable.Callback owner = new Drawable.Callback() {
      @Override public void invalidateDrawable(Drawable who) { ++updates[0]; }
      @Override public void scheduleDrawable(Drawable who, Runnable r, long when) {}
      @Override public void unscheduleDrawable(Drawable who, Runnable r) {}
    };
    d.setCallback(owner);
    for (int i = 1; i <= 60; ++i) {
      int argb = BASE + i * 7;
      content.setColor(argb);
      var ref = new RippleDrawable(ColorStateList.valueOf(TINT), new ColorDrawable(argb),
          new ColorDrawable(0x80ffffff));
      ref.setBounds(d.getBounds());
      check(frame(d).sameAs(state(ref, DOWN)));
    }
    java.lang.ref.Reference.reachabilityFence(owner);
    check(updates[0] >= 60);
    check(mask.draws == 1);
    mask.setAlpha(0);
    check(frame(d).getPixel(35, 30) == content.getColor() && mask.draws == 2);
    mask.setAlpha(128);
    check(frame(d).getPixel(35, 30) != content.getColor() && mask.draws == 3);
    d.setBounds(9, 9, 69, 63);
    frame(d);
    check(mask.draws == 4);
    Bitmap target = Bitmap.createBitmap(84, 65, Bitmap.Config.ARGB_8888);
    target.setDensity(555);
    d.draw(new Canvas(target));
    check(mask.draws == 5);
    d.setId(1, R.id.background);
    mask.setAlpha(0);
    content.setColor(0);
    // Without an explicit mask, content changes also change coverage.
    check(frame(d).getPixel(35, 30) == 0);
    content.setColor(0x80ff1100);
    check(Color.alpha(frame(d).getPixel(35, 30)) > 128);
  }
  private static void movingMask() {
    var mask = new ColorDrawable(0xffffffff);
    var d = new RippleDrawable(ColorStateList.valueOf(TINT), null, new InsetDrawable(mask, 6, 2, 9, 7));
    d.setRadius(60);
    for (int i = 0; i < 80; ++i) {
      int x = i / 8 % 3 * 8;
      int y = i / 8 % 4 * 5;
      int alpha = i * 53 & 255;
      d.setBounds(x, y, x + 60, y + 46);
      mask.setAlpha(alpha);
      var ref = new RippleDrawable(ColorStateList.valueOf(TINT), null,
          new InsetDrawable(new ColorDrawable(mask.getColor()), 6, 2, 9, 7));
      ref.setRadius(60);
      ref.setBounds(d.getBounds());
      check(state(d, DOWN).sameAs(state(ref, DOWN)));
    }
  }
  private static void resizeDuringLayout() {
    class Content extends ColorDrawable {
      Rect next;
      Content() { super(BASE); }
      @Override protected void onBoundsChange(Rect bounds) {
        super.onBoundsChange(bounds);
        if (next != null) {
          Rect target = next;
          next = null;
          ((Drawable) getCallback()).setBounds(target);
        }
      }
    }
    var content = new Content();
    var mask = new ColorDrawable(0x80ffffff);
    var d = new RippleDrawable(ColorStateList.valueOf(TINT), content, mask);
    var reference = new RippleDrawable(ColorStateList.valueOf(TINT),
        new ColorDrawable(BASE), new ColorDrawable(0x80ffffff));
    for (Rect target : new Rect[] {new Rect(21, 16, 79, 57), new Rect(3, 5, 59, 41)}) {
      content.next = target;
      d.setBounds(9, 8, 65, 44);
      reference.setBounds(target);
      check(d.getBounds().equals(target));
      check(content.getBounds().equals(target));
      check(mask.getBounds().equals(target));
      check(state(d, DOWN).sameAs(state(reference, DOWN)));
    }
  }
  private static void resizeDuringDraw() {
    class Changing extends ColorDrawable {
      boolean first = true;
      Changing() { super(0x80ffffff); }
      @Override public void draw(Canvas canvas) {
        super.draw(canvas);
        if (first) {
          first = false;
          ((Drawable) getCallback()).setBounds(19, 13, 65, 51);
        }
      }
    }
    var d = new RippleDrawable(ColorStateList.valueOf(TINT), null, new Changing());
    d.setBounds(4, 6, 81, 60);
    d.setRadius(70);
    check(state(d, DOWN).getPixel(42, 30) == 0);
    Bitmap pressed = frame(d);
    check(Color.alpha(pressed.getPixel(42, 30)) == 48);
    check(pressed.getPixel(12, 14) == 0);
    check(frame(d).sameAs(pressed));
  }
  static void idleMask() {
    Bitmap image = Bitmap.createBitmap(84, 65, Bitmap.Config.ARGB_8888);
    class CountCanvas extends Canvas {
      int saves;
      CountCanvas() { super(image); }
      @Override public int save() {
        ++saves;
        return super.save();
      }
    }
    var c = new CountCanvas();
    var mask = new ColorDrawable(0xfffe9008);
    var r = new RippleDrawable(ColorStateList.valueOf(TINT), null, mask);
    r.setBounds(9, 7, 58, 62);
    for (int i = 0; i < 20; ++i) r.draw(c);
    check(c.saves == 0 && image.getPixel(33, 34) == 0);
    for (int[] flags : new int[][] {DOWN, {R.attr.state_focused}, {R.attr.state_enabled, R.attr.state_hovered}}) {
      r.setState(flags);
      r.jumpToCurrentState();
      r.draw(c);
      check(Color.alpha(image.getPixel(33, 34)) > 0 && image.getPixel(4, 5) == 0);
      image.eraseColor(0);
      r.setState(new int[] {R.attr.state_enabled});
      r.jumpToCurrentState();
      int saves = c.saves;
      r.draw(c);
      check(c.saves == saves && image.getPixel(33, 34) == 0);
    }
    // Reclassifying the only layer must immediately reveal its pixels.
    r.setId(0, android.R.id.background);
    r.draw(c);
    check(image.getPixel(33, 34) == mask.getColor());
    image.eraseColor(0);
    r.setId(0, android.R.id.mask);
    r.draw(c);
    check(image.getPixel(33, 34) == 0);
  }
  private static void fillBounds() {
    class Layer extends ColorDrawable {
      int queries;
      Layer() { super(BASE); }
      @Override public int getIntrinsicWidth() { ++queries; return 11; }
      @Override public int getIntrinsicHeight() { ++queries; return 9; }
    }
    var content = new Layer();
    var mask = new Layer();
    var ripple = new RippleDrawable(ColorStateList.valueOf(TINT), content, mask);
    ripple.setLayerInsetRelative(0, 1, 2, 3, 4);
    ripple.setLayoutDirection(1);
    content.queries = mask.queries = 0;
    for (int x = 0; x < 16; ++x) {
      ripple.setBounds(x, 4, x + 58, 54);
      check(content.getBounds().equals(new Rect(x + 3, 6, x + 57, 50)));
      check(mask.getBounds().equals(ripple.getBounds()));
    }
    // A layer that fills both dimensions needs no intrinsic size lookup.
    check(content.queries == 0 && mask.queries == 0);
    ripple.setLayerGravity(0, android.view.Gravity.CENTER);
    check(content.getBounds().width() == 11 && content.getBounds().height() == 9);
    check(content.queries > 0 && mask.queries == 0);
    ripple.setLayerSize(0, 17, 15);
    check(content.getBounds().width() == 17 && content.getBounds().height() == 15);
  }
  private static void resources() throws Exception {
    Resources r = Resources.getSystem();
    var p = Xml.newPullParser();
    p.setInput(new StringReader("""
      <ripple xmlns:android="http://schemas.android.com/apk/res/android"
          android:color="#7f3388dd" android:effectColor="#ff0000" android:radius="13px">
        <item android:id="@android:id/background" android:drawable="#ffffff"/>
        <item android:id="@android:id/mask">
          <inset android:inset="4px"><color android:color="#808080"/></inset>
        </item>
      </ripple>"""));
    var d = (RippleDrawable) Drawable.createFromXml(r, p);
    check(d.getNumberOfLayers() == 2 && d.getId(1) == R.id.mask);
    check(d.getRadius() == 13 && d.getEffectColor().getDefaultColor() == Color.RED);
    d.setBounds(4, 4, 68, 60);
    check(state(d, DOWN).getPixel(35, 31) != Color.WHITE);
    var cs = d.getConstantState();
    d.setRadius(99);
    d.setEffectColor(ColorStateList.valueOf(Color.BLUE));
    var copy = (RippleDrawable) cs.newDrawable(r).mutate();
    copy.setBounds(d.getBounds());
    check(copy.getDrawable(1) != d.getDrawable(1) && copy.getDrawable(1).getCallback() == copy);
    check(copy.getEffectColor().getDefaultColor() == Color.RED && copy.getRadius() == 13);
    check(frame(copy).getPixel(35, 31) == Color.WHITE);
    var theme = r.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    for (String name : new String[]{"item_background_material", "btn_default_material", "slice_ripple_drawable",
        "btn_borderless_material", "notification_material_media_action_background"}) {
      int id = r.getIdentifier(name, "drawable", "android");
      Drawable a = r.getDrawable(id, theme);
      check(a instanceof RippleDrawable);
      a.setBounds(3, 2, 78, 62);
      try (var parser = r.getXml(id)) {
        var other = (RippleDrawable) Drawable.createFromXml(r, parser, theme);
        other.setBounds(a.getBounds());
        for (int[] flags : new int[][]{{}, DOWN, {R.attr.state_focused}, {R.attr.state_enabled}})
          check(state((RippleDrawable) a, flags).sameAs(state(other, flags)));
      }
    }
  }
  public static void main(String[] args) throws Exception {
    borderless();
    masks();
    iconMask();
    maskChanges();
    animatedContent();
    resizeDuringDraw();
    resizeDuringLayout();
    idleMask();
    fillBounds();
    resources();
    movingMask();
    System.out.println("CASES ripple " + checks);
  }
}
