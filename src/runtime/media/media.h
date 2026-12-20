#pragma once
#include <utility>
#include <atomic>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace venture::hle::libc { class File; }
namespace venture::gfx { struct SharedImage; }
namespace venture::audio { class Stream; }
namespace venture::media {
inline constexpr int unsupported = -10002, invalid = -10004, bad_state = -10005;
// Android MediaCodecInfo.CodecCapabilities color-format identifiers.
inline constexpr int color_surface=0x7f000789, color_rgba=0x7f00a000, color_nv12=21;
// ByteBuffer video is NV12 (COLOR_FormatYUV420SemiPlanar), as a Quest decoder
// outputs it: luma then interleaved CbCr, stride and slice height rounded to even.
inline constexpr int nv12_extent(int size) { return (size+1)&~1; }
struct Input {
  using ReadAt = std::function<std::int64_t(void*, std::uint64_t, std::int64_t)>;
  std::int64_t length = 0;
  ReadAt read_at;
  // An app callback source (MediaDataSource) read on demand, possibly over a
  // network: its identity hash samples it instead of reading it all.
  bool streamed = false;
};
// Position-based Android callbacks. A size of -1 means unknown. MediaPlayer
// can share recent reads between its independent audio and video extractors.
Input callback_input(std::int64_t length, Input::ReadAt read, bool share_tracks=false);
Input file_input(std::shared_ptr<hle::libc::File>, std::int64_t offset, std::int64_t length);
Input fd_input(int fd, std::int64_t offset, std::int64_t length);
Input path_input(std::string_view path);
struct Track {
  std::string mime;
  int rate = 0, channels = 0;
  int width = 0, height = 0, color_format = 0;
  std::int64_t duration_us = 0;
  std::vector<std::byte> config;
  bool allow_frame_drop = true;
  // Container metadata. Zero means unspecified for optional values.
  int bit_rate = 0, rotation = 0, color_standard = 0, color_transfer = 0, color_range = 0;
  std::int64_t frame_count = 0;
  int frame_rate_milli = 0;
  std::uint32_t channel_mask = 0;  // WAVE_FORMAT_EXTENSIBLE speaker order
  int block_align = 0, coded_bits = 0;
  // AVC High 10 and HEVC range extensions need a different hardware
  // path from the usual NV12 / P010 profiles on some GPUs.
  bool extended_yuv = false;
  // Use packet ticks in display order for elementary or DTS-only video.
  bool packet_clock = false;
};
struct Sample {
  std::vector<std::byte> bytes;
  std::int64_t time_us = -1;
  int track = -1;
  std::uint32_t flags = 0;
  std::array<std::uint8_t,10> skip_samples{};
  bool has_skip_samples=false;
};
struct Pcm {
  std::vector<float> samples;
  int rate = 0, channels = 0;
  std::int64_t time_us = 0;
};
struct VideoFrame {
  std::vector<std::uint8_t> rgba;  // NV12 bytes when decoded with nv12=true
  // Instead of rgba: the RGBA8 picture in GPU memory, for a consumer that
  // imports shared images.
  std::shared_ptr<const gfx::SharedImage> image;
  int width = 0, height = 0;
  std::int64_t time_us = 0;
  // releaseOutputBuffer(index, timestamp) assigns a new buffer timestamp.
  // Keep the decoder's media PTS for scheduling and onFrameRendered.
  std::optional<std::int64_t> render_timestamp_ns;
  bool ordered = false;
  // Stop waiting for the consumer as soon as this playback is flushed.
  std::stop_token cancelled;
  std::int64_t surface_timestamp_ns() const {
    if (render_timestamp_ns) return *render_timestamp_ns;
    if (time_us > INT64_MAX / 1000) return INT64_MAX;
    if (time_us < INT64_MIN / 1000) return INT64_MIN + 1;
    return time_us * 1000;
  }
};
bool video_mime(std::string_view mime);
bool hardware_decoder(std::string_view mime);
// A supported compressed audio MIME type or 16-bit little-endian PCM.
bool audio_mime(std::string_view mime);
// Packet timestamps are rounded to microseconds. Round back to the nearest
// sample when clipping the container origin/duration, avoiding one-frame loss.
void trim_pcm(Pcm&, std::int64_t begin_us, std::int64_t end_us);
class Library {
 public:
  explicit Library(const std::filesystem::path& directory);
  ~Library();
  Library(const Library&) = delete;
  bool available() const;
  static std::shared_ptr<Library> get();
  struct Impl;
  std::unique_ptr<Impl> impl;
};
class Extractor {
 public:
  explicit Extractor(std::shared_ptr<Library> library = Library::get());
  ~Extractor();
  int open(Input input);
  const std::vector<Track>& tracks() const;
  int select(int track, bool enabled = true);
  bool advance();
  const Sample& sample() const;
  int seek(std::int64_t time_us, int mode);
  void cancel();
  int error() const;
  const std::string& source_hash() const;
 private:
  friend class Player;
  int open(Input, std::string_view same_source_hash);
  struct Impl;
  std::unique_ptr<Impl> impl;
};
class Decoder {
 public:
  // A decoded picture held by reference, unconverted: a hardware decoder's
  // surface stays on the GPU until the picture is converted or dropped.
  class Picture {
   public:
    ~Picture();
    Picture(const Picture&)=delete;
    int width=0,height=0;
    std::int64_t time_us=0;
   private:
    friend class Decoder;
    Picture()=default;
    std::shared_ptr<Library> library;
    void* frame=nullptr;
  };
  explicit Decoder(std::shared_ptr<Library> library = Library::get());
  ~Decoder();
  // Hardware decode is preferred for large pictures, and for a Surface whose
  // consumer imports shared images, so pictures can stay on the GPU.
  int configure(const Track& track,bool surface=false,bool shared_images=false);
  // A metadata request converts just one selected picture to RGBA.
  int configure_preview(const Track& track);
  int send(const Sample* sample);  // null drains EOS
  int receive(Pcm* output);       // 1 frame, 0 EAGAIN, -1 EOF, negative error
  // 2 means a picture older than discard_before_us was decoded but not
  // converted. Reference pictures are retained by FFmpeg as usual.
  int receive(VideoFrame* output,std::int64_t discard_before_us=std::numeric_limits<std::int64_t>::min(),
              int output_width=0,int output_height=0,bool nv12=false,bool shared_image=false);
  int receive(std::shared_ptr<Picture>* output);
  // ByteBuffer output may directly borrow mapped NV12 storage until release.
  int receive_buffer(VideoFrame* output,std::shared_ptr<const std::byte>& mapped);
  // Downloads and converts a picture from this decoder; 1 on success. With
  // shared_image, a GPU picture is converted on the GPU into output->image.
  int convert(const Picture& picture,VideoFrame* output,int output_width=0,int output_height=0,bool nv12=false,
              bool shared_image=false);
  // The video decode backend: "software", "D3D11VA", "Vulkan", "VAAPI" or "NVDEC".
  std::string_view video_backend() const;
  std::int64_t video_conversion_us() const;
  void flush();
 private:
  enum class DecodePolicy { automatic, preview, d3d11, nvdec_or_vaapi, software };
  int open(const Track& track,bool surface,bool shared_images,DecodePolicy policy);
  struct Impl;
  std::unique_ptr<Impl> impl;
};
// Android synchronous codec contract. Decode runs on a private worker; four
// input packets and four decoded frames bound producer/consumer backpressure.
// With a Surface, decoded pictures stay unconverted until released for
// rendering, as a MediaCodec's output buffers stay in the decoder's memory:
// pictures the player drops cost no download or color conversion.
class Codec {
 public:
  struct Info { std::int32_t offset=0,size=0;std::int64_t time=0;std::uint32_t flags=0; };
  // A sink may take the frame's pixels.
  using Sink=std::function<int(VideoFrame&)>;
  // The consumer's fixed size, {0,0} for the source size, and whether it
  // imports GPU pictures (VideoFrame::image); queried on the worker.
  struct Target {
    int width=0,height=0;
    bool shared_image=false;
    Target()=default;
    Target(std::pair<int,int> extent,bool shared=false):width(extent.first),height(extent.second),shared_image(shared){}
  };
  using Extent=std::function<Target()>;
  Codec();
  ~Codec();
  void release();
  Codec(const Codec&)=delete;
  Codec& operator=(const Codec&)=delete;
  static void shutdown_all();
  int configure(const Track&, Sink = {}, Extent = {});
  int start();
  int stop();
  int flush(bool resend_format=false);
  int surface(Sink, Extent = {});
  void wait_for_activity(std::int64_t timeout_us);
  std::int64_t input(std::int64_t timeout_us);
  std::span<std::byte> input_buffer(std::uint64_t index,bool require_owned=true);
  int queue(std::uint64_t index,std::uint64_t offset,std::uint64_t size,std::int64_t time,std::uint32_t flags);
  std::int64_t output(Info*,std::int64_t timeout_us);
  std::span<const std::byte> output_buffer(std::uint64_t index);
  int release(std::uint64_t index,bool render,std::optional<std::int64_t> at_ns=std::nullopt);
  Track format(std::int64_t index=-1) const;
 private:
  struct Impl;
  std::shared_ptr<Impl> impl;
};
enum class PlayerApi { media_player,open_sl };
class Player {
 public:
  explicit Player(PlayerApi api=PlayerApi::media_player);
  ~Player();
  int source(Input input);
  int prepare();
  int start();
  int pause();
  int stop();
  int seek(std::int64_t time_us);
  void loop(bool enabled);
  // Fixed-size window consumers can scale during color conversion. Texture
  // consumers retain the source size. Extent is queried on the video worker.
  void surface(Codec::Sink,Codec::Extent extent={});
  void volume(float left, float right);
  void release();
  bool playing() const;
  bool completed() const;
  int error() const;
  std::int64_t position_us() const;
  std::int64_t duration_us() const;
  int video_width() const;
  int video_height() const;
  // The prepared source's tracks in container order; empty before prepare.
  std::vector<Track> tracks() const;
  std::shared_ptr<audio::Stream> stream() const;
 private:
  struct Impl;
  std::shared_ptr<Impl> impl;
};
} // namespace venture::media
