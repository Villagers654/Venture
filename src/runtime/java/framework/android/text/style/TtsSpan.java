package android.text.style;

import android.os.Parcel;
import android.os.PersistableBundle;
import android.text.ParcelableSpan;

/** Pronunciation metadata attached to a range of accessible text. */
public class TtsSpan implements ParcelableSpan {
  public static final String TYPE_TEXT = "android.type.text";
  public static final String TYPE_VERBATIM = "android.type.verbatim";
  public static final String ARG_TEXT = "android.arg.text";
  public static final String ARG_VERBATIM = "android.arg.verbatim";

  private final String type;
  private final PersistableBundle args;

  public TtsSpan(String type, PersistableBundle args) {
    this.type = type;
    this.args = args;
  }

  public TtsSpan(Parcel source) {
    this(source.readString(), source.readParcelable(null));
  }

  public String getType() { return type; }
  public PersistableBundle getArgs() { return args; }
  public int getSpanTypeId() { return 24; } // TextUtils.TTS_SPAN
  public int describeContents() { return 0; }
  public void writeToParcel(Parcel dest, int flags) {
    dest.writeString(type);
    dest.writeParcelable(args, flags);
  }

  public static class Builder<C extends Builder<?>> {
    private final String type;
    private final PersistableBundle args = new PersistableBundle();

    public Builder(String type) { this.type = type; }
    public TtsSpan build() { return new TtsSpan(type, args); }
    @SuppressWarnings("unchecked")
    private C self() { return (C) this; }
    public C setStringArgument(String key, String value) { args.putString(key, value); return self(); }
    public C setIntArgument(String key, int value) { args.putInt(key, value); return self(); }
    public C setLongArgument(String key, long value) { args.putLong(key, value); return self(); }
  }

  public static class SemioticClassBuilder<C extends SemioticClassBuilder<?>> extends Builder<C> {
    public SemioticClassBuilder(String type) { super(type); }
    public C setGender(String value) { return setStringArgument("android.arg.gender", value); }
    public C setAnimacy(String value) { return setStringArgument("android.arg.animacy", value); }
    public C setMultiplicity(String value) { return setStringArgument("android.arg.multiplicity", value); }
    public C setCase(String value) { return setStringArgument("android.arg.case", value); }
  }

  public static class VerbatimBuilder extends SemioticClassBuilder<VerbatimBuilder> {
    public VerbatimBuilder() { super(TYPE_VERBATIM); }
    public VerbatimBuilder(String value) { this(); setVerbatim(value); }
    public VerbatimBuilder setVerbatim(String value) { return setStringArgument(ARG_VERBATIM, value); }
  }

  public static class TextBuilder extends SemioticClassBuilder<TextBuilder> {
    public TextBuilder() { super(TYPE_TEXT); }
    public TextBuilder(String value) { this(); setText(value); }
    public TextBuilder setText(String value) { return setStringArgument(ARG_TEXT, value); }
  }
}
