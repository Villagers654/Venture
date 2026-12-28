package android.media;

public final class AudioPlaybackConfiguration {
  private final AudioAttributes attributes;
  AudioPlaybackConfiguration(AudioAttributes attributes) {
    this.attributes = attributes;
  }
  public AudioAttributes getAudioAttributes() { return attributes; }
  public int describeContents() { return 0; }
}
