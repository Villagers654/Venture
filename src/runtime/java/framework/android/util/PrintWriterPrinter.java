package android.util;

import java.io.PrintWriter;

public class PrintWriterPrinter implements Printer {
  private final PrintWriter out;
  public PrintWriterPrinter(PrintWriter out) { this.out = out; }
  @Override public void println(String text) { out.println(text); }
}
