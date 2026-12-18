// Opt-in, one sample per process. Run separately from the paced GL consumer:
// this measures the decoder's output rate without display pacing.
#include <doctest/doctest.h>
#include "media/media.h"
#include "media/ffmpeg_api.h"
#include "media/nv12.h"
#include "media/vulkan_video.h"
#include "gfx/shared_image.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <tuple>
#include "media_metrics.h"

namespace {
using namespace venture;
using Clock = std::chrono::steady_clock;

using test::cpu_ms;
using test::cpu_cycles;

double ms(Clock::duration elapsed) {
  return std::chrono::duration<double, std::milli>(elapsed).count();
}

// Check chroma independently of the luma frame counter. A format
// change can leave just one plane blank or from the preceding sequence.
template<class Chroma>
void check_chroma(int width, Chroma sample) {
  for (int patch = 0; patch < 3; ++patch) {
    auto x = (2 * patch + 1) * width / 6;
    int u = sample(x, 1), v = sample(x, 2);
    CAPTURE(patch);
    CAPTURE(u);
    CAPTURE(v);
    CHECK((patch == 2 ? u > 200 : u < 125));
    CHECK((patch == 0 ? v > 200 : v < 125));
  }
}

void check_bars(const std::uint8_t* data, int width, int height) {
  const auto pitch = media::nv12_extent(width);
  const auto* row = data + std::size_t(pitch) * (media::nv12_extent(height) + (height * 4 / 5) / 2);
  check_chroma(width, [&](int x, int c) { return row[(x & ~1) + c - 1]; });
}

// Compare the generated frame marker before the picture enters GL.
// This separates decoder/reference errors from stale display images.
template<class White>
void check_number(int index, int width, White white, const char* output) {
  unsigned number = 0;
  for (int bit = 0; bit < 8; ++bit)
    number |= unsigned(white((2 * bit + 1) * width / 16)) << bit;
  if (number != (index & 255))
    FAIL_CHECK(std::string(output), " frame byte ", number, " for output ", index);
}

// Compare every visible byte with the original planes from an independent
// FFmpeg download. Limited-range 4:2:0 must be exact except when the
// D3D video processor rounds P010 rather than truncating it. Filtering
// denser chroma or range conversion can also introduce a rounding step.
void check_nv12(const AVFrame& frame, const AVFrame& copy, const std::byte* data) {
  const auto* desc = media::Library::get()->impl->av_pix_fmt_desc_get(AVPixelFormat(copy.format));
  REQUIRE(desc);
  REQUIRE(desc->nb_components >= 3);
  REQUIRE(!(desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_BE)));
  const bool full = frame.color_range == AVCOL_RANGE_JPEG || copy.format == AV_PIX_FMT_YUVJ420P ||
                    copy.format == AV_PIX_FMT_YUVJ422P || copy.format == AV_PIX_FMT_YUVJ444P;
  const bool quantized = frame.format == AV_PIX_FMT_D3D11 && copy.format == AV_PIX_FMT_P010;
  const int pitch = media::nv12_extent(frame.width), rows = media::nv12_extent(frame.height);
  for (int c = 0; c < 3; ++c) {
    const auto& component = desc->comp[c];
    int plane = component.plane, bits = component.depth;
    REQUIRE(copy.data[plane]);
    REQUIRE((bits >= 8 && bits <= 16));
    const int nx = c ? 2 >> desc->log2_chroma_w : 1;
    const int ny = c ? 2 >> desc->log2_chroma_h : 1;
    REQUIRE((nx >= 1 && ny >= 1));
    const auto* dst = data + (c ? std::size_t(pitch)*rows + c-1 : 0);
    for (int y = 0; y < (c ? rows/2 : frame.height); ++y, dst += pitch) {
      for (int x = 0; x < (c ? pitch/2 : frame.width); ++x) {
        int sum = 0;
        for (int j = 0; j < ny; ++j) {
          auto* row = copy.data[plane] + std::min(y * ny + j, frame.height - 1) * copy.linesize[plane];
          for (int i = 0; i < nx; ++i) {
            auto* v = row + component.offset + component.step * std::min(x * nx + i, frame.width - 1);
            sum += bits > 8 ? (v[0] + v[1] * 256) >> component.shift : v[0];
          }
        }
        double average = double(sum) / (nx * ny);
        int expected = full ? int(std::lround(16 + average * (c ? 224 : 219) / ((1 << bits) - 1))) :
                              int(std::lround(average)) >> (bits-8);
        int actual = int(dst[c ? 2*x : x]);
        if (std::abs(actual - expected) > int(full || ny == 2 || quantized)) {
          FAIL("NV12 mismatch in component ", c, ", x ", x, ", y ", y, ", expected ", expected,
               ", actual ", actual);
        }
      }
    }
  }
}

