package android.graphics;

import android.view.PixelCopy;
import android.view.Surface;
import com.venture.runtime.NativeHost;

final class VenturePixelCopy {
  static boolean tryCopy(Surface source, HardwareRenderer.CopyRequest request) {
    long window = source.ventureNativeWindow();
    if (window == 0 && source.isValid()) return false;
    request.onCopyFinished(copy(window, request));
    return true;
  }

  private static int copy(long window, HardwareRenderer.CopyRequest request) {
    if (window == 0) return PixelCopy.ERROR_SOURCE_INVALID;
    Rect rect = request.mSrcRect;
    if (request.mDestinationBitmap == null) {
      int[] size = NativeHost.surfaceSize(window);
      if (size == null || size[0] <= 0 || size[1] <= 0) return PixelCopy.ERROR_SOURCE_INVALID;
      request.getDestinationBitmap(size[0], size[1]);
    }
    Bitmap bitmap = request.mDestinationBitmap;
    int width = bitmap.getWidth(), height = bitmap.getHeight();
    int[] pixels = new int[Math.multiplyExact(width, height)];
    int result = NativeHost.copySurfacePixels(window, rect.left, rect.top, rect.right, rect.bottom,
        width, height, pixels);
    if (result == PixelCopy.SUCCESS) bitmap.setPixels(pixels, 0, width, 0, 0, width, height);
    return result;
  }
}
