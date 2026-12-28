import android.R;
import android.content.res.ColorStateList;
import android.graphics.*;
import android.graphics.drawable.*;
import android.graphics.drawable.DrawableContainer.DrawableContainerState;
import android.os.SystemClock;
import android.util.StateSet;
import java.util.Arrays;
import java.util.IdentityHashMap;

public class DrawableFramesTest {
  private static final int P = R.attr.state_pressed, F = R.attr.state_focused, E = R.attr.state_enabled;
  private static final int RED = 0xffcc0033, BLUE = 0xff002299, GREEN = 0xff22ee11;
  private static int checks;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("frame check " + checks);
    ++checks;
  }
  private static int sample(Drawable d) {
    Bitmap image = Bitmap.createBitmap(7, 7, Bitmap.Config.ARGB_8888);
    d.draw(new Canvas(image));
    return image.getPixel(3, 3);
  }

  private static void matching() {
    check(StateSet.stateSetMatches(null, null));
    check(!StateSet.stateSetMatches(new int[]{-P}, null));
    check(StateSet.stateSetMatches(new int[]{-P}, StateSet.NOTHING));
    check(StateSet.isWildCard(StateSet.WILD_CARD) && StateSet.isWildCard(StateSet.NOTHING));
    check(StateSet.stateSetMatches(new int[]{E, -F, 0, F}, E));
    check(!StateSet.stateSetMatches(new int[]{E, -E}, E));
    check(StateSet.dump(new int[]{P, E, F}).equals("P E F "));
    int[] spare = {E, P, F};
    check(StateSet.trimStateSet(spare, 3) == spare);
    check(Arrays.equals(StateSet.trimStateSet(spare, 2), new int[]{E, P}));
    for (int required = 0; required < 32; ++required) {
      for (int forbidden = 0; forbidden < 32; ++forbidden) {
        int[] spec = new int[12];
        int n = 0;
        for (int b = 0; b < 5; ++b) {
          if ((required >> b & 1) != 0) spec[n++] = b + 1;
          if ((forbidden >> b & 1) != 0) spec[n++] = -b - 1;
        }
        spec[n + 1] = 777;
        ColorStateList tint = new ColorStateList(new int[][]{spec}, new int[]{GREEN});
        for (int selected = 0; selected < 32; ++selected) {
          int[] states = new int[7];
          int count = 0;
          for (int b = 4; b >= 0; --b)
            if ((selected >> b & 1) != 0) states[count++] = b + 1;
          states[count + 1] = 1;
          boolean match = (selected & required) == required && (selected & forbidden) == 0;
          check(StateSet.stateSetMatches(spec, states) == match);
          check(tint.getColorForState(states, RED) == (match ? GREEN : RED));
        }
      }
    }
  }

  private static final class Queue implements Drawable.Callback {
    final IdentityHashMap<Runnable, Long> pending = new IdentityHashMap<>();
    Drawable root;
    int changes;
    Queue(Drawable d) {
      root = d;
      d.setCallback(this);
    }
    @Override public void invalidateDrawable(Drawable who) {
      check(who == root);
      ++changes;
    }
    @Override public void scheduleDrawable(Drawable who, Runnable task, long when) {
      check(who == root && pending.put(task, when) == null);
    }
    @Override public void unscheduleDrawable(Drawable who, Runnable task) {
      check(who == root);
      pending.remove(task);
    }
    void tick() {
      check(pending.size() == 1);
      Runnable next = pending.keySet().iterator().next();
      pending.remove(next);
      next.run();
    }
  }

  private static void selectors() {
    StateListDrawable d = new StateListDrawable();
    ColorDrawable pressed = new ColorDrawable(RED), normal = new ColorDrawable(BLUE);
    int[] spec = {E, P, -F};
    d.addState(spec, pressed);
    check(d.isStateful() && d.hasFocusStateSpecified() && d.getCurrent() == null);
    d.addState(StateSet.WILD_CARD, normal);
    d.addState(new int[]{P}, new ColorDrawable(GREEN));
    check(d.getStateCount() == 3 && d.getStateSet(0) == spec);
    check(d.getCurrent() == normal && d.findStateDrawableIndex(new int[]{P}) == 1);
    check(!pressed.isVisible() && normal.isVisible());
    Queue queue = new Queue(d);
    d.setBounds(1, 1, 6, 4);
    d.setLevel(800);
    d.setLayoutDirection(1);
    d.setHotspotBounds(0, 2, 5, 7);
    d.setAutoMirrored(true);
    int changes = queue.changes;
    pressed.invalidateSelf();
    check(queue.changes == changes);
    check(sample(d) == BLUE && d.setState(new int[]{P, E}));
    check(!d.setState(new int[]{P, E}));
    check(d.getCurrent() == pressed && pressed.isVisible() && !normal.isVisible());
    check(pressed.getBounds().equals(d.getBounds()) && pressed.getLevel() == 800);
    check(pressed.getLayoutDirection() == 1 && d.isAutoMirrored());
    Rect r = new Rect();
    pressed.getHotspotBounds(r);
    check(r.equals(new Rect(0, 2, 5, 7)) && sample(d) == RED);
    d.setTintList(new ColorStateList(new int[][]{{P}, {}}, new int[]{GREEN, BLUE}));
    check(sample(d) == GREEN);
    check(d.setState(new int[]{P, E, F}));
    check(sample(d) == GREEN && d.getCurrent() == normal);
    d.setState(StateSet.WILD_CARD);
    check(sample(d) == BLUE);
    StateListDrawable copy = (StateListDrawable) d.getConstantState().newDrawable().mutate();
    check(copy != d && copy.getCurrent() != normal && copy.getBounds().isEmpty());
    check(copy.getStateDrawable(0).getCallback() == copy && copy.getCallback() == null);
    check(copy.getStateSet(0) != spec && Arrays.equals(copy.getStateSet(0), spec));
    copy.setBounds(0, 0, 4, 4);
    copy.setState(new int[]{E, P});
    check(sample(copy) == GREEN && sample(d) == BLUE);
    copy.setAlpha(31);
    // ColorDrawable multiplies base alpha by (alpha + (alpha >> 7)) / 256.
    check(copy.getAlpha() == 31 && sample(copy) >>> 24 == 30 && d.getAlpha() == 255);
    d.setEnterFadeDuration(60000);
    d.setExitFadeDuration(60000);
    d.setState(new int[]{E, P});
    check(pressed.getAlpha() == 0 && normal.isVisible());
    queue.tick();
    d.jumpToCurrentState();
    check(pressed.getAlpha() == 255 && !normal.isVisible() && queue.pending.isEmpty());
    d.setState(StateSet.WILD_CARD);
    d.setVisible(false, false);
    check(!normal.isVisible() && !pressed.isVisible() && queue.pending.isEmpty());
  }

  private static final class Sized extends ColorDrawable {
    int size;
    Sized(int n) { size = n; }
    @Override public int getIntrinsicWidth() { return size; }
    @Override public int getIntrinsicHeight() { return 2 * size; }
    @Override public boolean getPadding(Rect r) {
      r.set(size, 1, size + 1, 4);
      return true;
    }
  }

  private static void levels() {
    LevelListDrawable d = new LevelListDrawable();
    Sized first = new Sized(4), second = new Sized(9);
    d.addLevel(1, 5, first);
    d.addLevel(5, 8, second);
    check(d.getCurrent() == null && d.getIntrinsicWidth() == -1 && d.getMinimumHeight() == 0);
    d.setLevel(1);
    d.setLevel(5);
    check(d.getCurrent() == first && first.getLevel() == 5 && d.getIntrinsicHeight() == 8);
    DrawableContainerState state = (DrawableContainerState) d.getConstantState();
    check(state.getChildCount() == 2 && state.getChild(1) == second);
    state.setConstantSize(true);
    check(state.isConstantSize() && d.getIntrinsicWidth() == 9 && d.getMinimumHeight() == 18);
    Rect r = new Rect();
    check(d.getPadding(r) && r.equals(new Rect(9, 1, 10, 4)));
    second.size = 14;
    second.invalidateSelf();
    check(d.getIntrinsicWidth() == 14 && d.getPadding(r) && r.left == 14);
    d.setAutoMirrored(true);
    d.setLayoutDirection(1);
    check(d.getPadding(r) && r.left == 15 && r.right == 14);
    state.setVariablePadding(true);
    check(d.getPadding(r) && r.left == 5 && r.right == 4);
    for (int i = 0; i < 93; ++i) d.addLevel(i * 3 + 10, i * 3 + 11, new Sized(i));
    check(state.getChildCount() == 95 && d.getMinimumWidth() == 92);
    d.setLevel(8);
    check(d.getCurrent() == second);
    d.setLevel(9);
    check(d.getCurrent() == null && d.getOpacity() == PixelFormat.TRANSPARENT);
    LevelListDrawable copy = (LevelListDrawable) state.newDrawable();
    check(((DrawableContainerState) copy.getConstantState()).isConstantSize());
    for (int i = 10; i < 289; ++i) {
      d.setLevel(i);
      copy.setLevel(i);
      int n = (i - 10) / 3;
      check((i - 10) % 3 == 2 ? d.getCurrent() == null : d.getCurrent() == state.getChild(n + 2));
      check((d.getCurrent() == null) == (copy.getCurrent() == null));
    }
    d.addLevel(-4, -1, new ColorDrawable() {
      @Override public ConstantState getConstantState() { return null; }
    });
    check(d.getConstantState() == null);
    d.setLevel(-4);
    check(d.getCurrent() != null);
  }

  private static void animation() {
    AnimationDrawable d = new AnimationDrawable();
    Queue q = new Queue(d);
    d.setBounds(0, 0, 7, 7);
    d.start();
    check(q.pending.isEmpty());
    d.stop();
    d.addFrame(new ColorDrawable(RED), 159);
    check(sample(d) == RED && d.getNumberOfFrames() == 1);
    d.start();
    check(d.isRunning() && q.pending.isEmpty());
    d.stop();
    d.addFrame(new ColorDrawable(GREEN), 87);
    d.addFrame(new ColorDrawable(BLUE), 140);
    d.setOneShot(true);
    long before = SystemClock.uptimeMillis();
    d.start();
    d.start();
    check(q.pending.get(d) >= before + 159 && d.isRunning());
    check(d.getCurrent() == d.getFrame(0) && d.isOneShot() && d.getDuration(1) == 87);
    q.tick();
    check(sample(d) == GREEN);
    d.setVisible(false, false);
    check(!d.isRunning() && q.pending.isEmpty());
    d.run();
    check(d.getCurrent() == d.getFrame(1));
    d.setVisible(true, false);
    check(d.isRunning() && sample(d) == GREEN);
    q.tick();
    check(!d.isRunning() && q.pending.isEmpty() && sample(d) == BLUE);
    d.start();
    check(sample(d) == RED && d.isRunning());
    d.stop();
    check(q.pending.isEmpty());
    d.setOneShot(false);
    for (int i = 3; i < 77; ++i) d.addFrame(new ColorDrawable(GREEN + i), i);
    d.start();
    for (int i = 1; i < 280; ++i) {
      q.tick();
      check(d.isRunning() && d.getCurrent() == d.getFrame(i % 77));
    }
    d.setVisible(true, true);
    check(sample(d) == RED && q.pending.size() == 1);
    AnimationDrawable copy = (AnimationDrawable) d.getConstantState().newDrawable();
    check(copy.getNumberOfFrames() == 77 && copy.getDuration(76) == 76 && !copy.isRunning());
    check(copy.getFrame(12) != d.getFrame(12) && copy.getFrame(12).getCallback() == copy);
    d.stop();
    check(!d.isRunning() && q.pending.isEmpty());

    StateListDrawable owner = new StateListDrawable();
    owner.addState(new int[]{P}, d);
    owner.addState(StateSet.WILD_CARD, new ColorDrawable());
    q = new Queue(owner);
    d.start();
    check(q.pending.isEmpty());
    owner.setState(new int[]{P});
    q.tick();
    check(d.isRunning() && d.getCurrent() == d.getFrame(1));
    owner.setState(StateSet.WILD_CARD);
    check(!d.isRunning() && q.pending.isEmpty());
    owner.setState(new int[]{P});
    check(d.isRunning() && d.getCurrent() == d.getFrame(0));
    owner.setVisible(false, true);
    check(!d.isRunning() && q.pending.isEmpty());
    d.stop();
    owner.setVisible(true, false);
    check(!d.isRunning() && q.pending.isEmpty());
  }

  private static void replacements() {
    AnimationDrawable frames = new AnimationDrawable();
    frames.addFrame(new ColorDrawable(RED), 9);
    frames.addFrame(new ColorDrawable(BLUE), 10);
    RotateDrawable wrapper = new RotateDrawable();
    LayerDrawable parent = new LayerDrawable(new Drawable[]{wrapper});
    Queue q = new Queue(parent);
    wrapper.setDrawable(frames);
    frames.start();
    q.tick();
    wrapper.setDrawable(null);
    check(q.pending.isEmpty() && frames.getCallback() == null && !frames.isRunning());
    parent.setDrawable(0, frames);
    q.tick();
    parent.setDrawable(0, null);
    check(q.pending.isEmpty() && frames.getCallback() == null && !frames.isRunning());
    wrapper.setDrawable(frames);
    parent.setDrawable(0, wrapper);
    q.tick();
    parent.setDrawable(0, new ColorDrawable());
    check(q.pending.isEmpty() && !frames.isRunning());
  }

  public static void main(String[] args) {
    matching();
    selectors();
    levels();
    animation();
    replacements();
    System.out.println("Drawable frames passed " + checks + " checks");
  }
}
