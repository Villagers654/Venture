#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "media/vulkan_video.h"
#include "media/surface_pool.h"
#include "media/ffmpeg_api.h"
#include "media/nvdec_upload.h"
#ifdef VENTURE_VAAPI
#include "media/vaapi.h"
#endif
#include "gfx/mapped_readback.h"
#include "gfx/shared_image_export.h"
#include "common/environment.h"
#include "common/log.h"
#include "platform/process_info.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
extern "C" {
#include <libavutil/hwcontext_vulkan.h>
}
#ifdef _WIN32
#include <vulkan/vulkan_win32.h>
#include "media/d3d11_surface.h"
#endif

// The queue and frame locks are FFmpeg's documented synchronization for
// submissions to its device's queues and frames.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

namespace venture::media::vulkan_video {
namespace {
#include "yuv_rgba_comp.inc"
namespace nv12 {
#include "yuv_nv12_comp.inc"
}
namespace mapped420 {
#include "yuv_mapped_comp.inc"
}

using Uuid = std::array<std::uint8_t, 16>;
VkPhysicalDeviceIDProperties identity(AVVulkanDeviceContext* hw, Uuid* device, Uuid* driver) {
  auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceProperties2"));
  VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
  if (properties) properties(hw->phys_dev, &p);
  if (device) std::memcpy(device->data(), id.deviceUUID, 16);
  if (driver) std::memcpy(driver->data(), id.driverUUID, 16);
  return id;
}
AVVulkanDeviceContext* vulkan_context(AVBufferRef* device) {
  return static_cast<AVVulkanDeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(device->data)->hwctx);
}

struct DeviceState {
  std::mutex mutex;
  bool attempted = false;
  std::optional<Uuid> target;
  AVBufferRef* device = nullptr;  // process lifetime, like the host device
  AVBufferRef* cuda = nullptr;
  bool cuda_attempted = false;
#ifdef _WIN32
  std::optional<gfx::HostGpu> standalone;
#endif
#ifdef VENTURE_VAAPI
  AVBufferRef* va = nullptr;
  bool va_attempted = false, va_matched = false;
  std::vector<VAProfile> profiles;
#endif
};
DeviceState& device_state() {
  static auto* state = new DeviceState;
  return *state;
}

#define VULKAN_DEVICE_FUNCTIONS(X) \
  X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
  X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) \
  X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkQueueSubmit2) \
  X(vkCmdPipelineBarrier2) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) \
  X(vkCmdDispatch) X(vkCmdCopyImageToBuffer) X(vkCmdCopyBufferToImage) X(vkFlushMappedMemoryRanges) \
  X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) \
  X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) \
  X(vkDestroyPipelineLayout) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateComputePipelines) \
  X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
  X(vkUpdateDescriptorSets) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
  X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkInvalidateMappedMemoryRanges)

// FFmpeg's device, its functions and identity; shared by a converter and
// every image it has handed out.
struct Context : gfx::SharedImageDevice {
  std::shared_ptr<Library> library;
  AVBufferRef* device_ref = nullptr;
  AVHWDeviceContext* hwdev = nullptr;
  AVVulkanDeviceContext* hw = nullptr;
#define FIELD(n) PFN_##n n = nullptr;
  VULKAN_DEVICE_FUNCTIONS(FIELD)
#undef FIELD
  ~Context() { if (device_ref) library->impl->av_buffer_unref(&device_ref); }
  bool load(AVBufferRef* reference) {
    device_ref = library->impl->av_buffer_ref(reference);
    if (!device_ref) return false;
    hwdev = reinterpret_cast<AVHWDeviceContext*>(device_ref->data);
    hw = static_cast<AVVulkanDeviceContext*>(hwdev->hwctx);
    device = hw->act_dev;
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(hw->get_proc_addr(hw->inst, "vkGetDeviceProcAddr"));
    auto memory_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceMemoryProperties"));
    if (!gdpa || !memory_properties) return false;
#define LOAD(n) n = reinterpret_cast<PFN_##n>(gdpa(device, #n)); if (!n) return false;
    VULKAN_DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    memory_properties(hw->phys_dev, &memory);
    identity(hw, &device_uuid, &driver_uuid);
    bool enabled = false;
    for (int i = 0; i < hw->nb_enabled_dev_extensions; ++i)
      enabled |= std::string_view(gfx::shared_image_extension) == hw->enabled_dev_extensions[i];
    if (!load_image_functions(gdpa, enabled)) return false;
    return true;
  }
};

// A ByteBuffer can outlive the conversion that filled it. Keep the
// mapping and device alive, and only write buffers free of client leases.
struct MappedBuffer {
  std::shared_ptr<Context> context;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapped = nullptr;
  VkDeviceSize size = 0;
  bool coherent = false;
  bool host_cached = false;

