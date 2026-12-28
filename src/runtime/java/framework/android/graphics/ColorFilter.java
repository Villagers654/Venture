package android.graphics;

public class ColorFilter {
  // Inputs and outputs are straight sRGB. Filters run before destination blending.
  int filter(int argb) { return argb; }
}