TEST_CASE("Vulkan decoder driver exclusions distinguish codec, GPU generation and release") {
  using media::vulkan_video::blocked_driver;
  constexpr auto old = (595u << 22) | (95u << 14);
  constexpr auto beta = (621u << 22) | (73u << 14) | (4u << 6);
  CHECK(blocked_driver(0x10de, 0x2b85, old, "video/avc"));
  CHECK_FALSE(blocked_driver(0x10de, 0x2b85, old, "video/hevc"));
  CHECK_FALSE(blocked_driver(0x10de, 0x2704, old, "video/avc"));
  CHECK_FALSE(blocked_driver(0x10de, 0x2b85, 26u << 22, "video/avc"));
  CHECK_FALSE(blocked_driver(0x1002, 0x747e, old, "video/avc"));
  CHECK(blocked_driver(0x10de, 0x2704, old, "video/x-vnd.on2.vp9"));
  CHECK_FALSE(blocked_driver(0x10de, 0x2b85, beta, "video/avc"));
#ifdef _WIN32
  CHECK(blocked_driver(0x8086, 0x7d67, 0, "video/hevc"));
  CHECK_FALSE(blocked_driver(0x10de, 0x2b85, (621u << 22) | (61u << 14), "video/x-vnd.on2.vp9"));
#else
  CHECK_FALSE(blocked_driver(0x8086, 0x7d67, 0, "video/hevc"));
  CHECK(blocked_driver(0x10de, 0x2b85, beta - (1u << 6), "video/x-vnd.on2.vp9"));
#endif
}

TEST_CASE("CPU NV12 packing handles planar depth, padding, range and subsampling") {
  auto library = media::Library::get();
  REQUIRE(library->available());
  constexpr int width = 258, height = 74, pitch = 544;
  std::vector<std::uint8_t> input(pitch*height*3), output;
  for (auto format : {AV_PIX_FMT_NV12, AV_PIX_FMT_P010, AV_PIX_FMT_P016, AV_PIX_FMT_YUV420P,
                      AV_PIX_FMT_YUV420P10, AV_PIX_FMT_YUV420P12, AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV422P10,
                      AV_PIX_FMT_YUV422P12, AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P10, AV_PIX_FMT_YUV444P12,
                      AV_PIX_FMT_YUV444P16}) {
    CAPTURE(format);
    auto* desc = library->impl->av_pix_fmt_desc_get(format);
    REQUIRE(desc);
    AVFrame f{};
    f.format = format;
    f.width = width;
    f.height = height;
    for (int p = 0; p < 3; ++p) {
      f.linesize[p] = pitch;
      f.data[p] = input.data() + p*pitch*height;
    }
    for (std::size_t j = 0; j < input.size(); j += 2) {
      auto value = ((j * 977 + j/13) & ((1u << desc->comp[0].depth)-1)) << desc->comp[0].shift;
      input[j] = std::uint8_t(value);
      input[j+1] = std::uint8_t(desc->comp[0].depth == 8 ? value+31 : value>>8);
    }
    for (auto range : {AVCOL_RANGE_MPEG, AVCOL_RANGE_JPEG}) {
      if (range == AVCOL_RANGE_JPEG && !(format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_P010 ||
                                        format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUV420P10 ||
                                        format == AV_PIX_FMT_YUV422P || format == AV_PIX_FMT_YUV444P)) continue;
      f.color_range = range;
      for (int trim = 0; trim <= 1; ++trim) {
        f.width = width - trim;
        f.height = height - trim;
        REQUIRE(media::nv12::convert(f, output));
        REQUIRE(output.size() == width*height*3/2);
        check_nv12(f, f, reinterpret_cast<const std::byte*>(output.data()));
      }
    }
  }
}

