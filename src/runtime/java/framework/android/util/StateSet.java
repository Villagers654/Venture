package android.util;

import android.R;

public final class StateSet {
  private StateSet() {}
  public static final int[] WILD_CARD = {};
  public static final int[] NOTHING = {0};

  public static boolean isWildCard(int[] spec) {
    return spec.length == 0 || spec[0] == 0;
  }
  public static boolean stateSetMatches(int[] spec, int[] states) {
    if (states == null) return spec == null || isWildCard(spec);
    for (int test : spec) {
      if (test == 0) break;
      boolean found = false;
      int target = Math.abs(test);
      for (int state : states) {
        if (state == 0) break;
        if (state == target) {
          found = true;
          break;
        }
      }
      if ((test > 0) != found) return false;
    }
    return true;
  }
  public static boolean stateSetMatches(int[] spec, int state) {
    for (int test : spec) {
      if (test == 0) break;
      if ((test > 0) != (state == Math.abs(test))) return false;
    }
    return true;
  }
  public static int[] trimStateSet(int[] states, int size) {
    if (states.length == size) return states;
    int[] trimmed = new int[size];
    System.arraycopy(states, 0, trimmed, 0, size);
    return trimmed;
  }
  public static String dump(int[] states) {
    StringBuilder result = new StringBuilder();
    for (int state : states) {
      result.append(switch (state) {
        case R.attr.state_window_focused -> "W ";
        case R.attr.state_pressed -> "P ";
        case R.attr.state_selected -> "S ";
        case R.attr.state_focused -> "F ";
        case R.attr.state_enabled -> "E ";
        case R.attr.state_checked -> "C ";
        case R.attr.state_activated -> "A ";
        case R.attr.state_hovered -> "H ";
        default -> "";
      });
    }
    return result.toString();
  }
}
