import android.R;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.*;
import android.util.Xml;
import java.io.StringReader;

/** SDK checks for layering, constant states, restarts and endpoints. */
public final class TransitionsTest {
  static final int BASE = 0xffcc1144, TOP = 0xff1166ee;
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("transition " + checks);
    ++checks;
  }
  private static int pixel(TransitionDrawable d) {
    Bitmap b = Bitmap.createBitmap(5, 6, Bitmap.Config.ARGB_8888);
    d.setBounds(0, 0, 5, 6);
    Canvas c = new Canvas(b);
    int count = c.getSaveCount();
    d.draw(c);
    check(count == c.getSaveCount());
    return b.getPixel(3, 3);
  }
  private static final class Signals implements Drawable.Callback {
    int invalidations;
    @Override public void invalidateDrawable(Drawable who) { ++invalidations; }
    @Override public void scheduleDrawable(Drawable who, Runnable r, long when) { throw new AssertionError(); }
    @Override public void unscheduleDrawable(Drawable who, Runnable r) { throw new AssertionError(); }
  }
  private static void endpoints() {
    ColorDrawable base = new ColorDrawable(BASE), top = new ColorDrawable(TOP);
    var d = new TransitionDrawable(new Drawable[]{base, top, new ColorDrawable(0xff00ff00)});
    check(!d.isCrossFadeEnabled() && pixel(d) == BASE);
    Signals signals = new Signals();
    d.setCallback(signals);
    d.reverseTransition(0);
    check(pixel(d) == TOP);
    d.reverseTransition(0);
    check(pixel(d) == BASE);
    d.setCrossFadeEnabled(true);
    for (int i = 0; i < 48; ++i) {
      int then = signals.invalidations;
      d.startTransition(Integer.MAX_VALUE);
      check(signals.invalidations > then);
      then = signals.invalidations;
      check(pixel(d) == BASE && signals.invalidations == then + 1);
      d.jumpToCurrentState();
      then = signals.invalidations;
      check(pixel(d) == TOP && signals.invalidations == then);
      d.reverseTransition(800);
      check(pixel(d) == TOP);
      d.jumpToCurrentState();
      check(pixel(d) == BASE);
      d.startTransition(0);
      check(pixel(d) == TOP);
      d.resetTransition();
      check(pixel(d) == BASE);
      check(base.getColor() == BASE && top.getColor() == TOP);
    }
    d.startTransition(120);
    d.setVisible(false, false);
    int then = signals.invalidations;
    check(pixel(d) == BASE && signals.invalidations == then);
    d.setVisible(true, true);
    d.jumpToCurrentState();
    check(pixel(d) == TOP);
    top.setAlpha(91);
    int originalAlpha = top.getAlpha();
    check(originalAlpha > 0 && originalAlpha < 255 && pixel(d) >>> 24 == originalAlpha);
    d.setCrossFadeEnabled(false);
    check(pixel(d) >>> 24 == 255);
    check(top.getAlpha() == originalAlpha);
    d.resetTransition();
    d.setDrawable(0, null);
    check(pixel(d) == 0);
    check(pixel(new TransitionDrawable(new Drawable[0])) == 0);
    check(pixel(new TransitionDrawable(new Drawable[]{base})) == BASE);
  }
  private static void resources() throws Exception {
    var r = Resources.getSystem();
    var p = Xml.newPullParser();
    p.setInput(new StringReader("<transition xmlns:android='http://schemas.android.com/apk/res/android'>"
        + "<item android:id='@android:id/background' android:drawable='#cc1144'/>"
        + "<item android:right='1px' android:drawable='#1166ee'/></transition>"));
    var d = (TransitionDrawable) Drawable.createFromXml(r, p, null);
    check(d.getNumberOfLayers() == 2 && d.getId(0) == R.id.background);
    d.setCrossFadeEnabled(true);
    d.startTransition(0);
    check(pixel(d) == TOP);
    var state = d.getConstantState();
    var copy = (TransitionDrawable) state.newDrawable();
    check(copy.getLayerInsetRight(1) == 1);
    check(copy.isCrossFadeEnabled() && pixel(copy) == BASE);
    check(copy.getDrawable(0) != d.getDrawable(0));
    check(copy.getDrawable(1).getCallback() == copy);
    copy.mutate();
    copy.setDrawable(1, new ColorDrawable(0xff00ff00));
    copy.startTransition(0);
    check(pixel(copy) == 0xff00ff00 && pixel(d) == TOP);
    for (String suffix : new String[]{"", "_holo_light", "_holo_dark", "_light"}) {
      int id = r.getIdentifier("list_selector_background_transition" + suffix, "drawable", "android");
      check(id != 0);
      var theme = r.newTheme();
      theme.applyStyle(R.style.Theme_Material, true);
      var layer = (TransitionDrawable) r.getDrawable(id, theme);
      check(layer.getNumberOfLayers() == 2);
      check(layer.getDrawable(0) != null && layer.getDrawable(1) != null);
      layer.setCrossFadeEnabled(true);
      pixel(layer);
      layer.startTransition(0);
      pixel(layer);
      layer.resetTransition();
      pixel(layer);
    }
  }
  private static void metadata() {
    var d = new TransitionDrawable(new Drawable[]{new ColorDrawable(BASE), null, new ColorDrawable(TOP)});
    d.setLayerSize(1, 22, 31);
    d.setLayerGravity(0, android.view.Gravity.END);
    d.setLayerInsetRelative(2, 3, 5, 7, 9);
    d.setId(1, R.id.progress);
    d.setPaddingMode(LayerDrawable.PADDING_MODE_STACK);
    d.setPaddingRelative(2, 6, 8, 10);
    d.setAutoMirrored(true);
    d.setCrossFadeEnabled(true);
    var state = d.getConstantState();
    d.setId(1, R.id.background);
    d.setLayerInsetStart(2, 42);
    d.setLayerWidth(1, 1);
    d.setCrossFadeEnabled(false);
    for (int i = 0; i < 8; ++i) {
      var copy = (TransitionDrawable) state.newDrawable();
      check(copy.getNumberOfLayers() == 3 && copy.getDrawable(1) == null);
      check(copy.getLayerWidth(1) == 22 && copy.getLayerHeight(1) == 31);
      check(copy.getId(1) == R.id.progress && copy.getLayerGravity(0) == android.view.Gravity.END);
      check(copy.getLayerInsetStart(2) == 3 && copy.getLayerInsetEnd(2) == 7);
      check(copy.getLayerInsetTop(2) == 5 && copy.getLayerInsetBottom(2) == 9);
      check(copy.getStartPadding() == 2 && copy.getEndPadding() == 8);
      check(copy.getTopPadding() == 6 && copy.getBottomPadding() == 10);
      check(copy.getPaddingMode() == LayerDrawable.PADDING_MODE_STACK);
      check(copy.isAutoMirrored() && copy.isCrossFadeEnabled());
      copy.setLayerInsetEnd(2, i);
      copy.setDrawable(1, new ColorDrawable(TOP));
      check(copy.getDrawable(1).getCallback() == copy);
    }
  }
  public static void main(String[] args) throws Exception {
    endpoints();
    metadata();
    resources();
    System.out.println("CASES transitions " + checks);
  }
}
