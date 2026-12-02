package android.app;

/**
 * Text a notification action asks for (a reply field). Venture shows no notification shade, so an
 * action keeps its inputs without presenting them.
 */
public final class RemoteInput implements android.os.Parcelable {
  public static final String RESULTS_CLIP_LABEL = "android.remoteinput.results";
  public static final String EXTRA_RESULTS_DATA = "android.remoteinput.resultsData";
  private final String resultKey;
  private final CharSequence label;
  private final CharSequence[] choices;
  private final boolean allowFreeFormInput;
  private final android.os.Bundle extras;
  private RemoteInput(String resultKey, CharSequence label, CharSequence[] choices, boolean allowFreeFormInput,
      android.os.Bundle extras) {
    this.resultKey = resultKey;
    this.label = label;
    this.choices = choices;
    this.allowFreeFormInput = allowFreeFormInput;
    this.extras = extras;
  }
  public String getResultKey() { return resultKey; }
  public CharSequence getLabel() { return label; }
  public CharSequence[] getChoices() { return choices; }
  public boolean getAllowFreeFormInput() { return allowFreeFormInput; }
  public android.os.Bundle getExtras() { return extras; }
  /** No input arrives without a shade to type it in. */
  public static android.os.Bundle getResultsFromIntent(android.content.Intent intent) { return null; }
  public static final class Builder {
    private final String resultKey;
    private CharSequence label;
    private CharSequence[] choices;
    private boolean allowFreeFormInput = true;
    private final android.os.Bundle extras = new android.os.Bundle();
    public Builder(String resultKey) {
      if (resultKey == null) throw new IllegalArgumentException("Result key can't be null");
      this.resultKey = resultKey;
    }
    public Builder setLabel(CharSequence label) { this.label = label; return this; }
    public Builder setChoices(CharSequence[] choices) { this.choices = choices; return this; }
    public Builder setAllowFreeFormInput(boolean allow) { allowFreeFormInput = allow; return this; }
    public Builder addExtras(android.os.Bundle extras) { if (extras != null) this.extras.putAll(extras); return this; }
    public android.os.Bundle getExtras() { return extras; }
    public RemoteInput build() { return new RemoteInput(resultKey, label, choices, allowFreeFormInput, extras); }
  }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(android.os.Parcel out, int flags) { out.writeParcelable(this, flags); }
  public static final android.os.Parcelable.Creator<RemoteInput> CREATOR = new android.os.Parcelable.Creator<>() {
    @Override public RemoteInput createFromParcel(android.os.Parcel in) { return in.readParcelable(null); }
    @Override public RemoteInput[] newArray(int size) { return new RemoteInput[size]; }
  };
}
