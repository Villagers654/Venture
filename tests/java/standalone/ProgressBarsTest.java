import android.R;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.*;
import android.graphics.drawable.*;
import android.os.Parcel;
import android.os.Parcelable;
import android.view.*;
import android.widget.*;
import java.util.ArrayList;
import java.util.List;

public class ProgressBarsTest {
  private static final Context context = new ContextWrapper(null) {
    @Override public Resources getResources() { return Resources.getSystem(); }
  };
  private static final int RED = 0xffdd1122, GREEN = 0xff11dd33, BLUE = 0xff2244dd, WHITE = -1;
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("progress check " + checks);
    ++checks;
  }
  private static Bitmap image(int w, int h) { return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888); }
  private static Bitmap draw(View v) {
    Bitmap out = image(v.getWidth(), v.getHeight());
    Canvas c = new Canvas(out);
    int saved = c.getSaveCount();
    v.draw(c);
    check(c.getSaveCount() == saved);
    return out;
  }
  private static void pixel(Bitmap out, int x, int y, int expected) {
    int actual = out.getPixel(x, y);
    if (actual != expected)
      throw new AssertionError("pixel " + x + "," + y + " got " + Integer.toHexString(actual)
          + " expected " + Integer.toHexString(expected));
    ++checks;
  }
  private static int count(Bitmap out, int color) {
    int n = 0;
    for (int y = 0; y < out.getHeight(); ++y)
      for (int x = 0; x < out.getWidth(); ++x) if (out.getPixel(x, y) == color) ++n;
    return n;
  }
  private static Drawable clip(int color) {
    return new ClipDrawable(new ColorDrawable(color), Gravity.LEFT, ClipDrawable.HORIZONTAL);
  }
  private static LayerDrawable layers(Drawable background, Drawable secondary, Drawable primary) {
    LayerDrawable d = new LayerDrawable(new Drawable[]{background, secondary, primary});
    d.setId(0, R.id.background);
    d.setId(1, R.id.secondaryProgress);
    d.setId(2, R.id.progress);
    return d;
  }
  private static void defaults() {
    ProgressBar p = new ProgressBar(context);
    p.layout(0, 0, 96, 48);
    check(p.getProgressDrawable() != null && p.getIndeterminateDrawable() != null);
    check(!p.isIndeterminate() && p.getCurrentDrawable() == p.getProgressDrawable());
    p.setProgressTintList(ColorStateList.valueOf(GREEN));
    p.setProgress(50);
    pixel(draw(p), 30, 24, GREEN);
    p.setIndeterminate(true);
    p.getIndeterminateDrawable().setColorFilter(RED, PorterDuff.Mode.SRC_IN);
    check(p.getProgress() == 0 && p.getSecondaryProgress() == 0);
    check(p.getCurrentDrawable() == p.getIndeterminateDrawable() && !p.isAnimating());
    Bitmap circle = draw(p);
    check(count(circle, RED) > 40);
    pixel(circle, 48, 24, 0);
    p.setProgress(7);
    p.setSecondaryProgress(98);
    p.setIndeterminate(false);
    check(p.getProgress() == 50 && p.getSecondaryProgress() == 0);
    p.setMin(-40);
    p.setMax(-20);
    check(p.getProgress() == -20 && p.getSecondaryProgress() == -20);
    p.incrementProgressBy(Integer.MIN_VALUE);
    check(p.getProgress() == -40);
    p.incrementSecondaryProgressBy(-19);
    check(p.getSecondaryProgress() == -39);
    p.setMax(-99);
    check(p.getMin() == -40 && p.getMax() == -40);
    p.setMax(Integer.MAX_VALUE);
    p.setMin(Integer.MIN_VALUE);
    p.setProgress(0);
    check(((LayerDrawable) p.getProgressDrawable()).findDrawableByLayerId(R.id.progress).getLevel() == 5000);
    p.setProgress(Integer.MAX_VALUE);
    p.incrementProgressBy(1);
    check(p.getProgress() == Integer.MAX_VALUE);
    p.setProgressDrawable(clip(GREEN));
    p.setSecondaryProgress(0);
    LayerDrawable replacement = layers(new ColorDrawable(RED), clip(BLUE), clip(GREEN));
    p.setProgressDrawable(replacement);
    check(replacement.findDrawableByLayerId(R.id.secondaryProgress).getLevel() == 5000);
    p.setProgressDrawable(null);
    check(p.getCurrentDrawable() == null && count(draw(p), 0) == 96 * 48);
    p.setStateDescription("Copying");
    check("Copying".contentEquals(p.getStateDescription()));
  }

  private static void levels() {
    ProgressBar p = new ProgressBar(context);
    p.setPadding(3, 4, 9, 2);
    p.layout(0, 0, 113, 16);
    p.setMin(-50);
    p.setMax(150);
    Drawable primary = clip(RED), secondary = clip(GREEN);
    LayerDrawable d = layers(new ColorDrawable(BLUE), secondary, primary);
    p.setProgressDrawable(d);
    check(d.getBounds().equals(new Rect(0, 0, 101, 10)));
    for (int rtl = 0; rtl < 2; ++rtl) {
      p.setLayoutDirection(rtl);
      for (int i = 0; i < 63; ++i) {
        int a = (i * 41 % 201) - 50, b = (i * 29 % 201) - 50;
        p.setProgress(a);
        p.setSecondaryProgress(b);
        check(primary.getLevel() == (int) ((a + 50) / 200f * 10000));
        check(secondary.getLevel() == (int) ((b + 50) / 200f * 10000));
        Bitmap result = draw(p);
        int first = 101 - 101 * (10000 - primary.getLevel()) / 10000;
        int second = 101 - 101 * (10000 - secondary.getLevel()) / 10000;
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 113; ++x) {
          int column = rtl == 0 ? x - 3 : 103 - x;
          int color = y < 4 || y >= 14 || column < 0 || column >= 101 ? 0
              : column < first ? RED : column < second ? GREEN : BLUE;
          pixel(result, x, y, color);
        }
      }
    }
    p.setLayoutDirection(View.LAYOUT_DIRECTION_LTR);
    p.setProgress(0);
    p.setSecondaryProgress(100);
    p.setProgressTintList(new ColorStateList(new int[][]{{R.attr.state_pressed}, {}}, new int[]{BLUE, GREEN}));
    p.setSecondaryProgressTintList(ColorStateList.valueOf(RED));
    p.setProgressBackgroundTintList(ColorStateList.valueOf(WHITE));
    Bitmap out = draw(p);
    pixel(out, 3, 5, GREEN);
    pixel(out, 40, 5, RED);
    pixel(out, 90, 5, WHITE);
    p.setPressed(true);
    pixel(draw(p), 7, 7, BLUE);
    p.setProgressTintList(null);
    pixel(draw(p), 7, 7, RED);
    p.setProgressTintMode(PorterDuff.Mode.MULTIPLY);
    check(p.getProgressTintBlendMode() == BlendMode.MODULATE);
    p.setSecondaryProgressTintBlendMode(BlendMode.PLUS);
    check(p.getSecondaryProgressTintMode() == PorterDuff.Mode.ADD);
    p.setIndeterminateTintBlendMode(BlendMode.COLOR_BURN);
    check(p.getIndeterminateTintMode() == null);
    p.setIndeterminateTintMode(null);
    check(p.getIndeterminateTintBlendMode() == null);

    Drawable single = clip(RED);
    p.setProgressDrawable(single);
    check(d.getCallback() == null && single.getCallback() == p);
    p.setProgress(50);
    check(single.getLevel() == 5000);
    p.setSecondaryProgress(-30);
    check(single.getLevel() == 5000);
    p.setMax(350);
    check(single.getLevel() == 2500);
    p.setMin(50);
    check(single.getLevel() == 0 && p.getSecondaryProgress() == 50);
  }

  private static class Sized extends ColorDrawable {
    final int width, height;
    Sized(int w, int h, int color) { super(color); width = w; height = h; }
    @Override public int getIntrinsicWidth() { return width; }
    @Override public int getIntrinsicHeight() { return height; }
  }
  private static void measureAndSave() {
    ProgressBar p = new ProgressBar(context);
    p.setMinWidth(11);
    p.setMinHeight(9);
    p.setMaxWidth(61);
    p.setProgressDrawable(new Sized(115, 23, BLUE));
    p.setMaxHeight(21);
    p.setPadding(2, 4, 5, 6);
    p.measure(0, 0);
    check(p.getMeasuredWidth() == 68 && p.getMeasuredHeight() == 31);
    p.measure(View.MeasureSpec.makeMeasureSpec(53, View.MeasureSpec.AT_MOST),
        View.MeasureSpec.makeMeasureSpec(42, View.MeasureSpec.EXACTLY));
    check(p.getMeasuredWidth() == 53 && p.getMeasuredHeight() == 42);
    check((p.getMeasuredWidthAndState() & View.MEASURED_STATE_TOO_SMALL) != 0);
    p.setIndeterminateDrawable(new Sized(7, 8, RED));
    p.setIndeterminate(true);
    p.measure(0, 0);
    check(p.getMeasuredWidth() == 18 && p.getMeasuredHeight() == 19);
    p.layout(0, 0, 18, 19);
    pixel(draw(p), 2, 4, RED);
    p.setIndeterminateTintList(ColorStateList.valueOf(GREEN));
    pixel(draw(p), 2, 4, GREEN);
    p.setIndeterminate(false);
    p.setProgress(32);
    p.setSecondaryProgress(57);
    Parcelable state = p.onSaveInstanceState();
    ProgressBar restored = new ProgressBar(context);
    restored.onRestoreInstanceState(state);
    check(restored.getProgress() == 32 && restored.getSecondaryProgress() == 57);
    Parcel parcel = Parcel.obtain();
    try {
      View.BaseSavedState base = new View.BaseSavedState(AbsSavedState.EMPTY_STATE);
      check(base.getSuperState() == null);
      base.writeToParcel(parcel, 0);
      parcel.setDataPosition(0);
      check(View.BaseSavedState.CREATOR.createFromParcel(parcel).getSuperState() == AbsSavedState.EMPTY_STATE);
    } finally {
      parcel.recycle();
    }
    ProgressBar horizontal = new ProgressBar(context, null, 0, R.style.Widget_ProgressBar_Horizontal);
    horizontal.setProgress(73);
    check(!horizontal.isIndeterminate() && horizontal.getProgress() == 73);
    ProgressBar round = new ProgressBar(context, null, 0, R.style.Widget_ProgressBar);
    check(round.isIndeterminate());
    round.setIndeterminate(false);
    check(round.isIndeterminate());
  }

  private static void tiles() {
    Bitmap tile = image(2, 1);
    tile.setPixel(0, 0, RED);
    tile.setPixel(1, 0, GREEN);
    BitmapDrawable bitmap = new BitmapDrawable(context.getResources(), tile);
    bitmap.setFilterBitmap(false);
    ProgressBar p = new ProgressBar(context);
    p.layout(0, 0, 22, 6);
    LayerDrawable layers = layers(new ColorDrawable(BLUE), clip(BLUE), bitmap);
    p.setProgressDrawableTiled(layers);
    check(bitmap.getTileModeX() == null && bitmap.getCallback() == layers);
    LayerDrawable copy = (LayerDrawable) p.getProgressDrawable();
    check(copy != layers);
    ClipDrawable foreground = (ClipDrawable) copy.findDrawableByLayerId(R.id.progress);
    BitmapDrawable repeated = (BitmapDrawable) foreground.getDrawable();
    check(repeated.getTileModeX() == Shader.TileMode.REPEAT && repeated.getTileModeY() == Shader.TileMode.CLAMP);
    p.setProgress(50);
    Bitmap out = draw(p);
    for (int y = 0; y < 6; ++y)
      for (int x = 0; x < 22; ++x) pixel(out, x, y, x >= 11 ? BLUE : (x & 1) == 0 ? RED : GREEN);
    tile.setPixel(1, 0, WHITE);
    pixel(draw(p), 3, 2, WHITE);
    p.setProgress(100);
    repeated.setTileModeX(Shader.TileMode.MIRROR);
    pixel(draw(p), 2, 3, WHITE);
    pixel(draw(p), 3, 3, RED);
    repeated.setTileModeXY(null, null);
    pixel(draw(p), 1, 3, RED);
    pixel(draw(p), 20, 3, WHITE);
    AnimationDrawable frames = new AnimationDrawable();
    frames.addFrame(bitmap, 31);
    frames.addFrame(new ColorDrawable(RED), 47);
    frames.setOneShot(true);
    p.setIndeterminateDrawableTiled(frames);
    p.setIndeterminate(true);
    AnimationDrawable actual = (AnimationDrawable) p.getCurrentDrawable();
    check(actual != frames && actual.getNumberOfFrames() == 2 && actual.isOneShot());
    check(actual.getDuration(0) == 31 && actual.getDuration(1) == 47);
    pixel(draw(p), 21, 1, WHITE);
  }

  private static boolean touch(View v, int action, int x) {
    MotionEvent event = MotionEvent.obtain(0, 1, action, x, 9, 0);
    try {
      return v.dispatchTouchEvent(event);
    } finally {
      event.recycle();
    }
  }
  private static void seek() {
    SeekBar bar = new SeekBar(context);
    bar.setPadding(5, 2, 15, 6);
    bar.layout(0, 0, 120, 28);
    bar.setThumb(new Sized(12, 8, GREEN));
    bar.setProgressDrawable(new ColorDrawable(BLUE));
    bar.setTickMark(new Sized(2, 4, RED));
    bar.setMax(10);
    bar.setKeyProgressIncrement(-1);
    check(bar.getThumbOffset() == 6 && bar.getKeyProgressIncrement() == 1);
    List<String> events = new ArrayList<>();
    bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
      public void onStartTrackingTouch(SeekBar b) { events.add("start"); }
      public void onProgressChanged(SeekBar b, int value, boolean user) { events.add((user ? "user" : "set") + value); }
      public void onStopTrackingTouch(SeekBar b) { events.add("stop"); }
    });
    bar.setProgress(3);
    bar.setProgress(3);
    check(bar.getThumb().getBounds().equals(new Rect(30, 6, 42, 14)));
    Bitmap out = draw(bar);
    pixel(out, 35, 12, GREEN);
    pixel(out, 75, 12, RED);
    pixel(out, 59, 12, BLUE);
    bar.setSplitTrack(true);
    bar.getThumb().setAlpha(0);
    pixel(draw(bar), 35, 12, 0);
    bar.getThumb().setAlpha(255);
    bar.setThumbTintList(ColorStateList.valueOf(RED));
    pixel(draw(bar), 35, 12, RED);
    check(touch(bar, MotionEvent.ACTION_DOWN, 75) && bar.isPressed());
    check(touch(bar, MotionEvent.ACTION_MOVE, 95));
    check(touch(bar, MotionEvent.ACTION_UP, 101) && !bar.isPressed());
    check(events.equals(List.of("set3", "start", "user7", "user9", "user10", "stop")));
    events.clear();
    bar.setLayoutDirection(View.LAYOUT_DIRECTION_RTL);
    check(bar.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_DPAD_RIGHT)));
    check(bar.getProgress() == 9 && bar.getThumb().getBounds().left == 10);
    touch(bar, MotionEvent.ACTION_DOWN, 75);
    touch(bar, MotionEvent.ACTION_CANCEL, 75);
    check(events.equals(List.of("user9", "start", "user3", "stop")) && !bar.isPressed());
    check(touch(bar, MotionEvent.ACTION_DOWN, 65));
    bar.setEnabled(false);
    check(!bar.isPressed() && events.getLast().equals("stop"));
    check(!touch(bar, MotionEvent.ACTION_DOWN, 55));
    bar.setThumb(null);
    bar.setTickMark(null);
    check(bar.getThumb() == null && bar.getTickMark() == null);
  }

  private static void stars() {
    RatingBar bar = new RatingBar(context);
    check(bar.getNumStars() == 5 && bar.getMax() == 10 && bar.getStepSize() == .5f);
    bar.measure(0, 0);
    check(bar.getMeasuredWidth() > bar.getMeasuredHeight());
    bar.layout(0, 0, 100, 20);
    List<Float> changes = new ArrayList<>();
    bar.setOnRatingBarChangeListener((b, rating, user) -> changes.add(user ? -rating : rating));
    bar.setRating(2.5f);
    bar.setRating(2.5f);
    check(bar.getProgress() == 5 && bar.getSecondaryProgress() == 6 && bar.getRating() == 2.5f);
    int filled = count(draw(bar), 0xff008577);
    check(filled > 20);
    touch(bar, MotionEvent.ACTION_DOWN, 30);
    touch(bar, MotionEvent.ACTION_MOVE, 69);
    check(changes.equals(List.of(2.5f)));
    touch(bar, MotionEvent.ACTION_UP, 90);
    check(changes.equals(List.of(2.5f, -5f)) && bar.getRating() == 5f);
    check(count(draw(bar), 0xff008577) > filled);
    bar.setIsIndicator(true);
    check(!touch(bar, MotionEvent.ACTION_DOWN, 5));
    check(!bar.onKeyDown(KeyEvent.KEYCODE_DPAD_LEFT, new KeyEvent(0, KeyEvent.KEYCODE_DPAD_LEFT)));
    bar.setNumStars(7);
    bar.setStepSize(.25f);
    bar.setRating(3.24f);
    check(bar.getRating() == 3.25f && bar.getProgress() == 13 && bar.getMax() == 28);
    bar.setStepSize(0);
    bar.setMax(0);
    check(bar.getMax() == 28);
    bar.setProgressDrawableTiled(new BitmapDrawable(context.getResources(), image(11, 7)));
    bar.measure(0, 0);
    check(bar.getMeasuredWidth() == 77);
    bar.setNumStars(4);
    bar.measure(0, 0);
    check(bar.getMeasuredWidth() == 44);
    Sized custom = new Sized(40, 16, RED);
    bar.setProgressDrawableTiled(custom);
    bar.measure(0, 0);
    check(bar.getProgressDrawable() == custom && bar.getMeasuredWidth() == 40);
  }

  private static void defaultRendering() {
    // Exposing the drawables to an app must leave every pixel unchanged.
    java.util.Random random = new java.util.Random(215);
    for (int scene = 0; scene < 144; ++scene) {
      ProgressBar first = scene % 4 < 2 ? new ProgressBar(context) : new SeekBar(context);
      ProgressBar full = scene % 4 < 2 ? new ProgressBar(context) : new SeekBar(context);
      int width = 4 + random.nextInt(130), height = 1 + random.nextInt(26);
      int progress = random.nextInt(125), secondary = random.nextInt(125);
      full.getProgressDrawable();
      for (ProgressBar bar : new ProgressBar[]{first, full}) {
        if (scene % 2 != 0) bar.setLayoutDirection(View.LAYOUT_DIRECTION_RTL);
        if (scene % 3 != 0) bar.setPadding(5, 3, 8, 2);
        bar.setProgress(progress);
        bar.setSecondaryProgress(secondary);
        bar.measure(0, 0);
        bar.layout(0, 0, width, height);
        if (scene % 7 == 0) bar.setPaddingRelative(3, 0, 2, 1);
        if (scene % 11 == 0) bar.setProgressTintList(ColorStateList.valueOf(RED));
      }
      check(first.getMeasuredWidth() == full.getMeasuredWidth());
      check(first.getMeasuredHeight() == full.getMeasuredHeight());
      for (int pass = 0; pass < 3; ++pass) {
        Bitmap[] images = {image(width + 9, height + 8), image(width + 9, height + 8)};
        for (int i = 0; i < 2; ++i) {
          Canvas canvas = new Canvas(images[i]);
          canvas.translate(3, 2);
          if (scene % 9 == 0) canvas.clipRect(1, 1, width - 2, height - 3);
          if (pass == 1 && scene % 5 == 0) canvas.rotate(8);
          ProgressBar bar = i == 0 ? first : full;
          if (pass == 1) {
            bar.setMax(117);
            bar.setProgress(secondary);
            bar.setSecondaryProgress(progress);
          }
          if (pass == 2) {
            LayerDrawable layers = (LayerDrawable) bar.getProgressDrawable();
            check(layers.getBounds().width() == Math.max(0, width - bar.getPaddingLeft() - bar.getPaddingRight()));
            int level = layers.findDrawableByLayerId(R.id.progress).getLevel();
            check(level == (int) (10000 * (Math.min(117, secondary) / 117f)));
            layers.findDrawableByLayerId(R.id.secondaryProgress).setTint(WHITE);
          }
          bar.draw(canvas);
        }
        for (int y = 0; y < height + 8; ++y)
          for (int x = 0; x < width + 9; ++x) pixel(images[0], x, y, images[1].getPixel(x, y));
      }
    }
  }

  private static void paintDefaults() {
    Paint first = new Paint(), second = new Paint();
    float width = first.measureText("Venture");
    first.setTypeface(Typeface.MONOSPACE);
    first.setTextSize(41);
    Paint copy = new Paint(first);
    first.reset();
    check(first.measureText("Venture") == width && second.measureText("Venture") == width);
    check(first.getTextSize() == 16 && first.getTypeface() == null);
    check(copy.getTextSize() == 41 && copy.getTypeface() == Typeface.MONOSPACE);
    copy.setTextSize(8);
    check(second.getTextSize() == 16);
  }

  public static void main(String[] args) {
    defaults();
    levels();
    measureAndSave();
    tiles();
    seek();
    stars();
    defaultRendering();
    paintDefaults();
    System.out.println("Progress bars passed " + checks + " checks");
  }
}
