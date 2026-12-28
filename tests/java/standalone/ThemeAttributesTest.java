import android.R;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Random;

// Compiles against the Android SDK as well as Venture.
public final class ThemeAttributesTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("check " + checks);
    ++checks;
  }
  private static void fails(Class<? extends RuntimeException> type, Runnable action) {
    try {
      action.run();
      throw new AssertionError("expected " + type.getName());
    } catch (RuntimeException e) {
      if (!type.isInstance(e)) throw e;
      ++checks;
    }
  }
  private static void dimensions() {
    DisplayMetrics m = new DisplayMetrics();
    m.density = 2.5f;
    m.scaledDensity = 3;
    m.xdpi = 254;
    Random r = new Random(941);
    for (int i = 0; i < 10000; i++) {
      int unit = i % 6, radix = i % 4;
      int packed = (r.nextInt() & ~255) | radix << 4 | unit;
      float n = Math.scalb((float) (packed >> 8), switch (radix) {
        case 0 -> 0;
        case 1 -> -7;
        case 2 -> -15;
        default -> -23;
      });
      check(TypedValue.complexToFloat(packed) == n);
      float pixels = TypedValue.convertDimensionToPixels(unit, n, m);
      check(pixels == TypedValue.complexToDimension(packed, m));
      float back = TypedValue.convertPixelsToDimension(unit, pixels, m);
      check(Math.abs(back - n) <= Math.ulp(n) * 3);
      check(TypedValue.complexToDimensionPixelOffset(packed, m) == (int) pixels);
      int rounded = (int) (pixels >= 0 ? pixels + .5f : pixels - .5f);
      if (rounded == 0) rounded = (int) Math.signum(n);
      check(TypedValue.complexToDimensionPixelSize(packed, m) == rounded);
    }
    check(TypedValue.complexToFraction((64 << 8) | 16, 6, 22) == 3);
    check(TypedValue.complexToFraction((64 << 8) | 17, 6, 22) == 11);
    m.density = m.xdpi = m.scaledDensity = 0;
    for (int i = 1; i <= 5; ++i) check(TypedValue.deriveDimension(i, 11, m) == 0);
    fails(IllegalArgumentException.class, () -> TypedValue.deriveDimension(12, 7, m));
    check("3.0dip".equals(TypedValue.coerceToString(TypedValue.TYPE_DIMENSION, 3 << 8 | 1)));
    check("50.0%p".equals(TypedValue.coerceToString(TypedValue.TYPE_FRACTION, 64 << 8 | 17)));
    check("#abcdef".equals(TypedValue.coerceToString(TypedValue.TYPE_INT_COLOR_RGB8, 0xabcdef)));
    var a = new TypedValue();
    var b = new TypedValue();
    a.type = TypedValue.TYPE_INT_COLOR_ARGB4;
    a.density = 480;
    a.assetCookie = 3;
    a.resourceId = 67;
    a.changingConfigurations = 7;
    b.sourceResourceId = b.changingConfigurations = 9;
    b.setTo(a);
    check(b.isColorType() && b.density == 480 && b.resourceId == 67 && b.assetCookie == 3);
    check(b.sourceResourceId == 9 && b.changingConfigurations == 9);
  }

  private static void verifyTheme(Resources.Theme theme) {
    // Includes theme-to-theme aliases, multi-hop resource references,
    // absent fields, @null and references to style bags.
    Resources res = theme.getResources();
    int[] ids = new int[512];
    for (int i = 0; i < ids.length; ++i) ids[i] = R.attr.disabledAlpha + i;
    var field = new TypedValue();
    var target = new TypedValue();
    int count = 0, refs = 0, nulls = 0;
    try (TypedArray a = theme.obtainStyledAttributes(ids)) {
      for (int i = 0; i < ids.length; ++i) {
        int resource = 0;
        boolean present = theme.resolveAttribute(ids[i], field, false);
        if (present && field.type == TypedValue.TYPE_REFERENCE) {
          resource = field.data;
          if (resource != 0) {
            ++refs;
            try {
              res.getValue(resource, target, true);
              resource = target.type == TypedValue.TYPE_NULL ? 0 : target.resourceId;
            } catch (Resources.NotFoundException bag) {
              check(a.getType(i) == TypedValue.TYPE_REFERENCE);
            }
          }
          if (resource == 0) {
            present = false;
            ++nulls;
          }
        }
        check(a.getResourceId(i, 0) == resource);
        check(a.hasValueOrEmpty(i) == present);
        if (present) check(a.getIndex(count++) == i);
      }
      check(a.getIndexCount() == count && count > 40 && refs > 20 && nulls > 0);
    }
  }

  private static void themes() {
    Resources r = Resources.getSystem();
    var light = r.newTheme();
    var copy = r.newTheme();
    check(light.equals(copy) && light.hashCode() == 0 && light.getResources() == r);
    check(!light.resolveAttribute(R.attr.disabledAlpha, new TypedValue(), false));
    light.applyStyle(R.style.Theme_Material_Light, true);
    verifyTheme(light);
    check(!light.equals(copy) && light.hashCode() == 31 * R.style.Theme_Material_Light + 1);
    copy.setTo(light);
    copy.setTo(copy);
    check(light.equals(copy) && light.hashCode() == copy.hashCode());
    check(light.toString().contains("Theme.Material.Light"));
    int[] attrs = {R.attr.textViewStyle, R.attr.disabledAlpha, R.attr.textViewStyle};
    var old = copy.obtainStyledAttributes(attrs);
    var other = copy.obtainStyledAttributes(attrs);
    check(old != other && old.length() == 3 && old.getResources() == r);
    int style = old.getResourceId(0, 0);
    check(style != 0 && old.peekValue(0).type == TypedValue.TYPE_REFERENCE);
    check(old.getType(1) == TypedValue.TYPE_FLOAT && old.getFloat(1, -1) > 0);
    check(old.getIndex(1) == 1);
    check(old.getIndexCount() == 3 && old.getIndex(2) == 2);
    check(other.getIndex(2) == 2);
    old.recycle();
    fails(IllegalStateException.class, old::length);
    fails(IllegalStateException.class, old::getIndexCount);
    fails(IllegalStateException.class, () -> old.getIndex(0));
    fails(IllegalStateException.class, old::recycle);
    check(other.getIndexCount() == 3 && other.getIndex(1) == 1);
    attrs[1] = R.attr.textViewStyle;
    try (var edited = copy.obtainStyledAttributes(attrs)) {
      check(edited.getResourceId(1, 0) == style && other.getType(1) == TypedValue.TYPE_FLOAT);
    }
    copy.applyStyle(R.style.Theme_Material, true);
    check(!copy.equals(light));
    verifyTheme(copy);
    check(other.getResourceId(0, 0) == style);
    other.close();
    int hash = copy.hashCode();
    copy.applyStyle(R.style.Theme_Material, true);
    check(copy.hashCode() == hash);
    copy.rebase();
    verifyTheme(copy);
    verifyTheme(light);
    int[] order = light.getAttributeResolutionStack(R.attr.textViewStyle, R.style.Theme_Material, 0);
    check(order.length > 0 && order[0] == style && light.getExplicitStyle(null) == 0);
    int fallback = R.style.Widget_Material_ProgressBar;
    for (int attr : new int[] {R.attr.windowFrame, R.attr.disabledAlpha, R.attr.textColorLink}) {
      int[] stack = light.getAttributeResolutionStack(attr, fallback, 0);
      check(stack.length > 0 && stack[0] == fallback);
      try (var a = light.obtainStyledAttributes(null, new int[] {R.attr.indeterminate}, attr, fallback);
           var b = light.obtainStyledAttributes(fallback, new int[] {R.attr.indeterminate})) {
        check(a.getSourceResourceId(0, 0) == b.getSourceResourceId(0, 0));
        check(a.getBoolean(0, false) == b.getBoolean(0, false));
      }
    }
    check(light.getDrawable(R.color.white) != null);
    fails(Resources.NotFoundException.class, () -> r.getFont(R.color.white));
  }

  private static void overlappingQueries() {
    var theme = Resources.getSystem().newTheme();
    int[] lengths = {3, 16, 17, 96, 97, 128, 129, 512, 513};
    for (int style : new int[]{R.style.Theme_Material_Light, R.style.Theme_Material}) {
      theme.applyStyle(style, true);
      var resolved = new TypedValue();
      check(theme.resolveAttribute(R.attr.textViewStyle, resolved, false));
      int text = resolved.data;
      check(theme.resolveAttribute(R.attr.disabledAlpha, resolved, true));
      float disabled = resolved.getFloat();
      for (int n : lengths) {
        // The ends and length stay the same. Alternate a style reference
        // with a float in the middle and keep the first handle live.
        int[] ids = new int[n];
        ids[0] = ids[n - 1] = R.attr.textViewStyle;
        int middle = n / 2;
        ids[middle] = R.attr.disabledAlpha;
        try (var first = theme.obtainStyledAttributes(ids)) {
          for (int i = 0; i < 12; ++i) {
            boolean ref = (i & 1) == 0;
            ids[middle] = ref ? R.attr.textViewStyle : R.attr.disabledAlpha;
            try (var a = theme.obtainStyledAttributes(ids)) {
              check(a.getIndexCount() == 3 && a.getIndex(1) == middle);
              check(a.getResourceId(n - 1, -1) == text);
              if (ref) check(a.getResourceId(middle, -1) == text);
              else check(a.getFloat(middle, -1) == disabled);
            }
            check(first.getFloat(middle, -1) == disabled);
          }
        }
      }
    }
  }

  // Compiled XML with unqualified style="?android:attr/textViewStyle",
  // literal values, a reference, a theme alias, @empty and @null.
  private static byte[] layout() {
    String[] names = {"style", "text", "id", "padding", "enabled", "alpha", "visibility",
        "background", "scaleX", "scaleY", "maxWidth", "height", "textColor", "fontFamily",
        "View", "http://schemas.android.com/apk/res/android", "hello"};
    int[] ids = {0, R.attr.text, R.attr.id, R.attr.padding, R.attr.enabled, R.attr.alpha,
        R.attr.visibility, R.attr.background, R.attr.scaleX, R.attr.scaleY, R.attr.maxWidth,
        R.attr.height, R.attr.textColor, R.attr.fontFamily};
    int[] types = {2, 3, 1, 5, 18, 2, 17, 28, 0, 1, 6, 16, 1, 3};
    int[] data = {R.attr.textViewStyle, 16, R.color.black, (1 << 8) | 48, 1,
        R.attr.disabledAlpha, 8, 0xff55aa11, 1, 0, (32 << 8) | 17, -2, R.color.white, 16};
    var b = ByteBuffer.allocate(2048).order(ByteOrder.LITTLE_ENDIAN);
    b.putInt(0x00080003).putInt(0);
    int pool = b.position(), start = pool + 28 + 4 * names.length;
    b.putInt(0x001c0001).putInt(0).putInt(names.length).putInt(0).putInt(0).putInt(start - pool).putInt(0);
    b.position(start);
    for (int i = 0; i < names.length; ++i) {
      b.putInt(pool + 28 + 4 * i, b.position() - start);
      b.putShort((short) names[i].length());
      for (char c : names[i].toCharArray()) b.putChar(c);
      b.putChar((char) 0);
    }
    while (b.position() % 4 != 0) b.put((byte) 0);
    b.putInt(pool + 4, b.position() - pool);
    b.putInt(0x00080180).putInt(8 + 4 * ids.length);
    for (int id : ids) b.putInt(id);
    b.putInt(0x00100102).putInt(36 + 20 * ids.length).putInt(1).putInt(-1);
    b.putInt(-1).putInt(14).putInt(0x00140014).putInt(ids.length).putInt(1 << 16);
    for (int i = 0; i < ids.length; ++i) {
      b.putInt(i == 0 ? -1 : 15).putInt(i).putInt(-1).putInt(8 | types[i] << 24).putInt(data[i]);
    }
    b.putInt(0x00100103).putInt(24).putInt(1).putInt(-1).putInt(-1).putInt(14);
    b.putInt(4, b.position());
    return java.util.Arrays.copyOf(b.array(), b.position());
  }
  private static void xml() throws Exception {
    int source = 0x7f010001;
    Resources res = new Resources(Resources.getSystem().getAssets(), null, null) {
      @Override public java.io.InputStream openRawResource(int id) {
        check(id == source);
        return new java.io.ByteArrayInputStream(layout());
      }
    };
    var theme = res.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    int[] ids = {R.attr.text, R.attr.id, R.attr.padding, R.attr.enabled, R.attr.alpha,
        R.attr.visibility, R.attr.background, R.attr.scaleX, R.attr.scaleY, R.attr.maxWidth,
        R.attr.height, R.attr.textColor, R.attr.fontFamily};
    try (var parser = res.getLayout(source)) {
      check(parser.nextTag() == parser.START_TAG);
      check(Resources.getAttributeSetSourceResId(parser) == source);
      check(parser.getStyleAttribute() == R.attr.textViewStyle);
      var v = new TypedValue();
      check(theme.resolveAttribute(R.attr.textViewStyle, v, true));
      check(v.type == TypedValue.TYPE_REFERENCE && v.resourceId == theme.getExplicitStyle(parser));
      check(theme.resolveAttribute(R.attr.disabledAlpha, v, true));
      try (TypedArray raw = res.obtainAttributes(parser, ids);
           TypedArray a = theme.obtainStyledAttributes(parser, ids, 0, 0)) {
        check(raw.getType(4) == TypedValue.TYPE_ATTRIBUTE && raw.getSourceResourceId(4, 9) == 9);
        fails(UnsupportedOperationException.class, () -> raw.getFont(4));
        check(parser.nextTag() == parser.END_TAG);
        check(a.getPositionDescription() != null && a.length() == ids.length);
        check("hello".equals(a.getNonResourceString(0)) && "hello".contentEquals(a.getText(0)));
        check(a.getNonResourceString(1) == null && a.getResourceId(1, 0) == R.color.black);
        check(a.getSourceResourceId(1, 0) == source && a.peekValue(1).sourceResourceId == source);
        check(a.getDimensionPixelOffset(2, 3) == 0 && a.getDimensionPixelSize(2, 0) == 1);
        check(a.getLayoutDimension(2, "padding") == 1 && a.getDimension(2, 1) > 0);
        check(a.getBoolean(3, false) && a.getFloat(4, -1) == v.getFloat());
        check(a.getInteger(5, -1) == 8 && a.getInt(5, -1) == 8);
        check(a.getColorStateList(6).getDefaultColor() == 0xff55aa11 && a.getDrawable(6) != null);
        check(!a.hasValue(7) && a.hasValueOrEmpty(7) && a.peekValue(7) == null);
        check(!a.hasValue(8) && !a.hasValueOrEmpty(8) && a.getType(8) == TypedValue.TYPE_NULL);
        check(a.getIndexCount() == ids.length - 1 && a.getIndex(7) == 7 && a.getIndex(8) == 9);
        check(a.getFraction(9, 4, 20, 0) == 5 && a.getLayoutDimension(10, 4) == -2);
        check(a.getColor(11, 0) == -1 && a.getDrawable(11) != null && a.getFont(12) == null);
        check(a.getValue(2, v) && v.type == TypedValue.TYPE_DIMENSION && v.sourceResourceId == source);
        check(!a.getValue(7, v) && a.getLayoutDimension(7, 19) == 19);
        fails(UnsupportedOperationException.class, () -> a.getLayoutDimension(8, "missing"));
        fails(UnsupportedOperationException.class, () -> a.getInteger(4, -1));
        fails(UnsupportedOperationException.class, () -> a.getDimension(5, 0));
      }
      parser.setInput(new java.io.StringReader("<View/>"));
      check(parser.nextTag() == parser.START_TAG && Resources.getAttributeSetSourceResId(parser) == 0);
    }
  }

  public static void main(String[] args) throws Exception {
    dimensions();
    themes();
    overlappingQueries();
    xml();
    System.out.println("CASES theme attribute checks " + checks);
  }
}
