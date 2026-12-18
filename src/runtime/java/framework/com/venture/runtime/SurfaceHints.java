package com.venture.runtime;

import static android.view.Surface.*;

/** XR owns the display rate. Both Android frameworks still validate the compositor hint. */
public final class SurfaceHints {
  private SurfaceHints() {}

  public static void checkFrameRate(float frameRate, int compatibility, int changeFrameRateStrategy) {
    if (!(frameRate >= 0) || Float.isInfinite(frameRate)
        || (compatibility != FRAME_RATE_COMPATIBILITY_DEFAULT && compatibility != FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
        || (changeFrameRateStrategy != CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS && changeFrameRateStrategy != CHANGE_FRAME_RATE_ALWAYS))
      throw new IllegalArgumentException("Invalid argument to Surface.setFrameRate()");
  }
}