// Exercise the same compute and mapping path on CI drivers without
// Vulkan Video. Non-aligned rows and changing high/low bits expose pitch,
// odd dispatch-edge and P010 quantization mistakes.
TEST_CASE("media sample Vulkan packing of padded 4:2:0, 4:2:2 and 4:4:4") {
  if (!std::getenv("VENTURE_MEDIA_TEST_PACK")) return;
  auto library = media::Library::get();
  REQUIRE(library->available());
  constexpr int height = 146;
  for (auto format : {AV_PIX_FMT_NV12, AV_PIX_FMT_P010, AV_PIX_FMT_NV16, AV_PIX_FMT_P210,
                      AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P16}) {
    const bool planar = format == AV_PIX_FMT_YUV444P || format == AV_PIX_FMT_YUV444P16;
    const int step = format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_NV16 || format == AV_PIX_FMT_YUV444P ? 1 : 2;
    const int pitch = 288 * step;
    std::vector<std::uint8_t> pixels(std::size_t(pitch) * height * 3);
    AVFrame frame{};
    frame.format = format;
    frame.height = height;
    frame.linesize[0] = frame.linesize[1] = pitch;
    frame.data[0] = pixels.data();
    frame.data[1] = pixels.data() + pitch * height;
    if (planar) {
      frame.linesize[2] = pitch;
      frame.data[2] = pixels.data() + pitch * height * 2;
    }
    frame.extended_data = frame.data;
    frame.color_range = AVCOL_RANGE_MPEG;
    std::shared_ptr<const std::byte> mapped;
    {
      media::vulkan_video::Converter converter(library);
      for (int i = 0; i < 5; ++i) {
        // Change size once to exercise the pool reset, then reuse it.
        frame.width = i < 2 ? 260 : 258;
        frame.color_range = i == 3 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        CAPTURE(format);
        CAPTURE(i);
        for (std::size_t j = 0; j < pixels.size(); ++j) {
          auto value = std::uint8_t(j * 17 + i * 11 + j / 43);
          pixels[j] = step == 2 && !(j % 2) ? value & 0xc0 : value;
        }
        REQUIRE(converter.pack_nv12(&frame, mapped));
        REQUIRE(mapped);
        check_nv12(frame, frame, mapped.get());
      }
    }
    check_nv12(frame, frame, mapped.get());
  }
}

