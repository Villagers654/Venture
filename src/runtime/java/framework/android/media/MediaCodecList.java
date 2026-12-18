package android.media;

/** AOSP android.media.MediaCodecList over the decoders MediaCodec can create. */
public final class MediaCodecList {
  public static final int REGULAR_CODECS = 0, ALL_CODECS = 1;
  private static final MediaCodecInfo[] DECODERS = {
      new MediaCodecInfo("c2.android.avc.decoder", "video/avc"),
      new MediaCodecInfo("c2.android.hevc.decoder", "video/hevc"),
      new MediaCodecInfo("c2.android.vp9.decoder", "video/x-vnd.on2.vp9"),
      new MediaCodecInfo("c2.android.vp8.decoder", "video/x-vnd.on2.vp8"),
      new MediaCodecInfo("c2.android.av1.decoder", "video/av01"),
      new MediaCodecInfo("c2.android.aac.decoder", "audio/mp4a-latm"),
      new MediaCodecInfo("c2.android.opus.decoder", "audio/opus"),
      new MediaCodecInfo("c2.android.ac3.decoder", "audio/ac3"),
      new MediaCodecInfo("c2.android.eac3.decoder", "audio/eac3"),
      new MediaCodecInfo("c2.android.flac.decoder", "audio/flac"),
      new MediaCodecInfo("c2.android.mp3.decoder", "audio/mpeg"),
      new MediaCodecInfo("c2.android.mp2.decoder", "audio/mpeg-L2"),
      new MediaCodecInfo("c2.android.mp1.decoder", "audio/mpeg-L1"),
      new MediaCodecInfo("c2.android.wma1.decoder", "audio/x-ms-wma1"),
      new MediaCodecInfo("c2.android.wma2.decoder", "audio/x-ms-wma"),
      new MediaCodecInfo("c2.android.raw.decoder", "audio/raw"),
      new MediaCodecInfo("c2.android.latm.decoder", "audio/latm"),
      new MediaCodecInfo("c2.android.vorbis.decoder", "audio/vorbis"),
      new MediaCodecInfo("c2.android.alac.decoder", "audio/alac"),
      new MediaCodecInfo("c2.android.dts.decoder", "audio/vnd.dts"),
      new MediaCodecInfo("c2.android.truehd.decoder", "audio/true-hd"),
      new MediaCodecInfo("c2.android.mpeg1.decoder", "video/mpeg"),
      new MediaCodecInfo("c2.android.mpeg2.decoder", "video/mpeg2"),
      new MediaCodecInfo("c2.android.mpeg4.decoder", "video/mp4v-es"),
      new MediaCodecInfo("c2.android.h263.decoder", "video/3gpp"),
      new MediaCodecInfo("c2.android.mjpeg.decoder", "video/mjpeg"),
      new MediaCodecInfo("c2.android.vc1.decoder", "video/wvc1"),
      new MediaCodecInfo("c2.android.wmv3.decoder", "video/x-ms-wmv"),
      new MediaCodecInfo("c2.android.theora.decoder", "video/x-theora"),
      new MediaCodecInfo("c2.android.wmv1.decoder", "video/x-ms-wmv1"),
      new MediaCodecInfo("c2.android.wmv2.decoder", "video/x-ms-wmv2"),
      new MediaCodecInfo("c2.android.msmpeg4v3.decoder", "video/divx3"),
      new MediaCodecInfo("c2.android.flv.decoder", "video/x-flv"),
      new MediaCodecInfo("c2.android.vp6.decoder", "video/x-vnd.on2.vp6"),
      new MediaCodecInfo("c2.android.vp6f.decoder", "video/x-vnd.on2.vp6f"),
      new MediaCodecInfo("c2.android.prores.decoder", "video/prores"),
      new MediaCodecInfo("c2.android.dnxhd.decoder", "video/dnxhd"),
      new MediaCodecInfo("c2.android.dv.decoder", "video/dv"),
      new MediaCodecInfo("c2.android.ffv1.decoder", "video/ffv1"),
      new MediaCodecInfo("c2.android.huffyuv.decoder", "video/huffyuv"),
  };
  // Players often discard c2.android.* and software-only entries before
  // attempting MediaCodec. Probe once, with the same admission and device
  // selection rules as configure(). Standalone framework tests have no JNI.
  static {
    try {
      for (int i = 0; i < DECODERS.length; i++) {
        var info = DECODERS[i];
        var type = info.getSupportedTypes()[0];
        if (type.startsWith("video/") && MediaCodec.nativeHardwareDecoder(type))
          DECODERS[i] = new MediaCodecInfo(info.getName().replace("c2.android.", "c2.venture."), type);
      }
    } catch (UnsatisfiedLinkError unavailable) {}
  }
  public MediaCodecList(int kind) {
    if (kind != REGULAR_CODECS && kind != ALL_CODECS) throw new IllegalArgumentException("Invalid kind " + kind);
  }
  public static int getCodecCount() { return DECODERS.length; }
  public static MediaCodecInfo getCodecInfoAt(int index) {
    if (index < 0 || index >= DECODERS.length) throw new IllegalArgumentException();
    return DECODERS[index];
  }
  public MediaCodecInfo[] getCodecInfos() { return DECODERS.clone(); }
  public String findDecoderForFormat(MediaFormat format) {
    String mime = format.getString(MediaFormat.KEY_MIME);
    for (var info : DECODERS) if (info.getSupportedTypes()[0].equalsIgnoreCase(mime)) return info.getName();
    return null;
  }
  public String findEncoderForFormat(MediaFormat format) { return null; }
  /** The listed decoder for a media type, or null when MediaCodec cannot decode it. */
  static MediaCodecInfo decoderFor(String mime) {
    for (var info : DECODERS) if (info.getSupportedTypes()[0].equalsIgnoreCase(mime)) return info;
    return null;
  }
  static String typeForName(String name) {
    for (var info : DECODERS)
      if (info.getName().equalsIgnoreCase(name) || (info.isHardwareAccelerated()
          && info.getName().replace("c2.venture.", "c2.android.").equalsIgnoreCase(name)))
        return info.getSupportedTypes()[0];
    return null;
  }
}
