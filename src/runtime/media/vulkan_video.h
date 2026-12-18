// Vulkan Video decode (FFmpeg's Vulkan hwaccel) and GPU color conversion.
//
// FFmpeg creates its own VkDevice, with video decode queues, on the physical GPU
// Venture renders with. Decoded pictures stay VkImages; a compute pass
// converts a picture to RGBA8 at the consumer's size, into an image whose
// memory is exported to the consumer's device (gfx::SharedImage), or into a
// readback buffer for CPU consumers. Works on any Vulkan 1.3 driver offering
// the codec's video decode extension (Windows and Linux, any vendor).
#pragma once
#include "gfx/shared_image.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
namespace venture::media {
class Library;
namespace vulkan_video {
// A new reference to the process-wide FFmpeg Vulkan device on the host GPU
// (gfx::host_gpu() when known), or null when Vulkan or the device is unusable.
AVBufferRef* device_reference(Library&);
// Before the renderer starts, shared Surfaces use FFmpeg's Vulkan GPU.
// ByteBuffer decoders can reuse its identity without creating a device.
std::optional<gfx::HostGpu> presentation_gpu(Library&, bool shared);
// Derived by device UUID so the CUDA interop path never crosses adapters.
AVBufferRef* cuda_reference(Library&, bool known_adapter_only = false);
// The selected Linux display must offer a decoder for this codec.
AVBufferRef* vaapi_reference(Library&, std::string_view mime);
bool supports_nvdec(AVBufferRef* device, std::string_view mime, unsigned width = 0, unsigned height = 0);
// Check before opening a second device when we already know the XR adapter,
// and again against the actual FFmpeg device for headless/early probes.
constexpr bool blocked_driver(std::uint32_t vendor, std::uint32_t device, std::uint32_t version,
                              std::string_view mime) {
#ifdef _WIN32
  // Intel HEVC can stall on the second frame despite a successful profile query.
  if (vendor == 0x8086 && mime == "video/hevc") return true;
  constexpr auto fixed = (621u << 22) | (61u << 14);
#else
  constexpr auto fixed = (621u << 22) | (73u << 14) | (4u << 6);
#endif
  // NVIDIA proprietary driver versions use 10:8:8:6 bits. Don't apply
  // this workaround to Mesa. Before the Dec 11 Vulkan driver, VP9 size
  // changes can fault, and Blackwell returns stale AVC P pictures at
  // frame_num wrap (NVIDIA 7177537), without any decoder error.
  return vendor == 0x10de && version >= (400u << 22) && version < fixed &&
         (mime == "video/x-vnd.on2.vp9" || (device >= 0x2b00 && mime == "video/avc"));
}
bool supports_decode(AVBufferRef* device, std::string_view mime, int width, int height);

// Converts Vulkan, VA-API, NVDEC and D3D11VA pictures, or uploads software YUV planes
// directly. One per decoder, serialized by its owner.
class Converter {
 public:
  explicit Converter(std::shared_ptr<Library> library);
  ~Converter();
  Converter(const Converter&) = delete;
  Converter& operator=(const Converter&) = delete;
  // Let a software decoder fill cached upload buffers. Configure before
  // avcodec_open2 and retain this converter until avcodec_free_context.
  void enable_upload_buffers(AVCodecContext* codec, AVBufferRef* device);
  // Exactly one of image (GPU consumer) and rgba (CPU readback) is non-null.
  // False when this picture cannot be converted on the GPU; the caller then
  // downloads it instead.
  bool convert(AVFrame* picture, int width, int height,
               std::shared_ptr<const gfx::SharedImage>* image, std::vector<std::uint8_t>* rgba);
  // Borrow an immutable, tightly packed NV12 mapping until released.
  bool pack_nv12(AVFrame* picture, std::shared_ptr<const std::byte>& packed);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
}  // namespace vulkan_video
}  // namespace venture::media
