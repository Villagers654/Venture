package android.util;

public class StringBuilderPrinter implements Printer {
  private final StringBuilder builder;
  public StringBuilderPrinter(StringBuilder builder) { this.builder = builder; }
  @Override public void println(String text) {
    builder.append(text);
    if (!text.endsWith("\n")) builder.append('\n');
  }
}
