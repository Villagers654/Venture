package android.widget;

import android.R;
import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.drawable.Drawable;
import android.util.AttributeSet;

public class RatingBar extends AbsSeekBar {
  public interface OnRatingBarChangeListener {
    void onRatingChanged(RatingBar ratingBar, float rating, boolean fromUser);
  }
  private static final int[] ATTRS = {R.attr.numStars, R.attr.stepSize, R.attr.rating, R.attr.isIndicator};
  private int stars = 5, dragStart;
  private boolean indicator;
  private OnRatingBarChangeListener listener;

  public RatingBar(Context c) { this(c, null); }
  public RatingBar(Context c, AttributeSet attrs) { this(c, attrs, R.attr.ratingBarStyle); }
  public RatingBar(Context c, AttributeSet attrs, int style) { this(c, attrs, style, 0); }
  public RatingBar(Context c, AttributeSet attrs, int style, int res) {
    super(c, attrs, style, res);
    float step = .5f, rating = -1;
    if (c != null) {
      try (TypedArray a = c.obtainStyledAttributes(attrs, ATTRS, style, res)) {
        int count = a.getInt(0, stars);
        if (count > 0) stars = count;
        step = a.getFloat(1, step);
        rating = a.getFloat(2, rating);
        indicator = a.getBoolean(3, false);
      }
    }
    setFocusable(!indicator);
    setStepSize(step > 0 ? step : .5f);
    setKeyProgressIncrement(1);
    if (rating >= 0) setRating(rating);
  }

  @Override Drawable createTrack() { return ProgressDrawables.stars(stars, dp(24)); }
  public int getNumStars() { return stars; }
  public void setNumStars(int value) {
    if (value <= 0 || value == stars) return;
    stars = value;
    if (usingDefaultTrack()) replaceTrack(createTrack());
    else requestLayout();
    updateSecondary(getProgress());
  }
  public void setIsIndicator(boolean value) {
    indicator = value;
    setFocusable(!value);
  }
  public boolean isIndicator() { return indicator; }
  @Override boolean userAdjustable() { return !indicator; }
  @Override float touchProgressOffset() { return .6f; }
  @Override public synchronized void setMax(int value) {
    if (value > 0) super.setMax(value);
  }
  public float getStepSize() { return stars / (float) getMax(); }
  public void setStepSize(float step) {
    if (!(step > 0)) return;
    float levels = stars / step;
    int adjusted = (int) (levels / getMax() * getProgress());
    setMax((int) levels);
    setProgress(adjusted);
  }
  private float perStar() { return getMax() / (float) stars; }
  public float getRating() { return getProgress() / perStar(); }
  public void setRating(float rating) { setProgress(Math.round(rating * perStar())); }
  public void setOnRatingBarChangeListener(OnRatingBarChangeListener value) { listener = value; }
  public OnRatingBarChangeListener getOnRatingBarChangeListener() { return listener; }

  @Override boolean needsProgressCallbacks() { return true; }
  @Override void onStartTrackingTouch() { dragStart = getProgress(); }
  @Override void onStopTrackingTouch() {
    if (getProgress() != dragStart && listener != null) listener.onRatingChanged(this, getRating(), true);
  }
  @Override void onKeyChange() {
    if (listener != null) listener.onRatingChanged(this, getRating(), true);
  }
  private void updateSecondary(int value) {
    float levels = perStar();
    if (levels > 0) setSecondaryProgress((int) (Math.ceil(value / levels) * levels));
  }
  @Override void onProgressChanged(int value, boolean user) {
    updateSecondary(value);
    if (!user && listener != null) listener.onRatingChanged(this, value / perStar(), false);
  }
  @Override protected synchronized void onMeasure(int width, int height) {
    int naturalWidth = measureTrackAndThumb(width, height);
    if (!usingDefaultTrack() && sampleWidth <= 0) return;
    if (MeasureSpec.getMode(width) != MeasureSpec.EXACTLY) {
      long desired;
      if (sampleWidth > 0) {
        desired = (long) sampleWidth * stars;
      } else {
        if (naturalWidth < 0 || getClass() != RatingBar.class)
          naturalWidth = getProgressDrawable().getIntrinsicWidth();
        desired = (long) naturalWidth + getPaddingLeft() + getPaddingRight();
      }
      int pixels = Math.clamp(desired, 0, MEASURED_SIZE_MASK);
      setMeasuredDimension(resolveSizeAndState(pixels, width, 0), getMeasuredHeightAndState());
    }
  }
  @Override public CharSequence getAccessibilityClassName() { return RatingBar.class.getName(); }
}
