package android.util;

import java.io.PrintStream;

public class PrintStreamPrinter implements Printer {
  private final PrintStream out;
  public PrintStreamPrinter(PrintStream out) { this.out = out; }
  @Override public void println(String text) { out.println(text); }
}
