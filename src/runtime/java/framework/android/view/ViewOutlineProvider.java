package android.view;
public abstract class ViewOutlineProvider {
  public static final ViewOutlineProvider BACKGROUND = new ViewOutlineProvider() {
    public void getOutline(View view, android.graphics.Outline outline) {
      var background = view.getBackground();
      if (background != null) {
        background.getOutline(outline);
      } else {
        outline.setRect(0, 0, view.getWidth(), view.getHeight());
        outline.setAlpha(0);
      }
    }
  };
  public static final ViewOutlineProvider BOUNDS = new ViewOutlineProvider() {
    public void getOutline(View view, android.graphics.Outline outline) {
      outline.setRect(0, 0, view.getWidth(), view.getHeight());
    }
  };
  public static final ViewOutlineProvider PADDED_BOUNDS = new ViewOutlineProvider() {
    public void getOutline(View view, android.graphics.Outline outline) {
      outline.setRect(view.getPaddingLeft(), view.getPaddingTop(),
          view.getWidth() - view.getPaddingRight(), view.getHeight() - view.getPaddingBottom());
    }
  };
  public abstract void getOutline(View view, android.graphics.Outline outline);
}
