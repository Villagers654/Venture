import android.R;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.StateListDrawable;
import android.util.StateSet;
import android.view.View;
import android.view.ViewParent;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import java.util.ArrayList;

public class ViewVisibilityTest {
  private static final Context context = new ContextWrapper(null) {
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static final int RED = 0xffcc0033, BLUE = 0xff002299, GREEN = 0xff22ee11;
  private static int checks;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("visibility check " + checks);
    ++checks;
  }
  private static boolean has(View view, int attr) {
    return StateSet.stateSetMatches(new int[]{attr}, view.getDrawableState());
  }
  private static int pixel(View view) {
    Bitmap out = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888);
    view.draw(new Canvas(out));
    return out.getPixel(2, 2);
  }

  private static final class ExtraState extends View {
    int invalidations, layoutChanges, directionChanges;
    boolean recurse;
    final ArrayList<Integer> visibility = new ArrayList<>();
    ExtraState() { super(context); }
    @Override public void invalidate() {
      ++invalidations;
      if (recurse && getBackground() != null) getBackground().invalidateSelf();
    }
    @Override protected int[] onCreateDrawableState(int extraSpace) {
      return mergeDrawableStates(super.onCreateDrawableState(extraSpace + 1), new int[]{R.attr.state_checked});
    }
    @Override protected void onVisibilityChanged(View v, int value) { visibility.add(value); }
    @Override public void onRtlPropertiesChanged(int direction) { ++directionChanges; }
    @Override public void requestLayout() { ++layoutChanges; super.requestLayout(); }
    static void checkConstants() {
      check(EMPTY_STATE_SET.length == 0 && ENABLED_STATE_SET.length == 1);
      check(PRESSED_ENABLED_FOCUSED_SELECTED_WINDOW_FOCUSED_STATE_SET.length == 5);
      check(StateSet.stateSetMatches(new int[]{R.attr.state_pressed, R.attr.state_window_focused,
          -R.attr.state_selected}, PRESSED_ENABLED_WINDOW_FOCUSED_STATE_SET));
    }
  }
  private static void states() {
    View v = new View(context);
    int[] ids = {R.attr.state_enabled, R.attr.state_pressed, R.attr.state_activated,
        R.attr.state_focused, R.attr.state_selected, R.attr.state_hovered};
    for (int bits = 0; bits < 64; ++bits) {
      v.setEnabled((bits & 1) != 0);
      v.setPressed((bits & 2) != 0);
      v.setActivated((bits & 4) != 0);
      if ((bits & 8) != 0) v.requestFocus();
      else v.clearFocus();
      v.setSelected((bits & 16) != 0);
      v.setHovered((bits & 32) != 0);
      int[] state = v.getDrawableState();
      check(state == v.getDrawableState() && state.length == Integer.bitCount(bits));
      for (int i = 0; i < ids.length; ++i) check(has(v, ids[i]) == ((bits >> i & 1) != 0));
    }
    ExtraState.checkConstants();
    ExtraState custom = new ExtraState();
    custom.setPressed(true);
    check(has(custom, R.attr.state_checked) && has(custom, R.attr.state_pressed));
    CheckBox box = new CheckBox(context, null, 0);
    box.setChecked(false);
    check(!has(box, R.attr.state_checked));
    box.setOnCheckedChangeListener((button, checked) -> check(has(button, R.attr.state_checked) == checked));
    box.toggle();
    box.toggle();
  }

  private static void drawables() {
    ExtraState v = new ExtraState();
    v.layout(0, 0, 8, 8);
    StateListDrawable selector = new StateListDrawable();
    selector.addState(new int[]{-R.attr.state_enabled}, new ColorDrawable(RED));
    selector.addState(new int[]{R.attr.state_pressed}, new ColorDrawable(GREEN));
    selector.addState(StateSet.WILD_CARD, new ColorDrawable(BLUE));
    v.setBackground(selector);
    check(selector.getCallback() == v && pixel(v) == BLUE);
    v.setPressed(true);
    check(pixel(v) == GREEN);
    v.setEnabled(false);
    check(pixel(v) == RED);
    int before = v.invalidations;
    v.recurse = true;
    selector.invalidateSelf();
    check(v.invalidations == before + 1);
    v.recurse = false;
    v.setForeground(selector);
    v.setBackground(null);
    check(selector.getCallback() == v && pixel(v) == RED);
    v.setForeground(new ColorDrawable(GREEN));
    check(selector.getCallback() == null && pixel(v) == GREEN);
    before = v.invalidations;
    v.invalidateDrawable(selector);
    check(before == v.invalidations);
    v.setForeground(null);
    check(pixel(v) == 0);
  }

  private static void hierarchy() {
    FrameLayout root = new FrameLayout(context), parent = new FrameLayout(context);
    ExtraState v = new ExtraState();
    root.addView(parent);
    parent.addView(v);
    root.setVisibility(View.INVISIBLE);
    root.setVisibility(View.INVISIBLE);
    root.setVisibility(View.VISIBLE);
    parent.setVisibility(View.GONE);
    check(v.visibility.equals(java.util.List.of(View.INVISIBLE, View.VISIBLE, View.GONE)));
    check(!v.isShown() && v.getWindowVisibility() == View.GONE);
    parent.setVisibility(View.VISIBLE);
    v.setClickable(true);
    root.setPressed(true);
    check(parent.isPressed() && !v.isPressed());
    v.setPressed(true);
    root.setPressed(false);
    check(!v.isPressed());
    root.setActivated(true);
    root.setSelected(true);
    check(v.isActivated() && v.isSelected());
    v.setDuplicateParentStateEnabled(true);
    parent.setPressed(true);
    check(!v.isPressed() && has(v, R.attr.state_pressed));
    parent.setEnabled(false);
    check(v.isEnabled() && !has(v, R.attr.state_enabled));
    try {
      parent.setAddStatesFromChildren(true);
      throw new AssertionError("cyclic state dependency");
    } catch (IllegalStateException expected) {
      check(!parent.addStatesFromChildren());
    }
    v.setDuplicateParentStateEnabled(false);
    parent.setAddStatesFromChildren(true);
    check(has(parent, R.attr.state_checked) && has(parent, R.attr.state_enabled));
    parent.removeView(v);
    check(!has(parent, R.attr.state_checked) && !has(parent, R.attr.state_enabled));
    parent.addView(v);
    check(has(parent, R.attr.state_checked));
    parent.setAddStatesFromChildren(false);

    Drawable bg = new ColorDrawable(GREEN);
    v.setBackground(bg);
    v.setPaddingRelative(1, 2, 3, 4);
    check(v.isPaddingRelative() && v.getPaddingStart() == 1 && v.getPaddingRight() == 3);
    root.setLayoutDirection(View.LAYOUT_DIRECTION_RTL);
    ViewParent p = v.getParent();
    check(p.canResolveLayoutDirection() && p.isLayoutDirectionResolved());
    check(p.getLayoutDirection() == View.LAYOUT_DIRECTION_RTL);
    check(v.getPaddingLeft() == 3 && v.getPaddingRight() == 1 && v.getPaddingStart() == 1);
    check(v.getPaddingEnd() == 3 && v.getPaddingBottom() == 4 && v.getPaddingTop() == 2);
    check(bg.getLayoutDirection() == View.LAYOUT_DIRECTION_RTL);
    parent.setLayoutDirection(View.LAYOUT_DIRECTION_LTR);
    check(v.getPaddingLeft() == 1 && v.directionChanges == 2);
    v.setPadding(3, 5, 2, 1);
    parent.setLayoutDirection(View.LAYOUT_DIRECTION_INHERIT);
    check(!v.isPaddingRelative() && v.getPaddingLeft() == 3 && v.getPaddingStart() == 2);
    parent.removeView(v);
    check(v.getLayoutDirection() == View.LAYOUT_DIRECTION_LTR);
    int old = v.layoutChanges;
    v.setTransitionVisibility(View.GONE);
    check(v.getVisibility() == View.GONE && v.layoutChanges == old);
    v.setTransitionVisibility(View.VISIBLE);
  }

  private static void removal() {
    FrameLayout root = new FrameLayout(context);
    ArrayList<View> expected = new ArrayList<>();
    for (int i = 0; i < 290; ++i) {
      View child = new View(context);
      int at = i * 267 % (i + 1);
      root.addView(child, at);
      expected.add(at, child);
    }
    View keep = new View(context);
    root.addView(keep, 0, new FrameLayout.LayoutParams(17, 25));
    root.removeView(keep);
    root.addView(keep);
    check(keep.getLayoutParams().width == 17 && keep.getLayoutParams().height == 25);
    root.removeView(keep);
    root.removeViews(50, 90);
    for (int i = 50; i < 140; ++i) check(expected.get(i).getParent() == null);
    expected.subList(50, 140).clear();
    root.removeViewAt(38);
    expected.remove(38);
    check(root.getChildCount() == expected.size());
    for (int i = 0; i < expected.size(); ++i) {
      check(root.indexOfChild(expected.get(i)) == i);
      check(root.getChildAt(i) == expected.get(i));
    }
    try {
      root.removeViews(1, root.getChildCount());
      throw new AssertionError("past last child");
    } catch (IndexOutOfBoundsException expectedError) {
      check(root.getChildCount() == expected.size());
    }
    root.removeViewsInLayout(0, 0);
    root.removeAllViewsInLayout();
    check(root.getChildCount() == 0);
    for (View view : expected) check(view.getParent() == null);
    check(root.indexOfChild(new View(context)) == -1);
    check(root.getChildAt(0) == null && root.getChildAt(-1) == null);
    View v = new View(context);
    Object first = new Object(), second = new Object();
    v.setTag(first);
    v.setTag(123, null);
    check(v.getTag(123) == null);
    v.setTag(123, second);
    check(v.getTag() == first && v.getTag(123) == second);
    v.setTag(123, null);
    check(v.getTag() == first && v.getTag(123) == null);
    check(v.getViewTreeObserver() == v.getViewTreeObserver());
  }

  private static void changingChildren() {
    FrameLayout parent = new FrameLayout(context);
    java.util.Random random = new java.util.Random(3991);
    ArrayList<View> expected = new ArrayList<>();
    View[] views = new View[115];
    for (int i = 0; i < views.length; ++i) views[i] = new View(context);
    for (int i = 0; i < 8000; ++i) {
      View v = views[random.nextInt(views.length)];
      int n = expected.size();
      if (n > 0 && i % 7 == 1) {
        parent.removeViewAt(0);
        expected.remove(0);
      } else if (n > 0 && i % 29 == 2) {
        int at = random.nextInt(n);
        int end = at + random.nextInt(n - at + 1);
        parent.removeViews(at, end - at);
        expected.subList(at, end).clear();
      } else if (v.getParent() == null) {
        int at = switch (i % 3) { case 0 -> 0; case 1 -> n; default -> random.nextInt(n + 1); };
        parent.addView(v, at);
        expected.add(at, v);
      } else if (i % 2 == 0) {
        parent.removeView(v);
        expected.remove(v);
      } else {
        parent.bringChildToFront(v);
        expected.remove(v);
        expected.add(v);
      }
      check(parent.getChildCount() == expected.size());
      for (int k = 0; k < expected.size(); ++k) {
        check(parent.getChildAt(k) == expected.get(k));
        check(parent.indexOfChild(expected.get(k)) == k);
      }
      if (i % 100 == 0) {
        parent.setActivated((i / 100 & 1) == 0);
        for (View child : expected) check(child.isActivated() == parent.isActivated());
      }
    }
  }

  private static void stableTraversal() {
    FrameLayout parent = new FrameLayout(context);
    View red = new View(context), blue = new View(context), green = new View(context);
    red.setBackgroundColor(RED);
    blue.setBackgroundColor(BLUE);
    green.setBackgroundColor(GREEN);
    View mutating = new View(context) {
      @Override protected void onDraw(Canvas canvas) {
        parent.removeView(blue);
        if (green.getParent() == null) parent.addView(green);
      }
    };
    for (View child : new View[]{parent, mutating, red, blue, green}) child.layout(0, 0, 8, 8);
    parent.addView(mutating);
    parent.addView(red);
    parent.addView(blue);
    check(pixel(parent) == BLUE && parent.getChildCount() == 3);
    check(pixel(parent) == GREEN);
    parent.bringChildToFront(red);
    check(pixel(parent) == RED);
    parent.removeAllViews();
    check(pixel(parent) == 0);
    int[] calls = {0};
    parent.getViewTreeObserver().addOnGlobalLayoutListener(() -> {
      if (++calls[0] == 1) parent.requestLayout();
    });
    parent.requestLayout();
    check(calls[0] == 1);
  }

  public static void main(String[] args) {
    states();
    drawables();
    hierarchy();
    stableTraversal();
    removal();
    changingChildren();
    System.out.println("View visibility passed " + checks + " checks");
  }
}