  MappedBuffer() = default;
  MappedBuffer(const MappedBuffer&) = delete;
  MappedBuffer& operator=(const MappedBuffer&) = delete;
  ~MappedBuffer() {
    // Upload::create can fail while allocating planes, before it has a
    // staging device. Let those frames take the software conversion path.
    if (!context) return;
    auto& c = *context;
    if (mapped) c.vkUnmapMemory(c.device, memory);
    if (buffer) c.vkDestroyBuffer(c.device, buffer, nullptr);
    if (memory) c.vkFreeMemory(c.device, memory, nullptr);
  }
  bool create(VkDeviceSize bytes, VkBufferUsageFlags usage, VkMemoryPropertyFlags required = 0) {
    auto& c = *context;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    if (c.vkCreateBuffer(c.device, &info, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    c.vkGetBufferMemoryRequirements(c.device, buffer, &requirements);
    auto type = c.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | required,
                              VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type == UINT32_MAX) return false;
    const auto flags = c.memory.memoryTypes[type].propertyFlags;
    coherent = flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    host_cached = flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, type};
    if (c.vkAllocateMemory(c.device, &allocate, nullptr, &memory) != VK_SUCCESS) return false;
    if (c.vkBindBufferMemory(c.device, buffer, memory, 0) != VK_SUCCESS) return false;
    if (c.vkMapMemory(c.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
    size = bytes;
    return true;
  }
  bool visible(bool from_host = false) {
    if (coherent) return true;
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
    return (from_host ? context->vkFlushMappedMemoryRanges(context->device, 1, &range)
                      : context->vkInvalidateMappedMemoryRanges(context->device, 1, &range)) == VK_SUCCESS;
  }
};

// A single 8K AVC frame is 48 MiB. A software decoder can write the
// picture directly to cached RAM that Vulkan can read, avoiding another
// full-size CPU copy on GPUs whose video engine stops at 4K.
struct DecodeBuffers {
  using Buffer = std::shared_ptr<MappedBuffer>;
  std::mutex mutex;
  std::shared_ptr<Context> context;
  std::vector<Buffer> pool;
  VkDeviceSize budget = 768ULL << 20;
  bool unavailable = false;

  Buffer acquire(std::size_t bytes) {
    std::lock_guard lock(mutex);
    if (unavailable) return {};
    // A codec reference, queued output or borrowed VideoPicture holds the
    // second reference until libavcodec releases the last copy of the frame.
    std::erase_if(pool, [&](auto& b) { return b.use_count() == 1 && b->size != bytes; });
    VkDeviceSize total = bytes;
    for (auto& b : pool) {
      if (b.use_count() == 1) return b;
      total += b->size;
    }
    // Let FFmpeg's ordinary allocator handle unusually deep reference
    // queues. Never use write-combined memory for CPU motion compensation.
    if (total > budget || pool.size() >= 24) return {};
    auto b = std::make_shared<MappedBuffer>();
    b->context = context;
    if (!b->create(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                   VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
      unavailable = true;
      return {};
    }
    if (pool.empty()) log::info("media", "Decoding video into Vulkan upload buffers ({} bytes)", bytes);
    pool.push_back(b);
    return b;
  }

  static int get_buffer(AVCodecContext* codec, AVFrame* f, int flags) noexcept {
    // libavcodec can call this on its own frame threads. Never unwind
    // through the C decoder if growing the pool or allocating a lease fails.
    try {
      return static_cast<DecodeBuffers*>(codec->opaque)->allocate(codec, f, flags);
    } catch (const std::bad_alloc&) {
      return AVERROR(ENOMEM);
    } catch (...) {
      return AVERROR_EXTERNAL;
    }
  }

  int allocate(AVCodecContext* codec, AVFrame* f, int flags) {
    auto& api = *context->library->impl;
    const auto fallback = [&] { return api.avcodec_default_get_buffer2(codec, f, flags); };
    int width = f->width, height = f->height;
    const bool wide = f->format == AV_PIX_FMT_YUV420P10 || f->format == AV_PIX_FMT_YUV420P12;
    if ((!wide && f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
        width < 1 || width > 8192 || height < 1 || height > 8192) return fallback();
    int alignment[AV_NUM_DATA_POINTERS]{};
    api.avcodec_align_dimensions2(codec, &width, &height, alignment);
    // Match FFmpeg's get_buffer.c layout. Preserve a 2:1 luma/chroma
    // stride ratio, including the decoder's padding and SIMD alignment.
    int pitch = width * (wide ? 2 : 1);
    for (int i = 0; i < 3; ++i) {
      const int a = std::max(1, alignment[i]) * (i ? 2 : 1);
      pitch = (pitch + a - 1) & -a;
    }
    auto plane_size = [](int stride, int rows) {
      return (std::size_t(stride) * rows + AV_INPUT_BUFFER_PADDING_SIZE + 255) & ~std::size_t(255);
    };
    const auto y = plane_size(pitch, height), uv = plane_size(pitch / 2, (height + 1) / 2);
    auto b = acquire(y + 2 * uv);
    if (!b) return fallback();
    auto* data = static_cast<std::uint8_t*>(b->mapped);
    auto lease = std::make_unique<Buffer>(std::move(b));
    f->buf[0] = api.av_buffer_create(data, y + 2 * uv, [](void* opaque, std::uint8_t*) {
      delete static_cast<Buffer*>(opaque);
    }, lease.get(), 0);
    if (!f->buf[0]) return AVERROR(ENOMEM);
    lease.release();
    f->data[0] = data;
    f->data[1] = data + y;
    f->data[2] = data + y + uv;
    f->linesize[0] = pitch;
    f->linesize[1] = f->linesize[2] = pitch / 2;
    f->extended_data = f->data;
    return 0;
  }

  Buffer find(const AVFrame& f) {
    if (!context || !f.buf[0]) return {};
    std::lock_guard lock(mutex);
    for (auto& b : pool)
      if (b->mapped == f.buf[0]->data) return b;
    return {};
  }
};

// Upload just the YUV data. Use local (non-exported) images for the source
// planes. Only the final RGBA image needs a cross-device handle. Allocating
// exportable YUV planes through AVHWFramesContext can fail even on devices
// that support ordinary sampled textures of the same format.
struct Upload {
  MappedBuffer staging;
  VkDeviceSize staging_size = 0;
  gfx::SharedImageTarget<Context> planes[3];
  VkBufferImageCopy regions[3]{};
  int stride[3]{};
  int width = 0, height = 0, count = 0;
  AVPixelFormat format = AV_PIX_FMT_NONE;

  bool matches(const AVFrame& f) const {
    return width == f.width && height == f.height && format == f.format;
  }
  VkFormat plane_formats[3]{};
  bool create(const std::shared_ptr<Context>& context, const AVFrame& f, int depth, bool planar) {
    width = f.width;
    height = f.height;
    format = AVPixelFormat(f.format);
    count = planar ? 3 : 2;
    const auto* desc = context->library->impl->av_pix_fmt_desc_get(format);
    if (!desc) return false;
    VkDeviceSize bytes = 0;
    for (int i = 0; i < count; ++i) {
      const bool pair = i && !planar;
      const auto w = i && desc->log2_chroma_w ? (width+1)/2 : width;
      const auto h = i && desc->log2_chroma_h ? (height+1)/2 : height;
      const auto type = pair ? (depth > 8 ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM)
                             : (depth > 8 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM);
      plane_formats[i] = type;
      stride[i] = w * (pair ? 2 : 1) * (depth > 8 ? 2 : 1);
      regions[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      regions[i].imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
      regions[i].bufferOffset = bytes;
      bytes = (bytes + VkDeviceSize(stride[i])*h + 255) & ~VkDeviceSize(255);
    }
    staging.context = context;
    staging_size = bytes;
    return true;
  }
  // The native-size planar shader reads the mapped decoder buffer
  // itself. Allocate tiled planes only for uploads that need the sampler.
  bool allocate_planes() {
    if (planes[0].image) return true;
    for (int i = 0; i < count; ++i) {
      auto& plane = planes[i];
      plane.context = staging.context;
      auto extent = regions[i].imageExtent;
      if (!plane.allocate(extent.width, extent.height, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                          false, plane_formats[i])) return false;
    }
    return true;
  }
  // Cropping may move a plane off a valid VkBufferImageCopy boundary.
  // Use the regular upload in that case, or for frames from another pool.
  bool accepts(const AVFrame& f, const MappedBuffer& buffer) const {
    if (buffer.context != staging.context || count != 3) return false;
    for (int i = 0; i < count; ++i) {
      const auto offset = std::uintptr_t(f.data[i]) - std::uintptr_t(buffer.mapped);
      const auto step = f.linesize[i];
      if (step < stride[i] || offset >= buffer.size || offset % 4 ||
          offset + std::size_t(step) * (regions[i].imageExtent.height - 1) + stride[i] > buffer.size)
        return false;
    }
    return true;
  }
  bool copy(const AVFrame& f) {
    if (!staging.size && !staging.create(staging_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    for (int i = 0; i < count; ++i) {
      auto* dst = static_cast<std::uint8_t*>(staging.mapped) + regions[i].bufferOffset;
      const auto* src = f.data[i];
      const auto rows = regions[i].imageExtent.height;
      const std::ptrdiff_t step = f.linesize[i];
      if (!src || (step < stride[i] && step > -stride[i])) return false;
      if (step == stride[i])
        std::memcpy(dst, src, std::size_t(stride[i])*rows);
      else
        for (std::uint32_t y = 0; y < rows; ++y)
          std::memcpy(dst + std::size_t(y)*stride[i], src + std::ptrdiff_t(y)*step, stride[i]);
    }
    return staging.visible(true);
  }
  void record(VkCommandBuffer command, const AVFrame& f, const MappedBuffer* direct) const {
    // The previous submission has completed. Discard its planes, then
    // copy and sample the new planes in a single queue submission.
    auto& c = *staging.context;
    VkImageMemoryBarrier2 barriers[3]{};
    for (int i = 0; i < count; ++i) {
      auto& b = barriers[i];
      b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
      b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = planes[i].image;
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = count;
    dependency.pImageMemoryBarriers = barriers;
    c.vkCmdPipelineBarrier2(command, &dependency);
    for (int i = 0; i < count; ++i) {
      auto region = regions[i];
      if (direct) {
        region.bufferOffset = std::uintptr_t(f.data[i]) - std::uintptr_t(direct->mapped);
        region.bufferRowLength = f.linesize[i] / (stride[i] / region.imageExtent.width);
      }
      c.vkCmdCopyBufferToImage(command, direct ? direct->buffer : staging.buffer, planes[i].image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
  }
};

struct Slot : gfx::SharedImageTarget<Context> {
  VkImageView view = VK_NULL_HANDLE;
  ~Slot() {
    auto& c = *context;
    if (view) c.vkDestroyImageView(c.device, view, nullptr);
  }
  bool create(std::uint32_t width, std::uint32_t height, bool exported, bool sampled) {
    auto& c = *context;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (sampled) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!allocate(width, height, usage, exported)) return false;
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (c.vkCreateImageView(c.device, &view_info, nullptr, &view) != VK_SUCCESS) return false;
    return true;
  }
};

struct Conversion {
  float r[4], g[4], b[4];
  float scale[2], offset[2];
  std::int32_t size[2];
  std::int32_t planar;
};
static_assert(sizeof(Conversion) == 76);
struct MappedConversion {
  float matrix[12];
  std::int32_t width, height, y, u, v, y_pitch, uv_pitch;
};
static_assert(sizeof(MappedConversion) == sizeof(Conversion));

int sample_depth(AVPixelFormat format) {
  switch (format) {
    case AV_PIX_FMT_NV12: case AV_PIX_FMT_NV16:
    case AV_PIX_FMT_YUVJ420P: case AV_PIX_FMT_YUVJ422P: case AV_PIX_FMT_YUVJ444P:
    case AV_PIX_FMT_YUV420P: case AV_PIX_FMT_YUV422P: case AV_PIX_FMT_YUV444P: return 8;
    case AV_PIX_FMT_P010: case AV_PIX_FMT_P210:
    case AV_PIX_FMT_YUV420P10: case AV_PIX_FMT_YUV422P10: case AV_PIX_FMT_YUV444P10: return 10;
    case AV_PIX_FMT_YUV420P12: case AV_PIX_FMT_YUV422P12: case AV_PIX_FMT_YUV444P12: return 12;
    case AV_PIX_FMT_P016: case AV_PIX_FMT_P216:
    case AV_PIX_FMT_YUV420P16: case AV_PIX_FMT_YUV422P16: case AV_PIX_FMT_YUV444P16: return 16;
    default: return 0;
  }
}

// P010 is MSB-aligned. FFmpeg's planar 10/12-bit samples are LSB-aligned.
// Both are sampled as R16_UNORM, with unpacking folded into the matrix.
void coefficients(const AVFrame& f, int depth, bool planar, Conversion* out) {
  double kr = 0.299, kb = 0.114;
  if (f.colorspace == AVCOL_SPC_BT709) kr = 0.2126, kb = 0.0722;
  else if (f.colorspace == AVCOL_SPC_BT2020_NCL || f.colorspace == AVCOL_SPC_BT2020_CL) kr = 0.2627, kb = 0.0593;
  const double kg = 1 - kr - kb;
  const bool full = f.color_range == AVCOL_RANGE_JPEG || f.format == AV_PIX_FMT_YUVJ420P ||
                    f.format == AV_PIX_FMT_YUVJ422P || f.format == AV_PIX_FMT_YUVJ444P;
  const double peak = (1 << depth) - 1;
  const double unpack = depth == 8 ? 1 : 65535.0 / (peak * (planar ? 1 : 1 << (16 - depth)));
  const double step = 1 << (depth - 8);  // e.g. 10-bit limited luma is 64..940
  const double y_offset = full ? 0.0 : 16.0 * step / peak, y_range = full ? 1.0 : 219.0 * step / peak;
  const double c_offset = 128.0 * step / peak, c_range = full ? 1.0 : 224.0 * step / peak;
  auto row = [&](float* v, double cb, double cr) {
    v[0] = float(unpack / y_range);
    v[1] = float(unpack / c_range * cb);
    v[2] = float(unpack / c_range * cr);
    v[3] = float(-y_offset / y_range - (cb + cr) * c_offset / c_range);
  };
  row(out->r, 0, 2 * (1 - kr));
  row(out->g, -2 * kb * (1 - kb) / kg, -2 * kr * (1 - kr) / kg);
  row(out->b, 2 * (1 - kb), 0);
  out->planar = planar;
}
}  // namespace

AVBufferRef* device_reference(Library& library) {
  if (!library.available()) return nullptr;
  auto& a = *library.impl;
  auto& state = device_state();
  std::lock_guard lock(state.mutex);
  const auto host = gfx::host_gpu();
  // A capability probe can run before the XR runtime selects an adapter.
  // Reuse a matching device. If the selection changed, existing decoders
  // own their own references and only new ones switch to the host GPU.
  if (host && state.target != host->device_uuid) {
    state.target = host->device_uuid;
    if (state.device) {
      Uuid previous{};
      identity(vulkan_context(state.device), &previous, nullptr);
      if (previous != *state.target) {
#ifdef _WIN32
        state.standalone.reset();
#endif
        a.av_buffer_unref(&state.cuda);
        state.cuda_attempted = false;
        a.av_buffer_unref(&state.device);
      }
    }
#ifdef VENTURE_VAAPI
    // A pre-XR probe can open the default DRM node even if Vulkan failed.
    // In that case retry node selection when the host adapter becomes known.
    if (!state.device) {
      a.av_buffer_unref(&state.va);
      state.va_attempted = state.va_matched = false;
      state.profiles.clear();
    }
#endif
    state.attempted = state.device != nullptr;
  }
  if (!state.attempted) {
    state.attempted = true;
    // Diagnostic: a device index or name, or "off" for the other backends.
    const char* forced = venture::environment::getenv("VENTURE_MEDIA_VULKAN_DEVICE");
    if (forced && std::string_view(forced) == "off") {
      log::info("media", "Vulkan video disabled by VENTURE_MEDIA_VULKAN_DEVICE=off");
      return nullptr;
    }
    // FFmpeg selects by index or name. Physical device order follows the
    // loader's, so the host GPU is normally the first index tried.
    const int first = host ? host->vulkan_adapter : 0;
    const int count = host && host->vulkan_adapter_count ? host->vulkan_adapter_count : 8;
    for (int attempt = 0; attempt < count && !state.device; ++attempt) {
      const int index = attempt == 0 ? first : attempt == first ? 0 : attempt;
      AVBufferRef* device = nullptr;
      const std::string selection = forced && *forced ? std::string(forced) : std::to_string(index);
      // NVIDIA can expose dozens of compute queues. Creating all of them
      // stalls graphics on the same adapter when a library opens its first
      // preview. Keep one queue per family, including the video engine.
      AVDictionary* options = nullptr;
      if (host && host->vendor_id == 0x10de) a.av_dict_set(&options, "limit_queues", "1", 0);
      auto result = a.av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VULKAN, selection.c_str(), options, 0);
      a.av_dict_free(&options);
      if (result < 0) {
        if (!host || !host->vulkan_adapter_count || (forced && *forced)) break;
        continue;  // An older adapter may not support FFmpeg's Vulkan features.
      }
      Uuid uuid{};
      identity(vulkan_context(device), &uuid, nullptr);
      if ((forced && *forced) || !host || uuid == host->device_uuid) state.device = device;
      else a.av_buffer_unref(&device);
      if (forced && *forced) break;
    }
    if (state.device) {
      VkPhysicalDeviceProperties properties{};
      auto* hw = vulkan_context(state.device);
      if (auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
              hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceProperties")))
        get(hw->phys_dev, &properties);
      log::info("media", "Vulkan video device: {} (host GPU {})", properties.deviceName,
                forced && *forced ? "overridden" : host ? "matched" : "unknown");
    } else {
      log::info("media", "Vulkan video device unavailable");
    }
  }
  return state.device ? a.av_buffer_ref(state.device) : nullptr;
}

std::optional<gfx::HostGpu> presentation_gpu(Library& library, bool shared) {
  auto host = gfx::host_gpu();
#ifdef _WIN32
  // DXGI's default adapter can be different from Vulkan's first device.
  // Avoid a download + cross-adapter upload per frame on a standalone
  // Surface. Keep this local to video, so XR can still select any device.
  if (!host) {
    if (shared) {
      auto* ref = device_reference(library);
      if (!ref) return {};
      library.impl->av_buffer_unref(&ref);
    }
    auto& state = device_state();
    std::lock_guard lock(state.mutex);
    if (!state.device) return {};
    if (!state.standalone) {
      auto* hw = vulkan_context(state.device);
      gfx::HostGpu gpu;
      auto id = identity(hw, &gpu.device_uuid, &gpu.driver_uuid);
      gpu.dxgi_adapter = gfx::dxgi_adapter_index(id);
      gfx::probe_d3d11_images(gpu, id, hw->get_proc_addr, hw->inst, hw->phys_dev);
      if (auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
              hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceProperties"))) {
        VkPhysicalDeviceProperties properties{};
        get(hw->phys_dev, &properties);
        gpu.vendor_id = properties.vendorID;
        gpu.device_id = properties.deviceID;
        gpu.driver_version = properties.driverVersion;
        log::info("media", "Standalone Surface GPU: {} (DXGI adapter {})", properties.deviceName, gpu.dxgi_adapter);
      }
      state.standalone = gpu;
    }
    host = state.standalone;
  }
#else
  (void)library;
  (void)shared;
#endif
  return host;
}

AVBufferRef* cuda_reference(Library& library, bool known_adapter_only) {
#ifndef VENTURE_NVDEC
  (void)library;
  (void)known_adapter_only;
  return nullptr;
#else
  auto& state = device_state();
  if (auto host = gfx::host_gpu()) {
    if (host->vendor_id != 0x10de) return nullptr;
  } else if (known_adapter_only) {
    // Don't create a Vulkan device to find out whether this is an NVIDIA
    // machine when D3D11VA is already a suitable default.
    std::lock_guard lock(state.mutex);
    if (!state.device) return nullptr;
  }
  auto* device = device_reference(library);
  if (!device) return nullptr;
  auto& a = *library.impl;
  std::lock_guard lock(state.mutex);
  const bool current = state.device && state.device->data == device->data;
  a.av_buffer_unref(&device);
  if (!current) return nullptr;
  if (!state.cuda_attempted) {
    state.cuda_attempted = true;
    auto* hw = vulkan_context(state.device);
    VkPhysicalDeviceProperties properties{};
    if (auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceProperties")))
      get(hw->phys_dev, &properties);
    // This also gates headless probes. Don't load a CUDA driver on a
    // different vendor's device, even on a machine with multiple GPUs.
    if (properties.vendorID == 0x10de &&
        a.av_hwdevice_ctx_create_derived(&state.cuda, AV_HWDEVICE_TYPE_CUDA, state.device, 0) < 0)
      log::info("media", "CUDA unavailable on the selected Vulkan device");
  }
  return state.cuda ? a.av_buffer_ref(state.cuda) : nullptr;
#endif
}

AVBufferRef* vaapi_reference(Library& library, std::string_view mime) {
#ifndef VENTURE_VAAPI
  (void)library;
  (void)mime;
  return nullptr;
#else
  if (!library.available()) return nullptr;
  auto& a = *library.impl;
  auto* device = device_reference(library);
  auto& state = device_state();
  std::lock_guard lock(state.mutex);
  const bool current = device ? state.device && state.device->data == device->data : !state.device;
  a.av_buffer_unref(&device);
  if (!current) return nullptr;
  if (!state.va_attempted) {
    state.va_attempted = true;
    auto path = vaapi::render_node(state.device ? vulkan_context(state.device) : nullptr);
    if (a.av_hwdevice_ctx_create(&state.va, AV_HWDEVICE_TYPE_VAAPI,
                                 path.empty() ? nullptr : path.c_str(), nullptr, 0) >= 0) {
      state.va_matched = !path.empty();
      state.profiles = vaapi::decode_profiles(state.va);
      log::info("media", "VA-API decoder profiles={} matched_render_node={}", state.profiles.size(), !path.empty());
    }
  }
  return state.va && vaapi::supports(state.profiles, codec_id(mime)) ? a.av_buffer_ref(state.va) : nullptr;
#endif
}

#ifdef VENTURE_VAAPI
AVBufferRef* vaapi::mapped_device(Library& library, const AVHWDeviceContext* source) {
  auto& state = device_state();
  std::lock_guard lock(state.mutex);
  // Adapter selection can change between a headless probe and XR startup.
  // Existing decoders keep their VA reference and can still use readback.
  if (!state.va_matched || !state.va || !state.device ||
      reinterpret_cast<const AVHWDeviceContext*>(state.va->data) != source) return nullptr;
  return library.impl->av_buffer_ref(state.device);
}
#endif

bool supports_nvdec(AVBufferRef* device, std::string_view mime, unsigned width, unsigned height) {
#ifdef VENTURE_NVDEC
  // A CUDA context alone doesn't imply a video decoder (or even a
  // libnvcuvid installation). Probe the device before advertising a MIME.
  CUVIDDECODECAPS caps{};
  switch (codec_id(mime)) {
    case AV_CODEC_ID_H264: caps.eCodecType = cudaVideoCodec_H264; break;
    case AV_CODEC_ID_HEVC: caps.eCodecType = cudaVideoCodec_HEVC; break;
    case AV_CODEC_ID_VP8: caps.eCodecType = cudaVideoCodec_VP8; break;
    case AV_CODEC_ID_VP9: caps.eCodecType = cudaVideoCodec_VP9; break;
    case AV_CODEC_ID_AV1: caps.eCodecType = cudaVideoCodec_AV1; break;
    case AV_CODEC_ID_MPEG1VIDEO: caps.eCodecType = cudaVideoCodec_MPEG1; break;
    case AV_CODEC_ID_MPEG2VIDEO: caps.eCodecType = cudaVideoCodec_MPEG2; break;
    case AV_CODEC_ID_MPEG4: caps.eCodecType = cudaVideoCodec_MPEG4; break;
    case AV_CODEC_ID_MJPEG: caps.eCodecType = cudaVideoCodec_JPEG; break;
    case AV_CODEC_ID_WMV3:
    case AV_CODEC_ID_VC1: caps.eCodecType = cudaVideoCodec_VC1; break;
    default: return false;
  }
  caps.eChromaFormat = cudaVideoChromaFormat_420;
  auto* context = reinterpret_cast<AVHWDeviceContext*>(device->data);
  auto* hw = static_cast<AVCUDADeviceContext*>(context->hwctx);
  CudaFunctions* cu = nullptr;
  CuvidFunctions* video = nullptr;
  bool supported = false;
  if (cuda_load_functions(&cu, nullptr) >= 0 && cuvid_load_functions(&video, nullptr) >= 0 &&
      video->cuvidGetDecoderCaps && cu->cuCtxPushCurrent(hw->cuda_ctx) == CUDA_SUCCESS) {
    supported = video->cuvidGetDecoderCaps(&caps) == CUDA_SUCCESS && caps.bIsSupported &&
                width <= caps.nMaxWidth && height <= caps.nMaxHeight &&
                std::uint64_t(width) * height <= std::uint64_t(caps.nMaxMBCount) * 256;
    CUcontext previous{};
    cu->cuCtxPopCurrent(&previous);
  }
  cuvid_free_functions(&video);
  cuda_free_functions(&cu);
  return supported;
#else
  (void)device;
  (void)mime;
  (void)width;
  (void)height;
  return false;
#endif
}

bool supports_decode(AVBufferRef* device, std::string_view mime, int width, int height) {
#ifdef VENTURE_LEGACY_FFMPEG_AVC
  // Before 8.1.4 h264_picture.c can free the frame pool before the
  // Vulkan decoder waits on its semaphore during a resolution change.
  if (mime == "video/avc") return false;
#endif
  auto* hw = vulkan_context(device);
  // The loader can return a dispatch function even for a device with no
  // video support. Only query profiles FFmpeg can use on this device.
  auto enabled = [&](std::string_view required) {
    for (int i = 0; i < hw->nb_enabled_dev_extensions; ++i)
      if (required == hw->enabled_dev_extensions[i]) return true;
    return false;
  };
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR>(
      hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceVideoCapabilitiesKHR"));
  if (!query || !enabled(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME)) return false;
  auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      hw->get_proc_addr(hw->inst, "vkGetPhysicalDeviceProperties"));
  VkPhysicalDeviceProperties p{};
  if (!properties) return false;
  properties(hw->phys_dev, &p);
  if (blocked_driver(p.vendorID, p.deviceID, p.driverVersion, mime)) return false;
  // An app may send the sequence header after configure(). Check the common
  // profile(s) first, then let FFmpeg negotiate the actual stream.
  auto fits = [&](VkVideoCodecOperationFlagBitsKHR operation, const void* info, void* result, bool ten) {
    VkVideoProfileInfoKHR profile{VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, info};
    profile.videoCodecOperation = operation;
    profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
    profile.lumaBitDepth = profile.chromaBitDepth = ten ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
                                                       : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    VkVideoDecodeCapabilitiesKHR decode{VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, result};
    VkVideoCapabilitiesKHR caps{VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, &decode};
    return query(hw->phys_dev, &profile, &caps) == VK_SUCCESS &&
           caps.maxCodedExtent.width >= unsigned(width) && caps.maxCodedExtent.height >= unsigned(height) &&
           caps.minCodedExtent.width <= unsigned(width) && caps.minCodedExtent.height <= unsigned(height);
  };
  if (mime == "video/avc" && enabled(VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME)) {
    for (auto id : {STD_VIDEO_H264_PROFILE_IDC_HIGH, STD_VIDEO_H264_PROFILE_IDC_MAIN, STD_VIDEO_H264_PROFILE_IDC_BASELINE}) {
      VkVideoDecodeH264ProfileInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR, nullptr, id,
                                           VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR};
      VkVideoDecodeH264CapabilitiesKHR result{VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR};
      if (fits(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, &info, &result, false)) return true;
    }
  } else if (mime == "video/hevc" && enabled(VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME)) {
    for (bool ten : {false, true}) {
      VkVideoDecodeH265ProfileInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR, nullptr,
                                           ten ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN};
      VkVideoDecodeH265CapabilitiesKHR result{VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR};
      if (fits(VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, &info, &result, ten)) return true;
    }
  } else if (mime == "video/av01" && enabled(VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME)) {
    VkVideoDecodeAV1ProfileInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR, nullptr,
                                        STD_VIDEO_AV1_PROFILE_MAIN};
    VkVideoDecodeAV1CapabilitiesKHR result{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR};
    return fits(VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, &info, &result, false) ||
           fits(VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, &info, &result, true);
  } else if (mime == "video/x-vnd.on2.vp9" && enabled(VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME)) {
    for (bool ten : {false, true}) {
      VkVideoDecodeVP9ProfileInfoKHR info{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR, nullptr,
                                          ten ? STD_VIDEO_VP9_PROFILE_2 : STD_VIDEO_VP9_PROFILE_0};
      VkVideoDecodeVP9CapabilitiesKHR result{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR};
      if (fits(VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, &info, &result, ten)) return true;
    }
  }
  return false;
}

struct Converter::Impl {
  std::shared_ptr<Library> library;
  std::shared_ptr<Context> context;
  bool failed = false;
  DecodeBuffers decoded;
  std::unique_ptr<Upload> upload;
#ifdef VENTURE_VAAPI
  std::unique_ptr<vaapi::Import> va_import;
#endif
  std::unique_ptr<NvdecUpload> cuda;
#ifdef _WIN32
  std::unique_ptr<D3D11Surface> d3d;
  bool no_d3d_import = false;
#endif
  std::uint32_t family = 0;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer command = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
  VkDescriptorSet set = VK_NULL_HANDLE;
  SurfacePool<Slot> ring;
  std::uint32_t ring_width = 0, ring_height = 0;
  bool ring_exported = false;
  VkPipeline pack_pipeline = VK_NULL_HANDLE;
  VkPipeline mapped_pipeline = VK_NULL_HANDLE;
  std::array<std::shared_ptr<MappedBuffer>, 2> readbacks;

  ~Impl() {
    if (!context) return;
    auto& c = *context;
    // convert waits for every successful submission. The fence may be
    // unsignalled if initialization or submission failed.
    if (mapped_pipeline) c.vkDestroyPipeline(c.device, mapped_pipeline, nullptr);
    if (pack_pipeline) c.vkDestroyPipeline(c.device, pack_pipeline, nullptr);
    if (descriptor_pool) c.vkDestroyDescriptorPool(c.device, descriptor_pool, nullptr);
    if (pipeline) c.vkDestroyPipeline(c.device, pipeline, nullptr);
    if (pipeline_layout) c.vkDestroyPipelineLayout(c.device, pipeline_layout, nullptr);
    if (set_layout) c.vkDestroyDescriptorSetLayout(c.device, set_layout, nullptr);
    if (sampler) c.vkDestroySampler(c.device, sampler, nullptr);
    if (fence) c.vkDestroyFence(c.device, fence, nullptr);
    if (pool) c.vkDestroyCommandPool(c.device, pool, nullptr);
    // Handed-out slots keep the context alive until their consumers let go.
  }
  bool initialize(AVBufferRef* device) {
    context = std::make_shared<Context>();
    context->library = library;
    if (!context->load(device)) return false;
    auto& c = *context;
    auto* hw = c.hw;
    int chosen = -1;
    for (int i = 0; i < hw->nb_qf; ++i)
      if (hw->qf[i].flags & VK_QUEUE_COMPUTE_BIT) { chosen = i; break; }
    if (chosen < 0) return false;
    family = std::uint32_t(hw->qf[chosen].idx);
    c.vkGetDeviceQueue(c.device, family, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                      VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    if (c.vkCreateCommandPool(c.device, &pool_info, nullptr, &pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                             VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (c.vkAllocateCommandBuffers(c.device, &command_info, &command) != VK_SUCCESS) return false;
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (c.vkCreateFence(c.device, &fence_info, nullptr, &fence) != VK_SUCCESS) return false;
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (c.vkCreateSampler(c.device, &sampler_info, nullptr, &sampler) != VK_SUCCESS) return false;
    VkDescriptorSetLayoutBinding bindings[5]{
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 5, bindings};
    if (c.vkCreateDescriptorSetLayout(c.device, &set_info, nullptr, &set_layout) != VK_SUCCESS) return false;
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Conversion)};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout, 1, &push};
    if (c.vkCreatePipelineLayout(c.device, &layout_info, nullptr, &pipeline_layout) != VK_SUCCESS) return false;
    VkDescriptorPoolSize sizes[3]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo descriptor_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 3, sizes};
    if (c.vkCreateDescriptorPool(c.device, &descriptor_info, nullptr, &descriptor_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo set_allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptor_pool,
                                             1, &set_layout};
    return c.vkAllocateDescriptorSets(c.device, &set_allocate, &set) == VK_SUCCESS;
  }
  template<std::size_t N>
  bool ensure_pipeline(VkPipeline& output, const std::uint32_t (&code)[N]) {
    if (output) return true;
    auto& c = *context;
    const auto bytes = sizeof(code);
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                         bytes, code};
    VkShaderModule module{};
    if (c.vkCreateShaderModule(c.device, &module_info, nullptr, &module) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                           VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    pipeline_info.layout = pipeline_layout;
    auto created = c.vkCreateComputePipelines(c.device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &output);
    c.vkDestroyShaderModule(c.device, module, nullptr);
    return created == VK_SUCCESS;
  }
  // A free target of this size, waiting briefly for a consumer to let one go.
  std::shared_ptr<Slot> acquire(std::uint32_t width, std::uint32_t height, bool exported) {
    if (ring_width != width || ring_height != height || ring_exported != exported) {
      // Images still held by consumers stay alive through their references.
      ring = {};
      ring_width = width;
      ring_height = height;
      ring_exported = exported;
    }
    return ring.acquire([&]() -> std::shared_ptr<Slot> {
      auto created = std::make_shared<Slot>();
      created->context = context;
      if (created->create(width, height, exported, exported)) return created;
      // Some drivers allow only a transfer from an exportable image.
      if (!exported) return nullptr;
      created = std::make_shared<Slot>();
      created->context = context;
      return created->create(width, height, true, false) ? created : nullptr;
    });
  }
  std::shared_ptr<MappedBuffer> acquire_readback(VkDeviceSize size) {
    for (auto& slot : readbacks) {
      if (slot && slot.use_count() > 1) continue;
      if (!slot || slot->size < size) {
        auto created = std::make_shared<MappedBuffer>();
        created->context = context;
        if (!created->create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return {};
        slot = std::move(created);
      }
      return slot;
    }
    return {};
  }
  bool submit(const VkSubmitInfo2& submit) {
    auto& c = *context;
    if (c.vkResetFences(c.device, 1, &fence) != VK_SUCCESS) return false;
    c.hw->lock_queue(c.hwdev, family, 0);
    auto result = c.vkQueueSubmit2(queue, 1, &submit, fence);
    c.hw->unlock_queue(c.hwdev, family, 0);
    if (result != VK_SUCCESS) {
      failed = true;
      log::warn("media", "Vulkan video conversion submit failed ({})", int(result));
      return false;
    }
    return true;
  }
  void release_cuda_planes(int count, bool initial) {
    // The single converter is serialized and waits for the command's
    // fence before a new CUDA copy. Use GENERAL on both sides of the
    // queue family hand-off, including when sampling the imported planes.
    VkImageMemoryBarrier2 barriers[3]{};
    for (int i = 0; i < count; ++i) {
      auto& b = barriers[i];
      b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
      b.srcStageMask = initial ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      b.srcAccessMask = initial ? 0 : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      b.oldLayout = initial ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
      b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      b.srcQueueFamilyIndex = family;
      b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      b.image = cuda->image(i);
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkDependencyInfo release{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    release.imageMemoryBarrierCount = count;
    release.pImageMemoryBarriers = barriers;
    context->vkCmdPipelineBarrier2(command, &release);
  }
  bool upload_cuda(const AVHWFramesContext& frames, const AVFrame& f, int depth, bool planar, bool half_height) {
    int count = planar ? 3 : 2;
    if (!cuda || !cuda->matches(frames, f)) {
      cuda = std::make_unique<NvdecUpload>();
      if (!cuda->create(*library->impl, context, frames, f, depth, planar, half_height)) return false;
      auto& c = *context;
      VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                     VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      if (c.vkResetCommandBuffer(command, 0) != VK_SUCCESS || c.vkBeginCommandBuffer(command, &begin) != VK_SUCCESS)
        return false;
      release_cuda_planes(count, true);
      if (c.vkEndCommandBuffer(command) != VK_SUCCESS) return false;
      VkCommandBufferSubmitInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, command, 0};
      VkSubmitInfo2 init{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
      init.commandBufferInfoCount = 1;
      init.pCommandBufferInfos = &info;
      if (!submit(init) || c.vkWaitForFences(c.device, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
      log::info("media", "NVDEC to Vulkan {}-bit planes {}x{}", depth, f.width, f.height);
    }
    return cuda->copy(f, count);
  }
  bool convert(AVFrame* f, int width, int height, std::shared_ptr<const gfx::SharedImage>* image,
               std::vector<std::uint8_t>* rgba, std::shared_ptr<const std::byte>* packed);
};

bool Converter::Impl::convert(AVFrame* f, int width, int height, std::shared_ptr<const gfx::SharedImage>* image,
                              std::vector<std::uint8_t>* rgba, std::shared_ptr<const std::byte>* packed) {
  if (failed || !f || width <= 0 || height <= 0 ||
      width > 8192 || height > 8192 || (!packed && (!image == !rgba)))
    return false;
  const auto* source = f;
#ifdef VENTURE_VAAPI
  // A VA picture stores a surface ID in data[3], not an AVVkFrame.
  // Keep the mapping alive through submission and the completion fence.
  struct Unmap {
    Library::Impl& api;
    AVFrame* frame = nullptr;
    ~Unmap() { if (frame) api.av_frame_free(&frame); }
  } va_mapping{*library->impl};
  if (f->format == AV_PIX_FMT_VAAPI) {
    if (!va_import) va_import = std::make_unique<vaapi::Import>(*library);
    va_mapping.frame = va_import->map(f);
    if (!va_mapping.frame) return false;
    f = va_mapping.frame;
  }
#endif
  if (!f->data[0]) return false;
  const bool nvdec = f->format == AV_PIX_FMT_CUDA;
  const bool native = f->format == AV_PIX_FMT_VULKAN;
  const bool d3d11 = f->format == AV_PIX_FMT_D3D11;
  const bool software = !f->hw_frames_ctx;
  if (software && (nvdec || native || d3d11 || (!image && !packed))) return false;
  if (!software && !native && !nvdec && !d3d11) return false;
  auto* frames = software ? nullptr : reinterpret_cast<AVHWFramesContext*>(f->hw_frames_ctx->data);
  auto* vk_frames = native ? static_cast<AVVulkanFramesContext*>(frames->hwctx) : nullptr;
  const auto format = software ? AVPixelFormat(f->format) : frames->sw_format;
  const int depth = sample_depth(format);
  const bool half_height = format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_P010 || format == AV_PIX_FMT_P016;
  const bool planar = !half_height && format != AV_PIX_FMT_NV16 && format != AV_PIX_FMT_P210 && format != AV_PIX_FMT_P216;
  if (!depth || (planar && d3d11)) return false;
  const int image_width = native ? frames->width : f->width, image_height = native ? frames->height : f->height;
  // NVDEC can also supply 4:2:2 and 4:4:4 pictures. The planar inputs
  // supported by the packing shader have full-size, MSB-aligned planes.
  const bool planar444 = format == AV_PIX_FMT_YUV444P || format == AV_PIX_FMT_YUV444P16;
  if (packed && (d3d11 || (planar && !planar444) || width % 2 || height % 2 ||
                 source->crop_top || source->crop_bottom || source->crop_left || source->crop_right ||
                 width > image_width || height > image_height)) return false;
  if (native && (!(vk_frames->usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
                 (source->format == AV_PIX_FMT_VULKAN && !(vk_frames->img_flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT))))
    return false;
  const bool exported = image != nullptr;
  if (d3d11) {
#ifdef _WIN32
    // D3D11's video processor already produces the final RGBA texture.
    // No second Vulkan device, sampler, descriptor sets or compute shader.
    if (!exported || no_d3d_import) return false;
    const bool fresh = !d3d || !d3d->matches(*frames, width, height);
    if (fresh) {
      auto host = presentation_gpu(*library, true);
      d3d = std::make_unique<D3D11Surface>();
      if (!host || !d3d->create(*frames, width, height, *host)) d3d.reset();
    }
    bool busy = false;
    if (d3d && d3d->convert(*frames, *f, image, &busy)) {
      if (fresh) log::info("facts", "D3D11VA video processor to shared RGBA {}x{}", width, height);
      return true;
    }
    if (busy) return false;
    no_d3d_import = true;
    d3d.reset();
    log::info("media", "D3D11VA using staged upload for video conversion");
#endif
    return false;
  }
  DecodeBuffers::Buffer direct;
  if (nvdec || software) {
    if (f->width < 1 || f->height < 1 || f->width > 8192 || f->height > 8192 ||
        (nvdec && (f->width > frames->width || f->height > frames->height))) return false;
    if (!context) {
      auto* device = device_reference(*library);
      const bool ok = device && initialize(device);
      library->impl->av_buffer_unref(&device);
      if (!ok) { failed = true; return false; }
    }
    if (software) {
      if (!upload || !upload->matches(*f)) {
        upload = std::make_unique<Upload>();
        if (!upload->create(context, *f, depth, planar)) {
          upload.reset();
          failed = true;
          log::info("media", "Vulkan staging unavailable for pixel format {}", int(format));
          return false;
        }
        log::info("media", "Vulkan upload of {}-bit software video {}x{}", depth, f->width, f->height);
      }
      direct = decoded.find(*f);
      if (direct && !upload->accepts(*f, *direct)) direct.reset();
      if (!direct && !upload->copy(*f)) {
        upload.reset();
        return false;
      }
    } else if (!upload_cuda(*frames, *f, depth, planar, half_height)) {
      cuda.reset();
      failed = true;
      log::warn("media", "NVDEC interop unavailable, downloading video");
      return false;
    }
  } else if (!context) {
    if (!initialize(frames->device_ref)) {
      failed = true;
      log::warn("media", "Vulkan video conversion unavailable; downloading pictures");
      return false;
    }
  } else if (context->hwdev != frames->device_ctx) {
    return false;
  }
  auto& c = *context;
  if (exported && !c.exportable) return false;
  // Four pixels per word, two rows per block. Every Vulkan 1.3 driver
  // supports storage buffer ranges of at least 128 MiB. Only decode
  // buffers from get_buffer2 have the required usage and coherent memory.
  const bool mapped = direct && (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P) &&
      width % 8 == 0 && height % 2 == 0 &&
      direct->size <= (128ULL << 20) && !packed && width == f->width && height == f->height &&
      !f->crop_top && !f->crop_bottom && !f->crop_left && !f->crop_right &&
      f->linesize[1] == f->linesize[2] && !((f->linesize[0] | f->linesize[1]) & 3) &&
      ensure_pipeline(mapped_pipeline, mapped420::decode_shader);
  if (software && !mapped && !upload->allocate_planes()) {
    upload.reset();
    failed = true;
    return false;
  }
  if (!mapped && !(packed ? ensure_pipeline(pack_pipeline, nv12::decode_shader) :
                             ensure_pipeline(pipeline, decode_shader))) return false;
  std::shared_ptr<Slot> slot;
  if (!packed) {
    slot = acquire(std::uint32_t(width), std::uint32_t(height), exported);
    if (!slot) return false;
  }
  // The last UV pair may occupy only the low half of a shader word.
  // MediaCodec exposes exactly 3/2 bytes per pixel in the borrowed view.
  const auto bytes = (VkDeviceSize(width) * height * (packed ? 3 : 8) / 2 + 3) & ~VkDeviceSize(3);
  auto readback = exported ? nullptr : acquire_readback(bytes);
  if (!exported && !readback) return false;

  auto* frame = native ? reinterpret_cast<AVVkFrame*>(f->data[0]) : nullptr;
  const bool multiplane = frame && frame->img[1] == VK_NULL_HANDLE;
  const int plane_count = mapped ? 0 : planar ? 3 : 2;
  auto plane_image = [&](int plane) {
    if (software) return upload->planes[plane].image;
    if (nvdec) return cuda->image(plane);
    return frame->img[multiplane ? 0 : plane];
  };
  const auto single = depth > 8 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
  const auto pair = depth > 8 ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM;
  VkImageView planes[3]{};
  struct Views {
    Context& c;
    VkImageView* views;
    ~Views() { for (int i = 0; i < 3; ++i) if (views[i]) c.vkDestroyImageView(c.device, views[i], nullptr); }
  } views{c, planes};
  for (int plane = 0; plane < plane_count; ++plane) {
    VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &usage};
    info.image = plane_image(plane);
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = (!planar && plane == 1) ? pair : single;
    info.subresourceRange = {multiplane ? VkImageAspectFlags(VK_IMAGE_ASPECT_PLANE_0_BIT << plane)
                                        : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                             0, 1, 0, 1};
    if (c.vkCreateImageView(c.device, &info, nullptr, &planes[plane]) != VK_SUCCESS) return false;
  }
  const auto sampling_layout = nvdec ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VkDescriptorImageInfo descriptors[4]{{sampler, planes[0], sampling_layout},
                                       {sampler, planes[1], sampling_layout},
                                       {VK_NULL_HANDLE, slot ? slot->view : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL},
                                       {sampler, planes[planar ? 2 : 1], sampling_layout}};
  VkWriteDescriptorSet writes[4]{};
  for (std::uint32_t i = 0; i < 4; ++i) {
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, i, 0, 1,
                 i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                 &descriptors[i], nullptr, nullptr};
  }
  VkDescriptorBufferInfo buffer{};
  if (packed) {
    buffer = {readback->buffer, 0, bytes};
    writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 4, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer, nullptr};
  }
  if (mapped) {
    // Only the target image and the planar input at binding 4 are used.
    buffer = {direct->buffer, 0, direct->size};
    writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 4, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer, nullptr};
    c.vkUpdateDescriptorSets(c.device, 2, writes + 2, 0, nullptr);
  } else c.vkUpdateDescriptorSets(c.device, 4, writes, 0, nullptr);

  if (c.vkResetCommandBuffer(command, 0) != VK_SUCCESS) return false;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                 VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  if (c.vkBeginCommandBuffer(command, &begin) != VK_SUCCESS) return false;

  if (software && !mapped) upload->record(command, *f, direct.get());
  const int images = multiplane ? 1 : plane_count;
  if (vk_frames) vk_frames->lock_frame(frames, frame);
  struct FrameLock {
    AVVulkanFramesContext* vk_frames;
    AVHWFramesContext* frames;
    AVVkFrame* frame;
    ~FrameLock() { if (vk_frames) vk_frames->unlock_frame(frames, frame); }
  } frame_lock{vk_frames, frames, frame};
  VkImageMemoryBarrier2 barriers[4]{};
  for (int i = 0; i < images; ++i) {
    auto& b = barriers[i];
    b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = nvdec ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = nvdec ? 0 : VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = native ? frame->layout[i] :
                  nvdec ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = sampling_layout;
    b.srcQueueFamilyIndex = native ? frame->queue_family[i] :
                            nvdec ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = b.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED ? VK_QUEUE_FAMILY_IGNORED : family;
    b.image = plane_image(i);
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  }
  if (slot) {
    auto& target = barriers[images];
    target = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    target.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    target.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    target.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    target.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;  // every pixel is rewritten
    target.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    target.srcQueueFamilyIndex = target.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    target.image = slot->image;
    target.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  }
  VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = std::uint32_t(images + (slot ? 1 : 0));
  dependency.pImageMemoryBarriers = barriers;
  c.vkCmdPipelineBarrier2(command, &dependency);
  c.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, mapped ? mapped_pipeline : packed ? pack_pipeline : pipeline);
  c.vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0, nullptr);
  if (packed) {
    const std::int32_t params[] = {width, height, depth > 8, planar ? 2 : half_height ? 0 : 1,
                                   source->color_range == AVCOL_RANGE_JPEG};
    c.vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
    c.vkCmdDispatch(command, (std::uint32_t(width) + 63) / 64, (std::uint32_t(height) + 15) / 16, 1);
  } else {
    Conversion push{};
    coefficients(*source, depth, planar, &push);
    push.offset[0] = float(double(source->crop_left) / image_width);
    push.offset[1] = float(double(source->crop_top) / image_height);
    push.scale[0] = float((source->width - double(source->crop_left) - double(source->crop_right)) / image_width);
    push.scale[1] = float((source->height - double(source->crop_top) - double(source->crop_bottom)) / image_height);
    push.size[0] = width;
    push.size[1] = height;
    if (mapped) {
      auto offset = [&](int i) { return int((std::uintptr_t(f->data[i]) - std::uintptr_t(direct->mapped)) / 4); };
      MappedConversion m{{}, width, height, offset(0), offset(1), offset(2), f->linesize[0]/4, f->linesize[1]/4};
      std::memcpy(m.matrix, &push, sizeof(m.matrix));
      c.vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(m), &m);
      c.vkCmdDispatch(command, (std::uint32_t(width) + 63) / 64, (std::uint32_t(height) + 15) / 16, 1);
    } else {
      c.vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
      c.vkCmdDispatch(command, (std::uint32_t(width) + 15) / 16, (std::uint32_t(height) + 15) / 16, 1);
    }

    VkImageMemoryBarrier2 done{};
    done = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    done.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    done.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    done.image = slot->image;
    done.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (exported) {
      // Hand the image to the consumer's device, which acquires it from EXTERNAL.
      done.oldLayout = done.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      done.srcQueueFamilyIndex = family;
      done.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    } else {
      done.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      done.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
      done.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
      done.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      done.srcQueueFamilyIndex = done.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    }
    VkDependencyInfo finish{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    finish.imageMemoryBarrierCount = 1;
    finish.pImageMemoryBarriers = &done;
    c.vkCmdPipelineBarrier2(command, &finish);
    if (!exported) {
      VkBufferImageCopy copy{};
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copy.imageExtent = {std::uint32_t(width), std::uint32_t(height), 1};
      c.vkCmdCopyImageToBuffer(command, slot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->buffer, 1, &copy);
    }
  }
  if (readback) {
    VkBufferMemoryBarrier2 host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    host.srcStageMask = packed ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = packed ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = readback->buffer;
    host.size = VK_WHOLE_SIZE;
    VkDependencyInfo to_host{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    to_host.bufferMemoryBarrierCount = 1;
    to_host.pBufferMemoryBarriers = &host;
    c.vkCmdPipelineBarrier2(command, &to_host);
  }
  if (nvdec) release_cuda_planes(images, false);
  if (c.vkEndCommandBuffer(command) != VK_SUCCESS) return false;

  // Wait for the decode that produced the picture and signal the next value,
  // as every user of an AVVkFrame must.
  VkSemaphoreSubmitInfo waits[3]{}, signals[3]{};
  const int timelines = native ? images : 0;
  for (int i = 0; i < timelines; ++i) {
    waits[i] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, frame->sem[i], frame->sem_value[i],
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    signals[i] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, frame->sem[i], frame->sem_value[i] + 1,
                  VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
  }
  VkCommandBufferSubmitInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, command, 0};
  VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  submit.waitSemaphoreInfoCount = std::uint32_t(timelines);
  submit.pWaitSemaphoreInfos = waits;
  submit.commandBufferInfoCount = 1;
  submit.pCommandBufferInfos = &command_info;
  submit.signalSemaphoreInfoCount = std::uint32_t(timelines);
  submit.pSignalSemaphoreInfos = signals;
  if (!this->submit(submit)) return false;
  for (int i = 0; i < timelines; ++i) {
    frame->layout[i] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    frame->access[i] = VkAccessFlagBits(VK_ACCESS_SHADER_READ_BIT);
    ++frame->sem_value[i];
    if (frame->queue_family[i] != VK_QUEUE_FAMILY_IGNORED) frame->queue_family[i] = family;
  }
  // The frame state now describes the submitted work. Future users
  // wait on its timeline, so the CPU need not hold FFmpeg's frame lock
  // while waiting for the GPU or copying the readback.
  if (vk_frames) vk_frames->unlock_frame(frames, frame);
  frame_lock.vk_frames = nullptr;
  if (c.vkWaitForFences(c.device, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
    failed = true;
    return false;
  }
  if (readback) {
    if (!readback->visible()) return false;
    if (packed) {
      *packed = {readback, static_cast<const std::byte*>(readback->mapped)};
    } else {
      rgba->resize(std::size_t(bytes));
      gfx::copy_mapped_readback(rgba->data(), readback->mapped, rgba->size(), readback->host_cached);
    }
    return true;
  }
  // The consumer's reference keeps the target out of the ring until released.
  *image = std::shared_ptr<const gfx::SharedImage>(slot, &slot->shared);
  return true;
}

Converter::Converter(std::shared_ptr<Library> library) : impl(std::make_unique<Impl>()) {
  impl->library = std::move(library);
}
Converter::~Converter() = default;
void Converter::enable_upload_buffers(AVCodecContext* codec, AVBufferRef* device) {
  // The pool replaces FFmpeg's normal frame allocations. Allow for
  // reference pictures plus frame threading (96 MiB each for 8K Main10),
  // but limit the portion of available memory held in GPU mappings.
  platform::MemoryHeadroom memory;
  if (platform::memory_headroom(memory))
    impl->decoded.budget = std::min<std::uint64_t>(memory.available / 6, 2ULL << 30);
  if (!impl->initialize(device)) {
    impl->failed = true;
    return;
  }
  impl->decoded.context = impl->context;
  codec->opaque = &impl->decoded;
  codec->get_buffer2 = &DecodeBuffers::get_buffer;
}
bool Converter::convert(AVFrame* picture, int width, int height, std::shared_ptr<const gfx::SharedImage>* image,
                        std::vector<std::uint8_t>* rgba) {
  return impl->convert(picture, width, height, image, rgba, nullptr);
}
bool Converter::pack_nv12(AVFrame* picture, std::shared_ptr<const std::byte>& packed) {
  return impl->convert(picture, picture->width, picture->height, nullptr, nullptr, &packed);
}
}  // namespace venture::media::vulkan_video
