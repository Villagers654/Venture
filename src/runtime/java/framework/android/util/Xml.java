package android.util;

import java.io.IOException;
import java.io.InputStream;
import java.io.Reader;
import java.io.StringReader;
import java.io.UnsupportedEncodingException;
import javax.xml.XMLConstants;
import javax.xml.parsers.ParserConfigurationException;
import javax.xml.parsers.SAXParserFactory;
import org.xml.sax.ContentHandler;
import org.xml.sax.InputSource;
import org.xml.sax.SAXException;
import org.xml.sax.helpers.DefaultHandler;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import org.xmlpull.v1.XmlSerializer;

public class Xml {
  private Xml() {}

  public static String FEATURE_RELAXED = "http://xmlpull.org/v1/doc/features.html#relaxed";

  public enum Encoding {
    US_ASCII("US-ASCII"), UTF_8("UTF-8"), UTF_16("UTF-16"), ISO_8859_1("ISO-8859-1");

    private final String name;
    Encoding(String name) { this.name = name; }
  }

  public static Encoding findEncodingByName(String name) throws UnsupportedEncodingException {
    if (name == null) return Encoding.UTF_8;
    for (Encoding encoding : Encoding.values())
      if (encoding.name.equalsIgnoreCase(name)) return encoding;
    throw new UnsupportedEncodingException(name);
  }

  public static void parse(String xml, ContentHandler handler) throws SAXException {
    try {
      parse(new StringReader(xml), handler);
    } catch (IOException impossible) {
      throw new AssertionError(impossible);
    }
  }

  public static void parse(Reader input, ContentHandler handler) throws IOException, SAXException {
    parseSource(new InputSource(input), handler);
  }

  public static void parse(InputStream input, Encoding encoding, ContentHandler handler)
      throws IOException, SAXException {
    var source = new InputSource(input);
    source.setEncoding(encoding.name);
    parseSource(source, handler);
  }

  private static void parseSource(InputSource input, ContentHandler handler) throws IOException, SAXException {
    try {
      var factory = SAXParserFactory.newDefaultNSInstance();
      // Only consume the supplied document. Do not resolve other resources on the host.
      factory.setFeature(XMLConstants.FEATURE_SECURE_PROCESSING, true);
      factory.setFeature("http://apache.org/xml/features/disallow-doctype-decl", true);
      var reader = factory.newSAXParser().getXMLReader();
      reader.setProperty(XMLConstants.ACCESS_EXTERNAL_DTD, "");
      reader.setProperty(XMLConstants.ACCESS_EXTERNAL_SCHEMA, "");
      reader.setErrorHandler(new DefaultHandler());
      reader.setContentHandler(handler);
      reader.parse(input);
    } catch (ParserConfigurationException e) {
      throw new SAXException(e);
    }
  }

  public static XmlPullParser newPullParser() {
    XmlPullParser parser = new org.kxml2.io.KXmlParser();
    try {
      parser.setFeature(XmlPullParser.FEATURE_PROCESS_NAMESPACES, true);
    } catch (XmlPullParserException e) {
      throw new AssertionError(e);
    }
    return parser;
  }

  public static XmlSerializer newSerializer() {
    return new org.kxml2.io.KXmlSerializer();
  }

  public static AttributeSet asAttributeSet(XmlPullParser parser) {
    return parser instanceof AttributeSet attributes ? attributes : new XmlPullAttributes(parser);
  }
}
