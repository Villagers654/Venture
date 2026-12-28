package android.view.animation;

import android.content.Context;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.SystemClock;
import com.venture.runtime.ResourceXmlParser.AnimationTags;
import java.io.IOException;
import org.xmlpull.v1.XmlPullParserException;

public class AnimationUtils {
  public static long currentAnimationTimeMillis() { return SystemClock.uptimeMillis(); }

  public static Animation loadAnimation(Context context, int id) {
    try (var xml = context.getResources().ventureAnimation(id)) {
      xml.nextTag();
      return readAnimation(context, xml);
    } catch (IOException | XmlPullParserException e) {
      throw new Resources.NotFoundException("Animation " + id + ": " + e);
    }
  }

  // Enter on a start tag and leave on its matching end tag.
  private static Animation readAnimation(Context context, AnimationTags xml)
      throws IOException, XmlPullParserException {
    Animation result = switch (xml.getName()) {
      case "alpha" -> new AlphaAnimation(context, xml.attributes());
      case "scale" -> new ScaleAnimation(context, xml.attributes());
      case "translate" -> new TranslateAnimation(context, xml.attributes());
      case "rotate" -> new RotateAnimation(context, xml.attributes());
      case "set" -> new AnimationSet(context, xml.attributes());
      default -> throw new Resources.NotFoundException("Unknown animation " + xml.getName());
    };
    while (xml.nextTag() == XmlResourceParser.START_TAG) {
      if (!(result instanceof AnimationSet set))
        throw new Resources.NotFoundException("Nested animation outside a set");
      set.addAnimation(readAnimation(context, xml));
    }
    return result;
  }

  public static Interpolator loadInterpolator(Context context, int id) {
    try (var xml = context.getResources().ventureAnimation(id)) {
      xml.nextTag();
      return switch (xml.getName()) {
        case "linearInterpolator" -> new LinearInterpolator();
        case "accelerateDecelerateInterpolator" -> new AccelerateDecelerateInterpolator();
        case "accelerateInterpolator" -> new AccelerateInterpolator(context, xml.attributes());
        case "decelerateInterpolator" -> new DecelerateInterpolator(context, xml.attributes());
        case "anticipateInterpolator" -> new AnticipateInterpolator(context, xml.attributes());
        case "overshootInterpolator" -> new OvershootInterpolator(context, xml.attributes());
        case "anticipateOvershootInterpolator" -> new AnticipateOvershootInterpolator(context, xml.attributes());
        case "bounceInterpolator" -> new BounceInterpolator();
        case "cycleInterpolator" -> new CycleInterpolator(context, xml.attributes());
        case "pathInterpolator" -> new PathInterpolator(context, xml.attributes());
        default -> throw new Resources.NotFoundException("Unknown interpolator " + xml.getName());
      };
    } catch (IOException | XmlPullParserException e) {
      throw new Resources.NotFoundException("Interpolator " + id + ": " + e);
    }
  }
}
