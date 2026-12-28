package android.content.res;

import android.os.Parcel;
import android.os.Parcelable;
import android.util.TypedValue;
import com.venture.runtime.BinaryResources;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Set;

public class ColorStateList implements Parcelable {
  private static final int[][] SINGLE = {{}};
  private final int[][] states;
  private final int[] colors;

  public ColorStateList(int[][] states, int[] colors) {
    if (states.length != colors.length || colors.length == 0) throw new IllegalArgumentException();
    this.states = new int[states.length][];
    for (int i = 0; i < states.length; ++i) this.states[i] = states[i].clone();
    this.colors = colors.clone();
  }
  private ColorStateList(int color) {
    states = SINGLE;
    colors = new int[] {color};
  }
  public static ColorStateList valueOf(int color) { return new ColorStateList(color); }

  public int getDefaultColor() {
    for (int i = states.length - 1; i > 0; --i)
      if (states[i].length == 0) return colors[i];
    return colors[0];
  }
  public boolean isStateful() { return states[0].length > 0; }
  public boolean hasFocusStateSpecified() {
    for (int[] spec : states) {
      for (int attribute : spec) {
        if (attribute == 0) break;
        if (Math.abs(attribute) == android.R.attr.state_focused) return true;
      }
    }
    return false;
  }
  public boolean isOpaque() {
    for (int color : colors) if ((color >>> 24) != 255) return false;
    return true;
  }
  public ColorStateList withAlpha(int alpha) {
    int[] tinted = new int[colors.length];
    for (int i = 0; i < colors.length; i++) tinted[i] = (colors[i] & 0xffffff) | (alpha << 24);
    return new ColorStateList(states, tinted);
  }
  public int getColorForState(int[] state, int fallback) {
    for (int i = 0; i < states.length; ++i)
      if (android.util.StateSet.stateSetMatches(states[i], state)) return colors[i];
    return fallback;
  }

  static int modulate(int color, float factor) {
    int alpha = Math.clamp(Math.round((color >>> 24) * factor), 0, 255);
    return (color & 0xffffff) | (alpha << 24);
  }

  // Compiled selectors keep attribute IDs, references and float bits that
  // would be lost by converting them into ordinary XML text.
  static ColorStateList inflate(Resources res, BinaryResources.Node root, Resources.Theme theme,
                                Set<Integer> active) {
    if (!root.name.equals("selector")) throw new IllegalArgumentException("Not a selector");
    var specs = new ArrayList<int[]>();
    int[] colors = new int[root.children.size()];
    for (var item : root.children) {
      if (!item.name.equals("item")) continue;
      int[] spec = new int[item.orderedAttributes.size()];
      int count = 0, color = 0xffff00ff;
      float alpha = 1;
      for (var attr : item.orderedAttributes) {
        int id = attr.resourceId();
        var v = attr.value();
        if (v.type() == TypedValue.TYPE_ATTRIBUTE) {
          var resolved = new TypedValue();
          if (theme == null || !theme.resolveAttribute(v.data(), resolved, false)) continue;
          v = new BinaryResources.Value(resolved.type, resolved.data, null);
        }
        if (id == android.R.attr.color) {
          color = v.type() == TypedValue.TYPE_REFERENCE
              ? res.itemColor(v.data(), theme, active) : v.data();
        } else if (id == android.R.attr.alpha) {
          if (v.type() == TypedValue.TYPE_REFERENCE) v = res.value(v.data());
          if (v.type() == TypedValue.TYPE_FLOAT) alpha = Float.intBitsToFloat(v.data());
        } else if (id != 0 && id != android.R.attr.lStar) {
          spec[count++] = v.data() != 0 ? id : -id;
        }
      }
      colors[specs.size()] = modulate(color, alpha);
      specs.add(Arrays.copyOf(spec, count));
    }
    return new ColorStateList(specs.toArray(int[][]::new), Arrays.copyOf(colors, specs.size()));
  }

  public int describeContents() { return 0; }
  public void writeToParcel(Parcel parcel, int flags) {
    parcel.writeInt(states.length);
    for (int[] spec : states) parcel.writeIntArray(spec);
    parcel.writeIntArray(colors);
  }
  public static final Parcelable.Creator<ColorStateList> CREATOR = new Parcelable.Creator<>() {
    public ColorStateList createFromParcel(Parcel parcel) {
      int n = parcel.readInt();
      if (n <= 0 || n >= parcel.dataAvail()) throw new android.os.BadParcelableException("Bad color count");
      int[][] specs = new int[n][];
      for (int i = 0; i < n; i++) specs[i] = parcel.createIntArray();
      return new ColorStateList(specs, parcel.createIntArray());
    }
    public ColorStateList[] newArray(int size) { return new ColorStateList[size]; }
  };
}
