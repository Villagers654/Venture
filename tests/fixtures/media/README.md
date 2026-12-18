# Venture-authored media fixtures

For generated stress clips, decoder comparisons and player tests see
[Measuring video playback](../../../docs/design/media-playback.md).

`tone-aac.mp4` is a 0.25-second, 1 kHz synthetic sine wave at 48 kHz stereo.
It contains no game or third-party recording. It was authored with this command:

```text
ffmpeg -f lavfi -i sine=frequency=1000:sample_rate=48000:duration=0.25 -ac 2 -c:a aac -b:a 64000 -movflags +faststart tone-aac.mp4
```

That authoring tool is not bundled or used by Venture. The runtime dependency
has no encoder, muxer, filter, program or protocol enabled. Tests decode this
tiny committed fixture through the same bounded AVIO and AAC paths as guests.

pattern-h264.mp4 is a synthetic FFmpeg testsrc2 pattern, 128x72 at 12 fps for one second, encoded with libx264 (yuv420p, two B frames, GOP 12, faststart). It contains no game content.

`pattern-color.mkv` retains the same AVC samples. Only the Matroska container
specifies full-range BT.709. At (120, 16) the first frame has YCbCr values
170, 166, 16. The color test checks both RGB output and limited-range NV12.

    ffmpeg -i pattern-h264.mp4 -map 0:v:0 -c copy -colorspace bt709 -color_range pc -color_primaries bt709 -color_trc bt709 -fflags +bitexact -map_metadata -1 pattern-color.mkv

The raw Annex B file pattern.h264 contains the same 12 frames with no
container timestamps. The decoder must reorder the B-frames and keep the
12 Hz cadence even across a flush.

    ffmpeg -i pattern-h264.mp4 -c:v copy -bsf:v h264_mp4toannexb pattern.h264

`pattern-avi.avi` remuxes those same B-frames into an AVI with decode
timestamps and no presentation timestamps. The decoder must deliver the
pictures in the same order as for the elementary stream.

    ffmpeg -i pattern-h264.mp4 -map 0:v:0 -c:v copy -bsf:v h264_mp4toannexb -map_metadata -1 -fflags +bitexact pattern-avi.avi

`tone-short.dts` contains two 512-sample stereo DTS frames. The encoder
emitted the second frame on flush. A bounded or callback input has no
filename extension to help the demuxer recognize this short stream.

    ffmpeg -f lavfi -i sine=frequency=1000:sample_rate=48000 -ac 2 -c:a dca -strict -2 -frames:a 1 -b:a 768000 -f dts tone-short.dts

`pattern-switch.h264` concatenates three independently encoded six-frame
sequences. The decoder sees a new SPS at frames 6 and 12. Run this for
`128x72`, `192x108`, then `128x72` and concatenate the binary outputs in order.

    ffmpeg -f lavfi -i testsrc2=size=128x72:rate=12:duration=0.5 -c:v libx264 -threads:v 1 -bf 2 -g 6 -pix_fmt yuv420p -f h264 segment.h264

`pattern-switch.ivf` uses the same sizes and frame counts. AV1 grows from
128×72 to 192×108 at frame 6 with unchanged pixel format, then switches to
10-bit 128×72 at frame 12. Generate `a.ivf`, `b.ivf` and `c.ivf` in that order,
changing the size for the second command and using `yuv420p10le` for the
third. The playlist contains one `file a.ivf` line per segment with its name.

    ffmpeg -f lavfi -i testsrc2=size=128x72:rate=12:duration=0.5 -c:v libaom-av1 -threads:v 1 -cpu-used 8 -lag-in-frames 0 -g 6 -pix_fmt yuv420p a.ivf
    ffmpeg -f concat -i playlist -c copy pattern-switch.ivf

`pattern-vp9.webm` is the same synthetic testsrc2 pattern encoded with libvpx-vp9 (128x72, 12 fps, one second, one encoder thread). It exercises WebM/container duration fallback and VP9 RGBA output.

`pattern-av.mp4` combines the one-second H.264 pattern with the shorter AAC
tone, using stream copy. It verifies that video stays on consumed audio time
and continues through silence until its own end, without any game files.

`tone-mp3.mp3` is a 0.25-second, 1 kHz synthetic sine wave at 44.1 kHz mono,
encoded as 32 kb/s MP3 with a LAME/Info header and no ID3 tag:

```text
ffmpeg -f lavfi -i sine=frequency=1000:sample_rate=44100:duration=0.25 -ac 1 -c:a libmp3lame -b:a 32k -id3v2_version 0 tone-mp3.mp3
```

The MP3 exercises the MP3 demuxer, MPEG audio parser and float MP3 decoder that
Android's MP3Extractor and MP3 decoder cover on a Quest.

`tone-cover.mp3` adds one JPEG to the MP3 to check that album artwork stays
out of the video tracks. `pattern-clock.ts` moves the A/V pair an hour into a
transport stream to test offsets and seeking on the shared playback clock.

```text
ffmpeg -i tone-mp3.mp3 -i pattern-h264.mp4 -map 0:a -map 1:v -c:a copy -c:v mjpeg -frames:v 1 -disposition:v attached_pic tone-cover.mp3
ffmpeg -i pattern-av.mp4 -map 0 -c copy -output_ts_offset 3600 pattern-clock.ts
```

`pattern-av1.mp4` is the synthetic testsrc2 pattern at 256x144 (GPU AV1
decoders refuse 128x72), 12 fps, one second, GOP 12, encoded with libaom-av1
(`-cpu-used 8 -crf 50`, yuv420p, faststart). AV1 uses the video engine where
available, with dav1d as the software decoder.

`pattern-fields.mp4` contains six top-field-first interlaced AVC frames. It
exercises software conversion to both RGBA and NV12, including delayed output
at end of stream.

```
ffmpeg -f lavfi -i testsrc2=size=160x96:rate=12:duration=1 -vf tinterlace=interleave_top -c:v libx264 -flags:v +ilme+ildct+bitexact -fflags +bitexact -pix_fmt yuv420p -g 6 -crf 24 -threads 1 -map_metadata -1 -movflags +faststart pattern-fields.mp4
```

`tone-opus.webm`, `tone-ac3.mp4` and `tone-eac3-51.mkv` are the 0.25-second,
1 kHz, 48 kHz sine at 1/8 full scale: stereo libopus at 32 kb/s, stereo AC-3
at 96 kb/s, and E-AC-3 at 192 kb/s with the sine on all six channels of a 5.1
layout (`asplit=6` joined as `channel_layout=5.1`). They cover the Opus, AC-3
and E-AC-3 decoders and the stereo fold-down of surround output.

`tone-flac.mkv` is the same 48 kHz sine as stereo 24-bit FLAC in Matroska, as
remuxed Blu-ray audio is stored (4XVR, issue 197):

```
ffmpeg -f lavfi -i sine=frequency=1000:sample_rate=48000:duration=0.25 -ac 2 -c:a flac -sample_fmt s32 -bits_per_raw_sample 24 -map_metadata -1 -fflags +bitexact -flags +bitexact tone-flac.mkv
```
