import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.graphics.drawable.ColorDrawable;
import android.view.View;
import android.widget.AbsSeekBar;
import android.widget.ProgressBar;
import android.widget.RatingBar;
import android.widget.SeekBar;
import java.util.Random;

public final class WidgetMeasureTest {
  private static final Context context = new ContextWrapper(null) {
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("widget measure " + checks);
    ++checks;
  }
  private static final class Sized extends ColorDrawable {
    int width, height;
    View owner;
    @Override public int getIntrinsicWidth() {
      if (owner != null) check(Thread.holdsLock(owner));
      return width;
    }
    @Override public int getIntrinsicHeight() {
      if (owner != null) check(Thread.holdsLock(owner));
      return height;
    }
  }

  private static int expected(int desired, int size, int mode) {
    return switch (mode) {
      case View.MeasureSpec.EXACTLY -> size;
      case View.MeasureSpec.AT_MOST -> desired > size ? size | View.MEASURED_STATE_TOO_SMALL : desired;
      default -> desired;
    };
  }

  private static void dimensions(ProgressBar bar) {
    Random rng = new Random(412);
    bar.setIndeterminate(false);
    Sized track = new Sized(), thumb = new Sized();
    bar.setProgressDrawable(track);
    if (bar instanceof AbsSeekBar seek) seek.setThumb(thumb);
    bar.setMinWidth(6);
    bar.setMaxWidth(90);
    bar.setMinHeight(3);
    bar.setMaxHeight(45);
    int[] modes = {View.MeasureSpec.EXACTLY, View.MeasureSpec.AT_MOST, View.MeasureSpec.UNSPECIFIED};
    for (int i = 0; i < 2700; ++i) {
      int x = rng.nextInt(8), y = rng.nextInt(12);
      bar.setPadding(x, y, 3, 1);
      track.width = rng.nextInt(140);
      track.height = rng.nextInt(100);
      thumb.height = rng.nextInt(85);
      int w = rng.nextInt(128), h = rng.nextInt(96);
      int wm = modes[i % 3], hm = modes[(i / 3) % 3];
      track.owner = thumb.owner = bar;
      bar.forceLayout();
      bar.measure(View.MeasureSpec.makeMeasureSpec(w, wm), View.MeasureSpec.makeMeasureSpec(h, hm));
      track.owner = thumb.owner = null;
      int preferredWidth = Math.max(6, Math.min(90, track.width)) + x + 3;
      int preferredHeight = Math.max(3, Math.min(45, track.height));
      if (bar instanceof AbsSeekBar) preferredHeight = Math.max(preferredHeight, thumb.height);
      int width = expected(preferredWidth, w, wm);
      int height = expected(preferredHeight + y + 1, h, hm);
      check(bar.getMeasuredWidthAndState() == width);
      check(bar.getMeasuredHeightAndState() == height);
      check(bar.getMeasuredState() == ((width & 0xff000000) | ((height >>> 16) & 0xff00)));
    }
  }

  public static void main(String[] args) {
    for (var bar : new ProgressBar[]{new ProgressBar(context), new SeekBar(context), new RatingBar(context)}) {
      for (int i = 0; i < 256; ++i) {
        int w = View.MeasureSpec.makeMeasureSpec(i, View.MeasureSpec.EXACTLY);
        int h = View.MeasureSpec.makeMeasureSpec(255 - i, View.MeasureSpec.EXACTLY);
        bar.measure(w, h);
        check(bar.getMeasuredWidthAndState() == i && bar.getMeasuredHeightAndState() == 255 - i);
      }
      dimensions(bar);
    }
    System.out.println("CASES widget measurement " + checks);
  }
}
