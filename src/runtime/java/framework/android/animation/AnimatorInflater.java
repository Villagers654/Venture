package android.animation;

import android.R;
import android.content.Context;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.content.res.XmlResourceParser;
import android.util.PathParser;
import android.util.PathParser.PathData;
import android.util.TypedValue;
import android.view.InflateException;
import android.view.animation.AnimationUtils;
import com.venture.runtime.ResourceXmlParser.AnimationTags;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import org.xmlpull.v1.XmlPullParserException;

/** Android property animation resources, including nested sets and state selectors. */
public class AnimatorInflater {
  private static final int FLOAT = 0, INT = 1, PATH = 2, COLOR = 3, INFER = 4;
  private static final int[] ORDER = {R.attr.ordering};
  private static final int[] VALUES = {
      R.attr.propertyName, R.attr.valueType, R.attr.valueFrom, R.attr.valueTo
  };
  private static final int[] ANIMATOR = {
      R.attr.propertyName, R.attr.valueType, R.attr.valueFrom, R.attr.valueTo,
      R.attr.duration, R.attr.startOffset, R.attr.repeatCount, R.attr.repeatMode,
      R.attr.interpolator, R.attr.pathData, R.attr.propertyXName, R.attr.propertyYName
  };
  private static final int[] KEY = {R.attr.fraction, R.attr.value, R.attr.interpolator};
  private static final int[] ITEM = {R.attr.animation};

  public static Animator loadAnimator(Context context, int id) throws Resources.NotFoundException {
    try (var xml = context.getResources().ventureAnimation(id)) {
      xml.nextTag();
      return read(context, xml);
    } catch (IOException | XmlPullParserException e) {
      throw missing(id, e);
    }
  }

  public static StateListAnimator loadStateListAnimator(Context context, int id)
      throws Resources.NotFoundException {
    try (var xml = context.getResources().ventureAnimation(id)) {
      xml.nextTag();
      require(xml, "selector");
      StateListAnimator result = new StateListAnimator();
      while (xml.nextTag() == XmlResourceParser.START_TAG) {
        require(xml, "item");
        var attrs = xml.attributes();
        int[] spec = new int[attrs.getAttributeCount()];
        int count = 0;
        for (int i = 0; i < spec.length; ++i) {
          int attr = attrs.getAttributeNameResource(i);
          if (attr != 0 && attr != R.attr.animation)
            spec[count++] = attrs.getAttributeBooleanValue(i, false) ? attr : -attr;
        }
        int resource;
        try (var a = context.obtainStyledAttributes(attrs, ITEM)) {
          resource = a.getResourceId(0, 0);
        }
        Animator child;
        if (resource != 0) {
          child = loadAnimator(context, resource);
        } else {
          if (xml.nextTag() != XmlResourceParser.START_TAG)
            throw new InflateException("Expected an animation in selector item");
          child = read(context, xml);
        }
        end(xml);
        result.addState(count == spec.length ? spec : Arrays.copyOf(spec, count), child);
      }
      return result;
    } catch (IOException | XmlPullParserException e) {
      throw missing(id, e);
    }
  }

  private static Resources.NotFoundException missing(int id, Exception cause) {
    var e = new Resources.NotFoundException("Cannot read animator #0x" + Integer.toHexString(id));
    e.initCause(cause);
    return e;
  }
  private static void require(AnimationTags xml, String tag) {
    if (!tag.equals(xml.getName()))
      throw new InflateException("Expected " + tag + ", found " + xml.getName());
  }
  private static void end(AnimationTags xml) throws IOException, XmlPullParserException {
    if (xml.nextTag() != XmlResourceParser.END_TAG)
      throw new InflateException("Unexpected nested element " + xml.getName());
  }

  // Enter on a start tag and leave on its matching end tag.
  private static Animator read(Context context, AnimationTags xml)
      throws IOException, XmlPullParserException {
    if ("set".equals(xml.getName())) {
      boolean together;
      try (var a = context.obtainStyledAttributes(xml.attributes(), ORDER)) {
        together = a.getInt(0, 0) == 0;
      }
      var set = new AnimatorSet();
      var children = new ArrayList<Animator>();
      while (xml.nextTag() == XmlResourceParser.START_TAG) children.add(read(context, xml));
      if (together) set.playTogether(children);
      else set.playSequentially(children);
      return set;
    }

    boolean object = "objectAnimator".equals(xml.getName());
    if (!object) require(xml, "animator");
    ValueAnimator animator = object ? new ObjectAnimator() : new ValueAnimator();
    try (var a = context.obtainStyledAttributes(xml.attributes(), ANIMATOR)) {
      animator.setDuration(a.getInt(4, 300));
      animator.setStartDelay(a.getInt(5, 0));
      animator.setRepeatCount(a.getInt(6, 0));
      animator.setRepeatMode(a.getInt(7, ValueAnimator.RESTART));
      int interpolator = a.getResourceId(8, 0);
      if (interpolator != 0) animator.setInterpolator(AnimationUtils.loadInterpolator(context, interpolator));
      int type = a.getInt(1, INFER);
      if (object && a.hasValue(9)) {
        var path = PathParser.createPathFromPathData(a.getString(9));
        String x = a.getString(10), y = a.getString(11);
        if (x == null && y == null) throw new InflateException("Missing path coordinate properties");
        animator.setValues(ObjectAnimator.coordinates(x, y, path, type == INT));
      } else {
        String name = object ? a.getString(0) : "";
        if (object) ((ObjectAnimator) animator).setPropertyName(name);
        var values = endpoints(a, name, type);
        if (values != null) animator.setValues(values);
      }
    }
    ArrayList<PropertyValuesHolder> holders = null;
    while (xml.nextTag() == XmlResourceParser.START_TAG) {
      require(xml, "propertyValuesHolder");
      PropertyValuesHolder values = holder(context, xml);
      if (values == null) continue;
      if (holders == null) holders = new ArrayList<>();
      holders.add(values);
    }
    if (holders != null) animator.setValues(holders.toArray(PropertyValuesHolder[]::new));
    return animator;
  }

