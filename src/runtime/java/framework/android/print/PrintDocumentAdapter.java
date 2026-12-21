package android.print;

import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;

/**
 * AOSP android.print.PrintDocumentAdapter. Venture has no print spooler (a Quest
 * has no print service), so the system never asks one for a layout or write pass.
 * An app can drive an adapter itself (web view plugins print a page to PDF that
 * way); WebView.createPrintDocumentAdapter returns one that has no document to
 * give, so its layout and write passes report failure.
 */
public abstract class PrintDocumentAdapter {
  public static final String EXTRA_PRINT_PREVIEW = "EXTRA_PRINT_PREVIEW";
  public PrintDocumentAdapter() {}
  public void onStart() {}
  public void onLayout(PrintAttributes oldAttributes, PrintAttributes newAttributes,
      CancellationSignal cancellationSignal, LayoutResultCallback callback, Bundle extras) {
    if (callback != null) callback.onLayoutFailed(null);
  }
  public void onWrite(PageRange[] pages, ParcelFileDescriptor destination, CancellationSignal cancellationSignal,
      WriteResultCallback callback) {
    if (callback != null) callback.onWriteFailed(null);
  }
  public void onFinish() {}

  /** AOSP hides the constructor from apps; classes in this package (the plugins' own) extend it. */
  public abstract static class LayoutResultCallback {
    public LayoutResultCallback() {}
    public void onLayoutFinished(PrintDocumentInfo info, boolean changed) {}
    public void onLayoutFailed(CharSequence error) {}
    public void onLayoutCancelled() {}
  }

  /** AOSP hides the constructor from apps; classes in this package (the plugins' own) extend it. */
  public abstract static class WriteResultCallback {
    public WriteResultCallback() {}
    public void onWriteFinished(PageRange[] pages) {}
    public void onWriteFailed(CharSequence error) {}
    public void onWriteCancelled() {}
  }
}
