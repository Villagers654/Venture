package android.util;

import org.xmlpull.v1.XmlPullParser;

/** A live view of a text parser. Only compiled resources provide attribute name IDs. */
final class XmlPullAttributes implements AttributeSet {
  private final XmlPullParser input;

  XmlPullAttributes(XmlPullParser input) { this.input = input; }

  @Override public int getAttributeCount() { return input.getAttributeCount(); }
  @Override public String getAttributeNamespace(int index) { return input.getAttributeNamespace(index); }
  @Override public String getAttributeName(int index) { return input.getAttributeName(index); }
  @Override public String getAttributeValue(int index) { return input.getAttributeValue(index); }
  @Override public String getAttributeValue(String ns, String name) { return input.getAttributeValue(ns, name); }
  @Override public String getPositionDescription() { return input.getPositionDescription(); }
  @Override public int getAttributeNameResource(int index) { return 0; }

  private static int option(String value, String[] choices, int fallback) {
    if (value != null && !value.isEmpty())
      for (int i = 0; i < choices.length; ++i) if (value.equals(choices[i])) return i;
    return fallback;
  }
  private static boolean flag(String value, boolean fallback) {
    if (value == null || value.isEmpty()) return fallback;
    return value.equals("1") || value.equals("true") || value.equals("TRUE");
  }
  private static int number(String value, int fallback, boolean unsigned) {
    if (value == null || value.isEmpty()) return fallback;
    // Resource values may use #, 0x, or leading-zero octal syntax. Unsigned
    // values are parsed in a wider type and returned as their low 32 bits.
    return unsigned ? Long.decode(value).intValue() : Integer.decode(value);
  }
  private static float decimal(String value, float fallback) {
    return value == null ? fallback : Float.parseFloat(value);
  }

  @Override public int getAttributeListValue(int index, String[] choices, int fallback) {
    return option(getAttributeValue(index), choices, fallback);
  }
  @Override public int getAttributeListValue(String ns, String name, String[] choices, int fallback) {
    return option(getAttributeValue(ns, name), choices, fallback);
  }

  @Override public boolean getAttributeBooleanValue(int index, boolean fallback) {
    return flag(getAttributeValue(index), fallback);
  }
  @Override public boolean getAttributeBooleanValue(String ns, String name, boolean fallback) {
    return flag(getAttributeValue(ns, name), fallback);
  }

  @Override public int getAttributeIntValue(int index, int fallback) {
    return number(getAttributeValue(index), fallback, false);
  }
  @Override public int getAttributeIntValue(String ns, String name, int fallback) {
    return number(getAttributeValue(ns, name), fallback, false);
  }

  @Override public int getAttributeUnsignedIntValue(int index, int fallback) {
    return number(getAttributeValue(index), fallback, true);
  }
  @Override public int getAttributeUnsignedIntValue(String ns, String name, int fallback) {
    return number(getAttributeValue(ns, name), fallback, true);
  }

  @Override public int getAttributeResourceValue(int index, int fallback) {
    return number(getAttributeValue(index), fallback, false);
  }
  @Override public int getAttributeResourceValue(String ns, String name, int fallback) {
    return number(getAttributeValue(ns, name), fallback, false);
  }

  @Override public float getAttributeFloatValue(int index, float fallback) {
    return decimal(getAttributeValue(index), fallback);
  }
  @Override public float getAttributeFloatValue(String ns, String name, float fallback) {
    return decimal(getAttributeValue(ns, name), fallback);
  }

  @Override public String getIdAttribute() { return getAttributeValue(null, "id"); }
  @Override public String getClassAttribute() { return getAttributeValue(null, "class"); }
  @Override public int getIdAttributeResourceValue(int fallback) {
    return getAttributeResourceValue(null, "id", fallback);
  }
  @Override public int getStyleAttribute() { return getAttributeResourceValue(null, "style", 0); }
}
