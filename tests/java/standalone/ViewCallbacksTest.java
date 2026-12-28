import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.view.View;
import android.view.WindowInsetsController;
import java.util.ArrayList;
import java.util.List;

public final class ViewCallbacksTest {
  private static final Context context = new ContextWrapper(null) {
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("view callback check " + checks);
    ++checks;
  }

  private static void nested() {
    View view = new View(context);
    List<Integer> order = new ArrayList<>();
    View.OnLayoutChangeListener later = (v, l, t, r, b, a, c, d, e) -> order.add(30 + l);
    View.OnLayoutChangeListener second = (v, l, t, r, b, a, c, d, e) -> order.add(20 + l);
    View.OnLayoutChangeListener first = new View.OnLayoutChangeListener() {
      @Override public void onLayoutChange(View v, int l, int t, int r, int b,
          int ol, int ot, int or, int ob) {
        order.add(10 + l);
        v.removeOnLayoutChangeListener(this);
        v.addOnLayoutChangeListener(later);
        v.layout(2, 1, 12, 11);
      }
    };
    view.removeOnLayoutChangeListener(later);
    view.addOnLayoutChangeListener(first);
    view.addOnLayoutChangeListener(second);
    view.addOnLayoutChangeListener(first);
    view.layout(1, 1, 11, 11);
    check(order.equals(List.of(11, 22, 32, 21)));
    view.removeOnLayoutChangeListener(second);
    view.removeOnLayoutChangeListener(second);
    view.layout(3, 1, 13, 11);
    check(order.equals(List.of(11, 22, 32, 21, 33)));
    view.removeOnLayoutChangeListener(later);
    view.layout(4, 1, 14, 11);
    check(order.size() == 5);
  }

  private static void registers() {
    var v = new View(context);
    var w = new View(context);
    var first = v.getWindowInsetsController();
    var second = w.getWindowInsetsController();
    check(first != null && second != null && first != second);
    first.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    check(v.getWindowInsetsController() == first);
    check(first.getSystemBarsBehavior() == WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    check(w.getWindowInsetsController() == second);
    check(v.getWindowToken() == null && w.getApplicationWindowToken() == null);
    View.OnUnhandledKeyEventListener key = (item, event) -> false;
    v.removeOnUnhandledKeyEventListener(key);
    v.addOnUnhandledKeyEventListener(key);
    v.addOnUnhandledKeyEventListener(key);
    v.removeOnUnhandledKeyEventListener(key);
    v.removeOnUnhandledKeyEventListener(key);

    int[] calls = new int[23];
    var listeners = new View.OnLayoutChangeListener[calls.length];
    for (int i = 0; i < listeners.length; i++) {
      int index = i;
      listeners[i] = (item, l, t, r, b, ol, ot, or, ob) -> ++calls[index];
    }
    int[] expected = new int[calls.length];
    boolean[] active = new boolean[calls.length];
    var rng = new java.util.Random(137);
    for (int step = 0; step < 4096; ++step) {
      int index = rng.nextInt(calls.length);
      active[index] = rng.nextBoolean();
      if (active[index]) v.addOnLayoutChangeListener(listeners[index]);
      else v.removeOnLayoutChangeListener(listeners[index]);
      v.layout(step, 0, step + 10, 10);
      w.layout(step, 0, step + 10, 10);
      for (int i = 0; i < listeners.length; ++i) {
        if (active[i]) ++expected[i];
        check(calls[i] == expected[i]);
      }
    }
  }

  public static void main(String[] args) {
    nested();
    registers();
    System.out.println("CASES view callbacks " + checks);
  }
}
