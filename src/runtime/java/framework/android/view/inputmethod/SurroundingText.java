package android.view.inputmethod;

import android.os.Parcel;
import android.os.Parcelable;
import android.text.Spanned;
import android.text.SpannedString;
import android.text.TextUtils;
import java.util.Objects;

/** A stable slice of an editor with selection positions relative to the slice. */
public final class SurroundingText implements Parcelable {
  private final CharSequence text;
  private final int start, end, offset;

  public SurroundingText(CharSequence text, int selectionStart, int selectionEnd, int offset) {
    this.text = TextUtils.stringOrSpannedString(Objects.requireNonNull(text));
    start = selectionStart;
    end = selectionEnd;
    this.offset = offset;
  }
  public CharSequence getText() { return text; }
  public int getSelectionStart() { return start; }
  public int getSelectionEnd() { return end; }
  public int getOffset() { return offset; }

  static int length(int n) {
    if (n < 0) throw new IllegalArgumentException("Negative surrounding text length");
    return n;
  }
  static CharSequence slice(CharSequence text, int first, int last, int flags) {
    if ((flags & InputConnection.GET_TEXT_WITH_STYLES) != 0 && text instanceof Spanned rich)
      return SpannedString.ventureSnapshot(rich, first, last);
    return TextUtils.substring(text, first, last);
  }
  static SurroundingText around(CharSequence text, int a, int b, int offset, int before, int after, int flags) {
    int lo = Math.min(a, b), hi = Math.max(a, b);
    int first = lo - Math.min(lo, length(before));
    int last = hi + Math.min(text.length() - hi, length(after));
    return new SurroundingText(slice(text, first, last, flags), a - first, b - first,
        offset < 0 ? -1 : offset + first);
  }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) {
    dest.writeValue(text);
    dest.writeInt(start);
    dest.writeInt(end);
    dest.writeInt(offset);
  }
  public static final Creator<SurroundingText> CREATOR = new Creator<>() {
    public SurroundingText createFromParcel(Parcel source) {
      return new SurroundingText((CharSequence) source.readValue(null), source.readInt(), source.readInt(),
          source.readInt());
    }
    public SurroundingText[] newArray(int size) { return new SurroundingText[size]; }
  };
}
