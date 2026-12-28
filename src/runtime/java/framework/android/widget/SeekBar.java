package android.widget;

import android.content.Context;
import android.util.AttributeSet;

public class SeekBar extends AbsSeekBar {
  public interface OnSeekBarChangeListener {
    void onProgressChanged(SeekBar bar, int progress, boolean fromUser);
    void onStartTrackingTouch(SeekBar bar);
    void onStopTrackingTouch(SeekBar bar);
  }
  private OnSeekBarChangeListener listener;

  public SeekBar(Context c) { this(c, null); }
  public SeekBar(Context c, AttributeSet attrs) { this(c, attrs, android.R.attr.seekBarStyle); }
  public SeekBar(Context c, AttributeSet attrs, int style) { this(c, attrs, style, 0); }
  public SeekBar(Context c, AttributeSet attrs, int style, int res) { super(c, attrs, style, res); }

  public void setOnSeekBarChangeListener(OnSeekBarChangeListener value) { listener = value; }
  @Override boolean needsProgressCallbacks() { return listener != null; }
  @Override void onProgressChanged(int value, boolean user) {
    if (listener != null) listener.onProgressChanged(this, value, user);
  }
  @Override void onStartTrackingTouch() { if (listener != null) listener.onStartTrackingTouch(this); }
  @Override void onStopTrackingTouch() { if (listener != null) listener.onStopTrackingTouch(this); }
  @Override public CharSequence getAccessibilityClassName() { return SeekBar.class.getName(); }
}
