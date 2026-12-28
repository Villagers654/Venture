package com.venture.runtime;
import android.util.AttributeSet;
public class LayoutAttributes implements AttributeSet {
  public final BinaryResources.Node node;
  public final int sourceId;
  public LayoutAttributes(BinaryResources.Node n) { this(n, 0); }
  public LayoutAttributes(BinaryResources.Node n, int sourceId) {
    node = n;
    this.sourceId = sourceId;
  }
  private BinaryResources.Value value(int i) {
    return node.orderedAttributes.get(i).value();
  }
  private int index(String ns, String name) {
    for (int i = 0; i < getAttributeCount(); i++) {
      var a = node.orderedAttributes.get(i);
      if (a.name().equals(name) && (ns == null || a.namespace().equals(ns)))
        return i;
    }
    return -1;
  }
  public int getAttributeCount() {
    return node.orderedAttributes.size();
  }
  public String getAttributeName(int i) {
    return node.orderedAttributes.get(i).name();
  }
  public String getAttributeValue(int i) {
    return value(i).encoded();
  }
  public String getAttributeValue(String ns, String name) {
    int i = index(ns, name);
    return i < 0 ? null : getAttributeValue(i);
  }
  public String getPositionDescription() {
    return "binary XML <" + node.name + ">";
  }
  public int getAttributeNameResource(int i) {
    return node.orderedAttributes.get(i).resourceId();
  }
  public int getAttributeListValue(int i, String[] options, int def) {
    if (i < 0)
      return def;
    String v = getAttributeValue(i);
    for (int n = 0; n < options.length; n++)
      if (options[n].equals(v))
        return n;
    return def;
  }
  public boolean getAttributeBooleanValue(int i, boolean def) {
    return i < 0                ? def
        : value(i).type() == 18 ? value(i).data() != 0
                                : Boolean.parseBoolean(getAttributeValue(i));
  }
  public int getAttributeResourceValue(int i, int def) {
    return i < 0 || value(i).type() != 1 ? def : value(i).data();
  }
  public int getAttributeIntValue(int i, int def) {
    return i < 0 ? def : value(i).data();
  }
  public int getAttributeUnsignedIntValue(int i, int def) {
    int v = getAttributeIntValue(i, def);
    return v < 0 ? def : v;
  }
  public float getAttributeFloatValue(int i, float def) {
    return i < 0               ? def
        : value(i).type() == 4 ? Float.intBitsToFloat(value(i).data())
                               : value(i).data();
  }
  public int getAttributeListValue(String ns, String name, String[] options, int def) {
    return getAttributeListValue(index(ns, name), options, def);
  }
  public boolean getAttributeBooleanValue(String ns, String name, boolean def) {
    return getAttributeBooleanValue(index(ns, name), def);
  }
  public int getAttributeResourceValue(String ns, String name, int def) {
    return getAttributeResourceValue(index(ns, name), def);
  }
  public int getAttributeIntValue(String ns, String name, int def) {
    return getAttributeIntValue(index(ns, name), def);
  }
  public int getAttributeUnsignedIntValue(String ns, String name, int def) {
    return getAttributeUnsignedIntValue(index(ns, name), def);
  }
  public float getAttributeFloatValue(String ns, String name, float def) {
    return getAttributeFloatValue(index(ns, name), def);
  }
  public String getIdAttribute() {
    return getAttributeValue(null, "id");
  }
  public String getClassAttribute() {
    return getAttributeValue(null, "class");
  }
  public int getIdAttributeResourceValue(int def) {
    return getAttributeResourceValue(null, "id", def);
  }
  public int getStyleAttribute() {
    var style = node.attributes.get("style");
    return style != null && (style.type() == 1 || style.type() == 2) ? style.data() : 0;
  }
  // A view and its superclasses query the same XML element several
  // times. Keep a small index of positions, validating the ID on every
  // hit. Collisions and large elements use the ordinary ordered search.
  private byte[] positions;
  public BinaryResources.Value byId(int id) {
    var attrs = node.orderedAttributes;
    int n = attrs.size(), bucket = (id ^ (id >>> 8)) & 31;
    if (positions != null) {
      int i = (positions[bucket] & 255) - 1;
      if (i >= 0 && i < n) {
        var hit = attrs.get(i);
        if (hit.resourceId() == id) return hit.value();
      }
    }
    for (int i = 0; i < n; ++i) {
      var attr = attrs.get(i);
      if (attr.resourceId() == id) {
        if (n >= 8 && i < 255) {
          if (positions == null) positions = new byte[32];
          positions[bucket] = (byte) (i + 1);
        }
        return attr.value();
      }
    }
    return null;
  }
}
