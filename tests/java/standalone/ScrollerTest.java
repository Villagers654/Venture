import android.content.ContextWrapper;
import android.content.pm.ApplicationInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.util.DisplayMetrics;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.animation.Interpolator;
import android.widget.EdgeEffect;
import android.widget.OverScroller;
import android.widget.Scroller;

public final class ScrollerTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("scroll check " + checks);
    ++checks;
  }
  private static final class Display extends ContextWrapper {
    final ApplicationInfo app = new ApplicationInfo();
    final Resources resources;
    Display(int dpi) {
      super(null);
      app.targetSdkVersion = 32;
      var metrics = new DisplayMetrics();
      metrics.densityDpi = dpi;
      metrics.density = dpi / 160f;
      var config = new Configuration();
      config.densityDpi = dpi;
      resources = new Resources(Resources.getSystem().getAssets(), metrics, config);
    }
    @Override public Resources getResources() { return resources; }
    @Override public ApplicationInfo getApplicationInfo() { return app; }
  }

  private static void endpoints() {
    // Android 16.0.0_r1. Columns are density, x/y velocity, Scroller
    // duration and final position, then OverScroller's final position.
    int[][] motions = {
        {160, 5000, 0, 1815, 3178, 0, 3177, 0},
        {320, 5000, 0, 1089, 1907, 0, 1907, 0},
        {160, 1000, 0, 555, 194, 0, 194, 0},
        {160, 1500, 2000, 1089, 572, 763, 392, 647},
        {240, -4987, 321, 1346, -2350, 151, -2346, 20},
        {480, 20000, -1, 2244, 15709, -1, 15709, 0},
        {320, 0, 0, 0, 0, 0, 0, 0},
        {320, 5000, 5000, 1406, 2462, 2462, 1907, 1907},
        {160, 1200, 0, 634, 267, 0, 266, 0},
        {160, 2000, 0, 924, 647, 0, 647, 0},
        {160, 6000, 0, 2076, 4361, 0, 4360, 0},
        {160, 6000, 4000, 2377, 4993, 3329, 4360, 2156},
    };
    for (int[] row : motions) {
      var context = new Display(row[0]);
      var a = new Scroller(context);
      var b = new OverScroller(context);
      a.fling(0, 0, row[1], row[2], -100000, 100000, -100000, 100000);
      b.fling(0, 0, row[1], row[2], -100000, 100000, -100000, 100000);
      check(a.getDuration() == row[3]);
      check(a.getFinalX() == row[4] && a.getFinalY() == row[5]);
      check(b.getFinalX() == row[6] && b.getFinalY() == row[7]);
      check(b.getCurrVelocity() == (float) Math.hypot(row[1], row[2]));
      a.abortAnimation();
      b.abortAnimation();
      check(a.isFinished() && a.getCurrX() == row[4] && a.getCurrY() == row[5]);
      check(b.isFinished() && b.getCurrX() == row[6] && b.getCurrY() == row[7]);
    }
  }

  private static void preciseSteps() {
    var context = new Display(160);
    Interpolator quarter = input -> .25f;
    var a = new Scroller(context, quarter, false);
    var b = new OverScroller(context, quarter);
    check(a.isFinished() && !a.computeScrollOffset());
    check(b.isFinished() && !b.computeScrollOffset());
    a.startScroll(10, -20, -50, 80);
    check(a.getDuration() == 250);
    a.startScroll(10, -20, -50, 80, 60000);
    b.startScroll(10, -20, -50, 80, 60000);
    check(a.getCurrX() == 0 && a.getCurrY() == 0);
    check(b.getCurrX() == 10 && b.getCurrY() == -20);
    check(a.getStartX() == 10 && a.getStartY() == -20);
    check(b.getStartX() == 10 && b.getStartY() == -20);
    check(a.computeScrollOffset() && b.computeScrollOffset());
    check(a.getCurrX() == -2 && a.getCurrY() == 0);
    check(b.getCurrX() == -2 && b.getCurrY() == 0);
    check(b.getCurrVelocity() == 0);
    a.forceFinished(true);
    b.forceFinished(true);
    check(!a.computeScrollOffset() && a.getCurrX() == -2);
    check(!b.computeScrollOffset() && b.getCurrX() == -2);
    a.setFinalX(30);
    a.setFinalY(60);
    check(a.computeScrollOffset() && a.getCurrX() == 15 && a.getCurrY() == 0);
    a.extendDuration(60000);
    check(a.getDuration() >= 60000 && !a.isFinished());
    b.forceFinished(false);
    check(b.computeScrollOffset());
    a.abortAnimation();
    b.abortAnimation();
    check(a.getCurrX() == 30 && a.getCurrY() == 60 && !a.computeScrollOffset());
    check(b.getCurrX() == -40 && b.getCurrY() == 60 && !b.computeScrollOffset());
    a.startScroll(5, 10, -8, 21, 0);
    b.startScroll(5, 10, -8, 21, 0);
    check(a.computeScrollOffset() && a.getCurrX() == -3 && a.getCurrY() == 31);
    check(b.computeScrollOffset() && b.getCurrX() == -3 && b.getCurrY() == 31);
    check(!a.computeScrollOffset() && !b.computeScrollOffset());
  }

  private static void boundsAndMomentum() {
    var context = new Display(160);
    var normal = new OverScroller(context);
    var blocked = new OverScroller(context, null, 0, 0, false);
    for (var b : new OverScroller[] {normal, blocked}) {
      b.fling(0, 0, 1000, 0, 0, 10000, 0, 0);
      check(b.getFinalX() == 194 && b.getCurrVelocity() == 1000);
      b.fling(0, 0, 1000, 0, 0, 10000, 0, 0);
    }
    check(normal.getFinalX() == 647 && normal.getCurrVelocity() == 2000);
    check(blocked.getFinalX() == 194 && blocked.getCurrVelocity() == 1000);
    normal.fling(0, 0, -1000, 0, -10000, 10000, 0, 0);
    check(normal.getFinalX() == -194 && normal.getCurrVelocity() == 1000);
    normal.notifyHorizontalEdgeReached(-5, -5, 40);
    check(normal.isOverScrolled() && normal.getFinalX() == -45);
    normal.notifyHorizontalEdgeReached(-20, -20, 100);
    check(normal.getFinalX() == -45);
    normal.abortAnimation();
    check(!normal.isOverScrolled() && normal.getCurrX() == -45);
    normal.fling(0, 0, 0, 2000, 0, 0, 0, 10000);
    normal.notifyVerticalEdgeReached(20, 20, 75);
    check(normal.isOverScrolled() && normal.getFinalY() == 95);
    check(normal.springBack(-15, 101, 0, 20, 0, 70));
    check(normal.getStartX() == -15 && normal.getStartY() == 101 && normal.isOverScrolled());
    check(normal.getFinalX() == 0 && normal.getFinalY() == 70);
    normal.abortAnimation();
    check(normal.getCurrX() == 0 && normal.getCurrY() == 70 && normal.isFinished());
    check(!normal.springBack(8, 23, 0, 20, 0, 70));
    check(normal.getCurrX() == 8 && normal.getCurrY() == 23 && !normal.computeScrollOffset());
    normal.fling(100, 0, -1000, 0, 0, 50, 0, 0, 25, 0);
    check(!normal.isOverScrolled() && normal.getFinalX() == 0);
    normal.abortAnimation();
    normal.fling(100, 0, -20, 0, 0, 50, 0, 0, 25, 0);
    check(normal.isOverScrolled() && normal.getFinalX() == 50);
    normal.abortAnimation();
    var a = new Scroller(context);
    a.setFriction(0.03f);
    normal.setFriction(0.03f);
    a.fling(0, 0, 5000, 0, 0, 10000, 0, 0);
    normal.fling(0, 0, 5000, 0, 0, 10000, 0, 0);
    check(a.getDuration() == 1089 && a.getFinalX() == 1907);
    check(normal.getFinalX() == 1907);
    a.abortAnimation();
    normal.abortAnimation();
    a.fling(5, -10, 10000, -10000, 0, 30, -50, 0);
    normal.fling(5, -10, 10000, -10000, 0, 30, -50, 0);
    check(a.getFinalX() == 30 && a.getFinalY() == -50);
    check(normal.getFinalX() == 30 && normal.getFinalY() == -50);
  }

  private static void motion() {
    var t = VelocityTracker.obtain();
    var scroller = new OverScroller(new Display(160));
    for (int delay : new int[] {8, 40, 41, 100}) {
      t.addMovement(MotionEvent.obtain(0, 0, MotionEvent.ACTION_DOWN, 0, 0, 0));
      t.addMovement(MotionEvent.obtain(0, 10, MotionEvent.ACTION_MOVE, 20, 0, 0));
      t.addMovement(MotionEvent.obtain(0, 10 + delay, MotionEvent.ACTION_UP, 20, 0, 0));
      t.computeCurrentVelocity(1000);
      check(t.getXVelocity() == (delay > 40 ? 0 : 2000));
      scroller.fling(0, 0, (int) t.getXVelocity(), 0, 0, 2000, 0, 0);
      check(scroller.getFinalX() == (delay > 40 ? 0 : 647));
      scroller.abortAnimation();
    }
    t.recycle();
  }

  private static void distances() {
    var e = new EdgeEffect(new Display(160), null);
    var canvas = new Canvas();
    check(e.isFinished() && !e.draw(canvas) && e.getDistance() == 0);
    check(e.getMaxHeight() == 0);
    e.setSize(200, 160);
    check(e.getMaxHeight() == 160);
    check(e.onPullDistance(-0.1f, .5f) == 0 && e.isFinished());
    e.onPull(.25f);
    check(e.getDistance() == .25f && !e.isFinished());
    check(e.onPullDistance(.125f, 0) == .125f && e.getDistance() == .375f);
    check(e.onPullDistance(.75f, 1) == .75f && e.getDistance() == 1);
    check(e.onPullDistance(-2, .5f) == -1 && e.getDistance() == 0 && e.isFinished());
    e.onAbsorb(1000);
    check(!e.isFinished());
    e.onPull(.5f, .5f);
    e.onRelease();
    check(!e.isFinished() && e.getDistance() == .5f);
    e.finish();
    check(e.isFinished() && e.getDistance() == 0 && !e.draw(canvas));
    e.onAbsorb(0);
    check(e.draw(canvas) && e.isFinished() && !e.draw(canvas));
    e.setSize(0, 0);
    e.onPull(.125f);
    check(e.draw(canvas) && e.getDistance() == .125f);
    e.finish();
  }

  private static void colorsAndClip() {
    var e = new EdgeEffect(new Display(160));
    check(EdgeEffect.DEFAULT_BLEND_MODE == BlendMode.SRC_ATOP);
    check(e.getBlendMode() == BlendMode.SRC_ATOP);
    e.setSize(80, 40);
    e.setColor(0xffdd4400);
    check(e.getColor() == 0xffdd4400);
    var bitmap = Bitmap.createBitmap(120, 64, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(bitmap);
    canvas.translate(10, 7);
    canvas.clipRect(5, 0, 70, 64);
    int saved = canvas.getSaveCount();
    e.onPull(1f, .5f);
    check(e.draw(canvas));
    check(bitmap.getPixel(50, 7) == 0);  // SRC_ATOP leaves transparent pixels untouched.
    e.setBlendMode(BlendMode.SRC_OVER);
    check(e.getBlendMode() == BlendMode.SRC_OVER && e.draw(canvas));
    check(e.getColor() == 0xffdd4400 && canvas.getSaveCount() == saved);
    int center = bitmap.getPixel(50, 7);
    check((center >>> 24) == 38 && (center & 255) == 0);
    check((center >>> 16 & 255) > (center >>> 8 & 255));
    int count = 0;
    for (int y = 0; y < bitmap.getHeight(); ++y) {
      for (int x = 0; x < bitmap.getWidth(); ++x) {
        boolean covered = bitmap.getPixel(x, y) != 0;
        check(!covered || (x >= 15 && x < 80 && y >= 7 && y < 21));
        if (covered) ++count;
      }
    }
    check(count > 100);
    e.setBlendMode(null);
    check(e.getBlendMode() == null);
    canvas.drawColor(-1);
    check(bitmap.getPixel(14, 7) == 0 && bitmap.getPixel(15, 7) == -1 && bitmap.getPixel(80, 7) == 0);
    e.finish();
    check(!e.draw(canvas));
  }

  public static void main(String[] args) {
    endpoints();
    preciseSteps();
    boundsAndMomentum();
    motion();
    distances();
    colorsAndClip();
    System.out.println("CASES scroller, fling and edge checks " + checks);
  }
}