// Baseline: the very same pinned libavcodec, compressed packets, video
// device and threading policy, without the Android decoder or conversion.
// Only open a GPU if Venture actually decoded this stream on it.
enum class Reference { surface, buffer, download };
using Captures = std::vector<std::vector<std::byte>>;
int reference(const media::Track& track, const std::vector<media::Sample>& packets, std::string_view backend,
              Reference mode = Reference::surface, const Captures& captured = {}) {
  const bool shared = mode == Reference::surface;
  const bool download = mode == Reference::download;
  const char* name = shared ? "ffmpeg" : download ? "ffmpeg_download" : "ffmpeg_buffer";
  auto library = media::Library::get();
  auto& a = *library->impl;
  auto begin = Clock::now();
  const auto id = media::codec_id(track.mime);
  auto* codec = id == AV_CODEC_ID_AV1 ? a.avcodec_find_decoder_by_name(backend == "software" ? "libdav1d" : "av1") :
                                        a.avcodec_find_decoder(id);
  REQUIRE(codec);
  struct Session {
    media::Library::Impl& a;
    AVCodecContext* context;
    AVPacket* packet;
    AVFrame* frame;
    AVFrame* copy;
    ~Session() {
      a.av_frame_free(&copy);
      a.av_frame_free(&frame);
      a.av_packet_free(&packet);
      a.avcodec_free_context(&context);
    }
  } session{a, a.avcodec_alloc_context3(codec), a.av_packet_alloc(), a.av_frame_alloc(), a.av_frame_alloc()};
  auto [ctx, packet, frame] = std::tuple{session.context, session.packet, session.frame};
  REQUIRE((ctx && packet && frame && session.copy));
  ctx->width = track.width;
  ctx->height = track.height;
  ctx->bit_rate = track.bit_rate;
  ctx->block_align = track.block_align;
  ctx->bits_per_coded_sample = track.coded_bits;
  ctx->max_pixels = 8192LL * 8192;
  ctx->pkt_timebase = {1, 1000000};
  if (backend == "Vulkan") {
    ctx->hw_device_ctx = media::vulkan_video::device_reference(*library);
    REQUIRE(ctx->hw_device_ctx);
  } else if (backend == "VAAPI") {
    ctx->hw_device_ctx = media::vulkan_video::vaapi_reference(*library, track.mime);
    REQUIRE(ctx->hw_device_ctx);
  } else if (backend == "NVDEC") {
    ctx->hw_device_ctx = media::vulkan_video::cuda_reference(*library);
    REQUIRE(ctx->hw_device_ctx);
  } else if (backend == "D3D11VA") {
    const auto host = media::vulkan_video::presentation_gpu(*library, shared);
    std::string index = host && host->dxgi_adapter >= 0 ? std::to_string(host->dxgi_adapter) : "";
    REQUIRE(a.av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA,
                                     index.empty() ? nullptr : index.c_str(), nullptr, 0) == 0);
  }
  media::configure_video_context(*ctx, track, shared);
  if (ctx->hw_device_ctx && shared) ctx->extra_hw_frames = media::extra_surface_frames;
  if (!track.config.empty()) {
    ctx->extradata_size = int(track.config.size());
    ctx->extradata = static_cast<std::uint8_t*>(a.av_malloc(track.config.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    REQUIRE(ctx->extradata);
    std::memcpy(ctx->extradata, track.config.data(), track.config.size());
    std::memset(ctx->extradata + track.config.size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);
  }
  REQUIRE(a.avcodec_open2(ctx, codec, nullptr) == 0);
  int frames = 0;
  std::vector<double> intervals;
  double first = 0, cpu = cpu_ms();
  auto cycles = cpu_cycles();
  auto previous = Clock::now(), warm = previous;
  for (std::size_t i = 0; i <= packets.size(); ++i) {
    if (i < packets.size()) {
      const auto& sample = packets[i];
      REQUIRE(a.av_new_packet(packet, int(sample.bytes.size())) == 0);
      std::memcpy(packet->data, sample.bytes.data(), sample.bytes.size());
      packet->pts = sample.time_us;
    }
    REQUIRE(a.avcodec_send_packet(ctx, i < packets.size() ? packet : nullptr) == 0);
    a.av_packet_unref(packet);
    for (;;) {
      auto status = a.avcodec_receive_frame(ctx, frame);
      if (status != 0) {
        REQUIRE(status == (i < packets.size() ? AVERROR(EAGAIN) : AVERROR_EOF));
        break;
      }
      std::string_view actual = frame->format == AV_PIX_FMT_VULKAN ? "Vulkan" :
                                frame->format == AV_PIX_FMT_D3D11 ? "D3D11VA" :
                                frame->format == AV_PIX_FMT_CUDA ? "NVDEC" :
                                frame->format == AV_PIX_FMT_VAAPI ? "VAAPI" : "software";
      REQUIRE(actual == backend);
      // Native readback includes transfer of all planes but no color
      // conversion or repacking, e.g. 10-bit HEVC remains P010 here.
      if (download) {
        REQUIRE(a.av_hwframe_transfer_data(session.copy, frame, 0) == 0);
        if (std::getenv("VENTURE_MEDIA_TEST_ORDER") || std::getenv("VENTURE_MEDIA_TEST_BARS")) {
          auto& src = *session.copy;
          auto* desc = a.av_pix_fmt_desc_get(AVPixelFormat(src.format));
          REQUIRE(desc);
          REQUIRE(desc->nb_components >= 3);
          REQUIRE((desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_BE)) == 0);
          auto sample = [&](int c, int x, int y) {
            const auto& component = desc->comp[c];
            if (c) {
              x >>= desc->log2_chroma_w;
              y >>= desc->log2_chroma_h;
            }
            auto* p = src.data[component.plane] + std::ptrdiff_t(y) * src.linesize[component.plane] +
                      x * component.step + component.offset;
            return component.depth <= 8 ? int(p[0]) : (p[0] + 256 * p[1]) >> (component.shift + component.depth - 8);
          };
          CAPTURE(frames);
          if (std::getenv("VENTURE_MEDIA_TEST_ORDER"))
            check_number(frames, frame->width, [&](int x) {
              return sample(0, x, frame->height * 2 / 5) > 127;
            }, "FFmpeg download");
          if (std::getenv("VENTURE_MEDIA_TEST_BARS"))
            check_chroma(frame->width, [&](int x, int c) { return sample(c, x, frame->height * 4 / 5); });
        }
        if (std::size_t(frames) < captured.size()) {
          REQUIRE(captured[frames].size() == std::size_t(media::nv12_extent(frame->width)) * media::nv12_extent(frame->height) * 3 / 2);
          check_nv12(*frame, *session.copy, captured[frames].data());
        }
        a.av_frame_unref(session.copy);
      } else if (std::size_t(frames) < captured.size()) {
        REQUIRE(captured[frames].size() == std::size_t(media::nv12_extent(frame->width)) * media::nv12_extent(frame->height) * 3 / 2);
        check_nv12(*frame, *frame, captured[frames].data());
      }
      auto now = Clock::now();
      if (++frames == 1) first = ms(now - begin);
      if (frames == 8 && packets.size() > 16) {
        warm = now;
        cpu = cpu_ms();
        cycles = cpu_cycles();
        intervals.clear();
      } else intervals.push_back(ms(now - previous));
      previous = now;
      a.av_frame_unref(frame);
    }
  }
  const double elapsed = ms(Clock::now() - warm);
  cpu = cpu_ms() - cpu;
  cycles = cpu_cycles() - cycles;
  REQUIRE(frames > 0);
  if (!intervals.empty()) {
    std::sort(intervals.begin(), intervals.end());
    std::printf("media_sample path=%s backend=%.*s frames=%d first_ms=%.3f fps=%.2f cpu_ms_frame=%.3f "
                "cycles_frame=%.0f p95_ms=%.3f max_ms=%.3f peak_resident_kib=%llu\n",
                name, int(backend.size()), backend.data(), frames, first,
                intervals.size() * 1000. / elapsed, cpu / intervals.size(), double(cycles) / intervals.size(),
                intervals[(intervals.size() - 1) * 95 / 100], intervals.back(),
                static_cast<unsigned long long>(test::peak_resident_kib()));
  }
  return frames;
}

