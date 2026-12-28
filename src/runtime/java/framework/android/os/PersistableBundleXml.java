package android.os;

import android.util.Xml;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Array;
import java.util.ArrayDeque;
import java.util.IdentityHashMap;
import java.util.Iterator;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import org.xmlpull.v1.XmlSerializer;

/** Android PersistableBundle streams use XmlUtils value tags inside a bundle element. */
final class PersistableBundleXml {
  private static final String NESTED = "pbundle_as_map";
  private record Frame(PersistableBundle bundle, Iterator<String> keys) {
    Frame(PersistableBundle b) { this(b, b.keySet().iterator()); }
  }

  static void write(PersistableBundle root, OutputStream stream) throws IOException {
    XmlSerializer out = Xml.newSerializer();
    out.setOutput(stream, "UTF-8");
    out.startTag(null, "bundle");
    var stack = new ArrayDeque<Frame>();
    var active = new IdentityHashMap<PersistableBundle, Boolean>();
    active.put(root, true);
    stack.push(new Frame(root));
    while (!stack.isEmpty()) {
      Frame current = stack.peek();
      if (!current.keys.hasNext()) {
        stack.pop();
        active.remove(current.bundle);
        out.endTag(null, stack.isEmpty() ? "bundle" : NESTED);
        continue;
      }
      String key = current.keys.next();
      Object value = current.bundle.get(key);
      String tag = tag(value);
      out.startTag(null, tag);
      if (key != null) out.attribute(null, "name", key);
      if (value instanceof PersistableBundle nested) {
        if (active.put(nested, true) != null) throw new IOException("Cyclic persistable bundle");
        stack.push(new Frame(nested));
        continue;
      }
      if (value instanceof String text) {
        out.text(text);
      } else if (value != null && value.getClass().isArray()) {
        int length = Array.getLength(value);
        out.attribute(null, "num", Integer.toString(length));
        for (int i = 0; i < length; ++i) {
          Object item = Array.get(value, i);
          out.startTag(null, "item");
          if (item != null) out.attribute(null, "value", item.toString());
          out.endTag(null, "item");
        }
      } else if (value != null) {
        out.attribute(null, "value", value.toString());
      }
      out.endTag(null, tag);
    }
    out.flush();
  }

  private static String tag(Object value) throws IOException {
    if (value == null) return "null";
    if (value instanceof PersistableBundle) return NESTED;
    if (value instanceof String) return "string";
    if (value instanceof Integer) return "int";
    if (value instanceof Long) return "long";
    if (value instanceof Double) return "double";
    if (value instanceof Boolean) return "boolean";
    if (value instanceof int[]) return "int-array";
    if (value instanceof long[]) return "long-array";
    if (value instanceof double[]) return "double-array";
    if (value instanceof boolean[]) return "boolean-array";
    if (value instanceof String[]) return "string-array";
    throw new IOException("Unsupported persistable value");
  }

  static PersistableBundle read(InputStream stream) throws IOException {
    XmlPullParser in = Xml.newPullParser();
    try {
      in.setInput(stream, "UTF-8");
      in.nextTag();
      in.require(XmlPullParser.START_TAG, null, "bundle");
      var stack = new ArrayDeque<PersistableBundle>();
      var root = new PersistableBundle();
      stack.push(root);
      while (!stack.isEmpty()) {
        if (in.nextTag() == XmlPullParser.END_TAG) {
          stack.pop();
          continue;
        }
        String name = in.getAttributeValue(null, "name");
        String tag = in.getName();
        PersistableBundle current = stack.peek();
        if (NESTED.equals(tag)) {
          var child = new PersistableBundle();
          current.putPersistableBundle(name, child);
          stack.push(child);
        } else if ("string".equals(tag)) {
          current.putString(name, in.nextText());
        } else if (tag.endsWith("-array")) {
          current.putValue(name, readArray(in, tag.substring(0, tag.length() - 6)));
        } else {
          current.putValue(name, scalar(tag, in.getAttributeValue(null, "value")));
          in.nextTag();
          in.require(XmlPullParser.END_TAG, null, tag);
        }
      }
      return root;
    } catch (XmlPullParserException | NumberFormatException ex) {
      throw new IOException("Invalid persistable bundle", ex);
    }
  }

  private static Object scalar(String tag, String value) throws IOException {
    if ("null".equals(tag)) return null;
    if ("string".equals(tag)) return value;
    if (value == null) throw new IOException("Missing " + tag + " value");
    return switch (tag) {
      case "int" -> Integer.valueOf(value);
      case "long" -> Long.valueOf(value);
      case "double" -> Double.valueOf(value);
      case "boolean" -> {
        if (!"true".equalsIgnoreCase(value) && !"false".equalsIgnoreCase(value))
          throw new IOException("Invalid boolean value");
        yield Boolean.valueOf(value);
      }
      default -> throw new IOException("Unexpected persistable tag " + tag);
    };
  }

  private static Object readArray(XmlPullParser in, String type) throws IOException, XmlPullParserException {
    Class<?> component = switch (type) {
      case "int" -> int.class;
      case "long" -> long.class;
      case "double" -> double.class;
      case "boolean" -> boolean.class;
      case "string" -> String.class;
      default -> throw new IOException("Unexpected array type " + type);
    };
    int count = Integer.parseInt(in.getAttributeValue(null, "num"));
    if (count < 0) throw new IOException("Negative item count");
    // Grow from the actual item stream instead of trusting the declared count.
    Object array = Array.newInstance(component, Math.min(count, 16));
    int n = 0;
    while (in.nextTag() != XmlPullParser.END_TAG) {
      in.require(XmlPullParser.START_TAG, null, "item");
      if (n == count) throw new IOException("Too many array items");
      if (n == Array.getLength(array)) {
        Object bigger = Array.newInstance(component, n + Math.min(n, count - n));
        System.arraycopy(array, 0, bigger, 0, n);
        array = bigger;
      }
      Array.set(array, n++, scalar(type, in.getAttributeValue(null, "value")));
      in.nextTag();
      in.require(XmlPullParser.END_TAG, null, "item");
    }
    if (n != count) throw new IOException("Missing array items");
    return array;
  }
}
