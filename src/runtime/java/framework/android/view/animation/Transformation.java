package android.view.animation;

import android.graphics.Matrix;

public class Transformation {
  public static final int TYPE_IDENTITY = 0, TYPE_ALPHA = 1, TYPE_MATRIX = 2, TYPE_BOTH = 3;
  private final Matrix matrix = new Matrix();
  private float alpha = 1;
  private int type = TYPE_BOTH;

  public void clear() {
    matrix.reset();
    alpha = 1;
    type = TYPE_BOTH;
  }
  public Matrix getMatrix() { return matrix; }
  public float getAlpha() { return alpha; }
  public void setAlpha(float alpha) { this.alpha = alpha; }
  public int getTransformationType() { return type; }
  public void setTransformationType(int type) { this.type = type; }
  public void set(Transformation other) {
    matrix.set(other.matrix);
    alpha = other.alpha;
    type = other.type;
  }
  public void compose(Transformation other) {
    alpha *= other.alpha;
    matrix.preConcat(other.matrix);
  }
  public void postCompose(Transformation other) {
    alpha *= other.alpha;
    matrix.postConcat(other.matrix);
  }
}