enum class Path { pictures, surface, buffer, pcm };
int measure(const media::Track& track, const std::vector<media::Sample>& packets, Path path,
            std::string* backend = nullptr, Captures* captured = nullptr) {
  const bool surface = path == Path::surface || path == Path::pictures;
  const char* name = path == Path::pictures ? "pictures" : path == Path::surface ? "surface" :
                     path == Path::buffer ? "nv12" : "pcm";
  CAPTURE(std::string(name));
  media::Decoder decoder;
  auto begin = Clock::now();
  REQUIRE(decoder.configure(track, surface, surface) == 0);
  media::VideoFrame frame;
  media::Pcm pcm;
  std::shared_ptr<const std::byte> mapped, retained;
  std::vector<double> intervals;
  int frames = 0, images = 0, maps = 0;
  std::size_t samples = 0;
  double first = 0, cpu = cpu_ms();
  auto cycles = cpu_cycles();
  auto previous = Clock::now(), warm = previous;
  // Each successful receive must be followed by another receive before
  // submitting input. Drain delayed B-frames, including the last picture.
  for (std::size_t i = 0; i <= packets.size(); ++i) {
    REQUIRE(decoder.send(i < packets.size() ? &packets[i] : nullptr) == 0);
    for (;;) {
      std::shared_ptr<media::Decoder::Picture> picture;
      int status = path == Path::pcm ? decoder.receive(&pcm) :
                   path == Path::pictures ? decoder.receive(&picture) :
                   path == Path::buffer ? decoder.receive_buffer(&frame, mapped) :
                   decoder.receive(&frame, INT64_MIN, 0, 0, false, true);
      if (status != 1) {
        REQUIRE(status == (i < packets.size() ? 0 : -1));
        break;
      }
      ++frames;
      auto now = Clock::now();
      if (frames == 1) first = ms(now - begin);
      if (frames == 8 && packets.size() > 16) {
        warm = now;
        cpu = cpu_ms();
        cycles = cpu_cycles();
        intervals.clear();
      } else {
        intervals.push_back(ms(now - previous));
      }
      previous = now;
      if (path == Path::pcm) {
        REQUIRE(pcm.rate > 0);
        REQUIRE(pcm.channels == std::min(track.channels, 2));
        REQUIRE(std::all_of(pcm.samples.begin(), pcm.samples.end(), [](float x) { return std::isfinite(x); }));
        samples += pcm.samples.size() / pcm.channels;
      } else if (path == Path::buffer) {
        const auto size = std::size_t(media::nv12_extent(frame.width)) * media::nv12_extent(frame.height) * 3 / 2;
        REQUIRE(size > 0);
        REQUIRE((mapped || frame.rgba.size() == size));
        const auto* data = mapped ? reinterpret_cast<const std::uint8_t*>(mapped.get()) : frame.rgba.data();
        if (std::getenv("VENTURE_MEDIA_TEST_BARS")) {
          CAPTURE(frames);
          check_bars(data, frame.width, frame.height);
        }
        if (std::getenv("VENTURE_MEDIA_TEST_ORDER")) {
          const auto* row = data + std::size_t(media::nv12_extent(frame.width)) * (frame.height * 2 / 5);
          check_number(frames - 1, frame.width, [&](int x) { return row[x] > 127; }, "NV12");
        }
        if (captured && frames <= 2) {
          // Sample the actual MediaCodec conversion before the timing
          // window. Hold a mapping across the following conversion.
          if (retained) {
            REQUIRE(retained.get() != mapped.get());
            CHECK(std::memcmp(retained.get(), captured->front().data(), captured->front().size()) == 0);
            retained.reset();
          }
          const auto* bytes = reinterpret_cast<const std::byte*>(data);
          captured->emplace_back(bytes, bytes + size);
          if (frames == 1) retained = mapped;
        }
        maps += bool(mapped);
        mapped.reset();
      } else if (path == Path::surface) {
        REQUIRE((frame.image || frame.rgba.size() == std::size_t(frame.width) * frame.height * 4));
        images += bool(frame.image);
        frame.image.reset();
      } else {
        REQUIRE(picture);
      }
    }
  }
  const double elapsed = ms(Clock::now() - warm);
  cpu = cpu_ms() - cpu;
  cycles = cpu_cycles() - cycles;
  REQUIRE(frames > 0);
  if (path == Path::pcm) CHECK(samples > 0);
  // A software frame already lives in host memory. D3D11 can expose
  // padded textures, which require a row copy even on the fast path.
  if (captured && track.width % 2 == 0 && track.height % 2 == 0 &&
      (decoder.video_backend() == "Vulkan" || decoder.video_backend() == "NVDEC"))
    CHECK(maps == frames);
  if (!intervals.empty()) {
    std::sort(intervals.begin(), intervals.end());
    std::printf("media_sample path=%s backend=%.*s frames=%d images=%d mapped=%d samples=%zu "
                "first_ms=%.3f fps=%.2f cpu_ms_frame=%.3f cycles_frame=%.0f p95_ms=%.3f max_ms=%.3f "
                "peak_resident_kib=%llu\n",
                name, int(decoder.video_backend().size()), decoder.video_backend().data(), frames, images, maps, samples,
                first, intervals.size() * 1000. / elapsed, cpu / intervals.size(), double(cycles) / intervals.size(),
                intervals[(intervals.size() - 1) * 95 / 100], intervals.back(),
                static_cast<unsigned long long>(test::peak_resident_kib()));
  }
  if (backend) *backend = decoder.video_backend();
  // Exercise recovery outside the timed region. Cutting a download in
  // the middle of a sample may produce a decode error, a concealed frame,
  // or no picture. The following flush and clean replay must still work.
  auto receive = [&] {
    std::shared_ptr<media::Decoder::Picture> picture;
    return path == Path::pcm ? decoder.receive(&pcm) :
           path == Path::pictures ? decoder.receive(&picture) :
           path == Path::buffer ? decoder.receive_buffer(&frame, mapped) :
           decoder.receive(&frame, INT64_MIN, 0, 0, false, true);
  };
  if (std::getenv("VENTURE_MEDIA_TEST_INTERRUPTION")) {
    decoder.flush();
    const auto last = std::min(packets.size(), std::size_t(17)) - 1;
    auto cut = packets[last];
    cut.bytes.resize(std::max(std::size_t(1), cut.bytes.size() / 2));
    int result = 0;
    for (std::size_t i = 0; i <= last + 1; ++i) {
      result = decoder.send(i < last ? &packets[i] : i == last ? &cut : nullptr);
      if (result < 0) break;
      while ((result = receive()) == 1) {
        frame.image.reset();
        mapped.reset();
      }
      if (result < 0) break;
    }
    std::printf("interrupted %s sample=%zu drain_status=%d\n", name, last, result);
  }
  // Replay after a fully drained EOS or interruption, then flush again
  // while input and references can still be queued.
  decoder.flush();
  bool replay = false;
  for (std::size_t i = 0; !replay && i <= packets.size(); ++i) {
    REQUIRE(decoder.send(i < packets.size() ? &packets[i] : nullptr) == 0);
    int status = receive();
    REQUIRE(status >= 0);
    replay = status == 1;
    if (replay && path == Path::buffer && std::getenv("VENTURE_MEDIA_TEST_BARS")) {
      auto* bytes = mapped ? reinterpret_cast<const std::uint8_t*>(mapped.get()) : frame.rgba.data();
      REQUIRE(bytes);
      check_bars(bytes, frame.width, frame.height);
    }
  }
  CHECK(replay);
  decoder.flush();
  return frames;
}

