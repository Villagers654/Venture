package com.venture.runtime.web;

import java.util.IdentityHashMap;
import java.util.Map;

/**
 * A WebView's page on its way into a Surface. There is no Android view renderer
 * here, so a Surface's canvas (Surface.lockCanvas) draws nothing, with one
 * exception: a web view plugin draws its WebView into a Surface of its own to
 * get the page as a texture or a compositor layer. The view hands the page's
 * picture to that canvas here, and the Surface posts it when it is unlocked.
 */
public final class SurfaceFrames {
  /** One whole picture: premultiplied ARGB, one int per pixel, top row first. */
  public record Frame(int[] argb, int width, int height) {}

  private static final Frame NONE = new Frame(null, 0, 0);
  // Canvases between lockCanvas and unlockCanvasAndPost: a handful at most.
  private static final Map<Object, Frame> locked = new IdentityHashMap<>();

  private SurfaceFrames() {}

  /** Surface.lockCanvas: this canvas belongs to a Surface until it is taken back. */
  public static void lock(Object canvas) {
    synchronized (locked) {
      locked.put(canvas, NONE);
    }
  }

  /** WebView.onDraw: gives the canvas the page's picture; false when it is not a Surface's canvas. */
  public static boolean draw(Object canvas, int[] argb, int width, int height) {
    if (argb == null || width <= 0 || height <= 0 || argb.length != (long) width * height) return false;
    synchronized (locked) {
      if (!locked.containsKey(canvas)) return false;
      locked.put(canvas, new Frame(argb, width, height));
      return true;
    }
  }

  /** Surface.unlockCanvasAndPost: the picture drawn into the canvas since lock, or null. */
  public static Frame unlock(Object canvas) {
    synchronized (locked) {
      Frame frame = locked.remove(canvas);
      return frame == NONE ? null : frame;
    }
  }
}
