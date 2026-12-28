package com.venture.runtime;

import android.content.res.Configuration;
import android.os.LocaleList;
import android.util.DisplayMetrics;

/** The runtime's initial display profile. Application overrides start empty. */
public final class DeviceConfiguration {
  private DeviceConfiguration() {}

  public static Configuration create(DisplayMetrics display) {
    var profile = new Configuration();
    profile.fontScale = 1;
    profile.fontWeightAdjustment = 0;
    profile.colorMode = 0x5; // standard gamut and SDR
    profile.uiMode = 1 | Configuration.UI_MODE_NIGHT_NO;
    profile.screenLayout = 0x22; // normal size, long aspect ratio
    profile.touchscreen = 1;
    profile.keyboard = 1;
    profile.keyboardHidden = profile.hardKeyboardHidden = 2;
    profile.navigation = 1;
    profile.navigationHidden = 2;
    profile.setLocales(LocaleList.getDefault());
    updateDisplay(profile, display);
    return profile;
  }

  public static void updateDisplay(Configuration profile, DisplayMetrics display) {
    int dpi = display.densityDpi > 0 ? display.densityDpi : DisplayMetrics.DENSITY_XHIGH;
    float density = dpi / (float) DisplayMetrics.DENSITY_DEFAULT;
    profile.densityDpi = dpi;
    profile.screenWidthDp = Math.round(display.widthPixels / density);
    profile.screenHeightDp = Math.round(display.heightPixels / density);
    profile.smallestScreenWidthDp = Math.min(profile.screenWidthDp, profile.screenHeightDp);
    profile.orientation = display.widthPixels >= display.heightPixels
        ? Configuration.ORIENTATION_LANDSCAPE : Configuration.ORIENTATION_PORTRAIT;
  }
}