TEST_CASE("media sample decode, conversion, flush and replay") {
  const char* file = std::getenv("VENTURE_TEST_MEDIA_FILE");
  if (!file) return;
  media::Extractor extractor;
  auto source = test::media_input(file);
  const auto length = source.length;
  int reads = 0;
  double wait_ms = 0;
  std::uint64_t transferred = 0;
  if (auto delay = std::getenv("VENTURE_MEDIA_TEST_STREAM_MS")) {
    if (std::getenv("VENTURE_MEDIA_TEST_UNKNOWN_SIZE")) source.length = -1;
    const auto latency = std::chrono::milliseconds(std::clamp(std::atoi(delay), 0, 500));
    source = media::callback_input(source.length, [&, latency, read=std::move(source.read_at)](void* data, std::uint64_t size, std::int64_t offset) {
      ++reads;
      if (latency.count()) {
        auto start = Clock::now();
        std::this_thread::sleep_for(latency);
        wait_ms += ms(Clock::now() - start);
      }
      auto n = read(data, size, offset);
      if (n > 0) transferred += std::uint64_t(n);
      return n;
    });
  }
  const auto begin = Clock::now();
  REQUIRE(extractor.open(std::move(source)) == 0);
  const auto opened = Clock::now();
  const int probes = reads;
  // Select all playable streams before the first read, just like a
  // player. Reopening for each track hides packets skipped by selection
  // order and reprobes the entire container for every subtitle.
  const auto& tracks = extractor.tracks();
  std::vector<std::vector<media::Sample>> streams(tracks.size());
  int selected = 0;
  for (int i = 0; i < int(tracks.size()); ++i) {
    if (media::video_mime(tracks[i].mime) || media::audio_mime(tracks[i].mime)) {
      REQUIRE(extractor.select(i) == 0);
      ++selected;
    }
  }
  REQUIRE(selected > 0);
  std::size_t bytes = 0;
  while (extractor.sample().track >= 0) {
    const auto& sample = extractor.sample();
    auto& packets = streams.at(sample.track);
    auto limit = media::video_mime(tracks[sample.track].mime) ? 4096u : 65536u;
    if (packets.size() >= limit || sample.bytes.size() > 256 * 1024 * 1024 - bytes) break;
    bytes += sample.bytes.size();
    packets.push_back(sample);
    if (!extractor.advance()) break;
  }
  REQUIRE(extractor.error() == 0);
  const bool truncated = extractor.sample().track >= 0;
  if (reads) {
    const auto elapsed = ms(Clock::now() - begin);
    std::printf("media_io size=%lld bytes=%llu reads=%d probes=%d wait_ms=%.3f open_ms=%.3f total_ms=%.3f mbps=%.2f\n",
                static_cast<long long>(length), static_cast<unsigned long long>(transferred), reads, probes,
                wait_ms / reads, ms(opened - begin), elapsed, 8. * bytes / (elapsed * 1000));
  }
  for (int i = 0; i < int(tracks.size()); ++i) {
    const auto& track = tracks[i];
    CAPTURE(track.mime);
    const bool video = media::video_mime(track.mime);
    if (!video && !media::audio_mime(track.mime)) continue;
    const auto& packets = streams[i];
    REQUIRE_FALSE(packets.empty());
    std::printf("media_sample track=%d mime=%s size=%dx%d packets=%zu rate=%d channels=%d truncated=%d\n",
                i, track.mime.c_str(), track.width, track.height, packets.size(), track.rate, track.channels,
                int(truncated));
    if (video) {
      std::string backend;
      auto count = measure(track, packets, Path::pictures, &backend);
      const bool verify = std::getenv("VENTURE_MEDIA_TEST_NV12");
      if (backend != "software" || !verify) CHECK(reference(track, packets, backend) == count);
      if (const char* expected = std::getenv("VENTURE_MEDIA_EXPECT_FRAMES")) CHECK(count == std::atoi(expected));
      std::string surface, buffer;
      CHECK(measure(track, packets, Path::surface, &surface) == count);
      CHECK(surface == backend);
      Captures captured;
      CHECK(measure(track, packets, Path::buffer, &buffer, verify ? &captured : nullptr) == count);
      if (backend == "software" && verify)
        CHECK(reference(track, packets, backend, Reference::surface, captured) == count);
      if (buffer != backend || buffer != "software")
        CHECK(reference(track, packets, buffer, Reference::buffer) == count);
      if (buffer != "software" && (verify || std::getenv("VENTURE_MEDIA_TEST_DOWNLOAD")))
        CHECK(reference(track, packets, buffer, Reference::download, captured) == count);
    } else {
      measure(track, packets, Path::pcm);
    }
  }
  if (extractor.seek(0, 0) == 0) CHECK(extractor.sample().track >= 0);
}
}  // namespace
