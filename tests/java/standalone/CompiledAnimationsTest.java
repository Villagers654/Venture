import android.R;
import android.animation.Animator;
import android.animation.AnimatorInflater;
import android.animation.AnimatorSet;
import android.animation.ObjectAnimator;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.util.DisplayMetrics;
import android.view.View;
import android.view.animation.Animation;
import android.view.animation.AnimationUtils;
import android.view.animation.Transformation;
import java.util.Arrays;

/** Compare compiled animation loading to public XML parsers under changing configurations. */
public final class CompiledAnimationsTest {
  private static int checks;

  private static void check(boolean valid) {
    if (!valid) throw new AssertionError("compiled animation " + checks);
    ++checks;
  }

  private static Context context(Resources res) {
    return new ContextWrapper(null) {
      @Override public Resources getResources() { return res; }
    };
  }

  private static int id(Resources r, String type, String name) {
    int id = r.getIdentifier(name, type, "android");
    check(id != 0);
    return id;
  }

  private static void poses(Animation a, Animation b) {
    check(a != b && a.getClass() == b.getClass());
    check(a.getDuration() == b.getDuration() && a.getStartOffset() == b.getStartOffset());
    a.initialize(134, 59, 360, 540);
    b.initialize(134, 59, 360, 540);
    a.setStartTime(0);
    b.setStartTime(0);
    float[] x = new float[9], y = new float[9];
    for (int i = 0; i <= 32; ++i) {
      long time = a.getDuration() * i / 32;
      var left = new Transformation();
      var right = new Transformation();
      check(a.getTransformation(time, left) == b.getTransformation(time, right));
      check(left.getAlpha() == right.getAlpha());
      left.getMatrix().getValues(x);
      right.getMatrix().getValues(y);
      check(Arrays.equals(x, y));
    }
  }

  private static void independent(Context context) throws Exception {
    Resources r = context.getResources();
    int fade = R.animator.fade_in;
    var view = new View(context);
    var first = (ObjectAnimator) AnimatorInflater.loadAnimator(context, fade);
    long duration = first.getDuration();
    first.setTarget(view);
    first.setDuration(7);
    first.setCurrentFraction(1);
    check(view.getAlpha() == 1);
    first.setPropertyName("rotation");
    for (int i = 0; i < 8; ++i) {
      var again = (ObjectAnimator) AnimatorInflater.loadAnimator(context, fade);
      check(again != first && again.getTarget() == null && again.getDuration() == duration);
      check("alpha".equals(again.getPropertyName()) && again.getValues()[0] != first.getValues()[0]);
    }
    int id = id(r, "anim", "btn_checkbox_to_checked_box_inner_merged_animation");
    try (XmlResourceParser parser = r.getAnimation(id)) {
      check(parser.nextTag() == XmlResourceParser.START_TAG && "set".equals(parser.getName()));
      AnimatorSet one = (AnimatorSet) AnimatorInflater.loadAnimator(context, id);
      check("set".equals(parser.getName()) && parser.getDepth() == 1);
      Animator child = one.getChildAnimations().get(0);
      long ms = child.getDuration();
      child.setDuration(ms + 123);
      AnimatorSet two = (AnimatorSet) AnimatorInflater.loadAnimator(context, id);
      var other = two.getChildAnimations().get(0);
      check(child != other && other.getDuration() == ms);
      check(parser.nextTag() == XmlResourceParser.START_TAG && parser.getDepth() == 2);
      check(Resources.getAttributeSetSourceResId(parser) == id);
    }
  }

  private static void provider(Resources system) {
    var redirect = new Resources(system.getAssets(), system.getDisplayMetrics(), system.getConfiguration()) {
      int requests;
      @Override public XmlResourceParser getAnimation(int id) {
        if (id == 42) id = (++requests & 1) == 1 ? R.animator.fade_in : R.animator.fade_out;
        return super.getAnimation(id);
      }
    };
    var c = context(redirect);
    var v = new View(c);
    for (int i = 0; i < 12; ++i) {
      var a = (ObjectAnimator) AnimatorInflater.loadAnimator(c, 42);
      a.setTarget(v);
      a.setCurrentFraction(1);
      check(v.getAlpha() == ((i & 1) == 0 ? 1 : 0));
    }
    check(redirect.requests == 12);
  }

  public static void main(String[] args) throws Exception {
    Resources system = Resources.getSystem();
    var r = new Resources(system.getAssets(), system.getDisplayMetrics(), system.getConfiguration());
    var custom = new Resources(system.getAssets(), system.getDisplayMetrics(), system.getConfiguration()) {
      int calls;
      @Override public XmlResourceParser getAnimation(int id) {
        ++calls;
        return super.getAnimation(id);
      }
    };
    Context a = context(r), b = context(custom);
    independent(a);
    provider(system);
    for (int dpi : new int[]{160, 240, 420, 160}) {
      var metrics = new DisplayMetrics();
      metrics.setTo(system.getDisplayMetrics());
      var config = new Configuration(system.getConfiguration());
      metrics.densityDpi = config.densityDpi = dpi;
      metrics.density = dpi / 160f;
      r.updateConfiguration(config, metrics);
      custom.updateConfiguration(config, metrics);
      int style = dpi == 160 ? R.style.Theme_Material : R.style.Theme_Material_Light;
      a.getTheme().applyStyle(style, true);
      b.getTheme().applyStyle(style, true);
      for (String name : new String[]{"fade_in", "slide_in_left", "push_up_in", "activity_open_exit"}) {
        int id = id(r, "anim", name);
        poses(AnimationUtils.loadAnimation(a, id), AnimationUtils.loadAnimation(b, id));
      }
      for (String name : new String[]{"linear", "accelerate_quad", "fast_out_slow_in", "anticipate", "cycle"}) {
        int id = id(r, "interpolator", name);
        var first = AnimationUtils.loadInterpolator(a, id);
        var other = AnimationUtils.loadInterpolator(b, id);
        for (int i = -2; i < 260; ++i)
          check(first.getInterpolation(i / 256f) == other.getInterpolation(i / 256f));
      }
      int selector = id(r, "anim", "button_state_list_anim_material");
      var first = AnimatorInflater.loadStateListAnimator(a, selector);
      check(first != AnimatorInflater.loadStateListAnimator(a, selector));
      check(first != AnimatorInflater.loadStateListAnimator(b, selector));
    }
    check(custom.calls >= 40);
    System.out.println("CASES compiled animations " + checks);
  }
}