  private static boolean color(TypedArray a, int i) {
    int type = a.getType(i);
    return type >= TypedValue.TYPE_FIRST_COLOR_INT && type <= TypedValue.TYPE_LAST_COLOR_INT;
  }
  private static float decimal(TypedArray a, int i) {
    return a.getType(i) == TypedValue.TYPE_DIMENSION ? a.getDimension(i, 0) : a.getFloat(i, 0);
  }
  private static int whole(TypedArray a, int i, int type) {
    if (a.getType(i) == TypedValue.TYPE_DIMENSION) return (int) a.getDimension(i, 0);
    return type == COLOR || color(a, i) ? a.getColor(i, 0) : a.getInt(i, 0);
  }
  private static PropertyValuesHolder endpoints(TypedArray a, String name, int type) {
    boolean from = a.hasValue(2), to = a.hasValue(3);
    if (!from && !to) return null;
    int first = from ? 2 : 3;
    boolean pair = from && to;
    if (type == INFER) type = color(a, 2) || color(a, 3) ? COLOR : FLOAT;
    if (type == FLOAT) {
      float start = decimal(a, first);
      return pair ? PropertyValuesHolder.ofFloat(name, start, decimal(a, 3))
          : PropertyValuesHolder.ofFloat(name, start);
    }
    if (type == PATH) {
      var start = new PathData(a.getString(first));
      if (!pair) return PropertyValuesHolder.ofObject(name, new PathEvaluator(), start);
      var end = new PathData(a.getString(3));
      if (!PathParser.canMorph(start, end)) throw new InflateException("Incompatible pathData for " + name);
      return PropertyValuesHolder.ofObject(name, new PathEvaluator(), start, end);
    }
    int start = whole(a, first, type);
    var values = pair ? PropertyValuesHolder.ofInt(name, start, whole(a, 3, type))
        : PropertyValuesHolder.ofInt(name, start);
    if (type == COLOR) values.setEvaluator(ArgbEvaluator.INSTANCE);
    return values;
  }

  // Each clone owns a separate mutable path result.
  static final class PathEvaluator implements TypeEvaluator<PathData> {
    private final PathData result = new PathData();
    @Override public PathData evaluate(float fraction, PathData start, PathData end) {
      if (start == null || end == null || !PathParser.interpolatePathData(result, start, end, fraction))
        throw new IllegalArgumentException("Incompatible pathData");
      return result;
    }
  }

  private static PropertyValuesHolder holder(Context context, AnimationTags xml)
      throws IOException, XmlPullParserException {
    String name;
    int type;
    PropertyValuesHolder fallback;
    try (var a = context.obtainStyledAttributes(xml.attributes(), VALUES)) {
      name = a.getString(0);
      type = a.getInt(1, INFER);
      fallback = endpoints(a, name, type);
    }
    ArrayList<Keyframe> frames = new ArrayList<>();
    while (xml.nextTag() == XmlResourceParser.START_TAG) {
      require(xml, "keyframe");
      try (var a = context.obtainStyledAttributes(xml.attributes(), KEY)) {
        float time = a.getFloat(0, -1);
        if (type == INFER) type = color(a, 1) ? COLOR : FLOAT;
        Keyframe key;
        if (!a.hasValue(1)) key = empty(type, time);
        else if (type == FLOAT) key = Keyframe.ofFloat(time, decimal(a, 1));
        else if (type == PATH) key = Keyframe.ofObject(time, new PathData(a.getString(1)));
        else key = Keyframe.ofInt(time, whole(a, 1, type));
        int id = a.getResourceId(2, 0);
        if (id != 0) key.setInterpolator(AnimationUtils.loadInterpolator(context, id));
        frames.add(key);
      }
      end(xml);
    }
    if (frames.isEmpty()) return fallback;
    distribute(frames, type);
    var values = PropertyValuesHolder.ofKeyframe(name, frames.toArray(Keyframe[]::new));
    if (type == COLOR) values.setEvaluator(ArgbEvaluator.INSTANCE);
    if (type == PATH) values.setEvaluator(new PathEvaluator());
    return values;
  }
  private static Keyframe empty(int type, float fraction) {
    return switch (type) {
      case FLOAT -> Keyframe.ofFloat(fraction);
      case PATH -> Keyframe.ofObject(fraction);
      default -> Keyframe.ofInt(fraction);
    };
  }
  private static void distribute(ArrayList<Keyframe> frames, int type) {
    // An omitted end fraction takes the boundary. An explicit interior
    // fraction needs an extra endpoint whose value comes from the target.
    Keyframe last = frames.getLast();
    if (last.getFraction() < 0) last.setFraction(1);
    else if (last.getFraction() < 1) frames.add(empty(type, 1));
    Keyframe first = frames.getFirst();
    if (first.getFraction() < 0) first.setFraction(0);
    else if (first.getFraction() > 0) frames.add(0, empty(type, 0));
    for (int i = 1; i < frames.size() - 1; ++i) {
      if (frames.get(i).getFraction() >= 0) continue;
      int start = i - 1;
      while (i < frames.size() - 1 && frames.get(i).getFraction() < 0) ++i;
      float left = frames.get(start).getFraction();
      float step = (frames.get(i).getFraction() - left) / (i - start);
      for (int j = start + 1; j < i; ++j) frames.get(j).setFraction(left + step * (j - start));
    }
  }
}
