import android.app.Application;
import android.content.Context;
import android.content.res.Resources;
import android.graphics.drawable.*;
import android.os.*;
import android.view.View;
import android.widget.*;

/** Exercises the host view lifecycle and the UI queue in a private JVM. */
public class ProgressLifecycleTest {
  private static final Context context = new Application() {
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("lifecycle check " + checks);
    ++checks;
  }
  private static class Player extends ProgressBar {
    Runnable frame;
    int invalidations;
    Player() { super(context); }
    @Override public boolean postDelayed(Runnable r, long delay) {
      check(!getHandler().hasCallbacks(r));
      frame = r;
      return super.postDelayed(r, delay);
    }
    boolean scheduled() { return frame != null && getHandler().hasCallbacks(frame); }
    @Override public void invalidate() {
      ++invalidations;
      // Some progress widgets invalidate their drawable from inside invalidate.
      Drawable active = getCurrentDrawable();
      if (active != null) active.invalidateSelf();
      super.invalidate();
    }
  }
  private static AnimationDrawable movie() {
    AnimationDrawable d = new AnimationDrawable();
    d.addFrame(new ColorDrawable(-1), 10000);
    d.addFrame(new ColorDrawable(0), 10000);
    return d;
  }
  private static void restore(Player p) {
    p.setProgress(47);
    p.setSecondaryProgress(86);
    Parcel data = Parcel.obtain();
    try {
      p.onSaveInstanceState().writeToParcel(data, 0);
      data.setDataPosition(0);
      ProgressBar fresh = new ProgressBar(context);
      fresh.onRestoreInstanceState(ProgressBar.SavedState.CREATOR.createFromParcel(data));
      check(fresh.getProgress() == 47 && fresh.getSecondaryProgress() == 86);
    } finally {
      data.recycle();
    }
  }
  public static void main(String[] args) throws Exception {
    Looper.prepareMainLooper();
    FrameLayout root = new FrameLayout(context);
    FrameLayout parent = new FrameLayout(context);
    Player p = new Player();
    root.addView(parent);
    parent.addView(p);
    p.layout(0, 0, 100, 24);
    restore(p);
    Handler h = p.getHandler();
    AnimationDrawable a = movie();
    p.setIndeterminateDrawable(a);
    p.setIndeterminate(true);
    check(!p.isAnimating() && !a.isRunning() && !h.hasCallbacks(a));
    root.attach();
    check(p.isAnimating() && a.isRunning() && h.hasCallbacks(a));
    for (int i = 0; i < 120; ++i) {
      parent.setVisibility(i % 2 == 0 ? View.GONE : View.INVISIBLE);
      check(!p.isAnimating() && !a.isRunning() && !h.hasCallbacks(a));
      p.setVisibility(View.GONE);
      p.setVisibility(View.VISIBLE);
      check(!a.isRunning());
      parent.setVisibility(View.VISIBLE);
      check(p.isAnimating() && a.isRunning() && h.hasCallbacks(a));
      root.dispatchWindowVisibilityChanged(View.INVISIBLE);
      check(!p.isAnimating() && !a.isRunning() && !h.hasCallbacks(a));
      root.dispatchWindowVisibilityChanged(View.VISIBLE);
      check(a.isRunning() && h.hasCallbacks(a));
    }
    AnimationDrawable b = movie();
    p.setIndeterminateDrawable(b);
    check(b.isRunning() && h.hasCallbacks(b) && !a.isRunning() && !h.hasCallbacks(a));
    check(a.getCallback() == null);
    p.setIndeterminateDrawable(null);
    check(!h.hasCallbacks(b) && !p.scheduled() && b.getCallback() == null);
    ColorDrawable timed = new ColorDrawable(-1);
    p.setIndeterminateDrawable(timed);
    check(p.scheduled());
    p.setVisibility(View.INVISIBLE);
    check(!p.scheduled());
    p.setVisibility(View.VISIBLE);
    check(p.scheduled());
    p.setIndeterminate(false);
    check(!p.scheduled() && p.getProgress() == 47);
    LayerDrawable track = (LayerDrawable) p.getProgressDrawable();
    Drawable fg = track.findDrawableByLayerId(android.R.id.progress);
    p.setProgress(80, true);
    check(p.scheduled() && fg.getLevel() == 4700);
    p.setProgress(75, true);
    p.jumpDrawablesToCurrentState();
    check(!p.scheduled() && fg.getLevel() == 7500);
    p.setProgress(42, true);
    parent.removeView(p);
    check(!p.scheduled() && fg.getLevel() == 4200);
    parent.addView(p);
    check(p.invalidations > 0 && p.invalidations < 20000);

    SeekBar bar = new SeekBar(context);
    bar.setMax(1000);
    bar.setProgressDrawable(new ColorDrawable(-1) {
      @Override protected boolean onLevelChange(int level) {
        check(Looper.getMainLooper().isCurrentThread());
        return true;
      }
    });
    parent.addView(bar);
    int[] count = {0};
    bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
      public void onProgressChanged(SeekBar source, int value, boolean fromUser) {
        check(Looper.getMainLooper().isCurrentThread());
        check(source == bar && !fromUser && value == ++count[0]);
      }
      public void onStartTrackingTouch(SeekBar b) { throw new AssertionError(); }
      public void onStopTrackingTouch(SeekBar b) { throw new AssertionError(); }
    });
    Thread producer = new Thread(() -> {
      for (int i = 1; i <= 1000; ++i) {
        bar.setProgress(i);
        bar.setSecondaryProgress(i / 2);
      }
    });
    producer.start();
    producer.join();
    check(bar.getProgress() == 1000 && count[0] == 0);
    check(bar.getProgressDrawable().getLevel() == 0);
    p.setIndeterminate(true);
    p.setInterpolator(t -> .375f);
    h.postDelayed(() -> {
      check(count[0] == 1000 && bar.getProgressDrawable().getLevel() == 10000);
      check(bar.getSecondaryProgress() == 500 && timed.getLevel() == 3750);
      check(p.scheduled());
      root.detach();
      check(!p.scheduled() && !p.isAnimating());
      Looper.myLooper().quit();
    }, 75);
    Looper.loop();
    System.out.println("Progress lifecycle passed " + checks + " checks");
  }
}
