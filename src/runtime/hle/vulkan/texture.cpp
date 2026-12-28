#include "texture.h"
#include "texture_companions.h"
#include "texture_memory.h"
#include "core/stall_watch.h"
#include "core/thread_lifetime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstring>
#include <deque>
#include <optional>
#include <functional>
#include <future>
#include <cstdlib>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <tuple>
#include <thread>
#include <unordered_map>
#include <format>
#include <stdexcept>
#include <vector>

#include "chain.h"
#include "full_rate_image.h"
#include "common/environment.h"
#include "common/log.h"
#include "core/alloc_failure.h"
#include "gfx/anisotropy.h"
#include "gfx/gpu_device.h"
#include "gfx/pipeline_trace.h"
#include "gfx/queue_sync.h"
#include "gfx/texture_decode.h"
#include "gfx/vulkan_enumerate.h"
#include "gfx/vulkan_memory.h"
#include "command_pool_reset.h"
#include "internal.h"
#include "external.h"
#include "timing.h"
#include "platform/thread_priority.h"
#include "core/memory_pressure.h"

namespace venture::vulkan {
std::optional<bool> texture_push_override() {
  static const auto setting = []() -> std::optional<bool> {
    if (const auto* value = environment::getenv("VENTURE_TEXTURE_PUSH_DESCRIPTORS")) return std::strcmp(value, "0") != 0;
    return {};
  }();
  return setting;
}
namespace {
#include "texture_decode.inc"
namespace etc2_decode {
#include "etc2_decode.inc"
}
namespace float_array {
#include "texture_decode_float_array.inc"
}
namespace srgb_array {
#include "texture_decode_srgb_array.inc"
}
namespace float_volume {
#include "texture_decode_float_volume.inc"
}
namespace srgb_volume {
#include "texture_decode_srgb_volume.inc"
}
namespace unorm_array {
#include "texture_decode_unorm_array.inc"
}
namespace unorm_volume {
#include "texture_decode_unorm_volume.inc"
}
namespace depth {
#include "texture_depth.inc"
}
namespace bc7 {
#include "texture_bc7.inc"
}
namespace astc_address {
#include "texture_decode_address.inc"
}
namespace etc2_address {
#include "etc2_decode_address.inc"
}
namespace bc7_address {
#include "texture_bc7_address.inc"
}
namespace group32::astc {
#include "texture_decode_32.inc"
}
namespace group32::astc_address {
#include "texture_decode_address_32.inc"
}
namespace group32::etc2 {
#include "etc2_decode_32.inc"
}
namespace group32::etc2_address {
#include "etc2_decode_address_32.inc"
}
namespace group32::bc7 {
#include "texture_bc7_32.inc"
}
namespace group32::bc7_address {
#include "texture_bc7_address_32.inc"
}
template <class F>
F required_device_proc(PFN_vkVoidFunction function, const char* name) {
  if (!function) throw std::runtime_error(std::string("missing Vulkan device command ") + name);
  return reinterpret_cast<F>(function);
}
template <class F>
F vk(VkDevice device, const char* name) {
  return required_device_proc<F>(raw_device_proc(device, name), name);
}
template <class F, ProcedureName Name>
F vk(VkDevice device) {
  return required_device_proc<F>(FixedDeviceProcedure::get<Name>(device), Name.value);
}
template <class F, ProcedureName Name>
F next_cmd(VkCommandBuffer cmd) {
  if (auto f = cached_layer_proc<Layer::texture, Name>()) return reinterpret_cast<F>(f);
  return vk<F, Name>(command_device(cmd));
}
template <class F, ProcedureName Name>
F next_dev(VkDevice device) {
  if (auto f = cached_layer_proc<Layer::texture, Name>()) return reinterpret_cast<F>(f);
  return vk<F, Name>(device);
}
template <class F>
F phys(VkPhysicalDevice physical, const char* name) {
  return reinterpret_cast<F>(raw_physical_proc(physical, name));
}
struct TextureFailure : LayerFailure {
  explicit TextureFailure(VkResult result)
      : LayerFailure(result, "Vulkan texture operation failed: " + std::to_string(result)) {}
};
// One skipped texture operation, said once per second at most: the texture
// keeps its earlier contents (blank when it had none) and the game goes on.
void skipped_texture(std::string_view what, VkResult result) {
  static std::atomic<std::int64_t> next{0};
  static std::atomic<std::uint64_t> skipped{0};
  ++skipped;
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  auto due = next.load(std::memory_order_relaxed);
  if (now < due || !next.compare_exchange_strong(due, now + 1, std::memory_order_relaxed)) return;
  log::warn("vulkan", "Out of memory ({}): skipped {}; {} texture operations skipped so far, the game continues",
            int(result), what, skipped.load());
}
void checked(VkResult result) {
  if (result != VK_SUCCESS) throw TextureFailure(result);
}
std::uint32_t ceil_div(std::uint32_t a, std::uint32_t b) { return a / b + (a % b != 0); }
std::atomic<bool> emulation_forced{false};
bool astc_hdr(VkFormat format) {
  return format >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && format <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK;
}
bool astc(VkFormat format) {
  return (format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) || astc_hdr(format);
}
// Vulkan "Lifetime of Retrieved Results" makes raw format features invariant
// for the same physical device and parameters. Keep the three query shapes
// separate. No pNext pointers, guest overrides or emulation settings survive.
struct NativeFormats {
  struct Key {
    VkPhysicalDevice physical{};
    PFN_vkGetInstanceProcAddr loader{};
    std::uint64_t generation{};
    bool operator==(const Key&) const = default;
  } key;
  static constexpr std::size_t core = VK_FORMAT_ASTC_12x12_SRGB_BLOCK + 1;
  static constexpr std::size_t count =
      core + (VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK - VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK + 1);
  template <class T> struct Table {
    std::array<T, count> values;
    std::bitset<count> valid;
  };
  struct Wide {
    VkFormatProperties base;
    VkFormatFeatureFlags2 linear, optimal, buffer;
  };
  Table<VkFormatProperties> legacy, plain;
  Table<Wide> wide;
  std::uint32_t version = 0;
  struct Limits {
    std::uint32_t api_version;
    std::uint32_t storage_range;
  };
  std::optional<Limits> limits;
  std::optional<VkPhysicalDeviceFeatures> features;
  std::optional<bool> hdr_extension;
  bool all_sampled = false;

  template <class T, class Query>
  T read(Table<T>& table, VkFormat f, Query query) {
    auto index = static_cast<std::size_t>(f);
    if (astc_hdr(f))
      index = core + (f - VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK);
    else if (index >= core)
      return query();
    if (table.valid[index]) return table.values[index];
    const auto before = key;
    auto value = query();
    // A driver callback can recursively query another device on this thread.
    if (key == before) {
      table.values[index] = value;
      table.valid.set(index);
    }
    return value;
  }

  static std::optional<Limits> read_limits(VkPhysicalDevice p, NativeFormats* cache) {
    if (cache && cache->limits) return cache->limits;
    const auto before = cache ? cache->key : Key{};
    auto query = phys<PFN_vkGetPhysicalDeviceProperties>(p, "vkGetPhysicalDeviceProperties");
    if (!query) return {};
    VkPhysicalDeviceProperties properties{};
    query(p, &properties);
    Limits result{properties.apiVersion, properties.limits.maxStorageBufferRange};
    if (cache && cache->key == before) cache->limits = result;
    return result;
  }
  static bool core_1_3(VkPhysicalDevice p, NativeFormats* cache) {
    const auto version = cache ? cache->version : physical_instance_version(p);
    if (version < VK_API_VERSION_1_3) return false;
    const auto before = cache ? cache->key : Key{};
    const auto result = read_limits(p, cache);
    return (!cache || cache->key == before) && result && result->api_version >= VK_API_VERSION_1_3;
  }
};

NativeFormats* native_formats(VkPhysicalDevice physical) {
  NativeFormats* formats;
  try {
    formats = &thread_lifetime::local<NativeFormats, struct ThreadNativeFormats>();
  } catch (const std::bad_alloc&) {
    return nullptr;  // Optional storage must not turn a query into an allocation failure.
  }
  const NativeFormats::Key key{physical, gfx::gpu_device().get_instance_proc_addr,
                               layer_procedure_generation.load(std::memory_order_acquire)};
  if (formats->key != key) {
    formats->key = key;
    formats->version = physical_query_version(physical);
    formats->legacy.valid.reset();
    formats->plain.valid.reset();
    formats->wide.valid.reset();
    formats->limits.reset();
    formats->features.reset();
    formats->hdr_extension.reset();
    formats->all_sampled = false;
  }
  return formats->version ? formats : nullptr;
}
// Before Vulkan 1.3 even a format-properties query needs the host's
// ASTC HDR extension. The guest can still use our FP16 backing without it.
bool can_query_astc_hdr(VkPhysicalDevice p, NativeFormats*& formats) {
  if (formats && formats->hdr_extension) return *formats->hdr_extension;
  const auto before = formats ? formats->key : NativeFormats::Key{};
  if (NativeFormats::core_1_3(p, formats)) return true;
  auto enumerate = phys<PFN_vkEnumerateDeviceExtensionProperties>(p, "vkEnumerateDeviceExtensionProperties");
  if (!enumerate) return false;
  std::vector<VkExtensionProperties> extensions;
  auto result = gfx::enumerate_vulkan(extensions, [&](auto n, auto out) { return enumerate(p, nullptr, n, out); });
  const bool supported = std::ranges::any_of(extensions, [](const auto& e) {
    return std::string_view(e.extensionName) == VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME;
  });
  // A host callback may have switched the thread's cache to another device.
  if (formats && formats->key != before) formats = nullptr;
  if (result == VK_SUCCESS && formats) formats->hdr_extension = supported;
  return supported;
}
VkFormatProperties native_format_properties(VkPhysicalDevice p, VkFormat f) {
  auto* formats = native_formats(p);
  if (astc_hdr(f) && !can_query_astc_hdr(p, formats)) return {};
  auto query = [&] {
    VkFormatProperties properties{};
    phys<PFN_vkGetPhysicalDeviceFormatProperties>(p, "vkGetPhysicalDeviceFormatProperties")(p, f, &properties);
    return properties;
  };
  if (formats) return formats->read(formats->legacy, f, query);
  return query();
}
void native_format_properties2(VkPhysicalDevice p, VkFormat f, VkFormatProperties2* out) {
  auto query = [&] {
    phys<PFN_vkGetPhysicalDeviceFormatProperties2>(p, "vkGetPhysicalDeviceFormatProperties2")(p, f, out);
  };
  auto* formats = native_formats(p);
  if (astc_hdr(f) && !can_query_astc_hdr(p, formats)) {
    out->formatProperties = {};
    return;
  }
  if (!formats) return query();
  if (!out->pNext) {
    out->formatProperties = formats->read(formats->plain, f, [&] {
      query();
      return out->formatProperties;
    });
    return;
  }
  auto* next = static_cast<VkBaseOutStructure*>(out->pNext);
  // Extension arrays can be in/out. Only store an isolated core flags2 result
  // when both the instance and physical device support that structure.
  if (next->sType != VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 || next->pNext || !NativeFormats::core_1_3(p, formats))
    return query();
  auto& wide = *reinterpret_cast<VkFormatProperties3*>(next);
  auto result = formats->read(formats->wide, f, [&] {
    query();
    return NativeFormats::Wide{out->formatProperties, wide.linearTilingFeatures, wide.optimalTilingFeatures,
                               wide.bufferFeatures};
  });
  out->formatProperties = result.base;
  wide.linearTilingFeatures = result.linear;
  wide.optimalTilingFeatures = result.optimal;
  wide.bufferFeatures = result.buffer;
}
// A compressed format the host samples with optimal tiling passes through: the
// guest's images, views, copies and uploads reach the host unchanged, with no
// decode or BC7 store (emulated_image covers the images the host refuses).
// Other formats the decoder serves are decoded.
bool emulated(VkPhysicalDevice physical, VkFormat format, const VkFormatProperties* known = nullptr) {
  if (!texture_format(format)) return false;
  if (emulation_forced.load(std::memory_order_relaxed)) return true;
  if (astc(format) && !gfx::native_astc_allowed()) return true;
  if (known) return !(known->optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
  return !(native_format_properties(physical, format).optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
}
// VUID-VkImageCreateInfo-samples-02258: samples must be one of the counts that
// vkGetPhysicalDeviceImageFormatProperties reports for the image's parameters.
// Engines tuned for Adreno request 2x unconditionally; SwiftShader supports only
// 1x and 4x, accepts the image, and its draws then divide by a zero sample count
// on a host worker thread. Detected invalid usage fails with VALIDATION_FAILED.
bool supported_sample_count(VkPhysicalDevice physical, const VkImageCreateInfo& info) {
  if (info.samples == VK_SAMPLE_COUNT_1_BIT ||
      (info.tiling != VK_IMAGE_TILING_OPTIMAL && info.tiling != VK_IMAGE_TILING_LINEAR))
    return true;
  auto query = phys<PFN_vkGetPhysicalDeviceImageFormatProperties>(physical, "vkGetPhysicalDeviceImageFormatProperties");
  VkImageFormatProperties properties{};
  // Other unsupported parameters remain the host's to report.
  if (!query || query(physical, info.format, info.imageType, info.tiling, info.usage, info.flags, &properties) !=
                    VK_SUCCESS)
    return true;
  if (properties.sampleCounts & info.samples) return true;
  log::error("vulkan", "vkCreateImage: {} samples unsupported for format {} usage {:#x} (supported {:#x})",
             unsigned(info.samples), int(info.format), info.usage, properties.sampleCounts);
  return false;
}

struct Buffer {
  VkDevice device{};
  VkBuffer buffer{};
  VkDeviceAddress address{};
  // A range of a pooled block (texture_memory.h), shared with other private buffers.
  VkDeviceMemory memory{};
  VkDeviceSize offset{};
  VkDeviceSize size{};
  VkDeviceSize allocation_size{};
  VkMemoryPropertyFlags properties{};
  void* mapped{};
  std::shared_ptr<void> allocation;
  // Forced guest exit can leave these owners alive until static destruction,
  // after the HLE dispatch registry is gone. Resolve cleanup while the device
  // is registered; normal vkDestroyDevice releases all texture owners first.
  PFN_vkDestroyBuffer destroy_buffer{};
  ~Buffer() {
    if (buffer) destroy_buffer(device, buffer, nullptr);
    allocation.reset();
  }
};
// Memory for the layer's private texture resources: the lowest-index allowed
// DEVICE_LOCAL type, preferring one the host cannot map (on discrete GPUs a
// host-visible device-local type is the small BAR window), else the lowest
// allowed type. Types that need features the layer never enables are skipped.
VkResult allocate(VkDevice device, const VkMemoryRequirements& req, VkDeviceMemory* out) {
  VkPhysicalDeviceMemoryProperties memory{};
  auto physical = device_physical(device);
  phys<PFN_vkGetPhysicalDeviceMemoryProperties>(physical, "vkGetPhysicalDeviceMemoryProperties")(physical,
                                                                                                 &memory);
  const auto type = gfx::gpu_only_memory_type(memory, req.memoryTypeBits);
  if (type == memory.memoryTypeCount) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = type;
  const auto allocate_memory = vk<PFN_vkAllocateMemory>(device, "vkAllocateMemory");
  // A refused allocation is retried once after Venture's spare memory is given
  // back, then in system memory (VRAM full: an 8 GB card in a large level).
  const auto attempt = [&] {
    auto result = allocate_memory(device, &ai, nullptr, out);
    if (out_of_memory_result(result)) {
      alloc_failure::relieve();
      result = allocate_memory(device, &ai, nullptr, out);
    }
    if (result == VK_SUCCESS) note_device_memory(1);
    else if (out_of_memory_result(result))
      report_gpu_memory_failure(device, "texture companion memory", ai.allocationSize, ai.memoryTypeIndex);
    return result;
  };
  auto result = attempt();
  if (!out_of_memory_result(result)) return result;
  const auto spill = gfx::spill_memory_type(memory, req.memoryTypeBits);
  if (spill == memory.memoryTypeCount || spill == type) return result;
  ai.memoryTypeIndex = spill;
  result = attempt();
  static std::atomic<bool> reported{false};
  if (result == VK_SUCCESS && !reported.exchange(true))
    log::warn("vulkan", "GPU memory is full; decoded textures now also use system memory (slower)");
  return result;
}
// Maintenance4 and the live shadow must request identical buffer usage.
VkBufferCreateInfo texture_buffer_info(VkDeviceSize size, const VkImageCreateInfo* image_info, bool addresses) {
  VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  ci.size = size;
  ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
             VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (addresses) ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  if (image_info && image_info->sharingMode == VK_SHARING_MODE_CONCURRENT) {
    ci.sharingMode = image_info->sharingMode;
    ci.queueFamilyIndexCount = image_info->queueFamilyIndexCount;
    ci.pQueueFamilyIndices = image_info->pQueueFamilyIndices;
  }
  return ci;
}
VkResult make_buffer(VkDevice device, VkDeviceSize size, const VkImageCreateInfo* image_info,
                     std::shared_ptr<Buffer>& out, bool cpu_written = false, bool require_cached = false, bool mapped = false) {
  auto b = std::make_shared<Buffer>();
  b->device = device;
  b->size = size;
  b->destroy_buffer = vk<PFN_vkDestroyBuffer>(device, "vkDestroyBuffer");
  const auto get_address = texture_buffer_address(device);
  const auto ci = texture_buffer_info(size, image_info, get_address != nullptr);
  if (auto r = vk<PFN_vkCreateBuffer>(device, "vkCreateBuffer")(device, &ci, nullptr, &b->buffer); r != VK_SUCCESS) {
    if (out_of_memory_result(r)) report_gpu_memory_failure(device, "texture buffer object", size, ~0u);
    return r;
  }
  VkMemoryRequirements req{};
  vk<PFN_vkGetBufferMemoryRequirements>(device, "vkGetBufferMemoryRequirements")(device, b->buffer, &req);
  b->allocation_size = req.size;
  // The host can pack private buffers on four-byte boundaries. An eight-byte
  // EAC tail would then push subsequent 16-byte sources off the address path.
  const auto alignment = get_address && image_info ? texture_format(image_info->format).block_bytes : 0u;
  const auto place = [&](std::uint32_t type, bool map) {
    PrivateBufferMemory placed;
    const auto result = bind_private_buffer(device, b->buffer, type, map, alignment, placed);
    if (result != VK_SUCCESS) return result;
    b->memory = placed.memory;
    b->offset = placed.offset;
    b->mapped = placed.mapped;
    b->allocation = std::move(placed.allocation);
    if (get_address) {
      VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
      address.buffer = b->buffer;
      b->address = get_address(device, &address);
    }
    return VK_SUCCESS;
  };
  if (cpu_written) {
    VkPhysicalDeviceMemoryProperties properties{};
    phys<PFN_vkGetPhysicalDeviceMemoryProperties>(device_physical(device), "vkGetPhysicalDeviceMemoryProperties")(
        device_physical(device), &properties);
    std::uint32_t tried = 0;
    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    for (auto wanted : std::array<VkMemoryPropertyFlags, 3>{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                           VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)}) {
      if (!mapped && !(wanted & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) continue;
      if (require_cached && wanted != (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) continue;
      for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if (!(req.memoryTypeBits & (1u << i)) || (tried & (1u << i)) ||
            (flags & (VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_PROTECTED_BIT |
                      VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) || (flags & wanted) != wanted) continue;
        tried |= 1u << i;
        result = place(i, mapped);
        if (result == VK_ERROR_DEVICE_LOST) return result;
        if (result != VK_SUCCESS) continue;
        b->properties = flags;
        break;
      }
      if (result == VK_SUCCESS) break;
    }
    if (result != VK_SUCCESS) return result;
  } else {
    VkPhysicalDeviceMemoryProperties memory{};
    const auto physical = device_physical(device);
    phys<PFN_vkGetPhysicalDeviceMemoryProperties>(physical, "vkGetPhysicalDeviceMemoryProperties")(physical, &memory);
    // As allocate(): GPU-only memory, then system memory once VRAM is full.
    const auto type = gfx::gpu_only_memory_type(memory, req.memoryTypeBits);
    if (type == memory.memoryTypeCount) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto result = place(type, false);
    const auto spill = gfx::spill_memory_type(memory, req.memoryTypeBits);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && spill != memory.memoryTypeCount && spill != type) {
      result = place(spill, false);
      static std::atomic<bool> reported{false};
      if (result == VK_SUCCESS && !reported.exchange(true))
        log::warn("vulkan", "GPU memory is full; decoded textures now also use system memory (slower)");
    }
    if (result != VK_SUCCESS) return result;
  }
  out = std::move(b);
  return VK_SUCCESS;
}
// Scratch for commands that cannot return an error.
std::shared_ptr<Buffer> buffer(VkDevice device, VkDeviceSize size) {
  std::shared_ptr<Buffer> b;
  checked(make_buffer(device, size, nullptr, b));
  return b;
}
// Scratch a command can do without: empty, and the operation skipped, out of memory.
std::shared_ptr<Buffer> optional_buffer(VkDevice device, VkDeviceSize size, std::string_view what) {
  std::shared_ptr<Buffer> b;
  const auto result = make_buffer(device, size, nullptr, b);
  if (out_of_memory_result(result)) {
    skipped_texture(what, result);
    return {};
  }
  checked(result);
  return b;
}
// Both decoders read the first five words. BC7 reuses width and height.
// Packing the ASTC block dimensions lets both dynamic buffer descriptors
// and all seven words fit in the 16 compute user registers on RDNA.
struct DecodePush {
  std::uint32_t width, height, format, row_blocks, source_word, footprint, output_mode_or_layer;

  DecodePush(const DecodeRegion& r, std::uint32_t output)
      : width(r.width), height(r.height), format(static_cast<std::uint32_t>(r.format.compressed)),
        row_blocks(r.row_blocks), source_word(r.source_word), footprint(r.format.width | (r.format.height << 8)),
        output_mode_or_layer(output) {}
};
struct ImageDecodePush {
  DecodePush decode;
  VkOffset2D origin;
};
static_assert(offsetof(ImageDecodePush, origin) == 28 && sizeof(ImageDecodePush) == 36);
// Private uploads can supply the three buffer addresses in the same push
// as the dimensions. The shared BC7 pipeline reads the last two addresses.
struct AddressPush {
  std::uint32_t width, height, format, row_blocks, footprint, output;
  VkDeviceAddress source, rgba, blocks;
};
static_assert(offsetof(AddressPush, source) == 24 && offsetof(AddressPush, rgba) == 32 &&
              offsetof(AddressPush, blocks) == 40 && sizeof(AddressPush) == 48);
enum class TextureBinding { pooled, pushed, addresses };
struct Pipeline {
  TextureBinding binding{};
  // Each ETC2/EAC or BC7 invocation handles a 4x4 block. Dispatch
  // dimensions must agree with the particular module that was bound.
  bool small_groups = false;
  std::uint32_t groups_y_4x4(std::uint32_t height) const {
    return small_groups ? ceil_div(height, 16u) : ceil_div(height, 32u);
  }
  PFN_vkCmdPushDescriptorSetKHR push{};
  VkDescriptorType buffer_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  VkDevice device{};
  VkDescriptorSetLayout descriptors{};
  VkPipelineLayout layout{};
  VkPipeline pipeline{};
  PFN_vkDestroyPipeline destroy_pipeline{};
  PFN_vkDestroyPipelineLayout destroy_layout{};
  PFN_vkDestroyDescriptorSetLayout destroy_descriptors{};
  ~Pipeline() {
    if (pipeline) destroy_pipeline(device, pipeline, nullptr);
    if (layout) destroy_layout(device, layout, nullptr);
    if (descriptors) destroy_descriptors(device, descriptors, nullptr);
  }
};
struct TextureDescriptorPool {
  VkDevice device{};
  VkDescriptorPool handle{};
  PFN_vkDestroyDescriptorPool destroy{};
  std::array<VkDescriptorSet, 32> sets{};
  unsigned used{}, capacity{};
  ~TextureDescriptorPool() {
    if (handle) destroy(device, handle, nullptr);
  }
};
}  // namespace

struct DecodeResources {
  std::shared_ptr<Pipeline> pipeline, encoder;
  std::vector<std::unique_ptr<TextureDescriptorPool>> pools;
};

namespace {
struct BufferBinding {
  VkDescriptorSet set{};
  std::array<VkDescriptorBufferInfo, 3> buffers{};
  bool matches(const std::array<VkDescriptorBufferInfo, 3>& other) const {
    return set && std::ranges::equal(buffers, other, [](const auto& a, const auto& b) {
      return a.buffer == b.buffer && a.offset == b.offset && a.range == b.range;
    });
  }
};
struct BufferDecodes {
  DecodeResources astc, etc2;
  // A mutable image can alternate between two outputs as its mips are uploaded.
  std::array<BufferBinding, TextureStorage::max_planes> planes{};
};
void decode_buffer(DecodeResources& resources, VkDevice device, VkCommandBuffer cmd,
                   VkDescriptorBufferInfo source, VkDescriptorBufferInfo dest, VkDescriptorBufferInfo encoded,
                   const DecodeRegion& region, const fault_markers::Site& site, BufferBinding* binding = nullptr,
                   const AddressPush* addresses = nullptr);
// Private host image for TextureStorage::planes[1..].
struct Companion {
  VkDevice device{};
  VkImage image{};
  VkDeviceMemory memory{};
  std::shared_ptr<void> decoded_allocation;
  PFN_vkDestroyImage destroy_image{};
  PFN_vkFreeMemory free_memory{};
  PFN_vkDestroyImageView destroy_view{};
  bool lazy = false;
  bool active = false;
  VkFormat storage_format{};
  VkMemoryRequirements requirements{};
  VkSparseImageMemoryRequirements sparse{};
  std::vector<VkImageView> storage_views;
  std::shared_ptr<Buffer> activation;
  ~Companion() {
    for (auto view : storage_views) if (view) destroy_view(device, view, nullptr);
    if (image) destroy_image(device, image, nullptr);
    if (memory) {
      free_memory(device, memory, nullptr);
      note_device_memory(-1);
    }
  }
};
struct TextureProducer {
  VkDevice device{};
  VkFence fence{};
  VkSemaphore semaphore{};
  bool consumed = false;
  bool fence_submitted = false;
  PFN_vkDestroyFence destroy_fence{};
  PFN_vkDestroySemaphore destroy_semaphore{};
  ~TextureProducer() {
    if (fence) destroy_fence(device, fence, nullptr);
    if (semaphore) destroy_semaphore(device, semaphore, nullptr);
  }
};
// Staging remains accessible while a retirement is queued. The gate protects
// one 4 KiB CPU read at a time on the worker, never its allocation or completion.
// Foreground restoration also uses the gate to serialize accesses to this source.
// Cancellation waits for that read outside texture_lock before any GPU write.
struct RetainedSource {
  std::shared_ptr<Buffer> staging;
  std::unique_ptr<std::byte[]> bytes;
  std::mutex gate;
  std::atomic<bool> cancelled{false};
};
struct Image {
  VkDevice device{};
  VkImage image{};
  std::shared_ptr<void> decoded_allocation;
  std::mutex binding_mutex;
  VkMemoryRequirements guest_requirements{};
  std::atomic<bool> guest_bound{false};
  TextureFormat format;  // the guest's create format: block geometry for copies
  TextureStorage storage;
  VkImageCreateInfo info{};
  std::shared_ptr<Buffer> shadow;
  VkDeviceSize source_size{};
  std::vector<std::uint32_t> source_families;
  bool pageable_source = false;
  // A refused decode can leave any slice behind its compressed shadow.
  // Stay on full writebacks for that image. Recording a repair does not
  // imply submission, and command buffers can be replayed out of order.
  std::atomic<bool> recover_full_mips{false};
  std::chrono::steady_clock::time_point source_used{};
  std::shared_ptr<RetainedSource> retained;
  std::vector<std::unique_ptr<Companion>> companions;
  std::vector<VkDeviceSize> mip_offsets;
  VkDeviceSize layer_stride{};
  bool shadow_concurrent = false;
  std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> uploaded;
  std::map<VkQueue, std::shared_ptr<TextureProducer>> producers;
  VkImage plane(std::size_t index) const { return index ? companions.at(index - 1)->image : image; }
};
struct Commands {
  VkResult recording_error = VK_SUCCESS; // Sticky until begin/reset, reported by vkEndCommandBuffer.
  std::vector<std::shared_ptr<void>> resources;
  std::shared_ptr<BufferDecodes> buffer_decodes;
  std::pair<VkDevice, VkCommandPool> decode_pool{};
  std::vector<std::shared_ptr<Buffer>> decoded;
  bool reuse_decoded = true;
  std::vector<std::shared_ptr<Buffer>> decoded_planes;
  struct Upload { std::shared_ptr<Image> image; std::uint32_t mip, layer, z; };
  std::vector<Upload> uploads;
  std::vector<VkCommandBuffer> secondary;
  bool may_wait = false;
  // Venture passes (decodes, BC7 encodes, depth conversions) recorded into it, for the fault census.
  std::uint64_t passes = 0;
  // The latest guest submission serial (deferred_free_serial) per queue that carried it, directly or
  // through a primary; its passes' objects outlive a release only until these complete.
  std::vector<std::pair<VkQueue, std::uint64_t>> submitted;
  // Secondaries with Venture state that this primary executes.
  std::vector<VkCommandBuffer> executed;
};
// Decode binds only compute state. Replay application compute state in order
// (descriptor layout compatibility and push-constant layout history matter).
// Command buffer recording is externally synchronized, so per-command compute
// state lives off texture_lock behind a small per-thread cache.
struct ComputeStateEntry {
  PFN_vkCmdPushConstants push_fn{};
  VkCommandBuffer cmd{};
  VkPipelineLayout layout{};
  VkShaderStageFlags stages{};
  std::uint32_t offset{}, size{};
  std::size_t data_offset{};
  std::function<void()> callback;
  ComputeStateEntry() = default;
  explicit ComputeStateEntry(std::function<void()> fn) : callback(std::move(fn)) {}
  void replay(const std::vector<std::byte>& push_bytes) const {
    if (push_fn) push_fn(cmd, layout, stages, offset, size, push_bytes.data() + data_offset);
    else if (callback) callback();
  }
};
struct ComputeState {
  std::atomic<VkCommandBuffer> owner{};
  VkDevice device{};
  std::vector<ComputeStateEntry> entries;
  std::vector<std::byte> push_bytes;
};
std::mutex compute_states_mutex;
std::unordered_map<VkCommandBuffer, ComputeState*> compute_states;
std::deque<ComputeState> compute_state_storage;  // never shrinks: per-thread caches may point at a record
std::vector<ComputeState*> free_compute_states;
void clear_compute_state(ComputeState& s) {
  s.entries.clear();
  s.push_bytes.clear();
}
ComputeState* find_compute_state(VkCommandBuffer cmd, bool create) {
  struct Entry {
    VkCommandBuffer cmd{};
    ComputeState* state{};
  };
  thread_local std::array<Entry, 4> cache;
  thread_local std::uint32_t next_slot = 0;
  for (const auto& e : cache)
    if (e.state && e.cmd == cmd && e.state->owner.load(std::memory_order_acquire) == cmd) return e.state;
  std::lock_guard lock(compute_states_mutex);
  ComputeState* state = nullptr;
  auto it = compute_states.find(cmd);
  if (it != compute_states.end()) {
    state = it->second;
  } else if (create) {
    if (free_compute_states.empty()) {
      state = &compute_state_storage.emplace_back();
    } else {
      state = free_compute_states.back();
      free_compute_states.pop_back();
    }
    clear_compute_state(*state);
    state->device = command_device(cmd);
    state->owner.store(cmd, std::memory_order_release);
    compute_states.emplace(cmd, state);
  }
  if (state) cache[next_slot++ % cache.size()] = {cmd, state};
  return state;
}
std::recursive_mutex texture_lock;
// Objects of Venture's passes the GPU may read from the command buffer's executions.
static bool holds_pass_objects(const Commands& c) {
  return c.buffer_decodes || !c.resources.empty() || !c.decoded.empty() || !c.decoded_planes.empty() ||
         !c.uploads.empty();
}
// Commands a guest reset, freed or re-recorded, kept until the GPU work
// submitted before that completes (release_texture_commands).
// `trims` is its scratch pool's trim count at the release: scratch returns to
// the pool only if the pool was not trimmed (or destroyed) since.
struct Retiring { VkDevice device{}; Commands commands; std::uint64_t trims{}; };
std::map<std::uint64_t, Retiring> retiring;
std::uint64_t retiring_serial = 0;
std::map<std::pair<VkDevice, VkCommandPool>, std::uint64_t> scratch_trims;
struct LazyTextureDevice {
  VkQueue queue{};
  PFN_vkQueueWaitIdle wait_idle{};
  std::uint32_t family{};
  VkPhysicalDeviceFeatures features{};
  std::map<VkQueue, bool> finite_queues;
  std::vector<std::shared_ptr<TextureProducer>> pending;
};
std::map<VkDevice, LazyTextureDevice> lazy_devices;
std::map<std::pair<VkDevice, VkImageView>, std::weak_ptr<Image>> companion_views;
std::atomic<std::size_t> companion_view_count{0};
VkResult materialize_companion(const std::shared_ptr<Image>& image, std::size_t plane);
using PipelineFuture = std::shared_future<std::shared_ptr<Pipeline>>;
// Decode and BC7 must agree on both the descriptor layout and push range.
std::map<std::tuple<VkDevice, unsigned, TextureBinding>, PipelineFuture> pipelines;
struct SourceWorker {
  std::shared_future<void> pending;
  std::chrono::steady_clock::time_point next_scan{};
  VkImage cursor{};
  std::size_t scanned{};
};
std::map<VkDevice, SourceWorker> source_workers;
std::function<void()> source_worker_hook, source_copy_hook;
std::atomic<bool> pageable_sources_forced{false}, have_pageable_sources{false};
bool pageable_sources_enabled() {
  static const bool enabled = [] {
    const char* value = std::getenv("VENTURE_TEXTURE_PAGEABLE_SHADOWS");
    return !value || std::strcmp(value, "0") != 0;
  }();
  return enabled || pageable_sources_forced.load(std::memory_order_relaxed);
}
void finish_pipeline_workers() {
  std::vector<PipelineFuture> pending;
  std::vector<std::shared_future<void>> sources;
  {
    std::lock_guard lock(texture_lock);
    for (const auto& [key, future] : pipelines) pending.push_back(future);
    for (const auto& [device, worker] : source_workers) sources.push_back(worker.pending);
  }
  for (auto& future : pending) if (future.valid()) future.wait();
  for (auto& future : sources) if (future.valid()) future.wait();
}
void register_pipeline_exit() {
  // Dynamic registration runs before static dispatch maps are destroyed. An
  // app can call exit with a live device while its worker still resolves Vulkan.
  static const bool registered = std::atexit(finish_pipeline_workers) == 0;
  if (!registered) throw std::runtime_error("Cannot register decoder worker shutdown");
}
std::map<VkImage, std::shared_ptr<Image>> images;
// Companions are fixed before an image is published.
CompanionFilter companion_images;
std::map<VkCommandBuffer, Commands> command_state;
// Guest D24 images the Chain created with 32-bit float depth (host_depth_format).
std::map<VkImage, VkDevice> depth_aliases;
// Images of a compressed format the host samples natively (not decoded): their block geometry.
std::map<VkImage, TextureFormat> native_blocks;
// Reset returns scratch allocations to the parent pool, including when the
// guest requests RELEASE_RESOURCES (VkCommandBufferResetFlagBits). Reuse only
// within that pool: exclusive buffers keep their queue-family ownership.
struct ScratchPool {
  std::vector<std::shared_ptr<Buffer>> buffers;
  std::vector<std::unique_ptr<TextureDescriptorPool>> descriptors;
};
std::map<std::pair<VkDevice, VkCommandPool>, ScratchPool> scratch_pools;
struct ScratchBudget { VkDeviceSize bytes{}; std::size_t count{}, descriptor_pools{}; };
std::map<VkDevice, ScratchBudget> scratch_budgets;
constexpr VkDeviceSize scratch_byte_limit = 64 * 1024 * 1024;
// Keep small repeated uploads cheap even when protecting headroom.
constexpr VkDeviceSize reserved_scratch_limit = 4 * 1024 * 1024;
constexpr std::size_t scratch_count_limit = 64;
constexpr std::size_t idle_descriptor_pool_limit = 32; // At most 1024 idle sets per device.

std::shared_ptr<Buffer> decoded_buffer(VkDevice device, VkCommandBuffer cmd, std::size_t plane,
                                       VkDeviceSize size) {
  const auto key = std::pair{device, command_pool(cmd)};
  std::shared_ptr<Buffer> result;
  {
    std::lock_guard lock(texture_lock);
    auto& state = command_state[cmd];
    if (state.reuse_decoded && plane < state.decoded_planes.size()) {
      const auto& previous = state.decoded_planes[plane];
      if (previous && previous->size >= size) return previous;
      // A larger decode needs new storage: recorded descriptors still refer
      // to the old buffer. Allocate only the requested size, as before.
    }
    auto& idle = scratch_pools[key].buffers;
    auto best = idle.end();
    for (auto it = idle.begin(); it != idle.end(); ++it)
      if ((*it)->size >= size && (best == idle.end() || (*it)->size < (*best)->size)) best = it;
    if (best != idle.end()) {
      result = std::move(*best);
      idle.erase(best);
      auto& budget = scratch_budgets.at(device);
      budget.bytes -= result->allocation_size;
      --budget.count;
    }
  }
  if (!result) result = buffer(device, size);
  std::lock_guard lock(texture_lock);
  auto& state = command_state[cmd];
  state.decode_pool = key;
  state.decoded.push_back(result);
  if (state.reuse_decoded) {
    if (state.decoded_planes.size() <= plane) state.decoded_planes.resize(plane + 1);
    state.decoded_planes[plane] = result;
  }
  return result;
}
struct DescriptorTemplate {
  std::vector<VkDescriptorUpdateTemplateEntry> entries;
  VkPipelineBindPoint point{};
};
std::map<std::pair<VkDevice, VkDescriptorUpdateTemplate>, DescriptorTemplate> descriptor_templates;

std::shared_ptr<Image> image(VkImage handle) {
  std::lock_guard lock(texture_lock);
  auto it = images.find(handle);
  return it == images.end() ? nullptr : it->second;
}
// A rare restore can exhaust every mappable type while device-local memory
// remains available. Use the existing private queue for one-time initialization;
// putting update commands in the guest command buffer would replay stale bytes.
VkResult restore_device_source(const Image& img, const VkImageCreateInfo& sharing,
                               const std::byte* bytes, std::shared_ptr<Buffer>& out) {
  VkQueue queue{};
  std::uint32_t family{};
  {
    std::lock_guard lock(texture_lock);
    auto config = lazy_devices.find(img.device);
    if (config == lazy_devices.end()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    queue = config->second.queue; family = config->second.family;
  }
  const auto d = img.device;
  std::shared_ptr<Buffer> next;
  struct Upload {
    VkDevice d; VkQueue queue;
    VkCommandPool pool{}; VkFence fence{};
    bool submitted = false, complete = false;
    ~Upload() {
      if (submitted && !complete) {
        auto mutex = gfx::queue_mutex(queue);
        std::lock_guard lock(*mutex);
        vk<PFN_vkQueueWaitIdle>(d, "vkQueueWaitIdle")(queue);
      }
      if (pool) vk<PFN_vkDestroyCommandPool>(d, "vkDestroyCommandPool")(d, pool, nullptr);
      if (fence) vk<PFN_vkDestroyFence>(d, "vkDestroyFence")(d, fence, nullptr);
    }
  } upload{d, queue};
  auto result = make_buffer(d, img.source_size, &sharing, next);
  if (result != VK_SUCCESS) return result;
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.queueFamilyIndex = family;
  if (auto r = vk<PFN_vkCreateCommandPool>(d, "vkCreateCommandPool")(d, &pi, nullptr, &upload.pool);
      r != VK_SUCCESS) return r;
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = upload.pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer cmd{};
  if (auto r = vk<PFN_vkAllocateCommandBuffers>(d, "vkAllocateCommandBuffers")(d, &ai, &cmd);
      r != VK_SUCCESS) return r;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (auto r = vk<PFN_vkBeginCommandBuffer>(d, "vkBeginCommandBuffer")(cmd, &bi); r != VK_SUCCESS) return r;
  for (VkDeviceSize offset = 0; offset < next->size; offset += 65536)
    vk<PFN_vkCmdUpdateBuffer>(d, "vkCmdUpdateBuffer")(cmd, next->buffer, offset,
        std::min<VkDeviceSize>(65536, next->size - offset), bytes + offset);
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vk<PFN_vkCmdPipelineBarrier, "vkCmdPipelineBarrier">(d)(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
  if (auto r = vk<PFN_vkEndCommandBuffer>(d, "vkEndCommandBuffer")(cmd); r != VK_SUCCESS) return r;
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (auto r = vk<PFN_vkCreateFence>(d, "vkCreateFence")(d, &fi, nullptr, &upload.fence);
      r != VK_SUCCESS) return r;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
  {
    auto mutex = gfx::queue_mutex(queue);
    std::lock_guard lock(*mutex);
    result = vk<PFN_vkQueueSubmit>(d, "vkQueueSubmit")(queue, 1, &submit, upload.fence);
    upload.submitted = result == VK_SUCCESS;
  }
  if (result != VK_SUCCESS) return result;
  result = vk<PFN_vkWaitForFences>(d, "vkWaitForFences")(d, 1, &upload.fence, VK_TRUE, UINT64_MAX);
  if (result != VK_SUCCESS) return result;
  upload.complete = true; out = std::move(next);
  return VK_SUCCESS;
}
// Recorded commands retain the buffer itself until reset/free, including
// executable commands that may replay. No retirement future is awaited here.
std::shared_ptr<Buffer> source_buffer(const std::shared_ptr<Image>& img, VkCommandBuffer cmd = {}) {
  std::unique_lock lock(texture_lock);
  if (cmd) {
    auto state = command_state.find(cmd);
    if (state != command_state.end() && state->second.recording_error != VK_SUCCESS) return {};
  }
  auto retained = img->retained;
  auto staging = img->shadow;
  if (retained) {
    retained->cancelled.store(true, std::memory_order_release);
    lock.unlock();
    // An already-running read can finish one 4 KiB chunk. Allocation and all
    // other textures in the batch never hold this source's guard.
    std::unique_lock gate(retained->gate);
    lock.lock();
    if (img->shadow) staging = img->shadow;
    if (!staging) {
      VkImageCreateInfo sharing{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
      sharing.format = img->info.format;
      if (!img->source_families.empty()) {
        sharing.sharingMode = VK_SHARING_MODE_CONCURRENT;
        sharing.queueFamilyIndexCount = std::uint32_t(img->source_families.size());
        sharing.pQueueFamilyIndices = img->source_families.data();
      }
      lock.unlock();
      // Keep retained bytes intact on every allocation, mapping or upload failure.
      auto result = make_buffer(img->device, img->source_size, &sharing, staging, true, false, true);
      if (result == VK_SUCCESS) {
        std::memcpy(staging->mapped, retained->bytes.get(), std::size_t(img->source_size));
        if (!(staging->properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
          result = flush_private_buffer(staging->allocation);
        }
      }
      if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
        staging.reset();
        result = restore_device_source(*img, sharing, retained->bytes.get(), staging);
      }
      if (result != VK_SUCCESS) {
        if (!cmd) throw TextureFailure(result); // Result-returning view creation handles this directly.
        // Retained exact bytes survive; no dependent command is recorded. Out
        // of memory, a later use restores them again: this one is skipped,
        // instead of vkEndCommandBuffer failing the guest's whole frame.
        if (out_of_memory_result(result)) {
          skipped_texture("restoring a texture's compressed source", result);
          return {};
        }
        lock.lock();
        auto& error = command_state[cmd].recording_error;
        if (error == VK_SUCCESS) error = result;
        return {};
      }
      lock.lock();
      img->shadow = staging;
      // An uncached/noncoherent/device-local fallback stays resident. Repeated
      // access must not repeatedly fault or read slow uncached memory on the CPU.
      img->pageable_source = (staging->properties & (VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    if (img->retained == retained) img->retained.reset();
  }
  img->source_used = std::chrono::steady_clock::now();
  if (cmd) command_state[cmd].resources.push_back(staging);
  lock.unlock(); // Releasing a restored CPU copy must not hold the global lock.
  return staging;
}
void retire_sources(VkDevice device, bool force_idle) {
  if (!have_pageable_sources.load(std::memory_order_relaxed)) return;
  std::lock_guard lock(texture_lock);
  auto& worker = source_workers[device];
  const auto now = std::chrono::steady_clock::now();
  if (worker.pending.valid() && worker.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    return;
  if (!force_idle && now < worker.next_scan) return;
  worker.next_scan = now + std::chrono::milliseconds(250);
  worker.scanned = 0;
  struct Task { std::weak_ptr<Image> image; std::shared_ptr<RetainedSource> retained; };
  std::vector<Task> batch;
  VkDeviceSize bytes = 0;
  try {
    auto it = images.upper_bound(worker.cursor);
    const auto count = std::min<std::size_t>(64, images.size());
    for (std::size_t n = 0; n < count; ++n) {
      if (it == images.end()) it = images.begin();
      auto& [handle, img] = *it++;
      worker.cursor = handle; ++worker.scanned;
      if (img->device != device || !img->pageable_source || img->retained || !img->shadow ||
          img->shadow.use_count() != 1 ||
          (!force_idle && now - img->source_used < std::chrono::seconds(5))) continue;
      auto retained = std::make_shared<RetainedSource>();
      batch.push_back({img, retained});
      retained->staging = img->shadow;
      img->retained = retained;
      bytes += img->source_size;
      if (bytes >= 32 * 1024 * 1024) break;
    }
    if (batch.empty()) return;
    auto hook = source_worker_hook, copy_hook = source_copy_hook;
    worker.pending = std::async(std::launch::async, [batch, hook, copy_hook]() mutable {
      platform::lower_background_thread_priority();
      try { if (hook) hook(); }
      catch (...) { for (auto& task : batch) task.retained->cancelled.store(true); }
      for (auto& task : batch) {
        auto& retained = *task.retained;
        std::unique_ptr<std::byte[]> bytes;
        try {
          if (!retained.cancelled.load(std::memory_order_acquire)) {
            auto& buffer = *retained.staging;
            bytes = std::make_unique_for_overwrite<std::byte[]>(std::size_t(buffer.size));
            for (VkDeviceSize offset = 0; offset < buffer.size; offset += 4096) {
              std::lock_guard gate(retained.gate);
              if (retained.cancelled.load(std::memory_order_acquire)) break;
              std::memcpy(bytes.get() + offset, static_cast<std::byte*>(buffer.mapped) + offset,
                  std::size_t(std::min<VkDeviceSize>(4096, buffer.size - offset)));
              if (offset == 0 && copy_hook) copy_hook();
            }
          }
        } catch (...) { bytes.reset(); /* Keep staging if allocation or copying fails. */ }
        std::shared_ptr<Buffer> release;
        {
          std::lock_guard lock(texture_lock);
          auto img = task.image.lock();
          if (img && img->retained == task.retained && !retained.cancelled.load() && bytes) {
            retained.bytes = std::move(bytes);
            img->shadow.reset();
          } else if (img && img->retained == task.retained) img->retained.reset();
          release = std::move(retained.staging);
        }
        // Native buffer/memory cleanup runs on the worker, outside texture_lock.
        release.reset();
      }
      // A completed std::async state may retain its callable. Do not let the
      // device's shared_future retain restored CPU copies or test callbacks.
      batch.clear(); hook = {}; copy_hook = {};
    }).share();
  } catch (...) {
    for (auto& task : batch) {
      task.retained->cancelled.store(true);
      if (auto img = task.image.lock(); img && img->retained == task.retained) img->retained.reset();
    }
  }
}
constexpr unsigned astc_mode = 0;
// image_pipeline mode of the in-place depth word conversion (shaders/depth_convert.comp).
constexpr unsigned depth_mode = 7;
// image_pipeline mode of the BC7 encoder (shaders/bc7_encode.comp): RGBA8 words in, blocks out.
constexpr unsigned bc7_mode = 8;
constexpr unsigned etc2_decode_mode = 9;
TextureBinding descriptor_binding(VkDevice device, unsigned mode) {
  // ASTC LDR and HDR use the same buffer shader. Prefer dynamic descriptors
  // for both when the buffers cannot be addressed directly.
  if (mode != depth_mode && texture_push_override().value_or(mode != astc_mode) &&
      FixedDeviceProcedure::get<"vkCmdPushDescriptorSetKHR">(device))
    return TextureBinding::pushed;
  return TextureBinding::pooled;
}
void create_descriptors(Pipeline& p, unsigned mode) {
  p.destroy_descriptors = vk<PFN_vkDestroyDescriptorSetLayout>(p.device, "vkDestroyDescriptorSetLayout");
  const bool image_output = mode >= 1 && mode <= 6;
  if (p.binding == TextureBinding::pushed)
    p.push = vk<PFN_vkCmdPushDescriptorSetKHR>(p.device, "vkCmdPushDescriptorSetKHR");
  else if (!image_output && mode != depth_mode)
    p.buffer_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
  VkDescriptorSetLayoutBinding bindings[3] = {
      {0, p.buffer_type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {1, image_output ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : p.buffer_type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      {2, p.buffer_type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  if (p.push) di.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
  // The decoder and BC7 encoder share one immutable mapping of compressed
  // input, RGBA scratch and BC7 output for the entire upload.
  di.bindingCount = mode == depth_mode ? 1 : 3;
  di.pBindings = bindings;
  checked(vk<PFN_vkCreateDescriptorSetLayout>(p.device, "vkCreateDescriptorSetLayout")(p.device, &di, nullptr,
                                                                                     &p.descriptors));
}
std::span<const std::uint32_t> texture_shader(unsigned mode, bool addresses, bool small) {
  switch (mode) {
    case astc_mode:
      if (small) {
        if (addresses) return group32::astc_address::decode_shader;
        return group32::astc::decode_shader;
      }
      if (addresses) return astc_address::decode_shader;
      return decode_shader;
    case etc2_decode_mode:
      if (small) {
        if (addresses) return group32::etc2_address::decode_shader;
        return group32::etc2::decode_shader;
      }
      if (addresses) return etc2_address::decode_shader;
      return etc2_decode::decode_shader;
    case bc7_mode:
      if (small) {
        if (addresses) return group32::bc7_address::decode_shader;
        return group32::bc7::decode_shader;
      }
      if (addresses) return bc7_address::decode_shader;
      return bc7::decode_shader;
    case 1: return float_array::decode_shader;
    case 2: return srgb_array::decode_shader;
    case 3: return float_volume::decode_shader;
    case 4: return srgb_volume::decode_shader;
    case 5: return unorm_array::decode_shader;
    case 6: return unorm_volume::decode_shader;
    case depth_mode: return depth::decode_shader;
    default: throw std::logic_error("unknown texture pipeline");
  }
}
std::shared_ptr<Pipeline> create_pipeline(VkDevice device, unsigned mode, TextureBinding binding) {
  auto created = std::make_shared<Pipeline>();
  created->device = device;
  created->binding = binding;
  created->destroy_pipeline = vk<PFN_vkDestroyPipeline>(device, "vkDestroyPipeline");
  created->destroy_layout = vk<PFN_vkDestroyPipelineLayout>(device, "vkDestroyPipelineLayout");
  const bool addresses = binding == TextureBinding::addresses;
  VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  if (!addresses) {
    create_descriptors(*created, mode);
    li.setLayoutCount = 1;
    li.pSetLayouts = &created->descriptors;
  }
  VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT};
  range.size = addresses ? sizeof(AddressPush) : mode >= 1 && mode <= 6 ? sizeof(ImageDecodePush) : sizeof(DecodePush);
  li.pushConstantRangeCount = 1;
  li.pPushConstantRanges = &range;
  checked(vk<PFN_vkCreatePipelineLayout>(device, "vkCreatePipelineLayout")(device, &li, nullptr,
                                                                           &created->layout));
  const auto options = texture_pipeline_options(device);
  created->small_groups = options.small_groups;
  const auto code = texture_shader(mode, addresses, created->small_groups);
  VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  si.codeSize = code.size_bytes();
  si.pCode = code.data();
  VkShaderModule shader{};
  checked(vk<PFN_vkCreateShaderModule>(device, "vkCreateShaderModule")(device, &si, nullptr, &shader));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.layout = created->layout;
  // ID 31 is unused by our texture shaders. Vulkan ignores it, but XGL keys
  // both application and driver caches on specialization data. Tag even
  // layout zero so no layout can pick up an old untagged entry.
  const std::uint32_t layout = options.amd_layout.value_or(0);
  constexpr VkSpecializationMapEntry entry{31, 0, sizeof(layout)};
  const VkSpecializationInfo specialization{1, &entry, sizeof(layout), &layout};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
              nullptr,
              0,
              VK_SHADER_STAGE_COMPUTE_BIT,
              shader,
              "main",
              options.amd_layout ? &specialization : nullptr};
  auto result = gfx::create_decode_pipeline(
      device, VK_NULL_HANDLE, 1, &ci, nullptr, &created->pipeline);
  vk<PFN_vkDestroyShaderModule>(device, "vkDestroyShaderModule")(device, shader, nullptr);
  checked(result);
  return created;
}
PipelineFuture start_pipeline(VkDevice device, unsigned mode, TextureBinding binding) {
  register_pipeline_exit();
  std::lock_guard lock(texture_lock);
  auto [it, inserted] = pipelines.try_emplace(std::tuple{device, mode, binding});
  if (inserted) {
    try { it->second = std::async(std::launch::async, create_pipeline, device, mode, binding).share(); }
    catch (...) { pipelines.erase(it); throw; }
  }
  // First upload can race device setup. All callers share the same result or
  // exception, and never hold texture_lock while waiting for the worker.
  return it->second;
}
std::shared_ptr<Pipeline> image_pipeline(VkDevice device, unsigned mode) {
  return start_pipeline(device, mode, descriptor_binding(device, mode)).get();
}
void memory_barrier(VkDevice device, VkCommandBuffer cmd, VkPipelineStageFlags src_stage,
                    VkAccessFlags src_access, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = src_access;
  barrier.dstAccessMask = dst_access;
  vk<PFN_vkCmdPipelineBarrier, "vkCmdPipelineBarrier">(device)(cmd, src_stage, dst_stage, 0, 1, &barrier, 0,
                                                               nullptr, 0, nullptr);
}
// Extent of one depth slice of a mip; 3D mips hold mip_depth() such slices.
VkExtent3D mip_extent(const Image& img, std::uint32_t mip) {
  return {std::max(1u, img.info.extent.width >> mip), std::max(1u, img.info.extent.height >> mip), 1};
}
std::uint32_t mip_depth(const Image& img, std::uint32_t mip) {
  return img.info.imageType == VK_IMAGE_TYPE_3D ? std::max(1u, img.info.extent.depth >> mip) : 1;
}
VkDeviceSize slice_bytes(const Image& img, std::uint32_t mip) {
  auto e = mip_extent(img, mip);
  return VkDeviceSize(ceil_div(e.width, img.format.width)) * ceil_div(e.height, img.format.height) *
         img.format.block_bytes;
}
// Shadow storage is layer-major, then mip, then depth slice: 3D images keep
// their 2D-block slices contiguous within each mip, like array layers.
VkDeviceSize raw_offset(const Image& img, std::uint32_t mip, std::uint32_t layer, std::uint32_t z = 0) {
  return img.layer_stride * layer + img.mip_offsets.at(mip) + slice_bytes(img, mip) * z;
}
// The (layer, z) addressed by slice k of a copy: 3D images step through depth
// from offset_z (their layer is the base), other images through array layers.
std::pair<std::uint32_t, std::uint32_t> copy_slice(const Image& img, std::uint32_t base_layer,
                                                   std::int32_t offset_z, std::uint32_t k) {
  if (img.info.imageType == VK_IMAGE_TYPE_3D) return {base_layer, std::uint32_t(offset_z) + k};
  return {base_layer + k, 0};
}
std::uint32_t copy_slices(const Image& img, std::uint32_t layer_count, std::uint32_t depth) {
  return img.info.imageType == VK_IMAGE_TYPE_3D ? depth : layer_count;
}
// Decode binds only compute state; replay the application's afterwards.
void restore_compute(VkCommandBuffer cmd) {
  note_venture_compute_pass(cmd);
  auto* state = find_compute_state(cmd, false);
  if (!state) return;
  for (const auto& restore : state->entries) restore.replay(state->push_bytes);
}
}  // namespace

VkRect2D decode_window(TextureFormat format, bool bc7, VkExtent3D mip, VkOffset3D at, VkExtent3D changed) {
  // Round out to common block boundaries. For example one ASTC 6x6
  // update needs all four source blocks of a 12x12 tile to reproduce
  // exactly the BC7 blocks that straddle the update. Clip only at the mip edge.
  const auto axis = [bc7](std::uint32_t block, std::uint32_t end, std::int32_t start, std::uint32_t length) {
    if (start < 0 || static_cast<std::uint32_t>(start) >= end || !length)
      return std::pair{std::int32_t{}, end};
    const auto tile = bc7 ? std::lcm(block, 4u) : block;
    const auto origin = static_cast<std::uint32_t>(start);
    const auto first = origin / tile * tile;
    const auto last = length >= end - origin ? end : std::min(end, ceil_div(origin + length, tile) * tile);
    return std::pair{static_cast<std::int32_t>(first), last - first};
  };
  const auto [x, w] = axis(format.width, mip.width, at.x, changed.width);
  const auto [y, h] = axis(format.height, mip.height, at.y, changed.height);
  return {{x, y}, {w, h}};
}

namespace {
// Physical storage accesses do not have descriptor bounds. Count full row
// strides between rows and only the touched blocks in the final row.
std::optional<AddressPush> upload_addresses(const DecodeRegion& r, const Buffer& source, const Buffer& pixels,
                                            const Buffer* blocks) {
  if (!source.address || !pixels.address || (blocks && !blocks->address)) return {};
  const auto& f = r.format;
  const auto offset = VkDeviceSize(r.source_word) * 4;
  const auto cols = ceil_div(r.width, f.width), rows = ceil_div(r.height, f.height);
  if (!rows || !cols || r.row_blocks < cols) return {};
  const auto compressed = (VkDeviceSize(r.row_blocks) * (rows - 1) + cols) * f.block_bytes;
  const auto texels = VkDeviceSize(r.width) * r.height * f.texel_bytes;
  const auto encoded = VkDeviceSize(ceil_div(r.width, 4)) * ceil_div(r.height, 4) * 16;
  if (offset > source.size || compressed > source.size - offset || texels > pixels.size ||
      (blocks && encoded > blocks->size) ||
      (source.address + offset) % f.block_bytes || pixels.address % 4 || (blocks && blocks->address % 4))
    return {};
  return AddressPush{r.width, r.height, std::uint32_t(f.compressed), r.row_blocks, f.width | (f.height << 8),
                     f.texel_bytes == 8 ? 0x80000000u : 0u, source.address + offset, pixels.address,
                     blocks ? blocks->address : 0};
}
void decode_update(VkCommandBuffer cmd, const std::shared_ptr<Image>& img, std::uint32_t mip,
                   std::uint32_t layer, std::uint32_t z, VkImageLayout layout, VkOffset3D at, VkExtent3D changed) {
  const auto d = img->device;
  auto source = source_buffer(img, cmd);
  if (!source) return;
  if (!command_supports_compute(cmd))
    throw std::runtime_error("compressed uploads require a compute-capable queue family");
  const auto full = mip_extent(*img, mip);
  const auto row_blocks = ceil_div(full.width, img->format.width);
  const auto base = raw_offset(*img, mip, layer, z);
  // Even disjoint guest writes may cover the full mip in the fallback
  // below or share a BC7 tile. Keep the cross-command write ordering.
  VkRect2D window{{}, {full.width, full.height}};
  if (at.x || at.y || changed.width < full.width || changed.height < full.height) {
    static const bool partial = [] {
      const auto* env = environment::getenv("VENTURE_VK_PARTIAL_DECODE");
      return !env || std::string_view(env) != "0";
    }();
    if (partial && !img->recover_full_mips.load(std::memory_order_relaxed) &&
        (base + slice_bytes(*img, mip) - 1) / 4 <= UINT32_MAX) {
      const auto bc7 = std::ranges::any_of(img->storage.planes(), [](auto& p) { return bc7_format(p.format); });
      window = decode_window(img->format, bc7, full, at, changed);
    }
  }
  const auto block = VkDeviceSize(window.offset.y / img->format.height) * row_blocks + window.offset.x / img->format.width;
  const auto offset = base + block * img->format.block_bytes;
  const VkExtent3D extent{window.extent.width, window.extent.height, 1};
  const auto planes = img->storage.planes();
  // The shadow copy is already recorded. Order it before the next write
  // even if scratch allocation fails. Guest image barriers do not cover
  // the shadow. Also order full-mip writebacks for disjoint guest updates
  // and finish earlier transfer reads of scratch before we reuse it.
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                     (img->pageable_source ? VK_PIPELINE_STAGE_HOST_BIT : 0),
                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                     (img->pageable_source ? VK_ACCESS_HOST_READ_BIT : 0));
  // BC7 planes decode to RGBA8 scratch (texels), then encode into their own (blocks).
  std::array<std::shared_ptr<Buffer>, TextureStorage::max_planes> decoded, texels;
  try {
    for (std::size_t i = 0; i < planes.size(); ++i) {
      if (!i || !img->companions[i - 1]->lazy)
        decoded[i] = decoded_buffer(d, cmd, i, plane_bytes(planes[i], extent.width, extent.height));
      if (bc7_format(planes[i].format))
        texels[i] = decoded_buffer(d, cmd, planes.size() + i, VkDeviceSize(extent.width) * extent.height * 4);
    }
  } catch (const TextureFailure& failure) {
    // No shader has run and the decoded mip keeps its earlier contents.
    if (!out_of_memory_result(failure.result)) throw;
    img->recover_full_mips.store(true, std::memory_order_relaxed);
    skipped_texture(std::format("decoding a {}x{} texture mip", extent.width, extent.height), failure.result);
    return;
  }
  const bool lazy = std::ranges::any_of(img->companions, [](const auto& c) { return c->lazy; });
  std::shared_ptr<BufferDecodes> batch;
  {
    std::lock_guard lock(texture_lock);
    auto& state = command_state[cmd];
    state.resources.push_back(img);
    if (!state.buffer_decodes) state.buffer_decodes = std::make_shared<BufferDecodes>();
    batch = state.buffer_decodes;
    if (lazy) state.uploads.push_back({img, mip, layer, z});
  }
  // Make output available to the copy and to the next shader writing the
  // same scratch. The execution dependency also finishes shadow reads
  // before a later transfer overwrites them. Lazy planes write images
  // directly, so their consumers need the broader dependency.
  const auto finish_decode = [&] {
    memory_barrier(d, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   lazy ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                        : VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   lazy ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
                        : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
  };
  const fault_markers::Site site{img->info.tiling, img->info.extent, mip, layer, z};
  // Each recording owns its pools until retirement. Only the recording
  // thread allocates from them, with no driver calls under texture_lock.
  try {
    for (std::size_t i = 0; i < planes.size(); ++i) {
      DecodeRegion region{texture_format(planes[i].decode), extent.width, extent.height, row_blocks,
                          static_cast<std::uint32_t>(offset / 4), window.offset};
      region.format.decoded = planes[i].format;
      region.format.texel_bytes = planes[i].texel_bytes;
      if (i && img->companions[i - 1]->lazy) {
        auto& companion = *img->companions[i - 1];
        auto resources = record_decode_image(d, cmd, source->buffer, source->size,
            companion.storage_views.at(mip), companion.activation->buffer, region,
            img->info.imageType == VK_IMAGE_TYPE_3D, img->info.imageType == VK_IMAGE_TYPE_3D ? z : layer, site);
        std::lock_guard lock(texture_lock);
        command_state[cmd].resources.push_back(std::move(resources));
        continue;
      }
      VkDescriptorBufferInfo encoded{};
      if (texels[i]) {
        region.format.decoded = planes[i].format == VK_FORMAT_BC7_SRGB_BLOCK ? VK_FORMAT_R8G8B8A8_SRGB
                                                                              : VK_FORMAT_R8G8B8A8_UNORM;
        encoded = {decoded[i]->buffer, 0, decoded[i]->size};
      }
      const auto& dest = texels[i] ? texels[i] : decoded[i];
      auto& resources = astc(region.format.compressed) ? batch->astc : batch->etc2;
      const auto addresses = upload_addresses(region, *source, *dest, texels[i] ? decoded[i].get() : nullptr);
      decode_buffer(resources, d, cmd, {source->buffer, 0, source->size}, {dest->buffer, 0, dest->size},
                    encoded, region, site, &batch->planes[i], addresses ? &*addresses : nullptr);
    }
  } catch (const TextureFailure& failure) {
    img->recover_full_mips.store(true, std::memory_order_relaxed);
    restore_compute(cmd);
    if (!out_of_memory_result(failure.result)) throw;
    // Earlier planes can have pending writes even though no copy follows.
    finish_decode();
    skipped_texture(std::format("decoding a {}x{} texture mip", extent.width, extent.height), failure.result);
    return;
  } catch (...) {
    restore_compute(cmd);
    throw;
  }
  finish_decode();
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
  copy.imageOffset = {window.offset.x, window.offset.y, std::int32_t(z)};
  copy.imageExtent = extent;
  for (std::size_t i = 0; i < planes.size(); ++i) {
    if (!decoded[i]) continue;
    FaultPass pass(cmd, {fault_markers::PassKind::decoded_copy, img->info.format, planes[i].format, extent.width,
                         extent.height, 0, decoded[i]->size, {}, site});
    vk<PFN_vkCmdCopyBufferToImage, "vkCmdCopyBufferToImage">(d)(cmd, decoded[i]->buffer, img->plane(i),
                                                                 layout, 1, &copy);
  }
  restore_compute(cmd);
}

// A compressed image cannot be a framebuffer attachment, yet Quest drivers
// create one that names input-attachment usage (The Climb's ETC2 textures). The
// usage can never take effect, so the host image leaves it out.
constexpr VkImageUsageFlags unusable_usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
constexpr VkImageUsageFlags emulated_usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | unusable_usage;
constexpr VkImageCreateFlags emulated_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT |
                                              VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                              VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
// Select the backing formats without allocating image or view lists.
// Queries need the primary format and whether the host image is mutable.
// Creation also needs the actual planes and the views served by each one.
struct TextureViews {
  VkFormat primary{};
  VkFormat alternate{};
  bool shared{};
};
TextureViews mutable_texture_views(VkFormat format, std::span<const VkFormat> views) {
  if (!texture_format(format)) return {};
  if (format >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK) {
    // Views as the same-footprint UNORM or SRGB format would need an LDR plane too.
    if (std::ranges::any_of(views, [&](VkFormat view) { return view != format; })) return {};
    return {format};
  }
  // Each decoded compatibility class is a pair of adjacent enums from
  // VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK (147, odd) to VK_FORMAT_ASTC_12x12_SRGB_BLOCK
  // (184): the odd UNORM member, then its SRGB (ETC2, ASTC) or SNORM (EAC) partner.
  const auto first = static_cast<VkFormat>((format - 1) | 1);
  const auto second = static_cast<VkFormat>(first + 1);
  bool with_first = views.empty(), with_second = views.empty();
  for (auto view : views) {
    if (view == first) with_first = true;
    else if (view == second) with_second = true;
    else return {};
  }
  if (with_first != with_second) return {with_first ? first : second};
  // ETC2 decodes identically for UNORM and SRGB. One mutable UNORM
  // image serves both views, including when the guest requested SRGB.
  if (first <= VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK) return {first, second, true};
  // ASTC UNORM defaults to decode_unorm8 while SRGB uses the sRGB decode.
  // EAC UNORM and SNORM read the same bits as different values. Each format
  // gets its own plane, the image format's first.
  return {format, format == first ? second : first};
}
VkFormat bc7_storage_format(VkFormat format) {
  if (format == VK_FORMAT_R8G8B8A8_UNORM) return VK_FORMAT_BC7_UNORM_BLOCK;
  if (format == VK_FORMAT_R8G8B8A8_SRGB) return VK_FORMAT_BC7_SRGB_BLOCK;
  return format;
}
void use_bc7_storage(TextureStorage& storage) {
  for (auto& plane : storage.planes()) {
    plane.format = bc7_storage_format(plane.format);
    if (plane.shared()) plane.alternate_format = bc7_storage_format(plane.alternate_format);
  }
}
VkDeviceSize decoded_size(const VkImageCreateInfo& info, const TextureStorage& storage) {
  VkDeviceSize decoded = 0;
  for (const auto& plane : storage.planes())
    for (std::uint32_t mip = 0; mip < info.mipLevels; ++mip)
      decoded += plane_bytes(plane, std::max(1u, info.extent.width >> mip),
                             std::max(1u, info.extent.height >> mip)) * info.arrayLayers;
  return decoded;
}
// Creation, maintenance4 and format queries must agree on the shapes the
// decoder can back. Only creation needs to keep the decoded planes.
bool image_storage(const VkImageCreateInfo& guest, VkImageCreateInfo* host = nullptr, TextureStorage* storage = nullptr) {
  std::span<const VkFormat> views;
  for (auto* next = static_cast<const VkBaseInStructure*>(guest.pNext); next; next = next->pNext) {
    if (next->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) return false;
    const auto& list = *reinterpret_cast<const VkImageFormatListCreateInfo*>(next);
    views = {list.pViewFormats, list.viewFormatCount};
  }
  // 3D images of 2D-block formats are stacks of 2D slices (ASTC "sliced 3D").
  // A LINEAR image is created although queries report linear unsupported (as
  // Quest drivers allow it; Unreal's CPU-access textures): it is stored like an
  // optimal one. Its memory is not the image's, like any emulated image's.
  if ((guest.imageType != VK_IMAGE_TYPE_2D && guest.imageType != VK_IMAGE_TYPE_3D) ||
      (guest.tiling != VK_IMAGE_TILING_OPTIMAL && guest.tiling != VK_IMAGE_TILING_LINEAR) ||
      guest.samples != VK_SAMPLE_COUNT_1_BIT || (guest.usage & ~emulated_usage) ||
      (guest.flags & ~emulated_flags))
    return false;
  const bool mutable_image = guest.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  VkFormat format;
  bool mutable_host = false;
  if (!storage) {
    const auto selected = mutable_image ? mutable_texture_views(guest.format, views) : TextureViews{guest.format};
    const auto base = texture_format(selected.primary);
    if (!base) return false;
    format = base.decoded;
    mutable_host = selected.shared;
  } else {
    auto layout = texture_storage(guest.format, mutable_image, views);
    if (!layout) return false;
    format = layout.planes()[0].format;
    mutable_host = layout.planes()[0].shared();
    *storage = layout;
  }
  if (host) {
    *host = guest;
    host->pNext = nullptr;  // A host format list is only a hint; MUTABLE alone permits the views.
    host->format = format;
    host->tiling = VK_IMAGE_TILING_OPTIMAL;
    host->usage = (host->usage & ~unusable_usage) | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    host->flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (mutable_host) host->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  }
  return true;
}
std::atomic<bool> linear_refusal_forced{false};
// Whether the host's image format properties accept this image as it is.
bool host_accepts_image(VkPhysicalDevice physical, const VkImageCreateInfo& info) {
  if (info.tiling == VK_IMAGE_TILING_LINEAR && linear_refusal_forced.load(std::memory_order_relaxed)) return false;
  auto query = phys<PFN_vkGetPhysicalDeviceImageFormatProperties>(physical, "vkGetPhysicalDeviceImageFormatProperties");
  if (!query) return true;  // nothing to ask: the host decides at creation
  VkImageFormatProperties limits{};
  if (query(physical, info.format, info.imageType, info.tiling, info.usage, info.flags, &limits) != VK_SUCCESS)
    return false;
  return info.extent.width <= limits.maxExtent.width && info.extent.height <= limits.maxExtent.height &&
         info.extent.depth <= limits.maxExtent.depth && info.mipLevels <= limits.maxMipLevels &&
         info.arrayLayers <= limits.maxArrayLayers && (limits.sampleCounts & info.samples);
}
// A guest image of a format the host samples natively still goes through the
// decoder when the host refuses that image and the decoder can back it: a
// LINEAR image (Quest drivers create LINEAR ASTC although they report it
// unsupported; Creed: Rise to Glory), a 3D image of a 2D-block format (ASTC
// "sliced 3D") or a shape past the host's limits. Everything else of a native
// format is the host's own image.
bool emulated_image(VkPhysicalDevice physical, const VkImageCreateInfo& info) {
  if (emulated(physical, info.format)) return true;
  if (!texture_format(info.format) || host_accepts_image(physical, info)) return false;
  return image_storage(info);
}

VkResult write_activation(const std::shared_ptr<Buffer>& buffer, std::uint32_t value) {
  void* address{};
  auto r = map_private_buffer(buffer->allocation, &address);
  if (r != VK_SUCCESS) return r;
  std::memcpy(address, &value, sizeof(value));  // unmapped CPU-written buffers are HOST_COHERENT
  unmap_private_buffer(buffer->allocation);
  return VK_SUCCESS;
}
VkResult try_lazy_companion(VkDevice d, const VkImageCreateInfo& info, Companion& companion, bool& created) {
  created = false;
  if ((info.imageType != VK_IMAGE_TYPE_2D && info.imageType != VK_IMAGE_TYPE_3D) ||
      info.tiling != VK_IMAGE_TILING_OPTIMAL || (info.flags & VK_IMAGE_CREATE_PROTECTED_BIT))
    return VK_SUCCESS;
  std::lock_guard lock(texture_lock);
  auto config = lazy_devices.find(d);
  if (config == lazy_devices.end() ||
      (info.imageType == VK_IMAGE_TYPE_2D && !config->second.features.sparseResidencyImage2D) ||
      (info.imageType == VK_IMAGE_TYPE_3D && !config->second.features.sparseResidencyImage3D))
    return VK_SUCCESS;
  if (info.format != VK_FORMAT_R16G16B16A16_SFLOAT && info.format != VK_FORMAT_R8G8B8A8_SRGB &&
      info.format != VK_FORMAT_R8G8B8A8_UNORM)
    return VK_SUCCESS;
  auto ci = info;
  ci.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
  ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
  if (ci.format == VK_FORMAT_R8G8B8A8_SRGB) {
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  }
  std::uint32_t count = 0;
  auto physical = device_physical(d);
  phys<PFN_vkGetPhysicalDeviceSparseImageFormatProperties>(physical,
      "vkGetPhysicalDeviceSparseImageFormatProperties")(
      physical, ci.format, ci.imageType, ci.samples, ci.usage, ci.tiling, &count, nullptr);
  if (!count) return VK_SUCCESS;
  auto r = vk<PFN_vkCreateImage>(d, "vkCreateImage")(d, &ci, nullptr, &companion.image);
  if (r == VK_ERROR_FORMAT_NOT_SUPPORTED) return VK_SUCCESS;
  if (r != VK_SUCCESS) return r;
  auto query = vk<PFN_vkGetImageSparseMemoryRequirements>(d, "vkGetImageSparseMemoryRequirements");
  query(d, companion.image, &count, nullptr);
  std::vector<VkSparseImageMemoryRequirements> requirements(count);
  if (count) query(d, companion.image, &count, requirements.data());
  // Metadata must be resident even before first use. Keep the existing eager
  // implementation for those formats instead of adding a second allocator.
  if (count != 1 || requirements[0].formatProperties.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT) {
    companion.destroy_image(d, companion.image, nullptr);
    companion.image = VK_NULL_HANDLE;
    return VK_SUCCESS;
  }
  companion.sparse = requirements[0];
  companion.storage_format = ci.format;
  vk<PFN_vkGetImageMemoryRequirements>(d, "vkGetImageMemoryRequirements")(
      d, companion.image, &companion.requirements);
  if (auto result = make_buffer(d, sizeof(std::uint32_t), &ci, companion.activation, true);
      result != VK_SUCCESS) return result;
  if (auto result = write_activation(companion.activation, 0); result != VK_SUCCESS) return result;
  companion.destroy_view = vk<PFN_vkDestroyImageView>(d, "vkDestroyImageView");
  for (std::uint32_t mip = 0; mip < ci.mipLevels; ++mip) {
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = companion.image; view.format = ci.format;
    view.viewType = ci.imageType == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, ci.arrayLayers};
    VkImageView handle{};
    if (auto result = vk<PFN_vkCreateImageView>(d, "vkCreateImageView")(d, &view, nullptr, &handle);
        result != VK_SUCCESS) return result;
    companion.storage_views.push_back(handle);
  }
  companion.lazy = true;
  created = true;
  return VK_SUCCESS;
}
// Venture's own compute passes recorded into guest command buffers and the
// guest submissions, for the device-fault report (texture_pass_census).
std::atomic<std::uint64_t> decode_passes{0}, bc7_passes{0}, depth_passes{0}, guest_submits{0},
    passes_at_first_submit{UINT64_MAX}, passes_submitted{0};
// One pass in `counter` and in the guest command buffer it was recorded into
// (Venture's private command buffers have no record and are counted globally only).
void count_pass(std::atomic<std::uint64_t>& counter, VkCommandBuffer cmd) {
  counter.fetch_add(1, std::memory_order_relaxed);
  std::lock_guard lock(texture_lock);
  if (auto it = command_state.find(cmd); it != command_state.end()) ++it->second.passes;
}
std::atomic<int> compression_forced{-1};
// Decoded textures (RGBA8, 4 to 8 times their ASTC size; they filled 8-12 GB
// GPUs in Batman: Arkham Shadow, Asgard's Wrath 2 and Resident Evil 4) are
// stored as BC7 by default. VENTURE_TEXTURE_COMPRESSION (Settings > Runtime):
// always (1), never (0), or auto (2): once the GPU memory in use passes
// VENTURE_TEXTURE_COMPRESSION_THRESHOLD percent of the budget (default 50).
int compression_mode() {
  if (auto forced = compression_forced.load(std::memory_order_relaxed); forced >= 0) return forced;
  static const int mode = [] {
    const char* value = std::getenv("VENTURE_TEXTURE_COMPRESSION");
    if (!value) return 1;
    if (!std::strcmp(value, "never") || !std::strcmp(value, "0")) return 0;
    if (!std::strcmp(value, "auto") || !std::strcmp(value, "2")) return 2;
    return 1;
  }();
  return mode;
}
// Percent of the GPU memory budget in use past which automatic compression
// stores new textures as BC7. Textures decoded before it keep their size: at
// 50% a game fits about 2.5x the budget in decoded textures, at 90% 1.3x.
VkDeviceSize compression_threshold() {
  static const VkDeviceSize percent = [] {
    const char* value = std::getenv("VENTURE_TEXTURE_COMPRESSION_THRESHOLD");
    const long parsed = value ? std::strtol(value, nullptr, 10) : 0;
    return VkDeviceSize(parsed >= 1 && parsed <= 100 ? parsed : 50);
  }();
  return percent;
}
bool memory_budget_supported(VkPhysicalDevice physical);
std::atomic<std::int64_t> live_memory{0};
// Venture's idle decode scratch (scratch_pools), released before a refused
// allocation is retried. Recorded commands keep the scratch they use.
std::uint64_t release_idle_scratch() {
  decltype(scratch_pools) released;
  std::uint64_t bytes = 0;
  {
    std::unique_lock lock(texture_lock, std::try_to_lock);
    // A thread holding texture_lock may wait on this one; skip rather than deadlock.
    if (!lock.owns_lock()) return 0;
    released.swap(scratch_pools);
    for (auto& [device, budget] : scratch_budgets) {
      bytes += budget.bytes;
      budget = {};
    }
  }
  return bytes;
}
}  // namespace

void note_device_memory(std::int64_t delta) { live_memory.fetch_add(delta, std::memory_order_relaxed); }
std::uint64_t trim_idle_decode_buffers(VkDevice device, VkDeviceSize keep) {
  // A call on the live device owns the trim. The monitor never takes
  // Vulkan handles across device teardown or waits for a recording lock.
  std::array<std::shared_ptr<Buffer>, scratch_count_limit> removed;
  std::size_t count = 0;
  std::unique_lock lock(texture_lock, std::try_to_lock);
  if (!lock.owns_lock()) return 0;
  auto it = scratch_budgets.find(device);
  if (it == scratch_budgets.end() || it->second.bytes <= keep) return 0;
  auto& budget = it->second;
  const auto before = budget.bytes;
  for (auto& [key, pool] : scratch_pools) {
    if (key.first != device) continue;
    std::erase_if(pool.buffers, [&](auto& b) {
      if (budget.bytes <= keep || b.use_count() != 1 || count == removed.size()) return false;
      budget.bytes -= b->allocation_size;
      --budget.count;
      removed[count++] = std::move(b);
      return true;
    });
  }
  return before - budget.bytes;  // removed is destroyed after releasing the lock
}
std::uint64_t live_device_memory() { return std::uint64_t(std::max<std::int64_t>(0, live_memory.load())); }
void report_gpu_memory_failure(VkDevice device, std::string_view what, VkDeviceSize size, std::uint32_t memory_type) {
  try {
    alloc_failure::Gpu gpu;
    const auto physical = device_physical(device);
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    const bool budgeted = physical && memory_budget_supported(physical);
    if (budgeted) memory.pNext = &budget;
    auto query2 = physical ? phys<PFN_vkGetPhysicalDeviceMemoryProperties2>(physical,
        "vkGetPhysicalDeviceMemoryProperties2") : nullptr;
    if (query2) query2(physical, &memory);
    else if (physical)
      phys<PFN_vkGetPhysicalDeviceMemoryProperties>(physical, "vkGetPhysicalDeviceMemoryProperties")(
          physical, &memory.memoryProperties);
    const auto& m = memory.memoryProperties;
    if (physical && memory_type < m.memoryTypeCount) {
      const auto heap = m.memoryTypes[memory_type].heapIndex;
      gpu.known = true;
      gpu.type = memory_type;
      gpu.type_flags = m.memoryTypes[memory_type].propertyFlags;
      gpu.heap = heap;
      gpu.heap_flags = m.memoryHeaps[heap].flags;
      gpu.heap_size = m.memoryHeaps[heap].size;
      if (budgeted && query2) {
        gpu.heap_usage = budget.heapUsage[heap];
        gpu.heap_budget = budget.heapBudget[heap];
      }
      VkPhysicalDeviceProperties props{};
      phys<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &props);
      gpu.max_allocations = props.limits.maxMemoryAllocationCount;
      gpu.allocations = live_device_memory();
    }
    alloc_failure::report(gpu.known ? alloc_failure::Kind::gpu_memory : alloc_failure::Kind::gpu_object, what,
                          size, gpu.known ? &gpu : nullptr);
  } catch (...) {
    // Diagnostics must never turn a refused allocation into a worse failure.
  }
}
namespace {
bool memory_budget_supported(VkPhysicalDevice physical) {
  static std::mutex mutex;
  static std::map<VkPhysicalDevice, bool> support;
  std::lock_guard lock(mutex);
  auto [it, inserted] = support.try_emplace(physical, false);
  if (inserted) {
    auto enumerate = phys<PFN_vkEnumerateDeviceExtensionProperties>(physical,
        "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> extensions;
    if (enumerate && gfx::enumerate_vulkan(extensions, [&](std::uint32_t* n, VkExtensionProperties* p) {
          return enumerate(physical, nullptr, n, p);
        }) >= 0)
      it->second = std::ranges::any_of(extensions, [](const auto& e) {
        return std::string_view(e.extensionName) == VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
      });
  }
  return it->second;
}
// Device-local memory this process uses and the budget the driver gives it
// (VK_EXT_memory_budget); zero limit when the host cannot say. Past the budget
// the OS moves resources to system memory and frames slow down.
struct GpuMemory {
  VkDeviceSize usage = 0, limit = 0;
};
std::atomic<VkPhysicalDevice> last_physical{nullptr};
GpuMemory gpu_memory(VkPhysicalDevice physical) {
  const bool supported = memory_budget_supported(physical);
  auto query = phys<PFN_vkGetPhysicalDeviceMemoryProperties2>(physical, "vkGetPhysicalDeviceMemoryProperties2");
  if (!supported || !query) return {};
  VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
  VkPhysicalDeviceMemoryProperties2 memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
  query(physical, &memory);
  GpuMemory m;
  for (std::uint32_t i = 0; i < memory.memoryProperties.memoryHeapCount; ++i)
    if (memory.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
      m.usage += budget.heapUsage[i];
      m.limit += budget.heapBudget[i];
    }
  // VENTURE_DEBUG_GPU_HEAP_MB: Venture's own decisions see a card this small
  // (the harness's --gpu-heap-cap imitates an 8 GB card on a bigger one).
  static const VkDeviceSize heap_cap = [] {
    const char* value = std::getenv("VENTURE_DEBUG_GPU_HEAP_MB");
    const long long mb = value ? std::strtoll(value, nullptr, 10) : 0;
    return mb > 0 ? VkDeviceSize(mb) << 20 : VkDeviceSize(0);
  }();
  if (heap_cap && m.limit > heap_cap) m.limit = heap_cap;
  if (!last_physical.exchange(physical, std::memory_order_relaxed)) {
    // Once a device answers, the headroom monitor samples the latest one every
    // second, only while a device of it is alive: a game that destroys its
    // instance and makes another leaves the old handle dangling.
    memory_pressure::set_gpu_probe([](std::uint64_t& usage, std::uint64_t& budget) {
      const auto physical = last_physical.load(std::memory_order_relaxed);
      if (!physical) return false;
      GpuMemory sample;
      if (!with_live_physical(physical, [&] { sample = gpu_memory(physical); })) return false;
      usage = sample.usage;
      budget = sample.limit;
      return sample.limit != 0;
    });
  }
  // Each whole GiB crossed, up or down, goes to the log: a few lines per run
  // that show in a debug report whether GPU memory grows with each level.
  static std::atomic<VkDeviceSize> logged_gib{0};
  if (const auto gib = m.usage >> 30; m.limit && logged_gib.exchange(gib) != gib)
    log::info("vulkan", "GPU memory in use: {} of {} MiB", m.usage >> 20, m.limit >> 20);
  return m;
}
// Samples GPU memory at most once a second as images are created, so its log
// lines appear whatever the compression mode.
void watch_gpu_memory(VkPhysicalDevice physical) {
  static std::atomic<std::int64_t> next{0};
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  auto due = next.load(std::memory_order_relaxed);
  if (now < due || !next.compare_exchange_strong(due, now + 1, std::memory_order_relaxed)) return;
  gpu_memory(physical);
}
// Whether `incoming` more bytes would take device-local memory past the
// threshold share of the budget.
bool memory_pressure(VkPhysicalDevice physical, VkDeviceSize incoming) {
  // Once a texture allocation was refused, smaller storage is the fallback
  // whatever the budget reads (a commit limit leaves VRAM looking free).
  if (texture_memory_refused()) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true))
      log::info("vulkan", "A texture allocation was refused; new textures are stored as BC7 (quarter size)");
    return true;
  }
  // Little allocatable memory left on the host (commit on Windows) or GPU memory
  // near its budget: compress from now on, whatever the threshold says.
  if (venture::memory_pressure::level() >= venture::memory_pressure::Level::tight) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true))
      log::info("vulkan", "Memory pressure: new textures are stored as BC7 (quarter size)");
    return true;
  }
  const auto [usage, limit] = gpu_memory(physical);
  if (!limit || usage + incoming <= limit / 100 * compression_threshold()) return false;
  static std::atomic<bool> reported{false};
  if (!reported.exchange(true))
    log::info("vulkan", "GPU memory {}% used ({} of {} MiB); new textures are stored as BC7 (quarter size)",
              compression_threshold(), usage >> 20, limit >> 20);
  return true;
}
// BC7 storage needs a 2D image, the BC feature (enabled with the device when
// supported, host_texture_features) and 256-invocation encode groups.
bool compressible(VkPhysicalDevice physical, const VkImageCreateInfo& host) {
  if (host.imageType != VK_IMAGE_TYPE_2D) return false;
  // An entry point the host lacks (a minimal or mock driver) means no compression.
  auto get_features = phys<PFN_vkGetPhysicalDeviceFeatures>(physical, "vkGetPhysicalDeviceFeatures");
  auto get_properties = phys<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties");
  auto get_limits = phys<PFN_vkGetPhysicalDeviceImageFormatProperties>(physical, "vkGetPhysicalDeviceImageFormatProperties");
  if (!get_features || !get_properties || !get_limits) return false;
  VkPhysicalDeviceFeatures features{};
  get_features(physical, &features);
  VkPhysicalDeviceProperties props{};
  get_properties(physical, &props);
  if (!features.textureCompressionBC || props.limits.maxComputeWorkGroupInvocations < 256 ||
      props.limits.maxComputeWorkGroupSize[0] < 16 || props.limits.maxComputeWorkGroupSize[1] < 16)
    return false;
  VkImageFormatProperties limits{};
  return get_limits(physical, host.format, host.imageType, host.tiling, host.usage, host.flags, &limits) == VK_SUCCESS &&
         host.extent.width <= limits.maxExtent.width && host.extent.height <= limits.maxExtent.height &&
         host.mipLevels <= limits.maxMipLevels && host.arrayLayers <= limits.maxArrayLayers;
}
// Diagnostic: VENTURE_VULKAN_MEMORY_CENSUS=1 logs, every 10 s, the guest's
// device memory and what its images hold, by kind, to show where VRAM goes.
namespace census {
enum Kind { msaa, depth, attachment, sampled, other, decoded, kinds };
constexpr const char* names[kinds] = {"msaa", "depth", "attachment", "sampled", "other", "decoded"};
struct State {
  std::mutex mutex;
  std::map<VkImage, Kind> pending;
  std::map<VkImage, std::pair<Kind, VkDeviceSize>> bound;
  std::map<VkDeviceMemory, std::pair<VkDeviceSize, bool>> memories;
  std::array<VkDeviceSize, kinds> bytes{};
  std::array<std::size_t, kinds> count{};
  VkDeviceSize local = 0, host = 0;
  std::jthread reporter;
};
bool enabled() {
  static const bool on = [] {
    const char* v = std::getenv("VENTURE_VULKAN_MEMORY_CENSUS");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return on;
}
State& state() {
  static State s;
  static std::once_flag started;
  std::call_once(started, [] {
    s.reporter = std::jthread([](std::stop_token stop) {
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        std::lock_guard lock(s.mutex);
        std::string kinds_text;
        for (int k = 0; k < kinds; ++k)
          kinds_text += std::format(" {}={:.0f}MiB/{}", names[k], double(s.bytes[k]) / 1048576, s.count[k]);
        log::info("vulkan-census", "device-local={:.0f}MiB host={:.0f}MiB images:{}", double(s.local) / 1048576,
                  double(s.host) / 1048576, kinds_text);
      }
    });
  });
  return s;
}
Kind classify(const VkImageCreateInfo& info) {
  if (info.samples > VK_SAMPLE_COUNT_1_BIT) return msaa;
  if (info.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) return depth;
  if (info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) return attachment;
  if (info.usage & VK_IMAGE_USAGE_SAMPLED_BIT) return sampled;
  return other;
}
void created(VkImage image, Kind kind) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  s.pending[image] = kind;
}
void bound(VkDevice d, VkImage image, VkDeviceSize size = 0) {
  auto& s = state();
  if (!size) {
    VkMemoryRequirements requirements{};
    vk<PFN_vkGetImageMemoryRequirements>(d, "vkGetImageMemoryRequirements")(d, image, &requirements);
    size = requirements.size;
  }
  std::lock_guard lock(s.mutex);
  auto it = s.pending.find(image);
  if (it == s.pending.end()) return;
  s.bound[image] = {it->second, size};
  s.bytes[it->second] += size;
  ++s.count[it->second];
  s.pending.erase(it);
}
void destroyed(VkImage image) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  s.pending.erase(image);
  if (auto it = s.bound.find(image); it != s.bound.end()) {
    s.bytes[it->second.first] -= it->second.second;
    --s.count[it->second.first];
    s.bound.erase(it);
  }
}
}  // namespace census

// Both maintenance4 and live-image queries describe the guest reservation.
// An optimal image keeps its blocks and decoded planes in private allocations,
// so one alignment unit is enough. A mapped linear image needs its full size.
void guest_image_requirements(VkImageTiling tiling, VkMemoryRequirements& requirements) {
  if (tiling == VK_IMAGE_TILING_OPTIMAL)
    requirements.size = std::max<VkDeviceSize>(requirements.alignment, 1);
}

VkResult VKAPI_CALL create_image(VkDevice d, const VkImageCreateInfo* info,
                                 const VkAllocationCallbacks* alloc, VkImage* out) {
  const auto physical = device_physical(d);
  if (!info || !out) return VK_ERROR_INITIALIZATION_FAILED;
  if (!supported_sample_count(physical, *info)) return VK_ERROR_VALIDATION_FAILED;
  watch_gpu_memory(physical);
  if (venture::memory_pressure::level() != venture::memory_pressure::Level::normal) {
    const auto returned = trim_idle_decode_buffers(d, reserved_scratch_limit);
    if (returned >= (1u << 20))
      log::info("memory", "Returned {} MiB of idle decode buffers to the texture allocator", returned >> 20);
  }
  if (!emulated_image(physical, *info)) {
    const auto guest_depth = take_guest_depth_format(info->format);
    // The explicit multiview resolve layer adds transfer usage to native
    // color attachments and tracks their views for the end of the pass.
    auto result = next_dev<PFN_vkCreateImage, "vkCreateImage">(d)(d, info, alloc, out);
    if (result == VK_SUCCESS && guest_depth != VK_FORMAT_UNDEFINED) {
      std::lock_guard lock(texture_lock);
      depth_aliases[*out] = d;
    }
    // A native compressed image's block geometry, for copies with a decoded image of its class.
    if (result == VK_SUCCESS && texture_format(info->format)) {
      std::lock_guard lock(texture_lock);
      native_blocks[*out] = texture_format(info->format);
    }
    if (result == VK_SUCCESS && census::enabled()) {
      census::created(*out, census::classify(*info));
      if (std::uint64_t(info->extent.width) * info->extent.height * info->arrayLayers * info->samples >= (8u << 20))
        log::info("vulkan-census", "large image format={} {}x{}x{} samples={} usage={:#x} flags={:#x}",
                  int(info->format), info->extent.width, info->extent.height, info->arrayLayers,
                  unsigned(info->samples), info->usage, info->flags);
    }
    return result;
  }
  auto create = vk<PFN_vkCreateImage>(d, "vkCreateImage");
  auto img = std::make_shared<Image>();
  VkImageCreateInfo host{};
  if (!image_storage(*info, &host, &img->storage)) {
    log::error("vulkan", "unsupported emulated compressed image: format={} type={} extent={}x{}x{} "
                        "mips={} layers={} samples={} tiling={} usage={:#x} flags={:#x} chain={}",
               int(info->format), int(info->imageType), info->extent.width, info->extent.height,
               info->extent.depth, info->mipLevels, info->arrayLayers, unsigned(info->samples),
               int(info->tiling), info->usage, info->flags,
               info->pNext ? int(static_cast<const VkBaseInStructure*>(info->pNext)->sType) : -1);
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
  }
  if (info->tiling == VK_IMAGE_TILING_LINEAR) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true))
      log::warn("vulkan", "Linear compressed image (format {}) is stored as an optimal decoded image; "
                          "CPU access to its memory does not reach it", int(info->format));
  } else if (!emulated(physical, info->format)) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true))
      log::info("vulkan", "The host samples format {} but refuses a {}x{}x{} image of type {} usage={:#x} "
                          "flags={:#x}; images it refuses are decoded", int(info->format), info->extent.width,
                info->extent.height, info->extent.depth, int(info->imageType), info->usage, info->flags);
  }
  if (const auto mode = compression_mode(); mode != 0) {
    // BC7 changes only the backing and view formats. Keep the selected
    // planes and decoder inputs, including any restricted view list.
    auto compressed = host;
    compressed.format = bc7_storage_format(host.format);
    const bool shaped = bc7_format(compressed.format);
    if (mode == 1 && !(shaped && compressible(physical, compressed))) {
      static std::atomic<int> reported{0};
      if (reported.fetch_add(1) < 4)
        log::info("vulkan", "Texture format {} {}x{} usage={:#x} flags={:#x} stays decoded: {}", int(info->format),
                  info->extent.width, info->extent.height, info->usage, info->flags,
                  shaped ? "host cannot store it as BC7" : "no BC7 plane for this format");
    }
    if (shaped && compressible(physical, compressed) &&
        (mode == 1 || memory_pressure(physical, decoded_size(*info, img->storage)))) {
      static std::atomic<bool> reported{false};
      if (!reported.exchange(true))
        log::info("vulkan", "Storing decoded textures as BC7 from a {}x{} texture on ({})",
                  info->extent.width, info->extent.height, mode == 1 ? "always" : "GPU memory threshold");
      use_bc7_storage(img->storage);
      host = compressed;
    }
  }
  img->device = d;
  img->format = texture_format(info->format);
  img->info = *info;
  img->info.pNext = nullptr;
  for (std::uint32_t mip = 0; mip < info->mipLevels; ++mip) {
    img->mip_offsets.push_back(img->layer_stride);
    img->layer_stride += slice_bytes(*img, mip) * mip_depth(*img, mip);
  }
  const auto size = img->layer_stride * info->arrayLayers;
  VkPhysicalDeviceProperties props{};
  phys<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &props);
  for (const auto& plane : img->storage.planes())
    if (VkDeviceSize(info->extent.width) * info->extent.height * plane.texel_bytes >
        props.limits.maxStorageBufferRange)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  if (!size || size > props.limits.maxStorageBufferRange) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  auto families = device_queue_families(d);
  auto private_info = *info;
  {
    std::lock_guard lock(texture_lock);
    if (lazy_devices.contains(d) && families.size() > 1) {
      private_info.sharingMode = VK_SHARING_MODE_CONCURRENT;
      private_info.queueFamilyIndexCount = std::uint32_t(families.size());
      private_info.pQueueFamilyIndices = families.data();
      img->shadow_concurrent = true;
    }
  }
  img->source_size = size;
  if (private_info.sharingMode == VK_SHARING_MODE_CONCURRENT)
    img->source_families.assign(private_info.pQueueFamilyIndices,
        private_info.pQueueFamilyIndices + private_info.queueFamilyIndexCount);
  // Recreated exclusive buffers cannot inherit an old queue-family ownership
  // transfer. Multi-family devices use concurrent private shadows; otherwise
  // leave that source on its original backing.
  {
    std::lock_guard lock(texture_lock);
    // A private queue guarantees device-local restore when every mapped pool
    // is exhausted, without submitting behind unresolved guest semaphore waits.
    img->pageable_source = pageable_sources_enabled() && lazy_devices.contains(d) &&
        (private_info.sharingMode == VK_SHARING_MODE_CONCURRENT || families.size() == 1);
  }
  if (img->pageable_source) {
    auto r = make_buffer(d, size, &private_info, img->shadow, true, true, true);
    if (r == VK_ERROR_DEVICE_LOST) return r;
    if (r != VK_SUCCESS) {
      // Absence/exhaustion of compatible cached staging must not reject an
      // image the original device-local path can back. Never retire this one.
      img->shadow.reset();
      img->pageable_source = false;
    }
  }
  if (!img->pageable_source)
    if (auto r = make_buffer(d, size, &private_info, img->shadow); r != VK_SUCCESS) return r;
  vk<PFN_vkGetBufferMemoryRequirements>(d, "vkGetBufferMemoryRequirements")(
      d, img->shadow->buffer, &img->guest_requirements);
  guest_image_requirements(info->tiling, img->guest_requirements);
  if (img->pageable_source) {
    img->source_used = std::chrono::steady_clock::now();
    have_pageable_sources.store(true, std::memory_order_relaxed);
    register_pipeline_exit();
  }
  const auto planes = img->storage.planes();
  for (std::size_t i = 1; i < planes.size(); ++i) {
    auto companion = std::make_unique<Companion>();
    companion->device = d;
    companion->destroy_image = vk<PFN_vkDestroyImage>(d, "vkDestroyImage");
    companion->free_memory = vk<PFN_vkFreeMemory>(d, "vkFreeMemory");
    auto ci = host;
    if (img->shadow_concurrent) {
      ci.sharingMode = private_info.sharingMode;
      ci.queueFamilyIndexCount = private_info.queueFamilyIndexCount;
      ci.pQueueFamilyIndices = private_info.pQueueFamilyIndices;
    }
    ci.format = planes[i].format;
    ci.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    bool lazy = false;
    if (auto r = try_lazy_companion(d, ci, *companion, lazy); r != VK_SUCCESS) return r;
    if (lazy) { img->companions.push_back(std::move(companion)); continue; }
    if (auto r = create(d, &ci, nullptr, &companion->image); r != VK_SUCCESS) return r;
    if (auto r = bind_decoded_image(d, companion->image, companion->decoded_allocation); r != VK_SUCCESS)
      return r;
    img->companions.push_back(std::move(companion));
  }
  auto result = create(d, &host, alloc, out);
  if (result == VK_SUCCESS) {
    img->image = *out;
    if (census::enabled()) census::created(*out, census::decoded);
    std::lock_guard lock(texture_lock);
    if (!img->companions.empty()) companion_images.add(*out);
    images[*out] = std::move(img);
  }
  return result;
}
// An emulated image's layout is its raw blocks, layer-major then mip, which
// its memory requirements cover (a LINEAR image's mapped reads stay in range).
void VKAPI_CALL subresource_layout(VkDevice d, VkImage handle, const VkImageSubresource* sub,
                                   VkSubresourceLayout* out) {
  if (auto img = image(handle); img && sub && out && sub->mipLevel < img->info.mipLevels &&
                                sub->arrayLayer < img->info.arrayLayers) {
    const auto slice = slice_bytes(*img, sub->mipLevel);
    *out = {raw_offset(*img, sub->mipLevel, sub->arrayLayer), slice * mip_depth(*img, sub->mipLevel),
            VkDeviceSize(ceil_div(mip_extent(*img, sub->mipLevel).width, img->format.width)) *
                img->format.block_bytes,
            img->layer_stride, slice};
    return;
  }
  vk<PFN_vkGetImageSubresourceLayout>(d, "vkGetImageSubresourceLayout")(d, handle, sub, out);
}
void VKAPI_CALL destroy_image(VkDevice d, VkImage handle, const VkAllocationCallbacks* alloc) {
  // Forget the record before the host frees the handle: once it is freed, a
  // concurrent vkCreateImage may receive the same value and register its own
  // record. The shadow buffer outlives the host image.
  std::shared_ptr<Image> removed;
  {
    std::lock_guard lock(texture_lock);
    auto it = images.find(handle);
    if (it != images.end()) {
      removed = std::move(it->second);
      if (removed->retained) removed->retained->cancelled.store(true, std::memory_order_release);
      images.erase(it);
      if (images.empty()) companion_images.clear();
    }
    depth_aliases.erase(handle);
    native_blocks.erase(handle);
  }
  if (census::enabled()) census::destroyed(handle);
  vk<PFN_vkDestroyImage>(d, "vkDestroyImage")(d, handle, alloc);
}
void VKAPI_CALL image_requirements(VkDevice d, VkImage handle, VkMemoryRequirements* out) {
  if (auto img = image(handle)) { *out = img->guest_requirements; return; }
  vk<PFN_vkGetImageMemoryRequirements>(d, "vkGetImageMemoryRequirements")(d, handle, out);
}
void private_dedicated_requirements(void* chain) {
  for (auto* p = static_cast<VkBaseOutStructure*>(chain); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
      auto& dedicated = *reinterpret_cast<VkMemoryDedicatedRequirements*>(p);
      dedicated.prefersDedicatedAllocation = dedicated.requiresDedicatedAllocation = VK_FALSE;
    }
}
void VKAPI_CALL image_requirements2(VkDevice d, const VkImageMemoryRequirementsInfo2* info,
                                    VkMemoryRequirements2* out) {
  if (auto img = image(info->image)) {
    out->memoryRequirements = img->guest_requirements;
    private_dedicated_requirements(out->pNext);
    return;
  }
  vk<PFN_vkGetImageMemoryRequirements2>(d, "vkGetImageMemoryRequirements2")(d, info, out);
}
// Called with binding_mutex held. A guest can create a view before its
// first bind. Vulkan requires the host image to be backed by then, and
// Venture owns that backing independently of the guest's allocation.
VkResult ensure_decoded_memory(VkDevice d, Image& img) {
  if (img.decoded_allocation) return VK_SUCCESS;
  const auto result = bind_decoded_image(d, img.image, img.decoded_allocation);
  if (result == VK_SUCCESS && census::enabled()) census::bound(d, img.image);
  return result;
}
VkResult bind_private_image(VkDevice d, const std::shared_ptr<Image>& img) {
  // Serialize only competing binds of this image, never unrelated texture
  // creation or command recording while the driver allocates pooled memory.
  std::lock_guard lock(img->binding_mutex);
  if (img->guest_bound.load(std::memory_order_relaxed)) return VK_ERROR_VALIDATION_FAILED;
  if (auto r = ensure_decoded_memory(d, *img); r != VK_SUCCESS) return r;
  img->guest_bound.store(true, std::memory_order_release);
  return VK_SUCCESS;
}
VkResult VKAPI_CALL bind_image(VkDevice d, VkImage handle, VkDeviceMemory memory, VkDeviceSize offset) {
  if (auto img = image(handle)) return bind_private_image(d, img);
  const auto result = vk<PFN_vkBindImageMemory>(d, "vkBindImageMemory")(d, handle, memory, offset);
  if (result == VK_SUCCESS && census::enabled()) census::bound(d, handle);
  return result;
}
VkResult VKAPI_CALL bind_images(VkDevice d, std::uint32_t count, const VkBindImageMemoryInfo* infos) {
  bool translated = false;
  for (std::uint32_t i = 0; i < count; ++i) translated |= bool(image(infos[i].image));
  if (!translated) {
    const auto result = vk<PFN_vkBindImageMemory2>(d, "vkBindImageMemory2")(d, count, infos);
    if (result == VK_SUCCESS && census::enabled())
      for (std::uint32_t i = 0; i < count; ++i) census::bound(d, infos[i].image);
    return result;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& info = infos[i];
    VkResult result;
    if (auto img = image(info.image)) {
      // Disjoint, external, and sparse images are not advertised by this
      // compressed-image translator and cannot reach this binding path.
      if (info.pNext) return VK_ERROR_FEATURE_NOT_PRESENT;
      result = bind_private_image(d, img);
    } else {
      result = vk<PFN_vkBindImageMemory2>(d, "vkBindImageMemory2")(d, 1, &info);
      if (result == VK_SUCCESS && census::enabled()) census::bound(d, info.image);
    }
    if (result != VK_SUCCESS) return result;
  }
  return VK_SUCCESS;
}
// Quest memory is all CPU-visible and device-local, so games put their staging and
// per-frame buffers in a DEVICE_LOCAL|HOST_VISIBLE type. On a discrete GPU without Resizable
// BAR that type is a 256 MiB window that the VR runtime and streamer share; once it is full the
// game's request is refused and the game quits (Pinball FX VR on an RTX 4060 under Virtual
// Desktop). The request is placed in system memory with the same host properties instead,
// when buffers of every usage accept that type (images in that type are not covered: their
// allowed types are not known before they are bound).
VkResult allocate_guest_bar_fallback(VkDevice d, const VkMemoryAllocateInfo& info, const VkAllocationCallbacks* alloc,
                                     VkDeviceMemory* out, VkResult failure) {
  for (auto* link = static_cast<const VkBaseInStructure*>(info.pNext); link; link = link->pNext) {
    if (link->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO ||
        link->sType == VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT)
      continue;
    if (link->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO &&
        !reinterpret_cast<const VkMemoryDedicatedAllocateInfo*>(link)->image)
      continue;
    return failure;  // dedicated images, imports and exports keep their own type
  }
  VkPhysicalDeviceMemoryProperties memory{};
  const auto physical = device_physical(d);
  phys<PFN_vkGetPhysicalDeviceMemoryProperties>(physical, "vkGetPhysicalDeviceMemoryProperties")(physical, &memory);
  if (gfx::bar_fallback_memory_type(memory, info.memoryTypeIndex, ~0u) == memory.memoryTypeCount) return failure;
  // The types a buffer of any usage may use.
  VkBufferCreateInfo probe{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  probe.size = 256;
  probe.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
  VkBuffer buffer{};
  if (vk<PFN_vkCreateBuffer>(d, "vkCreateBuffer")(d, &probe, nullptr, &buffer) != VK_SUCCESS) return failure;
  VkMemoryRequirements req{};
  vk<PFN_vkGetBufferMemoryRequirements>(d, "vkGetBufferMemoryRequirements")(d, buffer, &req);
  vk<PFN_vkDestroyBuffer>(d, "vkDestroyBuffer")(d, buffer, nullptr);
  const auto type = gfx::bar_fallback_memory_type(memory, info.memoryTypeIndex, req.memoryTypeBits);
  if (type == memory.memoryTypeCount) return failure;
  auto copy = info;
  copy.memoryTypeIndex = type;
  const auto result = vk<PFN_vkAllocateMemory>(d, "vkAllocateMemory")(d, &copy, alloc, out);
  static std::atomic<bool> noted{false};
  if (result == VK_SUCCESS && !noted.exchange(true))
    log::warn("vulkan", "CPU-visible GPU memory is full (no Resizable BAR); the game's mapped buffers now also use "
                        "system memory (memory type {} instead of {})", type, info.memoryTypeIndex);
  return result == VK_SUCCESS ? result : failure;
}
VkResult VKAPI_CALL allocate_guest_memory(VkDevice d, const VkMemoryAllocateInfo* info,
                                          const VkAllocationCallbacks* alloc, VkDeviceMemory* out) {
  auto copy = *info;
  auto* link = reinterpret_cast<VkBaseOutStructure*>(&copy);
  while (link->pNext) {
    auto* next = link->pNext;
    if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO &&
        image(reinterpret_cast<const VkMemoryDedicatedAllocateInfo*>(next)->image)) {
      // The host image is backed separately. Keep the guest's dedicated
      // reservation, without dedicating that smaller allocation to an RGBA image.
      link->pNext = next->pNext;
    } else link = next;
  }
  auto result = vk<PFN_vkAllocateMemory>(d, "vkAllocateMemory")(d, &copy, alloc, out);
  if (out_of_memory_result(result)) result = allocate_guest_bar_fallback(d, copy, alloc, out, result);
  if (result == VK_SUCCESS) note_device_memory(1);
  // The guest receives the error as the API defines; the log says why.
  else if (out_of_memory_result(result))
    report_gpu_memory_failure(d, "the game's vkAllocateMemory", info->allocationSize, info->memoryTypeIndex);
  if (result == VK_SUCCESS && census::enabled()) {
    VkPhysicalDeviceMemoryProperties props{};
    const auto physical = device_physical(d);
    phys<PFN_vkGetPhysicalDeviceMemoryProperties>(physical, "vkGetPhysicalDeviceMemoryProperties")(physical, &props);
    const bool local = props.memoryTypes[info->memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    auto& s = census::state();
    std::lock_guard lock(s.mutex);
    s.memories[*out] = {info->allocationSize, local};
    (local ? s.local : s.host) += info->allocationSize;
  }
  return result;
}
void VKAPI_CALL free_guest_memory(VkDevice d, VkDeviceMemory memory, const VkAllocationCallbacks* alloc) {
  if (census::enabled() && memory) {
    auto& s = census::state();
    std::lock_guard lock(s.mutex);
    if (auto it = s.memories.find(memory); it != s.memories.end()) {
      (it->second.second ? s.local : s.host) -= it->second.first;
      s.memories.erase(it);
    }
  }
  if (memory) note_device_memory(-1);
  vk<PFN_vkFreeMemory>(d, "vkFreeMemory")(d, memory, alloc);
}
VkResult VKAPI_CALL create_view(VkDevice d, const VkImageViewCreateInfo* info,
                                const VkAllocationCallbacks* alloc, VkImageView* out) {
  auto copy = *info;
  if (!info->image) {
    // VrApi answers the foveation query with success and no image (vrapi/vulkan_images.cpp);
    // some engines create their R8G8 density view of that handle regardless (The Climb). A
    // full-density image stands in, rendering at full rate. Any other view of a null image is
    // invalid usage that would fault in the driver: refuse it.
    const bool density = info->format == VK_FORMAT_R8G8_UNORM &&
        (info->viewType == VK_IMAGE_VIEW_TYPE_2D || info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    const auto& range = info->subresourceRange;
    const auto layers = range.layerCount == VK_REMAINING_ARRAY_LAYERS ? std::max(2u, range.baseArrayLayer + 1)
                                                                       : range.baseArrayLayer + range.layerCount;
    if (density) copy.image = null_view_density_image(d, layers);
    if (!copy.image) {
      log::error("vulkan", "vkCreateImageView on a null image (format {}, view type {}) refused",
                 int(info->format), int(info->viewType));
      return VK_ERROR_INITIALIZATION_FAILED;
    }
    static std::once_flag noted;
    std::call_once(noted, [] {
      log::info("vulkan", "A density view of a null image uses a full-density image (empty VrApi foveation answer)");
    });
    return vk<PFN_vkCreateImageView>(d, "vkCreateImageView")(d, &copy, alloc, out);
  }
  if (auto img = image(info->image)) {
    // The chain is the call's translated copy. Usage and min-LOD apply to the
    // decoded view unchanged. Consume ASTC decode precision before forwarding
    // to the non-ASTC host view, selecting its matching decoded plane below.
    int unsupported = -1;
    bool has_usage = false;
    VkFormat decode_mode = VK_FORMAT_UNDEFINED;
    auto* link = reinterpret_cast<VkBaseOutStructure*>(&copy);
    while (link->pNext) {
      auto* next = link->pNext;
      if (next->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_ASTC_DECODE_MODE_EXT) {
        decode_mode = reinterpret_cast<VkImageViewASTCDecodeModeEXT*>(next)->decodeMode;
        link->pNext = next->pNext;
        continue;
      }
      if (next->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) {
        // The host image has no input-attachment usage for a view to name.
        has_usage = true;
        reinterpret_cast<VkImageViewUsageCreateInfo*>(next)->usage &= ~unusable_usage;
      }
      if (next->sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO &&
          next->sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT && unsupported < 0)
        unsupported = int(next->sType);
      link = next;
    }
    auto view = unsupported >= 0 ? std::nullopt : texture_view(img->storage, copy.format, decode_mode);
    if (!view) {
      log::error("vulkan", "unsupported view of emulated compressed image: image format={} view format={} chain={}",
                 int(img->format.compressed), int(copy.format), unsupported);
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    copy.image = img->plane(view->plane);
    copy.format = view->format;
    if (!view->plane && !img->guest_bound.load(std::memory_order_acquire)) {
      std::lock_guard lock(img->binding_mutex);
      if (auto r = ensure_decoded_memory(d, *img); r != VK_SUCCESS) return r;
    }
    if (view->plane && img->companions[view->plane - 1]->lazy) {
      // Cancel/reclaim retirement before the activation path takes texture_lock.
      std::shared_ptr<Buffer> source;
      try { source = source_buffer(img); }
      catch (const TextureFailure& failure) { return failure.result; }
      std::lock_guard lock(texture_lock);
      if (auto r = materialize_companion(img, view->plane); r != VK_SUCCESS) return r;
      // The private UNORM storage view needs STORAGE usage; a guest SRGB
      // sampling view must not inherit that unsupported usage bit.
      VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
      if (!has_usage) {
        usage.usage = img->info.usage & ~unusable_usage;
        usage.pNext = copy.pNext;
        copy.pNext = &usage;
      }
      auto r = vk<PFN_vkCreateImageView>(d, "vkCreateImageView")(d, &copy, alloc, out);
      if (r == VK_SUCCESS) {
        companion_views[{d, *out}] = img;
        companion_view_count.store(companion_views.size(), std::memory_order_release);
      }
      return r;
    }
  }
  return next_dev<PFN_vkCreateImageView, "vkCreateImageView">(d)(d, &copy, alloc, out);
}
void VKAPI_CALL destroy_view(VkDevice d, VkImageView view, const VkAllocationCallbacks* alloc) {
  if (companion_view_count.load(std::memory_order_acquire)) {
    std::lock_guard lock(texture_lock);
    if (companion_views.erase({d, view}))
      companion_view_count.store(companion_views.size(), std::memory_order_release);
  }
  next_dev<PFN_vkDestroyImageView, "vkDestroyImageView">(d)(d, view, alloc);
}
void VKAPI_CALL device_image_requirements(VkDevice d, const VkDeviceImageMemoryRequirements* info,
                                         VkMemoryRequirements2* out) {
  if (emulated_image(device_physical(d), *info->pCreateInfo)) {
    if (!image_storage(*info->pCreateInfo)) {
      // vkCreateImage refuses this descriptor too; report nothing to bind.
      log::error("vulkan", "memory requirements for unsupported emulated compressed image format={}",
                 int(info->pCreateInfo->format));
      out->memoryRequirements = {};
      return;
    }
    Image layout;
    layout.info = *info->pCreateInfo;
    layout.format = texture_format(layout.info.format);
    VkDeviceSize size = 0;
    for (std::uint32_t mip = 0; mip < layout.info.mipLevels; ++mip)
      size += slice_bytes(layout, mip) * mip_depth(layout, mip);
    size *= layout.info.arrayLayers;
    const auto ci = texture_buffer_info(size, &layout.info, texture_buffer_address(d) != nullptr);
    // Maintenance4 also provides the matching buffer query. Ask for the
    // shadow's requirements without creating a temporary driver object.
    VkDeviceBufferMemoryRequirements query{VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS};
    query.pCreateInfo = &ci;
    VkMemoryRequirements2 shadow{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    vk<PFN_vkGetDeviceBufferMemoryRequirements>(d, "vkGetDeviceBufferMemoryRequirements")(d, &query, &shadow);
    out->memoryRequirements = shadow.memoryRequirements;
    guest_image_requirements(layout.info.tiling, out->memoryRequirements);
    private_dedicated_requirements(out->pNext);
    return;
  }
  vk<PFN_vkGetDeviceImageMemoryRequirements>(d, "vkGetDeviceImageMemoryRequirements")(d, info, out);
}
void VKAPI_CALL device_sparse_requirements(VkDevice d, const VkDeviceImageMemoryRequirements* info,
                                          std::uint32_t* count, VkSparseImageMemoryRequirements2* out) {
  if (emulated_image(device_physical(d), *info->pCreateInfo)) {
    *count = 0;  // No sparse residency properties for an emulated format.
    return;
  }
  vk<PFN_vkGetDeviceImageSparseMemoryRequirements>(d, "vkGetDeviceImageSparseMemoryRequirements")(d, info, count,
                                                                                              out);
}
bool depth_alias(VkImage handle) {
  std::lock_guard lock(texture_lock);
  return depth_aliases.contains(handle);
}
struct DepthConversion {
  std::shared_ptr<Pipeline> pipeline;
  std::shared_ptr<Buffer> words;
  VkDescriptorPool pool{};
  PFN_vkDestroyDescriptorPool destroy_pool{};
  ~DepthConversion() {
    if (pool) destroy_pool(pipeline->device, pool, nullptr);
  }
};
// Tightly packed words of a depth buffer-image copy region in private scratch,
// and the copies between them and the guest buffer's rows and slices.
struct DepthRegion {
  std::uint32_t words;
  std::vector<VkBufferCopy> rows;  // guest offset in srcOffset, scratch offset in dstOffset
};
DepthRegion depth_region(const VkBufferImageCopy& r) {
  const auto width = r.imageExtent.width, height = r.imageExtent.height;
  const auto row = r.bufferRowLength ? r.bufferRowLength : width;
  const auto rows = r.bufferImageHeight ? r.bufferImageHeight : height;
  const auto slices = r.imageSubresource.layerCount * r.imageExtent.depth;
  DepthRegion region{width * height * slices, {}};
  if (row == width && rows == height) {
    region.rows.push_back({r.bufferOffset, 0, VkDeviceSize(region.words) * 4});
    return region;
  }
  for (std::uint32_t k = 0; k < slices; ++k)
    for (std::uint32_t y = 0; y < height; ++y)
      region.rows.push_back({r.bufferOffset + (VkDeviceSize(k) * rows + y) * row * 4,
                             (VkDeviceSize(k) * height + y) * width * 4, VkDeviceSize(width) * 4});
  return region;
}
// Multiply in 64 bits before limiting to the copy size. A device limit
// of 2^26 groups would otherwise wrap the step to zero and stall recording.
constexpr std::uint32_t depth_batch_words(std::uint32_t max_groups, std::uint32_t count) {
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(std::uint64_t(max_groups) * 64, count));
}
static_assert(depth_batch_words(65535, 65535 * 64 + 1) == 65535 * 64);
static_assert(depth_batch_words(1u << 26, 65) == 65);
static_assert(depth_batch_words(UINT32_MAX, 1) == 1);

// Converts scratch words between the guest's D24 buffer layout and the host's
// D32 float layout, ordered after the transfer that filled them and before the
// transfer that consumes them.
void convert_depth(VkCommandBuffer cmd, const std::shared_ptr<Buffer>& words, std::uint32_t count, bool to_unorm) {
  const auto d = command_device(cmd);
  if (!command_supports_compute(cmd))
    throw std::runtime_error("24-bit depth buffer copies on this host require a compute-capable queue family");
  auto conversion = std::make_shared<DepthConversion>();
  conversion->pipeline = image_pipeline(d, depth_mode);
  conversion->words = words;
  conversion->destroy_pool = vk<PFN_vkDestroyDescriptorPool>(d, "vkDestroyDescriptorPool");
  auto& p = *conversion->pipeline;
  VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = 1;
  pi.poolSizeCount = 1;
  pi.pPoolSizes = &size;
  checked(vk<PFN_vkCreateDescriptorPool>(d, "vkCreateDescriptorPool")(d, &pi, nullptr, &conversion->pool));
  {
    std::lock_guard lock(texture_lock);
    command_state[cmd].resources.push_back(conversion);
  }
  count_pass(depth_passes, cmd);
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = conversion->pool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &p.descriptors;
  VkDescriptorSet set{};
  checked(vk<PFN_vkAllocateDescriptorSets>(d, "vkAllocateDescriptorSets")(d, &ai, &set));
  VkDescriptorBufferInfo buffer{words->buffer, 0, VkDeviceSize(count) * 4};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = set;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &buffer;
  vk<PFN_vkUpdateDescriptorSets>(d, "vkUpdateDescriptorSets")(d, 1, &write, 0, nullptr);
  VkPhysicalDeviceProperties props{};
  const auto physical = device_physical(d);
  phys<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &props);
  const auto step = depth_batch_words(props.limits.maxComputeWorkGroupCount[0], count);
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
  FaultPass pass(cmd, {fault_markers::PassKind::depth_conversion,
                       to_unorm ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_X8_D24_UNORM_PACK32,
                       to_unorm ? VK_FORMAT_X8_D24_UNORM_PACK32 : VK_FORMAT_D32_SFLOAT, count, 1, 0,
                       VkDeviceSize(count) * 4, {ceil_div(step, 64), 1, 1}});
  vk<PFN_vkCmdBindPipeline>(d, "vkCmdBindPipeline")(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
  vk<PFN_vkCmdBindDescriptorSets>(d, "vkCmdBindDescriptorSets")(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout,
                                                                0, 1, &set, 0, nullptr);
  for (std::uint32_t base = 0; base < count;) {
    const auto n = std::min(step, count - base);
    const std::uint32_t push[3] = {base, count, to_unorm ? 1u : 0u};
    vk<PFN_vkCmdPushConstants>(d, "vkCmdPushConstants")(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                                        sizeof(push), push);
    vk<PFN_vkCmdDispatch>(d, "vkCmdDispatch")(cmd, ceil_div(n, 64), 1, 1);
    base += n;
  }
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  restore_compute(cmd);
}
// Buffer copies of an aliased image's depth aspect: the guest's words are
// packed 24-bit UNORM, the host image's 32-bit float. Stencil is identical.
void copy_buffer_depth(VkCommandBuffer cmd, VkBuffer source, VkImage dest, VkImageLayout layout,
                       std::uint32_t count, const VkBufferImageCopy* regions) {
  const auto d = command_device(cmd);
  auto copy = vk<PFN_vkCmdCopyBufferToImage>(d, "vkCmdCopyBufferToImage");
  for (std::uint32_t i = 0; i < count; ++i) {
    auto r = regions[i];
    if (!(r.imageSubresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)) {
      copy(cmd, source, dest, layout, 1, &r);
      continue;
    }
    const auto region = depth_region(r);
    if (!region.words) continue;
    auto words = optional_buffer(d, VkDeviceSize(region.words) * 4, "a depth upload");
    if (!words) continue;
    vk<PFN_vkCmdCopyBuffer>(d, "vkCmdCopyBuffer")(cmd, source, words->buffer, std::uint32_t(region.rows.size()),
                                                  region.rows.data());
    convert_depth(cmd, words, region.words, false);
    r.bufferOffset = 0;
    r.bufferRowLength = r.bufferImageHeight = 0;
    copy(cmd, words->buffer, dest, layout, 1, &r);
  }
}
void copy_depth_buffer(VkCommandBuffer cmd, VkImage source, VkImageLayout layout, VkBuffer dest,
                       std::uint32_t count, const VkBufferImageCopy* regions) {
  const auto d = command_device(cmd);
  auto copy = vk<PFN_vkCmdCopyImageToBuffer>(d, "vkCmdCopyImageToBuffer");
  for (std::uint32_t i = 0; i < count; ++i) {
    auto r = regions[i];
    if (!(r.imageSubresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)) {
      copy(cmd, source, layout, dest, 1, &r);
      continue;
    }
    auto region = depth_region(r);
    if (!region.words) continue;
    auto words = optional_buffer(d, VkDeviceSize(region.words) * 4, "a depth readback");
    if (!words) continue;
    r.bufferOffset = 0;
    r.bufferRowLength = r.bufferImageHeight = 0;
    copy(cmd, source, layout, words->buffer, 1, &r);
    convert_depth(cmd, words, region.words, true);
    for (auto& row : region.rows) std::swap(row.srcOffset, row.dstOffset);
    vk<PFN_vkCmdCopyBuffer>(d, "vkCmdCopyBuffer")(cmd, words->buffer, dest, std::uint32_t(region.rows.size()),
                                                  region.rows.data());
  }
}
template <class Region, class Info>
std::vector<VkBufferImageCopy> plain_regions(const Info& info) {
  std::vector<VkBufferImageCopy> regions;
  for (std::uint32_t i = 0; i < info.regionCount; ++i) {
    const Region& r = info.pRegions[i];
    regions.push_back({r.bufferOffset, r.bufferRowLength, r.bufferImageHeight, r.imageSubresource,
                       r.imageOffset, r.imageExtent});
  }
  return regions;
}
struct BlockRows {
  VkDeviceSize offset, pitch;  // bytes
};
BlockRows buffer_rows(const TextureFormat& format, const VkBufferImageCopy& r, std::uint32_t slice) {
  const auto width = r.bufferRowLength ? r.bufferRowLength : r.imageExtent.width;
  const auto height = r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height;
  const auto pitch = VkDeviceSize(ceil_div(width, format.width)) * format.block_bytes;
  return {r.bufferOffset + slice * pitch * ceil_div(height, format.height), pitch};
}
BlockRows image_rows(const Image& img, std::uint32_t mip, std::uint32_t layer, std::uint32_t z,
                     VkOffset3D offset) {
  const auto& f = img.format;
  const auto pitch = VkDeviceSize(ceil_div(mip_extent(img, mip).width, f.width)) * f.block_bytes;
  return {raw_offset(img, mip, layer, z) + (offset.y / f.height) * pitch +
              VkDeviceSize(offset.x / f.width) * f.block_bytes,
          pitch};
}
// Full rows of compressed blocks form one contiguous copy per slice. Keep
// distinct rows for partial-width regions or a padded pitch on either side.
void append_block_rows(std::vector<VkBufferCopy>& copies, const TextureFormat& format, VkExtent3D extent,
                       BlockRows src, BlockRows dst) {
  const auto width = VkDeviceSize(ceil_div(extent.width, format.width)) * format.block_bytes;
  const auto rows = ceil_div(extent.height, format.height);
  if (rows && src.pitch == width && dst.pitch == width) {
    copies.push_back({src.offset, dst.offset, width * rows});
    return;
  }
  copies.reserve(rows);
  for (std::uint32_t y = 0; y < rows; ++y)
    copies.push_back({src.offset + y * src.pitch, dst.offset + y * dst.pitch, width});
}
void VKAPI_CALL copy_buffer_image(VkCommandBuffer cmd, VkBuffer source, VkImage dest, VkImageLayout layout,
                                  std::uint32_t count, const VkBufferImageCopy* regions) {
  stall_watch::texture_upload();
  if (depth_alias(dest)) return copy_buffer_depth(cmd, source, dest, layout, count, regions);
  auto d = command_device(cmd);
  auto img = image(dest);
  if (!img)
    return vk<PFN_vkCmdCopyBufferToImage>(d, "vkCmdCopyBufferToImage")(cmd, source, dest, layout, count,
                                                                       regions);
  auto target = source_buffer(img, cmd);
  if (!target) return;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& r = regions[i];
    std::vector<VkBufferCopy> copies;
    const auto slices = copy_slices(*img, r.imageSubresource.layerCount, r.imageExtent.depth);
    for (std::uint32_t k = 0; k < slices; ++k) {
      const auto [layer, z] = copy_slice(*img, r.imageSubresource.baseArrayLayer, r.imageOffset.z, k);
      copies.clear();
      append_block_rows(copies, img->format, r.imageExtent, buffer_rows(img->format, r, k),
                        image_rows(*img, r.imageSubresource.mipLevel, layer, z, r.imageOffset));
      vk<PFN_vkCmdCopyBuffer, "vkCmdCopyBuffer">(d)(cmd, source, target->buffer,
                                                     static_cast<std::uint32_t>(copies.size()), copies.data());
      decode_update(cmd, img, r.imageSubresource.mipLevel, layer, z, layout, r.imageOffset, r.imageExtent);
    }
  }
}
void VKAPI_CALL copy_image_buffer(VkCommandBuffer cmd, VkImage source, VkImageLayout layout, VkBuffer dest,
                                  std::uint32_t count, const VkBufferImageCopy* regions) {
  if (depth_alias(source)) return copy_depth_buffer(cmd, source, layout, dest, count, regions);
  auto d = command_device(cmd);
  auto img = image(source);
  if (!img)
    return vk<PFN_vkCmdCopyImageToBuffer>(d, "vkCmdCopyImageToBuffer")(cmd, source, layout, dest, count,
                                                                       regions);
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  auto retained = source_buffer(img, cmd);
  if (!retained) return;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& r = regions[i];
    std::vector<VkBufferCopy> copies;
    const auto slices = copy_slices(*img, r.imageSubresource.layerCount, r.imageExtent.depth);
    for (std::uint32_t k = 0; k < slices; ++k) {
      const auto [layer, z] = copy_slice(*img, r.imageSubresource.baseArrayLayer, r.imageOffset.z, k);
      append_block_rows(copies, img->format, r.imageExtent,
                        image_rows(*img, r.imageSubresource.mipLevel, layer, z, r.imageOffset),
                        buffer_rows(img->format, r, k));
    }
    vk<PFN_vkCmdCopyBuffer>(d, "vkCmdCopyBuffer")(cmd, retained->buffer, dest,
                                                  static_cast<std::uint32_t>(copies.size()), copies.data());
  }
}
void VKAPI_CALL copy_image(VkCommandBuffer cmd, VkImage source, VkImageLayout source_layout, VkImage dest,
                           VkImageLayout dest_layout, std::uint32_t count, const VkImageCopy* regions) {
  auto d = command_device(cmd);
  auto src = image(source), dst = image(dest);
  if (!src && !dst)
    return vk<PFN_vkCmdCopyImage>(d, "vkCmdCopyImage")(cmd, source, source_layout, dest, dest_layout, count,
                                                       regions);
  auto src_buffer = src ? source_buffer(src, cmd) : nullptr;
  auto dst_buffer = dst ? source_buffer(dst, cmd) : nullptr;
  if ((src && !src_buffer) || (dst && !dst_buffer)) return;
  // Size-compatible copies (VUID-vkCmdCopyImage-srcImage-01548) only need the
  // same block geometry; the destination decodes with its own storage.
  if (src && dst &&
      (src->format.width != dst->format.width || src->format.height != dst->format.height ||
       src->format.block_bytes != dst->format.block_bytes))
    throw std::runtime_error("compressed copies between different block sizes are unsupported");
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
  if (!src || !dst) {
    // Uncompressed <-> compressed: each texel of the uncompressed image is one
    // block, and the extent counts source texels. The emulated side's blocks
    // live in its shadow buffer, laid out as an image of block-sized texels.
    // Native compressed <-> decoded (a host-sampled format whose image the
    // host refused is decoded, emulated_image): the native side is an image
    // of the same blocks, addressed in texels like the guest's region.
    const auto& img = src ? *src : *dst;
    const auto bw = img.format.width, bh = img.format.height, bytes = img.format.block_bytes;
    bool native = false;
    {
      std::lock_guard lock(texture_lock);
      if (auto it = native_blocks.find(src ? dest : source); it != native_blocks.end()) {
        if (it->second.width != bw || it->second.height != bh || it->second.block_bytes != bytes)
          throw std::runtime_error("compressed copies between different block sizes are unsupported");
        native = true;
      }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto& r = regions[i];
      const auto& blocks_sub = src ? r.srcSubresource : r.dstSubresource;
      const auto& texels_sub = src ? r.dstSubresource : r.srcSubresource;
      const auto blocks_at = src ? r.srcOffset : r.dstOffset;
      const auto row = ceil_div(mip_extent(img, blocks_sub.mipLevel).width, bw);
      VkBufferImageCopy c{};
      c.bufferRowLength = native ? row * bw : row;
      c.imageOffset = src ? r.dstOffset : r.srcOffset;
      c.imageExtent = src && !native ? VkExtent3D{ceil_div(r.extent.width, bw), ceil_div(r.extent.height, bh), 1}
                                     : VkExtent3D{r.extent.width, r.extent.height, 1};
      // Slices of a 3D image are its depth slices. The uncompressed image is
      // 3D when its subresource has one layer: copies between a 3D image and a
      // 2D array map depth slices to layers.
      const auto slices = copy_slices(img, blocks_sub.layerCount, r.extent.depth);
      const auto texels_at = c.imageOffset;
      const bool texels_3d = texels_sub.layerCount == 1;
      for (std::uint32_t k = 0; k < slices; ++k) {
        const auto [layer, z] = copy_slice(img, blocks_sub.baseArrayLayer, blocks_at.z, k);
        c.bufferOffset = raw_offset(img, blocks_sub.mipLevel, layer, z) +
                         (VkDeviceSize(blocks_at.y / bh) * row + blocks_at.x / bw) * bytes;
        c.imageOffset.z = texels_3d ? texels_at.z + std::int32_t(k) : texels_at.z;
        c.imageSubresource = {texels_sub.aspectMask, texels_sub.mipLevel,
                              texels_sub.baseArrayLayer + (texels_3d ? 0 : k), 1};
        if (src) {
          vk<PFN_vkCmdCopyBufferToImage>(d, "vkCmdCopyBufferToImage")(cmd, src_buffer->buffer, dest, dest_layout,
                                                                      1, &c);
        } else {
          vk<PFN_vkCmdCopyImageToBuffer>(d, "vkCmdCopyImageToBuffer")(cmd, source, source_layout,
                                                                      dst_buffer->buffer, 1, &c);
          // An uncompressed source pixel supplies one compressed block.
          auto changed = r.extent;
          if (!native) {
            changed.width *= bw;
            changed.height *= bh;
          }
          decode_update(cmd, dst, blocks_sub.mipLevel, layer, z, dest_layout, blocks_at, changed);
        }
      }
    }
    return;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    auto& r = regions[i];
    std::vector<VkBufferCopy> copies;
    // Depth slices of a 3D image correspond to array layers of a 2D one.
    const auto slices = copy_slices(*src, r.srcSubresource.layerCount, r.extent.depth);
    for (std::uint32_t k = 0; k < slices; ++k) {
      const auto [src_layer, src_z] = copy_slice(*src, r.srcSubresource.baseArrayLayer, r.srcOffset.z, k);
      const auto [dst_layer, dst_z] = copy_slice(*dst, r.dstSubresource.baseArrayLayer, r.dstOffset.z, k);
      copies.clear();
      append_block_rows(copies, src->format, r.extent,
                        image_rows(*src, r.srcSubresource.mipLevel, src_layer, src_z, r.srcOffset),
                        image_rows(*dst, r.dstSubresource.mipLevel, dst_layer, dst_z, r.dstOffset));
      vk<PFN_vkCmdCopyBuffer>(d, "vkCmdCopyBuffer")(cmd, src_buffer->buffer, dst_buffer->buffer,
                                                    static_cast<std::uint32_t>(copies.size()), copies.data());
      decode_update(cmd, dst, r.dstSubresource.mipLevel, dst_layer, dst_z, dest_layout, r.dstOffset, r.extent);
    }
  }
}
void VKAPI_CALL copy_buffer_image2(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2* info) {
  // Counted here only when it does not go on to copy_buffer_image.
  if (depth_alias(info->dstImage)) {
    stall_watch::texture_upload();
    auto regions = plain_regions<VkBufferImageCopy2>(*info);
    return copy_buffer_depth(cmd, info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount,
                             regions.data());
  }
  if (!image(info->dstImage)) {
    stall_watch::texture_upload();
    return vk<PFN_vkCmdCopyBufferToImage2>(command_device(cmd), "vkCmdCopyBufferToImage2")(cmd, info);
  }
  if (info->pNext) throw std::runtime_error("compressed buffer-image copy chain unsupported");
  std::vector<VkBufferImageCopy> regions;
  for (std::uint32_t i = 0; i < info->regionCount; ++i) {
    auto& r = info->pRegions[i];
    if (r.pNext) throw std::runtime_error("compressed buffer-image region chain unsupported");
    regions.push_back({r.bufferOffset, r.bufferRowLength, r.bufferImageHeight, r.imageSubresource,
                       r.imageOffset, r.imageExtent});
  }
  copy_buffer_image(cmd, info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount,
                    regions.data());
}
void VKAPI_CALL copy_image_buffer2(VkCommandBuffer cmd, const VkCopyImageToBufferInfo2* info) {
  if (depth_alias(info->srcImage)) {
    auto regions = plain_regions<VkBufferImageCopy2>(*info);
    return copy_depth_buffer(cmd, info->srcImage, info->srcImageLayout, info->dstBuffer, info->regionCount,
                             regions.data());
  }
  if (!image(info->srcImage))
    return vk<PFN_vkCmdCopyImageToBuffer2>(command_device(cmd), "vkCmdCopyImageToBuffer2")(cmd, info);
  if (info->pNext) throw std::runtime_error("compressed image-buffer copy chain unsupported");
  std::vector<VkBufferImageCopy> regions;
  for (std::uint32_t i = 0; i < info->regionCount; ++i) {
    auto& r = info->pRegions[i];
    if (r.pNext) throw std::runtime_error("compressed image-buffer region chain unsupported");
    regions.push_back({r.bufferOffset, r.bufferRowLength, r.bufferImageHeight, r.imageSubresource,
                       r.imageOffset, r.imageExtent});
  }
  copy_image_buffer(cmd, info->srcImage, info->srcImageLayout, info->dstBuffer, info->regionCount,
                    regions.data());
}
void VKAPI_CALL copy_image2(VkCommandBuffer cmd, const VkCopyImageInfo2* info) {
  if (!image(info->srcImage) && !image(info->dstImage))
    return vk<PFN_vkCmdCopyImage2>(command_device(cmd), "vkCmdCopyImage2")(cmd, info);
  if (info->pNext) throw std::runtime_error("compressed image copy chain unsupported");
  std::vector<VkImageCopy> regions;
  for (std::uint32_t i = 0; i < info->regionCount; ++i) {
    auto& r = info->pRegions[i];
    if (r.pNext) throw std::runtime_error("compressed image copy region chain unsupported");
    regions.push_back({r.srcSubresource, r.srcOffset, r.dstSubresource, r.dstOffset, r.extent});
  }
  copy_image(cmd, info->srcImage, info->srcImageLayout, info->dstImage, info->dstImageLayout,
             info->regionCount, regions.data());
}
template <class ImageBarrier>
std::vector<VkBufferMemoryBarrier> shadow_ownership(VkCommandBuffer cmd, std::uint32_t count,
                                                    const ImageBarrier* barriers) {
  std::vector<VkBufferMemoryBarrier> out;
  for (std::uint32_t i = 0; i < count; ++i) {
    auto& barrier = barriers[i];
    if (barrier.srcQueueFamilyIndex == barrier.dstQueueFamilyIndex) continue;
    auto img = image(barrier.image);
    if (!img || img->shadow_concurrent || img->info.sharingMode == VK_SHARING_MODE_CONCURRENT) continue;
    auto source = source_buffer(img, cmd);
    if (!source) continue;
    const auto& range = barrier.subresourceRange;
    auto levels = range.levelCount == VK_REMAINING_MIP_LEVELS ? img->info.mipLevels - range.baseMipLevel
                                                              : range.levelCount;
    auto layers = range.layerCount == VK_REMAINING_ARRAY_LAYERS ? img->info.arrayLayers - range.baseArrayLayer
                                                                : range.layerCount;
    for (std::uint32_t layer = 0; layer < layers; ++layer)
      for (std::uint32_t level = 0; level < levels; ++level) {
        auto mip = range.baseMipLevel + level;
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.srcQueueFamilyIndex = barrier.srcQueueFamilyIndex;
        b.dstQueueFamilyIndex = barrier.dstQueueFamilyIndex;
        b.buffer = source->buffer;
        b.offset = raw_offset(*img, mip, range.baseArrayLayer + layer);
        b.size = slice_bytes(*img, mip) * mip_depth(*img, mip);
        out.push_back(b);
      }
  }
  return out;
}
// Eager companions follow guest layouts and ownership. Sparse companions use
// GENERAL and concurrent sharing so private first-use decoding is independent
// of the guest's current layout and queue family. A barrier on a null image is
// dropped: VrApi answers the foveation query with no image, and an engine that
// views that handle (texture.cpp vkCreateImageView) also transitions it (The
// Climb: the NVIDIA driver faulted). The stand-in density image keeps its layout.
// Unset when the barriers pass through unchanged.
template <class Barrier>
std::optional<std::vector<Barrier>> with_companions(std::uint32_t count, const Barrier* barriers) {
  if (!count) return std::nullopt;
  const bool check_companions = !companion_images.empty();
  std::optional<std::vector<Barrier>> out;
  auto start = [&](std::uint32_t upto) {
    if (!out) out.emplace(barriers, barriers + upto);
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    if (!barriers[i].image) { start(i); continue; }
    if (out) out->push_back(barriers[i]);
    if (!check_companions || !companion_images.may_contain(barriers[i].image)) continue;
    auto img = image(barriers[i].image);
    if (!img || img->companions.empty()) continue;
    start(i + 1);
    for (auto& companion : img->companions) {
      out->push_back(barriers[i]);
      out->back().image = companion->image;
      if (companion->lazy) {
        out->back().oldLayout = barriers[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED ?
            VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
        out->back().newLayout = VK_IMAGE_LAYOUT_GENERAL;
        out->back().srcQueueFamilyIndex = out->back().dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      }
    }
  }
  return out;
}
VkDependencyInfo with_companions(const VkDependencyInfo& info, std::vector<VkImageMemoryBarrier2>& storage) {
  auto copy = info;
  if (auto images = with_companions(info.imageMemoryBarrierCount, info.pImageMemoryBarriers)) {
    storage = std::move(*images);
    copy.imageMemoryBarrierCount = static_cast<std::uint32_t>(storage.size());
    copy.pImageMemoryBarriers = storage.data();
  }
  return copy;
}
// Null images, queue-family transfers and possible companion images
// require the full translation path.
template <bool Preflight = false, class Barrier>
bool forward_image_barriers(std::uint32_t count, const Barrier* barriers) {
  if (!count) return true;
  const bool check_companions = !companion_images.empty();
  return std::all_of(barriers, barriers + count, [check_companions](const auto& b) {
    if constexpr (Preflight)
      if (b.oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || b.newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
        return false;
    return b.image && b.srcQueueFamilyIndex == b.dstQueueFamilyIndex &&
           (!check_companions || !companion_images.may_contain(b.image));
  });
}
void VKAPI_CALL barrier(VkCommandBuffer cmd, VkPipelineStageFlags source, VkPipelineStageFlags dest,
                        VkDependencyFlags flags, std::uint32_t memory_count, const VkMemoryBarrier* memory,
                        std::uint32_t buffer_count, const VkBufferMemoryBarrier* buffers,
                        std::uint32_t image_count, const VkImageMemoryBarrier* image_barriers) {
  note_layouts(cmd, image_count, image_barriers);
  auto submit = [&] {
    vk<PFN_vkCmdPipelineBarrier, "vkCmdPipelineBarrier">(command_device(cmd))(
        cmd, source, dest, flags, memory_count, memory, buffer_count, buffers, image_count, image_barriers);
  };
  if (forward_image_barriers(image_count, image_barriers)) return submit();
  auto additional = shadow_ownership(cmd, image_count, image_barriers);
  if (!additional.empty()) {
    if (buffer_count) additional.insert(additional.end(), buffers, buffers + buffer_count);
    buffers = additional.data();
    buffer_count = static_cast<std::uint32_t>(additional.size());
    source |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dest |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  }
  auto images = with_companions(image_count, image_barriers);
  if (images) {
    image_barriers = images->data();
    image_count = static_cast<std::uint32_t>(images->size());
  }
  submit();
}
void VKAPI_CALL wait_events(VkCommandBuffer cmd, std::uint32_t event_count, const VkEvent* events,
                            VkPipelineStageFlags source, VkPipelineStageFlags dest,
                            std::uint32_t memory_count, const VkMemoryBarrier* memory,
                            std::uint32_t buffer_count, const VkBufferMemoryBarrier* buffers,
                            std::uint32_t image_count, const VkImageMemoryBarrier* image_barriers) {
  { std::lock_guard lock(texture_lock);
    if (lazy_devices.contains(command_device(cmd))) command_state[cmd].may_wait = true; }
  note_layouts(cmd, image_count, image_barriers);
  // Event source stages must match vkCmdSetEvent; don't change those stages.
  // Ownership transfers are prohibited with vkCmdWaitEvents by Vulkan.
  auto additional = shadow_ownership(cmd, image_count, image_barriers);
  if (!additional.empty()) throw std::runtime_error("queue ownership transfer in vkCmdWaitEvents");
  auto images = with_companions(image_count, image_barriers);
  if (images) {
    image_barriers = images->data();
    image_count = static_cast<std::uint32_t>(images->size());
  }
  vk<PFN_vkCmdWaitEvents, "vkCmdWaitEvents">(command_device(cmd))(cmd, event_count, events, source, dest,
                                                                  memory_count, memory, buffer_count, buffers,
                                                                  image_count, image_barriers);
}
void VKAPI_CALL barrier2(VkCommandBuffer cmd, const VkDependencyInfo* info) {
  note_layouts(cmd, info);
  auto submit = [&](const VkDependencyInfo* dependency) {
    vk<PFN_vkCmdPipelineBarrier2, "vkCmdPipelineBarrier2">(command_device(cmd))(cmd, dependency);
  };
  if (forward_image_barriers(info->imageMemoryBarrierCount, info->pImageMemoryBarriers)) return submit(info);
  std::vector<VkBufferMemoryBarrier2> buffers;
  for (std::uint32_t i = 0; i < info->imageMemoryBarrierCount; ++i) {
    auto extra = shadow_ownership(cmd, 1, &info->pImageMemoryBarriers[i]);
    if (extra.empty()) continue;
    if (buffers.empty()) {
      // The guest array can go straight to the driver unless shadow buffers
      // also need ownership transfers. Keep the original barriers first.
      buffers.reserve(info->bufferMemoryBarrierCount + extra.size());
      if (info->bufferMemoryBarrierCount)
        buffers.assign(info->pBufferMemoryBarriers, info->pBufferMemoryBarriers + info->bufferMemoryBarrierCount);
    }
    for (auto& raw : extra) {
      VkBufferMemoryBarrier2 copy{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
      copy.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      copy.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      copy.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
      copy.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
      copy.srcQueueFamilyIndex = raw.srcQueueFamilyIndex;
      copy.dstQueueFamilyIndex = raw.dstQueueFamilyIndex;
      copy.buffer = raw.buffer;
      copy.offset = raw.offset;
      copy.size = raw.size;
      buffers.push_back(copy);
    }
  }
  std::vector<VkImageMemoryBarrier2> images;
  auto copy = with_companions(*info, images);
  if (!buffers.empty()) {
    copy.bufferMemoryBarrierCount = static_cast<std::uint32_t>(buffers.size());
    copy.pBufferMemoryBarriers = buffers.data();
  }
  submit(&copy);
}
// vkCmdWaitEvents2 must name the dependencies its vkCmdSetEvent2 did; both
// gain the same companion barriers.
void VKAPI_CALL set_event2(VkCommandBuffer cmd, VkEvent event, const VkDependencyInfo* info) {
  std::vector<VkImageMemoryBarrier2> images;
  auto copy = with_companions(*info, images);
  vk<PFN_vkCmdSetEvent2, "vkCmdSetEvent2">(command_device(cmd))(cmd, event, &copy);
}
void VKAPI_CALL wait_events2(VkCommandBuffer cmd, std::uint32_t count, const VkEvent* events,
                             const VkDependencyInfo* infos) {
  { std::lock_guard lock(texture_lock);
    if (lazy_devices.contains(command_device(cmd))) command_state[cmd].may_wait = true; }
  for (std::uint32_t i = 0; i < count; ++i) note_layouts(cmd, &infos[i]);
  std::vector<std::vector<VkImageMemoryBarrier2>> images;
  std::vector<VkDependencyInfo> copies;
  for (std::uint32_t i = 0; i < count; ++i) {
    auto changed = with_companions(infos[i].imageMemoryBarrierCount, infos[i].pImageMemoryBarriers);
    if (!changed) continue;
    if (copies.empty()) {
      copies.assign(infos, infos + count);
      images.reserve(count);
    }
    auto& storage = images.emplace_back(std::move(*changed));
    copies[i].imageMemoryBarrierCount = static_cast<std::uint32_t>(storage.size());
    copies[i].pImageMemoryBarriers = storage.data();
  }
  if (!copies.empty()) infos = copies.data();
  vk<PFN_vkCmdWaitEvents2, "vkCmdWaitEvents2">(command_device(cmd))(cmd, count, events, infos);
}
void VKAPI_CALL execute_commands(VkCommandBuffer cmd, std::uint32_t count, const VkCommandBuffer* secondary) {
  vk<PFN_vkCmdExecuteCommands>(command_device(cmd), "vkCmdExecuteCommands")(cmd, count, secondary);
  fault_markers_execute(cmd, count, secondary);
  note_executed_layouts(cmd, count, secondary);
  std::lock_guard lock(texture_lock);
  if (count && lazy_devices.contains(command_device(cmd)))
    command_state[cmd].secondary.insert(command_state[cmd].secondary.end(), secondary, secondary + count);
  std::uint64_t passes = 0;
  std::vector<VkCommandBuffer> executed;
  for (std::uint32_t i = 0; i < count; ++i)
    if (auto it = command_state.find(secondary[i]); it != command_state.end()) {
      passes += it->second.passes;
      executed.push_back(secondary[i]);
    }
  if (executed.empty()) return;
  auto& state = command_state[cmd];
  state.passes += passes;
  state.executed.insert(state.executed.end(), executed.begin(), executed.end());
}
VkResult VKAPI_CALL begin(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info) {
  const auto device = command_device(cmd);
  auto r = vk<PFN_vkBeginCommandBuffer, "vkBeginCommandBuffer">(device)(cmd, info);
  if (r == VK_SUCCESS) {
    release_texture_commands(device, cmd);
    release_render_commands(cmd);
    fault_markers_begin(cmd, *info);
    if (const auto bindings = command_null_vertex_bindings(cmd)) {
      static constexpr std::array<VkBuffer, max_null_vertex_bindings> buffers{};
      static constexpr std::array<VkDeviceSize, max_null_vertex_bindings> offsets{};
      vk<PFN_vkCmdBindVertexBuffers, "vkCmdBindVertexBuffers">(device)(
          cmd, 0, bindings, buffers.data(), offsets.data());
    }
    // Without SIMULTANEOUS_USE only one execution can be pending. Reusing
    // outputs across distinct decodes must not introduce cross-execution
    // aliasing when the same command buffer runs on multiple queues.
    // Ordinary graphics-only recordings need no texture bookkeeping.
    if (info->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) {
      std::lock_guard lock(texture_lock);
      command_state[cmd].reuse_decoded = false;
    }
  }
  return r;
}
VkResult VKAPI_CALL end(VkCommandBuffer cmd) {
  fault_markers_end(cmd);
  auto result = vk<PFN_vkEndCommandBuffer, "vkEndCommandBuffer">(command_device(cmd))(cmd);
  std::lock_guard lock(texture_lock);
  auto it = command_state.find(cmd);
  if (it != command_state.end() && it->second.recording_error != VK_SUCCESS)
    return it->second.recording_error;
  return result;
}
VkResult VKAPI_CALL reset(VkCommandBuffer cmd, VkCommandBufferResetFlags flags) {
  const auto device = command_device(cmd);
  auto r = vk<PFN_vkResetCommandBuffer, "vkResetCommandBuffer">(device)(cmd, flags);
  if (r == VK_SUCCESS) {
    release_texture_commands(device, cmd);
    release_render_commands(cmd);
  }
  return r;
}
void VKAPI_CALL bind_pipeline(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline p) {
  // The guest's pipeline may be a background-created proxy that only the
  // pipeline layer below resolves.
  auto f = next_cmd<PFN_vkCmdBindPipeline, "vkCmdBindPipeline">(cmd);
  f(cmd, point, p);
  if (point == VK_PIPELINE_BIND_POINT_COMPUTE) {
    find_compute_state(cmd, true)->entries.emplace_back([=] { f(cmd, point, p); });
  }
}
void VKAPI_CALL bind_sets(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                          std::uint32_t first, std::uint32_t count, const VkDescriptorSet* sets,
                          std::uint32_t dynamic_count, const std::uint32_t* dynamic) {
  auto f = next_cmd<PFN_vkCmdBindDescriptorSets, "vkCmdBindDescriptorSets">(cmd);
  f(cmd, point, layout, first, count, sets, dynamic_count, dynamic);
  if (point == VK_PIPELINE_BIND_POINT_COMPUTE) {
    std::vector<VkDescriptorSet> s;
    if (count) s.assign(sets, sets + count);
    std::vector<std::uint32_t> offsets;
    if (dynamic_count) offsets.assign(dynamic, dynamic + dynamic_count);
    find_compute_state(cmd, true)->entries.emplace_back(
        [=] { f(cmd, point, layout, first, count, s.data(), dynamic_count, offsets.data()); });
  }
}
void VKAPI_CALL push_constants(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages,
                               std::uint32_t offset, std::uint32_t size, const void* values) {
  auto f = next_cmd<PFN_vkCmdPushConstants, "vkCmdPushConstants">(cmd);
  f(cmd, layout, stages, offset, size, values);
  auto& state = *find_compute_state(cmd, true);
  if (!state.entries.empty()) {
    auto& last = state.entries.back();
    if (last.push_fn == f && last.layout == layout && last.stages == stages &&
        last.offset == offset && last.size == size) {
      if (size) std::memcpy(state.push_bytes.data() + last.data_offset, values, size);
      return;
    }
  }
  const auto data_offset = state.push_bytes.size();
  if (size) {
    state.push_bytes.resize(data_offset + size);
    std::memcpy(state.push_bytes.data() + data_offset, values, size);
  }
  ComputeStateEntry entry;
  entry.push_fn = f;
  entry.cmd = cmd;
  entry.layout = layout;
  entry.stages = stages;
  entry.offset = offset;
  entry.size = size;
  entry.data_offset = data_offset;
  state.entries.push_back(std::move(entry));
}
void VKAPI_CALL bind_sets2(VkCommandBuffer cmd, const VkBindDescriptorSetsInfo* info) {
  if (info->pNext) throw std::runtime_error("descriptor set chain unsupported during texture emulation");
  auto f = next_cmd<PFN_vkCmdBindDescriptorSets2, "vkCmdBindDescriptorSets2">(cmd);
  f(cmd, info);
  if (info->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT) {
    auto copy = *info;
    std::vector<VkDescriptorSet> sets;
    if (info->descriptorSetCount)
      sets.assign(info->pDescriptorSets, info->pDescriptorSets + info->descriptorSetCount);
    std::vector<std::uint32_t> offsets;
    if (info->dynamicOffsetCount)
      offsets.assign(info->pDynamicOffsets, info->pDynamicOffsets + info->dynamicOffsetCount);
    find_compute_state(cmd, true)->entries.emplace_back([=]() mutable {
      copy.pDescriptorSets = sets.data();
      copy.pDynamicOffsets = offsets.data();
      f(cmd, &copy);
    });
  }
}
void VKAPI_CALL push_constants2(VkCommandBuffer cmd, const VkPushConstantsInfo* info) {
  push_constants(cmd, info->layout, info->stageFlags, info->offset, info->size, info->pValues);
}
struct PushWrites {
  std::vector<VkWriteDescriptorSet> writes;
  std::vector<std::vector<std::byte>> data;
  Chain chain;
};
bool image_descriptor(VkDescriptorType type) {
  return type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
         type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
         type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}
// Caller holds texture_lock.
bool translate_descriptor_locked(VkDevice d, VkDescriptorImageInfo& info) {
  if (info.imageLayout == VK_IMAGE_LAYOUT_GENERAL) return false;
  auto it = companion_views.find({d, info.imageView});
  if (it == companion_views.end() || it->second.expired())
    return false;
  info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
  return true;
}
// Writes own their image infos here (push copies).
void translate_write(VkDevice d, VkWriteDescriptorSet& write) {
  if (!image_descriptor(write.descriptorType)) return;
  auto* infos = const_cast<VkDescriptorImageInfo*>(write.pImageInfo);
  if (write.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT && sampled_input_reads()) {
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    for (std::uint32_t i = 0; i < write.descriptorCount; ++i) infos[i].imageView = sampled_input_view(infos[i].imageView);
  }
  std::lock_guard lock(texture_lock);
  for (std::uint32_t i = 0; i < write.descriptorCount; ++i) translate_descriptor_locked(d, infos[i]);
}
// Input attachment writes as sampled image writes (input_attachments.cpp): the
// converted writes, or empty when there are none.
std::vector<VkWriteDescriptorSet> sampled_input_writes(std::uint32_t count, const VkWriteDescriptorSet* writes,
                                                        std::vector<std::vector<VkDescriptorImageInfo>>& images) {
  std::vector<VkWriteDescriptorSet> converted;
  if (!sampled_input_reads()) return converted;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (writes[i].descriptorType != VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) continue;
    if (converted.empty()) {
      converted.assign(writes, writes + count);
      images.resize(count);
    }
    converted[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    if (!writes[i].descriptorCount || !writes[i].pImageInfo) continue;
    images[i].assign(writes[i].pImageInfo, writes[i].pImageInfo + writes[i].descriptorCount);
    for (auto& image : images[i]) image.imageView = sampled_input_view(image.imageView);
    converted[i].pImageInfo = images[i].data();
  }
  return converted;
}
void VKAPI_CALL update_descriptors(VkDevice d, std::uint32_t count, const VkWriteDescriptorSet* writes,
                                    std::uint32_t copy_count, const VkCopyDescriptorSet* copies) {
  auto update = next_dev<PFN_vkUpdateDescriptorSets, "vkUpdateDescriptorSets">(d);
  std::vector<std::vector<VkDescriptorImageInfo>> input_images;
  const auto inputs = sampled_input_writes(count, writes, input_images);
  if (!inputs.empty()) writes = inputs.data();
  if (!companion_view_count.load(std::memory_order_acquire)) {
    update(d, count, writes, copy_count, copies);
    return;
  }
  bool has_image = false;
  for (std::uint32_t i = 0; i < count; ++i)
    if (image_descriptor(writes[i].descriptorType) && writes[i].descriptorCount) {
      has_image = true;
      break;
    }
  if (!has_image) {
    update(d, count, writes, copy_count, copies);
    return;
  }
  std::vector<VkWriteDescriptorSet> translated;
  std::vector<std::vector<VkDescriptorImageInfo>> images_storage;
  {
    std::lock_guard lock(texture_lock);
    if (!companion_views.empty()) {
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto& write = writes[i];
        if (!image_descriptor(write.descriptorType) || !write.descriptorCount) continue;
        bool changed = false;
        for (std::uint32_t j = 0; j < write.descriptorCount; ++j) {
          const auto& image = write.pImageInfo[j];
          if (image.imageLayout == VK_IMAGE_LAYOUT_GENERAL) continue;
          auto it = companion_views.find({d, image.imageView});
          if (it != companion_views.end() && !it->second.expired()) {
            changed = true;
            break;
          }
        }
        if (!changed) continue;
        if (translated.empty()) {
          translated.assign(writes, writes + count);
          images_storage.resize(count);
        }
        images_storage[i].assign(write.pImageInfo, write.pImageInfo + write.descriptorCount);
        for (auto& info : images_storage[i]) {
          if (info.imageLayout == VK_IMAGE_LAYOUT_GENERAL) continue;
          auto it = companion_views.find({d, info.imageView});
          if (it != companion_views.end() && !it->second.expired())
            info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        translated[i].pImageInfo = images_storage[i].data();
      }
    }
  }
  update(d, count, translated.empty() ? writes : translated.data(), copy_count, copies);
}
std::size_t descriptor_size(VkDescriptorType type) {
  switch (type) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
      return sizeof(VkDescriptorImageInfo);
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
      return sizeof(VkDescriptorBufferInfo);
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
      return sizeof(VkBufferView);
    default:
      throw std::runtime_error("unsupported push descriptor type");
  }
}
void assign_descriptor_data(VkWriteDescriptorSet& write, const void* data) {
  auto size = descriptor_size(write.descriptorType);
  if (size == sizeof(VkBufferView))
    write.pTexelBufferView = static_cast<const VkBufferView*>(data);
  else if (write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
           write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
           write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
           write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
    write.pBufferInfo = static_cast<const VkDescriptorBufferInfo*>(data);
  else
    write.pImageInfo = static_cast<const VkDescriptorImageInfo*>(data);
}
std::shared_ptr<PushWrites> copy_writes(VkDevice d, std::uint32_t count, const VkWriteDescriptorSet* writes) {
  auto copy = std::make_shared<PushWrites>();
  if (!count) return copy;
  copy->writes.assign(writes, writes + count);
  copy->data.resize(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    auto& w = copy->writes[i];
    if (w.pNext) throw std::runtime_error("push descriptor extension data is unsupported");
    auto bytes = descriptor_size(w.descriptorType) * w.descriptorCount;
    const void* source = w.pImageInfo;
    if (w.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
        w.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
      source = w.pTexelBufferView;
    else if (w.descriptorType >= VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
             w.descriptorType <= VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
      source = w.pBufferInfo;
    copy->data[i].resize(bytes);
    if (bytes) std::memcpy(copy->data[i].data(), source, bytes);
    assign_descriptor_data(w, copy->data[i].data());
    translate_write(d, w);
  }
  return copy;
}
void record_push(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout, std::uint32_t set,
                 const std::shared_ptr<PushWrites>& copy) {
  auto f = next_cmd<PFN_vkCmdPushDescriptorSet, "vkCmdPushDescriptorSet">(cmd);
  auto record = [=] {
    f(cmd, point, layout, set, static_cast<std::uint32_t>(copy->writes.size()), copy->writes.data());
  };
  record();
  if (point == VK_PIPELINE_BIND_POINT_COMPUTE) {
    find_compute_state(cmd, true)->entries.emplace_back(std::move(record));
  }
}
void VKAPI_CALL push_descriptors(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                                 std::uint32_t set, std::uint32_t count, const VkWriteDescriptorSet* writes) {
  record_push(cmd, point, layout, set, copy_writes(command_device(cmd), count, writes));
}
void VKAPI_CALL push_descriptors2(VkCommandBuffer cmd, const VkPushDescriptorSetInfo* info) {
  auto f = next_cmd<PFN_vkCmdPushDescriptorSet2, "vkCmdPushDescriptorSet2">(cmd);
  if (info->pNext) throw std::runtime_error("push descriptor info chain unsupported");
  auto writes = copy_writes(command_device(cmd), info->descriptorWriteCount, info->pDescriptorWrites);
  auto copy = *info;
  copy.pDescriptorWrites = writes->writes.data();
  auto record = [f, cmd, copy, writes] { f(cmd, &copy); };
  record();
  if (info->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT) {
    find_compute_state(cmd, true)->entries.emplace_back(std::move(record));
  }
}
VkResult VKAPI_CALL create_template(VkDevice d, const VkDescriptorUpdateTemplateCreateInfo* info,
                                    const VkAllocationCallbacks* alloc, VkDescriptorUpdateTemplate* out) {
  // The record keeps the guest's types: its input attachment entries name views to replace.
  VkDescriptorUpdateTemplateCreateInfo sampled;
  std::vector<VkDescriptorUpdateTemplateEntry> sampled_entries;
  const auto* host = info;
  if (sampled_input_reads() && info->descriptorUpdateEntryCount &&
      std::any_of(info->pDescriptorUpdateEntries, info->pDescriptorUpdateEntries + info->descriptorUpdateEntryCount,
                  [](const auto& e) { return e.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; })) {
    sampled_entries.assign(info->pDescriptorUpdateEntries,
                           info->pDescriptorUpdateEntries + info->descriptorUpdateEntryCount);
    for (auto& e : sampled_entries) e.descriptorType = sampled_input_type(e.descriptorType);
    sampled = *info;
    sampled.pDescriptorUpdateEntries = sampled_entries.data();
    host = &sampled;
  }
  auto r =
      vk<PFN_vkCreateDescriptorUpdateTemplate>(d, "vkCreateDescriptorUpdateTemplate")(d, host, alloc, out);
  if (r == VK_SUCCESS) {
    // Pushes need every entry for replay. Ordinary updates only consult the
    // registry for image layouts or sampled input attachments.
    if (info->templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET &&
        std::ranges::none_of(std::span(info->pDescriptorUpdateEntries, info->descriptorUpdateEntryCount),
                             [](const auto& entry) { return image_descriptor(entry.descriptorType); }))
      return r;
    DescriptorTemplate record;
    if (info->descriptorUpdateEntryCount)
      record.entries.assign(info->pDescriptorUpdateEntries,
                            info->pDescriptorUpdateEntries + info->descriptorUpdateEntryCount);
    record.point = info->pipelineBindPoint;
    std::lock_guard lock(texture_lock);
    descriptor_templates.insert_or_assign({d, *out}, std::move(record));
  }
  return r;
}
void VKAPI_CALL destroy_template(VkDevice d, VkDescriptorUpdateTemplate t,
                                 const VkAllocationCallbacks* alloc) {
  // The driver can recycle the handle before its destroy call returns.
  {
    std::lock_guard lock(texture_lock);
    if (auto it = descriptor_templates.find({d, t}); it != descriptor_templates.end()) descriptor_templates.erase(it);
  }
  vk<PFN_vkDestroyDescriptorUpdateTemplate>(d, "vkDestroyDescriptorUpdateTemplate")(d, t, alloc);
}
void VKAPI_CALL push_template(VkCommandBuffer cmd, VkDescriptorUpdateTemplate t, VkPipelineLayout layout,
                              std::uint32_t set, const void* data) {
  const auto d = command_device(cmd);
  DescriptorTemplate info;
  {
    std::lock_guard lock(texture_lock);
    info = descriptor_templates.at({d, t});
  }
  auto writes = std::make_shared<PushWrites>();
  writes->data.resize(info.entries.size());
  for (std::size_t i = 0; i < info.entries.size(); ++i) {
    auto& e = info.entries[i];
    auto size = descriptor_size(e.descriptorType);
    auto& payload = writes->data[i];
    payload.resize(size * e.descriptorCount);
    for (std::uint32_t j = 0; j < e.descriptorCount; ++j)
      std::memcpy(payload.data() + j * size, static_cast<const std::byte*>(data) + e.offset + j * e.stride,
                  size);
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstBinding = e.dstBinding;
    w.dstArrayElement = e.dstArrayElement;
    w.descriptorCount = e.descriptorCount;
    w.descriptorType = e.descriptorType;
    assign_descriptor_data(w, payload.data());
    translate_write(d, w);
    writes->writes.push_back(w);
  }
  // Expand now: Vulkan permits destroying a descriptor template immediately
  // after recording its push. Replaying a saved template handle would use freed
  // driver state when another texture upload is recorded later.
  record_push(cmd, info.point, layout, set, writes);
}
void VKAPI_CALL push_template2(VkCommandBuffer cmd, const VkPushDescriptorSetWithTemplateInfo* info) {
  if (info->pNext) throw std::runtime_error("push descriptor template chain unsupported");
  push_template(cmd, info->descriptorUpdateTemplate, info->layout, info->set, info->pData);
}
// Inspect all views under one lock. A read-only probe must not modify pData.
bool template_companion_locked(VkDevice d, const DescriptorTemplate& info, const std::byte* data) {
  for (const auto& entry : info.entries) {
    if (!image_descriptor(entry.descriptorType)) continue;
    for (std::uint32_t i = 0; i < entry.descriptorCount; ++i) {
      VkDescriptorImageInfo image;
      std::memcpy(&image, data + entry.offset + i * entry.stride, sizeof(image));
      if (translate_descriptor_locked(d, image)) return true;
    }
  }
  return false;
}
std::vector<std::byte> template_payload(VkDevice d, VkDescriptorUpdateTemplate t, const void* data,
                                        bool sampled, bool companions) {
  DescriptorTemplate info;
  {
    std::lock_guard lock(texture_lock);
    const auto it = descriptor_templates.find({d, t});
    if (it == descriptor_templates.end()) return {};
    const auto& record = it->second;
    sampled = sampled && std::ranges::any_of(record.entries, [](const auto& entry) {
      return entry.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT && entry.descriptorCount;
    });
    if (!sampled && (!companions || !template_companion_locked(d, record, static_cast<const std::byte*>(data))))
      return {};
    // Copy metadata only if this update needs a translated payload.
    info = record;
  }
  std::size_t bytes = 0;
  bool disjoint = true;
  for (const auto& entry : info.entries) {
    if (!entry.descriptorCount) continue;
    auto size = entry.descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK ? std::size_t(1) :
        entry.descriptorType == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR ? sizeof(VkAccelerationStructureKHR) :
        entry.descriptorType == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV ? sizeof(VkAccelerationStructureNV) :
        descriptor_size(entry.descriptorType);
    auto stride = entry.descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK ? std::size_t(1) : entry.stride;
    if (entry.offset < bytes || (entry.descriptorCount > 1 && stride < size)) disjoint = false;
    bytes = std::max(bytes, entry.offset + (entry.descriptorCount - 1) * stride + size);
  }
  const auto* first = static_cast<const std::byte*>(data);
  std::vector<std::byte> payload(first, first + bytes);
  auto visit = [&](auto translate) {
    for (const auto& entry : info.entries) {
      if (!image_descriptor(entry.descriptorType)) continue;
      for (std::uint32_t i = 0; i < entry.descriptorCount; ++i) {
        auto* slot = payload.data() + entry.offset + i * entry.stride;
        VkDescriptorImageInfo image;
        std::memcpy(&image, slot, sizeof(image));
        translate(entry.descriptorType, image);
        std::memcpy(slot, &image, sizeof(image));
      }
    }
  };
  auto input = [](VkDescriptorType type, VkDescriptorImageInfo& image) {
    if (type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) image.imageView = sampled_input_view(image.imageView);
  };
  // Batch companion lookups without nesting the sampled input registry lock.
  // Aliased slots must still be processed in the guest's original order.
  if (sampled && companions && !disjoint) {
    visit([&](VkDescriptorType type, VkDescriptorImageInfo& image) {
      input(type, image);
      std::lock_guard lock(texture_lock);
      translate_descriptor_locked(d, image);
    });
  } else {
    if (sampled) visit(input);
    if (companions) {
      std::lock_guard lock(texture_lock);
      visit([&](VkDescriptorType, VkDescriptorImageInfo& image) { translate_descriptor_locked(d, image); });
    }
  }
  return payload;
}
void VKAPI_CALL update_template(VkDevice d, VkDescriptorSet set, VkDescriptorUpdateTemplate t,
                                const void* data) {
  const bool companions = companion_view_count.load(std::memory_order_acquire) != 0;
  const bool sampled = sampled_input_reads();
  std::vector<std::byte> payload;
  if (companions || sampled) payload = template_payload(d, t, data, sampled, companions);
  // Host callbacks may create or destroy templates. Never call them under texture_lock.
  vk<PFN_vkUpdateDescriptorSetWithTemplate, "vkUpdateDescriptorSetWithTemplate">(d)(
      d, set, t, payload.empty() ? data : payload.data());
}
// Both query versions already have the native feature bits. Use that answer
// to choose a backing once and keep the 32-bit and 64-bit results consistent.
void guest_format_properties(VkPhysicalDevice p, VkFormat f, VkFormatProperties& out, void* chain) {
  const bool decode = emulated(p, f, &out);
  if (decode) {
    const auto backing = native_format_properties(p, texture_format(f).decoded);
    out.linearTilingFeatures = 0;
    out.bufferFeatures = 0;
    out.optimalTilingFeatures =
        backing.optimalTilingFeatures &
        (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
         VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
  } else if (f == VK_FORMAT_R8G8_UNORM && emulated_density_maps(p)) {
    out.optimalTilingFeatures |= VK_FORMAT_FEATURE_FRAGMENT_DENSITY_MAP_BIT_EXT;
  } else {
    return;
  }
  for (auto* next = static_cast<VkBaseOutStructure*>(chain); next; next = next->pNext) {
    if (next->sType != VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) continue;
    auto& p3 = *reinterpret_cast<VkFormatProperties3*>(next);
    if (decode) {
      p3.linearTilingFeatures = 0;
      p3.optimalTilingFeatures = out.optimalTilingFeatures;
      p3.bufferFeatures = 0;
    } else {
      p3.optimalTilingFeatures |= VK_FORMAT_FEATURE_2_FRAGMENT_DENSITY_MAP_BIT_EXT;
    }
  }
}
void VKAPI_CALL format_properties(VkPhysicalDevice p, VkFormat f, VkFormatProperties* out) {
  *out = native_format_properties(p, f);
  guest_format_properties(p, f, *out, nullptr);
}
void VKAPI_CALL format_properties2(VkPhysicalDevice p, VkFormat f, VkFormatProperties2* out) {
  native_format_properties2(p, f, out);
  guest_format_properties(p, f, out->formatProperties, out->pNext);
}
// Both Vulkan image format queries require zero capabilities for an
// unsupported shape. This exception applies only to the base properties.
VkResult unsupported_image_properties(VkImageFormatProperties* out) {
  *out = {};
  return VK_ERROR_FORMAT_NOT_SUPPORTED;
}
// What a decoded image of the guest's format can be: the host's answer for
// its storage. LINEAR is reported unsupported, as on the hosts it serves.
VkResult decoded_image_properties(VkPhysicalDevice p, VkFormat f, VkImageType type, VkImageTiling tiling,
                                  VkImageUsageFlags usage, VkImageCreateFlags flags, const void* chain,
                                  VkImageFormatProperties* out) {
  if (tiling != VK_IMAGE_TILING_OPTIMAL) return VK_ERROR_FORMAT_NOT_SUPPORTED;
  VkImageCreateInfo guest{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, chain, flags, type, f, {1, 1, 1}, 1, 1,
                          VK_SAMPLE_COUNT_1_BIT, tiling, usage};
  VkImageCreateInfo host{};
  if (!image_storage(guest, &host)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
  auto r = phys<PFN_vkGetPhysicalDeviceImageFormatProperties>(p, "vkGetPhysicalDeviceImageFormatProperties")(
      p, host.format, type, tiling, host.usage, host.flags, out);
  if (r == VK_SUCCESS) {
    const auto limits = NativeFormats::read_limits(p, native_formats(p));
    if (!limits) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
    out->maxResourceSize = std::min(out->maxResourceSize, VkDeviceSize(limits->storage_range));
  }
  return r;
}
// `chain` is the guest VkPhysicalDeviceImageFormatInfo2 chain, or nullptr.
VkResult image_properties_chained(VkPhysicalDevice p, VkFormat f, VkImageType type, VkImageTiling tiling,
                                  VkImageUsageFlags usage, VkImageCreateFlags flags, const void* chain,
                                  bool emulate, VkImageFormatProperties* out) {
  if (emulated_density_maps(p)) {
    // A density-only image is created as a sampled image (chain.cpp).
    usage &= ~VkImageUsageFlags(VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT);
    if (!usage) usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    flags &= ~VkImageCreateFlags(VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT);
  }
  if (!emulate) {
    auto r = phys<PFN_vkGetPhysicalDeviceImageFormatProperties>(p, "vkGetPhysicalDeviceImageFormatProperties")(
        p, f, type, tiling, usage, flags, out);
    if (r == VK_ERROR_FORMAT_NOT_SUPPORTED && texture_format(f)) {
      // A native compressed format the host refuses in this shape (sliced 3D)
      // is decoded at creation (emulated_image) and answered as decoded.
      VkImageFormatProperties decoded{};
      if (decoded_image_properties(p, f, type, tiling, usage, flags, chain, &decoded) == VK_SUCCESS) {
        *out = decoded;
        return VK_SUCCESS;
      }
    }
    return r;
  }
  const auto result = decoded_image_properties(p, f, type, tiling, usage, flags, chain, out);
  return result == VK_ERROR_FORMAT_NOT_SUPPORTED ? unsupported_image_properties(out) : result;
}
VkResult VKAPI_CALL image_properties(VkPhysicalDevice p, VkFormat f, VkImageType type, VkImageTiling tiling,
                                     VkImageUsageFlags usage, VkImageCreateFlags flags,
                                     VkImageFormatProperties* out) {
  return image_properties_chained(p, f, type, tiling, usage, flags, nullptr, emulated(p, f), out);
}
VkResult VKAPI_CALL image_properties2(VkPhysicalDevice p, const VkPhysicalDeviceImageFormatInfo2* info,
                                      VkImageFormatProperties2* out) {
  if (!emulated(p, info->format)) {
    auto host = *info;
    if (emulated_density_maps(p)) {
      host.usage &= ~VkImageUsageFlags(VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT);
      if (!host.usage) host.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
      host.flags &= ~VkImageCreateFlags(VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT);
    }
    auto result = phys<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        p, "vkGetPhysicalDeviceImageFormatProperties2")(p, &host, out);
    if (result == VK_SUCCESS) external_image_properties(out);
    // As image_properties_chained: a shape of a native format the host
    // refuses is decoded, when nothing but a format list extends the query.
    if (result == VK_ERROR_FORMAT_NOT_SUPPORTED && texture_format(info->format) && !out->pNext) {
      VkImageFormatProperties decoded{};
      if (decoded_image_properties(p, info->format, info->type, info->tiling, host.usage, host.flags, info->pNext,
                                   &decoded) == VK_SUCCESS) {
        out->imageFormatProperties = decoded;
        return VK_SUCCESS;
      }
    }
    return result;
  }
  // Only a format list may extend the query; it narrows the views as at creation.
  if (out->pNext) return unsupported_image_properties(&out->imageFormatProperties);
  return image_properties_chained(p, info->format, info->type, info->tiling, info->usage, info->flags,
                                  info->pNext, true, &out->imageFormatProperties);
}
void VKAPI_CALL features(VkPhysicalDevice p, VkPhysicalDeviceFeatures* out) {
  auto* formats = native_formats(p);
  if (formats && formats->features) {
    *out = *formats->features;
  } else {
    const auto before = formats ? formats->key : NativeFormats::Key{};
    phys<PFN_vkGetPhysicalDeviceFeatures>(p, "vkGetPhysicalDeviceFeatures")(p, out);
    if (formats && formats->key == before) formats->features = *out;
  }
  guest_texture_features(p, *out);
}
void VKAPI_CALL features2(VkPhysicalDevice p, VkPhysicalDeviceFeatures2* out) {
  phys<PFN_vkGetPhysicalDeviceFeatures2>(p, "vkGetPhysicalDeviceFeatures2")(p, out);
  guest_texture_features(p, out->features);
  for (auto* next = static_cast<VkBaseOutStructure*>(out->pNext); next; next = next->pNext) {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES)
      reinterpret_cast<VkPhysicalDeviceVulkan14Features*>(next)->hostImageCopy = VK_FALSE;
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES)
      reinterpret_cast<VkPhysicalDeviceHostImageCopyFeatures*>(next)->hostImageCopy = VK_FALSE;
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
      reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(next)->textureCompressionASTC_HDR = guest_astc_hdr(p);
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES)
      reinterpret_cast<VkPhysicalDeviceTextureCompressionASTCHDRFeatures*>(next)->textureCompressionASTC_HDR =
          guest_astc_hdr(p);
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT && emulated_density_maps(p)) {
      auto& density = *reinterpret_cast<VkPhysicalDeviceFragmentDensityMapFeaturesEXT*>(next);
      density.fragmentDensityMap = VK_TRUE;
      density.fragmentDensityMapDynamic = VK_FALSE;
      density.fragmentDensityMapNonSubsampledImages = VK_TRUE;
    }
  }
}
}  // namespace

bool jit_barriers(std::uint32_t count, const VkImageMemoryBarrier* images) {
  return forward_image_barriers<true>(count, images);
}
bool jit_barriers(const VkDependencyInfo* info) {
  return forward_image_barriers<true>(info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
}

void configure_lazy_texture_device(VkDevice d, VkQueue queue, std::uint32_t family,
                                    const VkPhysicalDeviceFeatures& features) {
  std::lock_guard lock(texture_lock);
  auto& config = lazy_devices[d];
  config.queue = queue; config.family = family; config.features = features;
  config.wait_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(cleanup_device_proc(d, "vkQueueWaitIdle"));
  if (!config.wait_idle) throw std::runtime_error("missing Vulkan cleanup command vkQueueWaitIdle");
}
void ensure_texture_source_test_queue(VkDevice d, VkQueue queue, std::uint32_t family) {
  std::lock_guard lock(texture_lock);
  // Preserve real private-queue features, including sparse companion coverage.
  if (lazy_devices.contains(d)) return;
  auto& config = lazy_devices[d];
  config.queue = queue; config.family = family;
  config.wait_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(cleanup_device_proc(d, "vkQueueWaitIdle"));
  if (!config.wait_idle) throw std::runtime_error("missing Vulkan cleanup command vkQueueWaitIdle");
}
namespace {
void gather_uploads(VkCommandBuffer cmd, std::vector<Commands::Upload>& uploads, bool& may_wait,
                    std::set<VkCommandBuffer>& visited) {
  if (!visited.insert(cmd).second) return;
  auto it = command_state.find(cmd);
  if (it == command_state.end()) return;
  uploads.insert(uploads.end(), it->second.uploads.begin(), it->second.uploads.end());
  may_wait |= it->second.may_wait;
  for (auto secondary : it->second.secondary) gather_uploads(secondary, uploads, may_wait, visited);
}
bool inactive_companion(const Image& img) {
  return std::ranges::any_of(img.companions, [](const auto& c) { return c->lazy && !c->active; });
}
VkResult retire_producer(LazyTextureDevice& config, const std::shared_ptr<TextureProducer>& producer) {
  if (producer->fence_submitted) return VK_SUCCESS;
  VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  info.waitSemaphoreCount = 1; info.pWaitSemaphores = &producer->semaphore; info.pWaitDstStageMask = &stage;
  auto mutex = gfx::queue_mutex(config.queue);
  std::lock_guard queue_lock(*mutex);
  auto r = vk<PFN_vkQueueSubmit>(producer->device, "vkQueueSubmit")(config.queue, 1, &info, producer->fence);
  if (r == VK_SUCCESS) { producer->fence_submitted = true; producer->consumed = true; }
  return r;
}

VkResult materialize_companion_impl(const std::shared_ptr<Image>& img, std::size_t plane) {
  auto& companion = *img->companions.at(plane - 1);
  if (!companion.lazy || companion.active) return VK_SUCCESS;
  const auto d = img->device;
  auto& config = lazy_devices.at(d);
  // Only submissions without unresolved guest waits are deferred. Waiting
  // for their private fences cannot depend on a later guest API call.
  for (const auto& [queue, producer] : img->producers) {
    if (auto r = retire_producer(config, producer); r != VK_SUCCESS) return r;
    if (auto r = vk<PFN_vkWaitForFences>(d, "vkWaitForFences")(
            d, 1, &producer->fence, VK_TRUE, UINT64_MAX); r != VK_SUCCESS) return r;
  }
  auto bindings = sparse_image_bindings(img->info, companion.requirements, companion.sparse);
  if (!companion.memory) {
    auto requirements = companion.requirements;
    requirements.size = bindings.bytes;
    if (auto r = allocate(d, requirements, &companion.memory); r != VK_SUCCESS) return r;
  }
  for (auto& tile : bindings.tiles) tile.memory = companion.memory;
  for (auto& tail : bindings.tails) tail.memory = companion.memory;
  VkSparseImageMemoryBindInfo tiles{companion.image,
      static_cast<std::uint32_t>(bindings.tiles.size()), bindings.tiles.data()};
  VkSparseImageOpaqueMemoryBindInfo tails{companion.image,
      static_cast<std::uint32_t>(bindings.tails.size()), bindings.tails.data()};
  VkBindSparseInfo bind{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
  bind.imageBindCount = bindings.tiles.empty() ? 0 : 1;
  bind.pImageBinds = &tiles;
  bind.imageOpaqueBindCount = bindings.tails.empty() ? 0 : 1;
  bind.pImageOpaqueBinds = &tails;
  auto source = img->uploaded.empty() ? nullptr : source_buffer(img);
  struct Initialization {
    VkDevice d;
    VkQueue queue;
    std::shared_ptr<Buffer> activation;
    VkFence fence{};
    VkCommandPool pool{};
    bool submitted = false;
    bool complete = false;
    bool activated = false;
    std::vector<std::shared_ptr<DecodeResources>> decodes;
    ~Initialization() {
      if (submitted && !complete) {
        auto mutex = gfx::queue_mutex(queue);
        std::lock_guard lock(*mutex);
        vk<PFN_vkQueueWaitIdle>(d, "vkQueueWaitIdle")(queue);
      }
      if (!activated) write_activation(activation, 0);
      if (pool) vk<PFN_vkDestroyCommandPool>(d, "vkDestroyCommandPool")(d, pool, nullptr);
      if (fence) vk<PFN_vkDestroyFence>(d, "vkDestroyFence")(d, fence, nullptr);
    }
  } init{d, config.queue, companion.activation};
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (auto r = vk<PFN_vkCreateFence>(d, "vkCreateFence")(d, &fi, nullptr, &init.fence);
      r != VK_SUCCESS) return r;
  {
    auto mutex = gfx::queue_mutex(config.queue);
    std::lock_guard queue_lock(*mutex);
    if (auto r = vk<PFN_vkQueueBindSparse>(d, "vkQueueBindSparse")(
            config.queue, 1, &bind, init.fence); r != VK_SUCCESS) return r;
    init.submitted = true;
  }
  // Sparse binding is not ordered against command-buffer execution without
  // synchronization. Finish it before submitting the initialization dispatch.
  if (auto r = vk<PFN_vkWaitForFences>(d, "vkWaitForFences")(
          d, 1, &init.fence, VK_TRUE, UINT64_MAX); r != VK_SUCCESS) return r;
  init.complete = true;
  if (auto r = vk<PFN_vkResetFences>(d, "vkResetFences")(d, 1, &init.fence);
      r != VK_SUCCESS) return r;
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = config.family;
  if (auto r = vk<PFN_vkCreateCommandPool>(d, "vkCreateCommandPool")(d, &pi, nullptr, &init.pool);
      r != VK_SUCCESS) return r;
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = init.pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer cmd{};
  if (auto r = vk<PFN_vkAllocateCommandBuffers>(d, "vkAllocateCommandBuffers")(d, &ai, &cmd);
      r != VK_SUCCESS) return r;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (auto r = vk<PFN_vkBeginCommandBuffer>(d, "vkBeginCommandBuffer")(cmd, &bi);
      r != VK_SUCCESS) return r;
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = companion.image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, img->info.mipLevels, 0, img->info.arrayLayers};
  barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  vk<PFN_vkCmdPipelineBarrier, "vkCmdPipelineBarrier">(d)(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  if (auto r = write_activation(companion.activation, 1); r != VK_SUCCESS) return r;
  for (const auto& [mip, layer, z] : img->uploaded) {
    auto extent = mip_extent(*img, mip);
    const auto& target = img->storage.planes()[plane];
    DecodeRegion region{texture_format(target.decode), extent.width, extent.height,
        ceil_div(extent.width, img->format.width),
        static_cast<std::uint32_t>(raw_offset(*img, mip, layer, z) / 4)};
    region.format.decoded = target.format;
    region.format.texel_bytes = target.texel_bytes;
    init.decodes.push_back(record_decode_image(d, cmd, source->buffer, source->size,
        companion.storage_views.at(mip), companion.activation->buffer, region,
        img->info.imageType == VK_IMAGE_TYPE_3D, img->info.imageType == VK_IMAGE_TYPE_3D ? z : layer));
  }
  memory_barrier(d, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
  auto r = vk<PFN_vkEndCommandBuffer>(d, "vkEndCommandBuffer")(cmd);
  if (r == VK_SUCCESS) {
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    auto mutex = gfx::queue_mutex(config.queue);
    std::lock_guard queue_lock(*mutex);
    r = vk<PFN_vkQueueSubmit>(d, "vkQueueSubmit")(config.queue, 1, &submit, init.fence);
    if (r == VK_SUCCESS) { init.submitted = true; init.complete = false; }
  }
  if (r == VK_SUCCESS)
    r = vk<PFN_vkWaitForFences>(d, "vkWaitForFences")(d, 1, &init.fence, VK_TRUE, UINT64_MAX);
  if (r != VK_SUCCESS) return r;
  init.complete = init.activated = true;
  companion.active = true;
  if (!inactive_companion(*img)) img->producers.clear();
  return VK_SUCCESS;
}

VkResult materialize_companion(const std::shared_ptr<Image>& img, std::size_t plane) {
  try { return materialize_companion_impl(img, plane); }
  catch (const TextureFailure& failure) { return failure.result; }
}
template<class Submit, class Native>
VkResult submit_textures(VkQueue queue, std::uint32_t count, const Submit* submits,
                         VkFence fence, Native native) {
  auto binding = queue_binding(queue);
  const auto d = binding ? binding->device : VK_NULL_HANDLE;
  std::unique_lock lock(texture_lock);
  auto device = lazy_devices.find(d);
  auto submit = [&](const Submit* infos) {
    if constexpr (std::is_same_v<Submit, VkSubmitInfo>)
      return timed_submit(queue, count, infos, fence, native);
    else return timed_submit2(queue, count, infos, fence, native);
  };
  if (device == lazy_devices.end()) { lock.unlock(); return submit(submits); }
  auto& config = device->second;
  auto [finite_queue, inserted] = config.finite_queues.try_emplace(queue, true);
  bool finite = finite_queue->second;
  std::vector<Commands::Upload> uploads;
  std::set<VkCommandBuffer> visited;
  for (std::uint32_t i = 0; i < count; ++i) {
    bool may_wait = false;
    if constexpr (std::is_same_v<Submit, VkSubmitInfo>) {
      may_wait = submits[i].waitSemaphoreCount != 0;
      for (std::uint32_t j = 0; j < submits[i].commandBufferCount; ++j)
        gather_uploads(submits[i].pCommandBuffers[j], uploads, may_wait, visited);
    } else {
      may_wait = submits[i].waitSemaphoreInfoCount != 0;
      for (std::uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j)
        gather_uploads(submits[i].pCommandBufferInfos[j].commandBuffer, uploads, may_wait, visited);
    }
    finite &= !may_wait;
  }
  // Before a potentially blocked producer enters a guest queue, back its
  // companions. Existing deferred producers have no unresolved guest waits.
  if (!finite) for (const auto& upload : uploads) {
    for (std::size_t plane = 1; plane < upload.image->storage.planes().size(); ++plane)
      if (auto r = materialize_companion(upload.image, plane); r != VK_SUCCESS) return r;
  }
  std::shared_ptr<TextureProducer> producer;
  std::vector<Submit> copies;
  std::vector<VkSemaphore> signals;
  std::vector<VkSemaphoreSubmitInfo> signals2;
  std::vector<std::uint64_t> signal_values;
  std::vector<std::uint32_t> signal_devices;
  Chain chain;
  if (finite && std::ranges::any_of(uploads, [](const auto& u) { return inactive_companion(*u.image); })) {
    producer = std::make_shared<TextureProducer>();
    producer->device = d;
    producer->destroy_fence = vk<PFN_vkDestroyFence>(d, "vkDestroyFence");
    producer->destroy_semaphore = vk<PFN_vkDestroySemaphore>(d, "vkDestroySemaphore");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (auto r = vk<PFN_vkCreateFence>(d, "vkCreateFence")(d, &fi, nullptr, &producer->fence);
        r != VK_SUCCESS) return r;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (auto r = vk<PFN_vkCreateSemaphore>(d, "vkCreateSemaphore")(d, &si, nullptr, &producer->semaphore);
        r != VK_SUCCESS) return r;
    copies.assign(submits, submits + count);
    auto& last = copies.back();
    if constexpr (std::is_same_v<Submit, VkSubmitInfo>) {
      if (last.signalSemaphoreCount) signals.assign(last.pSignalSemaphores,
          last.pSignalSemaphores + last.signalSemaphoreCount);
      signals.push_back(producer->semaphore);
      last.pSignalSemaphores = signals.data(); last.signalSemaphoreCount++;
      last.pNext = chain.translate(last.pNext);
      if (chain.result() != VK_SUCCESS) return chain.result();
      for (auto* node = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(last.pNext));
           node; node = node->pNext) {
        if (node->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
          auto& timeline = *reinterpret_cast<VkTimelineSemaphoreSubmitInfo*>(node);
          if (timeline.signalSemaphoreValueCount) signal_values.assign(timeline.pSignalSemaphoreValues,
              timeline.pSignalSemaphoreValues + timeline.signalSemaphoreValueCount);
          signal_values.push_back(0);
          timeline.signalSemaphoreValueCount++; timeline.pSignalSemaphoreValues = signal_values.data();
        } else if (node->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO) {
          auto& group = *reinterpret_cast<VkDeviceGroupSubmitInfo*>(node);
          if (group.signalSemaphoreCount) signal_devices.assign(group.pSignalSemaphoreDeviceIndices,
              group.pSignalSemaphoreDeviceIndices + group.signalSemaphoreCount);
          signal_devices.push_back(0);
          group.signalSemaphoreCount++; group.pSignalSemaphoreDeviceIndices = signal_devices.data();
        }
      }
    } else {
      if (last.signalSemaphoreInfoCount) signals2.assign(last.pSignalSemaphoreInfos,
          last.pSignalSemaphoreInfos + last.signalSemaphoreInfoCount);
      VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
      signal.semaphore = producer->semaphore; signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      signals2.push_back(signal);
      last.pSignalSemaphoreInfos = signals2.data(); last.signalSemaphoreInfoCount++;
    }
  }
  auto r = submit(copies.empty() ? submits : copies.data());
  if (r != VK_SUCCESS) return r;
  finite_queue->second = finite;
  for (const auto& upload : uploads) {
    upload.image->uploaded.emplace(upload.mip, upload.layer, upload.z);
    if (producer && inactive_companion(*upload.image)) upload.image->producers[queue] = producer;
  }
  if (producer) {
    config.pending.push_back(producer);
    // Failure here does not invalidate a successful guest submission. Keep
    // its signal alive and retry the private wait at first use instead.
    retire_producer(config, producer);
  }
  std::erase_if(config.pending, [&](const auto& p) {
    return p->fence_submitted && vk<PFN_vkGetFenceStatus>(d, "vkGetFenceStatus")(d, p->fence) == VK_SUCCESS;
  });
  return r;
}
} // namespace
namespace {
// Counts a guest submission and returns the Venture passes in its command buffers.
template <class Submit>
std::uint64_t count_guest_submit(std::uint32_t count, const Submit* submits) {
  if (guest_submits.fetch_add(1, std::memory_order_relaxed) == 0)
    passes_at_first_submit.store(decode_passes.load(std::memory_order_relaxed) + bc7_passes.load(std::memory_order_relaxed) +
                                 depth_passes.load(std::memory_order_relaxed), std::memory_order_relaxed);
  std::uint64_t passes = 0;
  std::lock_guard lock(texture_lock);
  if (command_state.empty()) return 0;
  auto add = [&](VkCommandBuffer cmd) {
    if (auto it = command_state.find(cmd); it != command_state.end()) passes += it->second.passes;
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    if constexpr (std::is_same_v<Submit, VkSubmitInfo>)
      for (std::uint32_t j = 0; j < submits[i].commandBufferCount; ++j) add(submits[i].pCommandBuffers[j]);
    else
      for (std::uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j)
        add(submits[i].pCommandBufferInfos[j].commandBuffer);
  }
  return passes;
}
// Marks the command buffers of an accepted submission, and the secondaries they
// execute, with the queue's submission serial. True if any holds Venture state.
template <class Submit>
bool note_guest_submit(VkQueue queue, std::uint64_t serial, std::uint32_t count, const Submit* submits) {
  std::lock_guard lock(texture_lock);
  if (command_state.empty()) return false;
  bool noted = false;
  // Only command buffers holding pass objects; compute state replay alone holds nothing on the GPU.
  auto mark = [&](Commands& state) {
    if (!holds_pass_objects(state)) return;
    auto at = std::ranges::find(state.submitted, queue, &std::pair<VkQueue, std::uint64_t>::first);
    if (at == state.submitted.end()) state.submitted.emplace_back(queue, serial);
    else at->second = serial;
    noted = true;
  };
  auto add = [&](VkCommandBuffer cmd) {
    auto it = command_state.find(cmd);
    if (it == command_state.end()) return;
    mark(it->second);
    for (auto secondary : it->second.executed)
      if (auto s = command_state.find(secondary); s != command_state.end()) mark(s->second);
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    if constexpr (std::is_same_v<Submit, VkSubmitInfo>)
      for (std::uint32_t j = 0; j < submits[i].commandBufferCount; ++j) add(submits[i].pCommandBuffers[j]);
    else
      for (std::uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j)
        add(submits[i].pCommandBufferInfos[j].commandBuffer);
  }
  return noted;
}
// After an accepted submission holding Venture state, a fence follows it, so a
// release after the guest waited for that work finds it complete.
template <class Submit>
void track_guest_submit(VkQueue queue, std::uint32_t count, const Submit* submits) {
  if (note_guest_submit(queue, deferred_free_serial(queue), count, submits)) deferred_free_cover(queue);
}
}  // namespace
// Passes are counted when recorded and again when the driver accepts a submission
// holding them: a device lost before then (the loss is reported by a later call)
// cannot have been caused by passes that never reached the GPU.
std::string texture_pass_census() {
  const auto first = passes_at_first_submit.load(std::memory_order_relaxed);
  return std::format("{} guest submissions; Venture recorded {} texture decodes, {} BC7 encodes and {} depth "
                     "conversions into guest command buffers ({} before the first submission; {} in submissions "
                     "the driver accepted)",
                     guest_submits.load(std::memory_order_relaxed), decode_passes.load(std::memory_order_relaxed),
                     bc7_passes.load(std::memory_order_relaxed), depth_passes.load(std::memory_order_relaxed),
                     first == UINT64_MAX ? std::string("none submitted") : std::to_string(first),
                     passes_submitted.load(std::memory_order_relaxed));
}
VkResult texture_submit(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits,
                        VkFence fence, PFN_vkQueueSubmit native) {
  const auto passes = count_guest_submit(count, submits);
  auto result = submit_textures(queue, count, submits, fence, native);
  if (result == VK_SUCCESS) {
    passes_submitted.fetch_add(passes, std::memory_order_relaxed);
    track_guest_submit(queue, count, submits);
    submitted_layouts(count, submits);
  }
  if (have_pageable_sources.load(std::memory_order_relaxed) && result == VK_SUCCESS) {
    auto binding = queue_binding(queue);
    if (!binding) return result;
    try { retire_sources(binding->device, false); }
    catch (...) { /* Retirement must not fail an already successful submission. */ }
  }
  return result;
}
VkResult texture_submit2(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits,
                         VkFence fence, PFN_vkQueueSubmit2 native) {
  const auto passes = count_guest_submit(count, submits);
  auto result = submit_textures(queue, count, submits, fence, native);
  if (result == VK_SUCCESS) {
    passes_submitted.fetch_add(passes, std::memory_order_relaxed);
    track_guest_submit(queue, count, submits);
    submitted_layouts(count, submits);
  }
  if (have_pageable_sources.load(std::memory_order_relaxed) && result == VK_SUCCESS) {
    auto binding = queue_binding(queue);
    if (!binding) return result;
    try { retire_sources(binding->device, false); }
    catch (...) { /* Retirement must not fail an already successful submission. */ }
  }
  return result;
}
void force_pageable_texture_sources(bool forced) { pageable_sources_forced.store(forced); }
void trim_texture_sources(VkDevice device) { retire_sources(device, true); }
void wait_texture_sources(VkDevice device) {
  std::shared_future<void> pending;
  {
    std::lock_guard lock(texture_lock);
    if (auto it = source_workers.find(device); it != source_workers.end()) pending = it->second.pending;
  }
  if (pending.valid()) pending.wait();
}
bool texture_source_gpu_resident(VkImage handle) {
  std::lock_guard lock(texture_lock);
  auto img = image(handle);
  return img && bool(img->shadow);
}
void set_texture_source_copy_hook(std::function<void()> hook) {
  std::lock_guard lock(texture_lock);
  source_copy_hook = std::move(hook);
}
void set_texture_source_worker_hook(std::function<void()> hook) {
  std::lock_guard lock(texture_lock);
  source_worker_hook = std::move(hook);
}
std::size_t texture_source_scan_count(VkDevice device) {
  std::lock_guard lock(texture_lock);
  return source_workers.at(device).scanned;
}
void texture_queue_idle(VkQueue queue) {
  std::lock_guard lock(texture_lock);
  auto binding = queue_binding(queue);
  if (binding && lazy_devices.contains(binding->device)) lazy_devices.at(binding->device).finite_queues[queue] = true;
}
void texture_queue_uncertain(VkQueue queue) {
  std::lock_guard lock(texture_lock);
  auto binding = queue_binding(queue);
  if (binding && lazy_devices.contains(binding->device)) lazy_devices.at(binding->device).finite_queues[queue] = false;
}
namespace {
fault_markers::Pass decode_pass(fault_markers::PassKind kind, const DecodeRegion& region, VkFormat output,
                                VkDeviceSize source_size, const std::uint32_t (&groups)[3],
                                const fault_markers::Site& site) {
  return {kind, region.format.compressed, output, region.width, region.height, VkDeviceSize(region.source_word) * 4,
          source_size, {groups[0], groups[1], groups[2]}, site};
}
}  // namespace
// All pooled buffer sets use the same three storage bindings. A direct
// image or a standalone pass owns just one set and never recycles it.
static std::unique_ptr<TextureDescriptorPool> texture_descriptor_pool(const Pipeline& p, VkCommandBuffer cmd,
                                                                     bool image_output, bool batch) {
  if (batch) {
    const auto key = std::pair{p.device, command_pool(cmd)};
    std::lock_guard lock(texture_lock);
    auto& idle = scratch_pools[key].descriptors;
    if (!idle.empty()) {
      auto pool = std::move(idle.back());
      idle.pop_back();
      --scratch_budgets.at(p.device).descriptor_pools;
      return pool;
    }
  }
  auto pool = std::make_unique<TextureDescriptorPool>();
  pool->device = p.device;
  pool->destroy = vk<PFN_vkDestroyDescriptorPool, "vkDestroyDescriptorPool">(p.device);
  auto create = [&](unsigned count) {
    VkDescriptorPoolSize sizes[] = {{p.buffer_type, (image_output ? 2u : 3u) * count},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = count;
    pi.poolSizeCount = image_output ? 2 : 1;
    pi.pPoolSizes = sizes;
    VkDescriptorPool handle{};
    const auto result = vk<PFN_vkCreateDescriptorPool, "vkCreateDescriptorPool">(p.device)(
        p.device, &pi, nullptr, &handle);
    if (result == VK_SUCCESS) {
      pool->handle = handle;
      pool->capacity = count;
    }
    return result;
  };
  auto result = create(batch ? unsigned(pool->sets.size()) : 1);
  if (batch && out_of_memory_result(result)) result = create(1);
  checked(result);
  return pool;
}
static VkDescriptorSet allocate_texture_set(DecodeResources& resources, VkCommandBuffer cmd,
                                             bool image_output, bool batch) {
  const auto& p = *resources.pipeline;
  auto& pools = resources.pools;
  if (pools.empty() || pools.back()->used == pools.back()->capacity)
    pools.push_back(texture_descriptor_pool(p, cmd, image_output, batch));
  auto& pool = *pools.back();
  auto& slot = pool.sets[pool.used];
  if (!slot) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool.handle;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &p.descriptors;
    VkDescriptorSet set{};
    checked(vk<PFN_vkAllocateDescriptorSets, "vkAllocateDescriptorSets">(p.device)(p.device, &ai, &set));
    slot = set;
  }
  ++pool.used;
  return slot;
}
// Bind once per upload, including after any guest pipeline change.
static void bind_texture(DecodeResources& resources, VkCommandBuffer cmd, VkDescriptorBufferInfo input,
                         VkDescriptorBufferInfo rgba, VkDescriptorBufferInfo encoded = {},
                         VkImageView destination = VK_NULL_HANDLE, BufferBinding* binding = nullptr) {
  auto& p = *resources.pipeline;
  const auto d = p.device;
  const bool dynamic = p.buffer_type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
  const auto bind_set = [&](VkDescriptorSet set) {
    // Mips are addressed by the shader. Every dynamic binding in the set
    // requires an offset, including those unused by the current pipeline.
    constexpr std::uint32_t offsets[3]{};
    vk<PFN_vkCmdBindDescriptorSets, "vkCmdBindDescriptorSets">(d)(
        cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, dynamic ? 3 : 0, dynamic ? offsets : nullptr);
  };
  // Supply live buffers in all dynamic slots, including the unused input of
  // a standalone encode and the unused output of a decode without BC7.
  if (dynamic) {
    if (!input.buffer) input = rgba;
    if (!encoded.buffer) encoded = rgba;
  }
  // Direct image output uses binding 1 for the view and 2 for its activation word.
  const std::array buffers{input, rgba, destination ? rgba : encoded};
  // Mips address the same buffers through push constants. The source and
  // scratch stay alive for the recording, even if a later upload grows them.
  const bool reuse = !p.push && binding && binding->matches(buffers);
  VkDescriptorSet set{};
  if (!p.push && !reuse)
    set = allocate_texture_set(resources, cmd, destination != VK_NULL_HANDLE, binding != nullptr);
  vk<PFN_vkCmdBindPipeline, "vkCmdBindPipeline">(d)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
  if (reuse) return bind_set(binding->set);
  VkDescriptorImageInfo image{VK_NULL_HANDLE, destination, VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet writes[3]{};
  const unsigned first = input.buffer ? 0 : 1;
  const unsigned count = (destination || encoded.buffer ? 3 : 2) - first;
  for (unsigned i = 0; i < count; ++i) {
    auto& w = writes[i];
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = first + i;
    w.descriptorCount = 1;
    if (w.dstBinding == 1 && destination) {
      w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      w.pImageInfo = &image;
    } else {
      w.descriptorType = p.buffer_type;
      w.pBufferInfo = &buffers[w.dstBinding];
    }
  }
  if (p.push) {
    p.push(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, count, writes);
  } else {
    vk<PFN_vkUpdateDescriptorSets, "vkUpdateDescriptorSets">(d)(d, count, writes, 0, nullptr);
    if (binding) *binding = {set, buffers};
    bind_set(set);
  }
}
static void dispatch_bc7(const Pipeline& encoder, VkCommandBuffer cmd, VkDeviceSize source_size,
                         std::uint32_t width, std::uint32_t height, const fault_markers::Site& site) {
  count_pass(bc7_passes, cmd);
  fault_markers::Pass marked{fault_markers::PassKind::bc7_encode, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_BC7_UNORM_BLOCK,
                             width, height, 0, source_size,
                             {ceil_div(width, 32u), encoder.groups_y_4x4(height), 1}, site};
  FaultPass pass(cmd, marked);
  vk<PFN_vkCmdDispatch, "vkCmdDispatch">(encoder.device)(cmd, marked.groups[0], marked.groups[1], marked.groups[2]);
}
namespace {
void decode_buffer(DecodeResources& resources, VkDevice d, VkCommandBuffer cmd, VkDescriptorBufferInfo source,
                   VkDescriptorBufferInfo dest, VkDescriptorBufferInfo encoded, const DecodeRegion& region,
                   const fault_markers::Site& site, BufferBinding* binding, const AddressPush* addresses) {
  // One workgroup per ASTC block, or one invocation per ETC2/EAC block.
  const bool is_astc = astc(region.format.compressed);
  const bool direct = addresses != nullptr;
  if (!resources.pipeline || (resources.pipeline->binding == TextureBinding::addresses) != direct) {
    const auto mode = is_astc ? astc_mode : etc2_decode_mode;
    const auto access = direct ? TextureBinding::addresses : descriptor_binding(d, mode);
    resources.pipeline = start_pipeline(d, mode, access).get();
    resources.encoder.reset();
  }
  // Reuse the decoder's push constants and, where applicable, its set.
  if (encoded.buffer && !resources.encoder)
    resources.encoder = start_pipeline(d, bc7_mode, resources.pipeline->binding).get();
  count_pass(decode_passes, cmd);
  const std::uint32_t groups[] = {
      ceil_div(region.width, is_astc ? region.format.width : 32u),
      is_astc ? ceil_div(region.height, region.format.height) : resources.pipeline->groups_y_4x4(region.height), 1};
  {
    FaultPass pass(cmd, decode_pass(fault_markers::PassKind::decode, region, region.format.decoded, source.range,
                                    groups, site));
    if (addresses) {
      vk<PFN_vkCmdBindPipeline, "vkCmdBindPipeline">(d)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, resources.pipeline->pipeline);
      vk<PFN_vkCmdPushConstants, "vkCmdPushConstants">(d)(cmd, resources.pipeline->layout,
                                                         VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(*addresses), addresses);
    } else {
      bind_texture(resources, cmd, source, dest, encoded, VK_NULL_HANDLE, binding);
      const DecodePush push(region, region.format.texel_bytes == 8 ? 0x80000000u : 0u);
      vk<PFN_vkCmdPushConstants, "vkCmdPushConstants">(d)(cmd, resources.pipeline->layout,
                                                         VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    }
    vk<PFN_vkCmdDispatch, "vkCmdDispatch">(d)(cmd, groups[0], groups[1], groups[2]);
  }
  if (encoded.buffer) {
    memory_barrier(d, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    vk<PFN_vkCmdBindPipeline, "vkCmdBindPipeline">(d)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                                       resources.encoder->pipeline);
    dispatch_bc7(*resources.encoder, cmd, dest.range, region.width, region.height, site);
  }
}
}  // namespace
std::shared_ptr<DecodeResources> record_decode(VkDevice d, VkCommandBuffer cmd, VkBuffer source,
                                               VkDeviceSize source_size, VkBuffer dest,
                                               VkDeviceSize dest_size, const DecodeRegion& region,
                                               const fault_markers::Site& site, VkDescriptorBufferInfo encoded) {
  auto resources = std::make_shared<DecodeResources>();
  decode_buffer(*resources, d, cmd, {source, 0, source_size}, {dest, 0, dest_size}, encoded, region, site);
  return resources;
}
std::shared_ptr<DecodeResources> record_encode_bc7(VkDevice d, VkCommandBuffer cmd, VkBuffer source,
    VkDeviceSize source_size, VkBuffer dest, VkDeviceSize dest_size, std::uint32_t width, std::uint32_t height,
    const fault_markers::Site& site) {
  auto resources = std::make_shared<DecodeResources>();
  resources->pipeline = image_pipeline(d, bc7_mode);
  bind_texture(*resources, cmd, {}, {source, 0, source_size}, {dest, 0, dest_size});
  const std::uint32_t push[] = {width, height};
  vk<PFN_vkCmdPushConstants, "vkCmdPushConstants">(d)(cmd, resources->pipeline->layout,
                                                       VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
  dispatch_bc7(*resources->pipeline, cmd, source_size, width, height, site);
  return resources;
}
std::shared_ptr<DecodeResources> record_decode_image(VkDevice d, VkCommandBuffer cmd, VkBuffer source,
    VkDeviceSize source_size, VkImageView destination, VkBuffer activation, const DecodeRegion& region,
    bool volume, std::uint32_t slice, const fault_markers::Site& site) {
  if ((region.format.compressed < VK_FORMAT_ASTC_4x4_UNORM_BLOCK ||
       region.format.compressed > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) &&
      (region.format.compressed < VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK ||
       region.format.compressed > VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK))
    throw std::runtime_error("direct image decode requires ASTC");
  auto resources = std::make_shared<DecodeResources>();
  const bool srgb = region.format.decoded == VK_FORMAT_R8G8B8A8_SRGB;
  resources->pipeline = image_pipeline(d, region.format.decoded == VK_FORMAT_R8G8B8A8_UNORM
      ? (volume ? 6u : 5u) : (volume ? 3u : 1u) + unsigned(srgb));
  count_pass(decode_passes, cmd);
  const std::uint32_t groups[] = {ceil_div(region.width, region.format.width),
                                  ceil_div(region.height, region.format.height), 1};
  FaultPass pass(cmd, decode_pass(fault_markers::PassKind::decode_image, region, region.format.decoded, source_size,
                                  groups, site));
  bind_texture(*resources, cmd, {source, 0, source_size}, {activation, 0, sizeof(std::uint32_t)}, {}, destination);
  const ImageDecodePush push{{region, slice}, region.image_offset};
  vk<PFN_vkCmdPushConstants>(d, "vkCmdPushConstants")(cmd, resources->pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT,
      0, sizeof(push), &push);
  vk<PFN_vkCmdDispatch>(d, "vkCmdDispatch")(cmd, groups[0], groups[1], groups[2]);
  return resources;
}
SparseImageBindings sparse_image_bindings(const VkImageCreateInfo& image,
    const VkMemoryRequirements& memory, const VkSparseImageMemoryRequirements& sparse) {
  SparseImageBindings plan;
  const auto granularity = sparse.formatProperties.imageGranularity;
  if (!memory.alignment || !granularity.width || !granularity.height || !granularity.depth ||
      sparse.formatProperties.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT)
    throw std::runtime_error("unsupported sparse image geometry");
  auto align = [&](VkDeviceSize size) { return (size + memory.alignment - 1) / memory.alignment * memory.alignment; };
  for (std::uint32_t layer = 0; layer < image.arrayLayers; ++layer) {
    for (std::uint32_t mip = 0; mip < std::min(image.mipLevels, sparse.imageMipTailFirstLod); ++mip) {
      VkExtent3D extent{std::max(1u, image.extent.width >> mip),
                        std::max(1u, image.extent.height >> mip),
                        std::max(1u, image.extent.depth >> mip)};
      for (std::uint32_t z = 0; z < extent.depth; z += granularity.depth)
        for (std::uint32_t y = 0; y < extent.height; y += granularity.height)
          for (std::uint32_t x = 0; x < extent.width; x += granularity.width) {
            VkSparseImageMemoryBind bind{};
            bind.subresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer};
            bind.offset = {std::int32_t(x), std::int32_t(y), std::int32_t(z)};
            bind.extent = {std::min(granularity.width, extent.width - x),
                           std::min(granularity.height, extent.height - y),
                           std::min(granularity.depth, extent.depth - z)};
            bind.memoryOffset = plan.bytes;
            plan.tiles.push_back(bind);
            plan.bytes += memory.alignment;
          }
    }
    if (sparse.imageMipTailFirstLod < image.mipLevels && sparse.imageMipTailSize &&
        (!(sparse.formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) || layer == 0)) {
      VkSparseMemoryBind tail{};
      tail.resourceOffset = sparse.imageMipTailOffset;
      if (!(sparse.formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT))
        tail.resourceOffset += layer * sparse.imageMipTailStride;
      tail.size = sparse.imageMipTailSize;
      plan.bytes = align(plan.bytes);
      tail.memoryOffset = plan.bytes;
      plan.tails.push_back(tail);
      plan.bytes += tail.size;
    }
  }
  plan.bytes = align(plan.bytes);
  return plan;
}

TextureFormat texture_format(VkFormat format) {
  constexpr std::uint32_t sizes[][2] = {{4, 4}, {5, 4},  {5, 5},  {6, 5},  {6, 6},   {8, 5},   {8, 6},
                                        {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
  // ASTC HDR decodes to FP16 (shaders/decode.comp), in the footprint order of the LDR pairs.
  if (format >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && format <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK) {
    auto index = static_cast<unsigned>(format - VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK);
    return {format, VK_FORMAT_R16G16B16A16_SFLOAT, sizes[index][0], sizes[index][1], 16, 8u};
  }
  if (format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) {
    auto index = static_cast<unsigned>(format - VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    bool srgb = index & 1;
    return {format,
            srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM,
            sizes[index / 2][0],
            sizes[index / 2][1],
            16,
            4u};
  }
  if (format >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && format <= VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK) {
    bool srgb = (format - VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK) & 1;
    return {format, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4,
            4,      format >= VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK ? 16u : 8u,  4};
  }
  if (format >= VK_FORMAT_EAC_R11_UNORM_BLOCK && format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) {
    bool rg = format >= VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
    return {format, rg ? VK_FORMAT_R32G32_SFLOAT : VK_FORMAT_R32_SFLOAT, 4, 4, rg ? 16u : 8u, rg ? 8u : 4u};
  }
  return {};
}
TextureStorage texture_storage(VkFormat format, bool mutable_format, std::span<const VkFormat> view_formats,
                               bool compressed) {
  const auto [primary, alternate, shared] =
      mutable_format ? mutable_texture_views(format, view_formats) : TextureViews{format};
  const auto base = texture_format(primary);
  if (!base) return {};
  TextureStorage storage;
  if (shared) {
    storage = TextureStorage({base.decoded, base.compressed, alternate, base.texel_bytes,
                              alternate, VK_FORMAT_R8G8B8A8_SRGB});
  } else {
    auto plane = [](const TextureFormat& t) {
      return TextureStorage::Plane{t.decoded, t.compressed, t.compressed, t.texel_bytes};
    };
    storage = alternate ? TextureStorage(plane(base), plane(texture_format(alternate)))
                        : TextureStorage(plane(base));
  }
  if (compressed) use_bc7_storage(storage);
  return storage;
}
std::optional<TextureView> texture_view(const TextureStorage& storage, VkFormat format, VkFormat decode_mode) {
  const bool linear_astc = (format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK &&
      format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK && (format & 1)) ||
      (format >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && format <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK);
  const auto planes = storage.planes();
  for (std::size_t i = 0; i < planes.size(); ++i) {
    const auto& p = planes[i];
    const bool alternate = p.shared() && p.alternate_guest == format;
    if (p.guest != format && !alternate) continue;
    // A BC7 plane holds the UNORM8 decode, re-encoded.
    const auto stored = p.format == VK_FORMAT_BC7_UNORM_BLOCK ? VK_FORMAT_R8G8B8A8_UNORM : p.format;
    if (linear_astc && decode_mode != VK_FORMAT_UNDEFINED && stored != decode_mode) continue;
    return TextureView{i, alternate ? p.alternate_format : p.format};
  }
  return std::nullopt;
}
void force_texture_emulation(bool forced) { emulation_forced.store(forced, std::memory_order_relaxed); }
void force_linear_compressed_refusal(bool forced) { linear_refusal_forced.store(forced, std::memory_order_relaxed); }
void force_texture_compression(int mode) { compression_forced.store(mode, std::memory_order_relaxed); }
std::vector<VkImage> emulated_texture_planes(VkImage handle) {
  std::vector<VkImage> out;
  if (auto img = image(handle))
    for (std::size_t i = 0; i < img->storage.planes().size(); ++i) out.push_back(img->plane(i));
  return out;
}
void texture_extensions(VkPhysicalDevice physical, std::vector<VkExtensionProperties>& extensions) {
  // Only native ASTC forwards explicit FP16 view precision. Emulated LDR
  // images have UNORM8 storage and must not advertise the broader contract.
  if (emulated(physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK))
    std::erase_if(extensions, [](const auto& extension) {
      return std::string_view(extension.extensionName) == VK_EXT_ASTC_DECODE_MODE_EXTENSION_NAME;
    });
  // Without ASTC HDR, Unity decodes HDR textures on the CPU, then re-encodes them
  // to RGB9E5 on its render thread, stalling level loads (Batman: Arkham Shadow).
  if (!host_astc_hdr(physical) && guest_astc_hdr(physical)) {
    VkExtensionProperties hdr{};
    std::strcpy(hdr.extensionName, VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME);
    hdr.specVersion = VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_SPEC_VERSION;
    extensions.push_back(hdr);
  }
}
namespace {
// Many footprints decode to the same host format. When that format is
// sampleable, both native and decoded images meet the feature requirement.
// Otherwise every affected footprint must be supported natively.
struct SampledFormats {
  VkPhysicalDevice physical;
  bool all_sampled = true;
  std::array<VkFormat, 4> sampled{};  // LDR and ETC2/EAC share both RGBA8 formats.
  std::size_t count = 0;

  bool supports(int first, int last) {
    for (int f = first; f <= last; ++f) {
      auto format = static_cast<VkFormat>(f);
      const auto backing = texture_format(format).decoded;
      const auto end = sampled.begin() + count;
      if (std::find(sampled.begin(), end, backing) != end) continue;
      const auto properties = native_format_properties(physical, backing);
      if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) {
        if (count < sampled.size()) sampled[count++] = backing;
      } else {
        all_sampled = false;
        if (emulated(physical, format)) return false;
      }
    }
    return true;
  }
};
}  // namespace
bool guest_astc_hdr(VkPhysicalDevice physical) {
  return SampledFormats{physical}.supports(VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK, VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK);
}
bool host_astc_hdr(VkPhysicalDevice physical) { return !emulated(physical, VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK); }
void host_astc_hdr_features(VkPhysicalDevice physical, const void* chain) {
  if (host_astc_hdr(physical)) return;
  for (auto* next = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(chain)); next;
       next = next->pNext) {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
      reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(next)->textureCompressionASTC_HDR = VK_FALSE;
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES)
      reinterpret_cast<VkPhysicalDeviceTextureCompressionASTCHDRFeatures*>(next)->textureCompressionASTC_HDR =
          VK_FALSE;
  }
}
void guest_texture_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures& out) {
  auto* cache = native_formats(physical);
  if (cache && cache->all_sampled) {
    out.textureCompressionASTC_LDR = out.textureCompressionETC2 = VK_TRUE;
    return;
  }
  const auto before = cache ? cache->key : NativeFormats::Key{};
  SampledFormats formats{physical};
  out.textureCompressionASTC_LDR =
      formats.supports(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
  out.textureCompressionETC2 =
      formats.supports(VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK);
  // Native support can be overridden. Only a complete set of sampleable
  // decode backings guarantees support independently of the current settings.
  if (cache && cache->key == before) cache->all_sampled = formats.all_sampled;
}
VkResult host_texture_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures& requested) {
  VkPhysicalDeviceFeatures native{};
  phys<PFN_vkGetPhysicalDeviceFeatures>(physical, "vkGetPhysicalDeviceFeatures")(physical, &native);
  auto available = native;
  guest_texture_features(physical, available);
  if ((requested.textureCompressionASTC_LDR && !available.textureCompressionASTC_LDR) ||
      (requested.textureCompressionETC2 && !available.textureCompressionETC2))
    return VK_ERROR_FEATURE_NOT_PRESENT;
  // A format the host samples is the host's own image even when the guest
  // never enabled its feature (a Quest driver samples ASTC either way), so a
  // host feature behind a passed-through format is always enabled.
  requested.textureCompressionASTC_LDR = native.textureCompressionASTC_LDR &&
      (requested.textureCompressionASTC_LDR || !emulated(physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK));
  requested.textureCompressionETC2 = native.textureCompressionETC2 &&
      (requested.textureCompressionETC2 || !emulated(physical, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK));
  static std::once_flag reported;
  std::call_once(reported, [&] {
    log::info("vulkan", "ASTC: LDR {}, HDR {}{}",
              emulated(physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK) ? "decoded by Venture" : "native (passed through)",
              host_astc_hdr(physical) ? "native (passed through)" : "decoded by Venture",
              gfx::native_astc_allowed() ? "" : " (VENTURE_NATIVE_ASTC=0)");
  });
  // BC7 storage for decoded textures under GPU memory pressure (create_image).
  requested.textureCompressionBC |= native.textureCompressionBC;
  if (guest_anisotropy(physical) > 0) requested.samplerAnisotropy = VK_TRUE;
  return VK_SUCCESS;
}
float guest_anisotropy(VkPhysicalDevice physical) {
  static std::mutex lock;
  static std::map<VkPhysicalDevice, float> levels;
  std::lock_guard guard(lock);
  if (auto it = levels.find(physical); it != levels.end()) return it->second;
  VkPhysicalDeviceProperties properties{};
  VkPhysicalDeviceFeatures features{};
  phys<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
  phys<PFN_vkGetPhysicalDeviceFeatures>(physical, "vkGetPhysicalDeviceFeatures")(physical, &features);
  return levels[physical] = gfx::anisotropy_level(properties, features);
}
// Returns a retired command buffer's scratch to its pool; the rest is destroyed
// after the lock is released (`done` outlives `lock`).
static void finish_retiring(std::uint64_t id) {
  Commands done;
  std::lock_guard lock(texture_lock);
  auto it = retiring.find(id);
  if (it == retiring.end()) return;  // the device was released first
  done = std::move(it->second.commands);
  const auto device = it->second.device;
  const bool trimmed = scratch_trims[done.decode_pool] != it->second.trims;
  retiring.erase(it);
  // A released device took its retiring commands, so this device is alive.
  if (!done.decoded.empty() && !trimmed) {
    auto& budget = scratch_budgets[device];
    auto& idle = scratch_pools[done.decode_pool];
    const auto limit = venture::memory_pressure::level() == venture::memory_pressure::Level::normal
                           ? scratch_byte_limit : reserved_scratch_limit;
    for (auto& b : done.decoded) {
      if (budget.count == scratch_count_limit || budget.bytes >= limit || b->allocation_size > limit - budget.bytes)
        continue;
      budget.bytes += b->allocation_size;
      ++budget.count;
      idle.buffers.push_back(std::move(b));
    }
    // Only completed recordings hand their sets back. The buffer mappings
    // are recording-local, so the next owner rewrites each set before use.
    if (done.buffer_decodes) {
      for (auto* decoder : {&done.buffer_decodes->astc, &done.buffer_decodes->etc2}) {
        for (auto& pool : decoder->pools) {
          if (budget.descriptor_pools == idle_descriptor_pool_limit) break;
          pool->used = 0;
          idle.descriptors.push_back(std::move(pool));
          ++budget.descriptor_pools;
        }
      }
    }
  }
}
// Skip a run of empty records under one lock, but retire only one live
// record at a time. Its destructors and completion checks must run unlocked.
static void retire_next_commands(VkDevice device, std::span<const VkCommandBuffer>& pending) {
  Commands removed;
  std::uint64_t id = 0;
  std::vector<std::pair<VkQueue, std::uint64_t>> waits;
  {
    std::lock_guard lock(texture_lock);
    if (command_state.empty()) {
      pending = {};
      return;
    }
    auto it = command_state.end();
    do {
      it = command_state.find(pending.front());
      pending = pending.subspan(1);
    } while (it == command_state.end() && !pending.empty());
    if (it == command_state.end()) return;
    removed = std::move(it->second);
    command_state.erase(it);
    if (holds_pass_objects(removed)) {
      id = ++retiring_serial;
      waits = std::move(removed.submitted);
      const auto trims = scratch_trims[removed.decode_pool];
      retiring.emplace(id, Retiring{device, std::move(removed), trims});
    }
  }
  // Destroyed outside texture_lock, as is the GPU-free state of a command
  // buffer that recorded no pass.
  if (!id) return;
  // A guest normally waits for a command buffer's work before it resets, frees
  // or re-records it: then its submissions have completed and the passes'
  // objects return at once (a never-submitted one has nothing pending either).
  // Quest's driver keeps freed allocations until the GPU retires them, so a
  // title may also release a command buffer whose submission still runs (as
  // with vkFreeMemory, deferred_free.cpp); the passes' descriptor pools,
  // scratch and sources then live until those submissions complete, checked at
  // each later submission. Never call this under texture_lock: covering a busy
  // queue takes its submission mutex, which submissions hold while they take
  // texture_lock.
  if (waits.empty()) finish_retiring(id);
  else defer_until_complete(device, std::move(waits), [id] { finish_retiring(id); });
}
void release_texture_commands(VkDevice device, VkCommandBuffer command) {
  release_texture_commands(device, {&command, 1});
}
void release_texture_commands(VkDevice device, std::span<const VkCommandBuffer> commands) {
  {
    std::lock_guard lock(compute_states_mutex);
    if (!compute_states.empty()) {
      for (auto command : commands) {
        if (auto it = compute_states.find(command); it != compute_states.end()) {
          it->second->owner.store(VK_NULL_HANDLE, std::memory_order_release);
          clear_compute_state(*it->second);
          free_compute_states.push_back(it->second);
          compute_states.erase(it);
        }
      }
    }
  }
  while (!commands.empty()) retire_next_commands(device, commands);
}
std::size_t texture_commands_retiring(VkDevice device) {
  std::lock_guard lock(texture_lock);
  return std::size_t(std::ranges::count_if(retiring, [&](const auto& r) { return r.second.device == device; }));
}
void trim_texture_pool(VkDevice device, VkCommandPool pool) {
  ScratchPool removed;
  {
    std::lock_guard lock(texture_lock);
    ++scratch_trims[{device, pool}];
    auto it = scratch_pools.find({device, pool});
    if (it == scratch_pools.end()) return;
    removed = std::move(it->second);
    scratch_pools.erase(it);
    auto& budget = scratch_budgets[device];
    budget.descriptor_pools -= removed.descriptors.size();
    for (const auto& b : removed.buffers) {
      budget.bytes -= b->allocation_size;
      --budget.count;
    }
  }
}
void release_texture_device(VkDevice device) {
  {
    std::lock_guard lock(texture_lock);
    for (const auto& [handle, img] : images)
      if (img->device == device && img->retained)
        img->retained->cancelled.store(true, std::memory_order_release);
  }
  // Also on device loss: no mapped staging can be freed while a CPU reader runs.
  wait_texture_sources(device);
  std::vector<PipelineFuture> pending;
  {
    std::lock_guard lock(texture_lock);
    if (auto it = lazy_devices.find(device); it != lazy_devices.end()) {
      auto mutex = gfx::queue_mutex(it->second.queue);
      std::lock_guard queue_lock(*mutex);
      it->second.wait_idle(it->second.queue);
    }
    std::erase_if(pipelines, [&](auto& entry) {
      if (std::get<0>(entry.first) != device) return false;
      pending.push_back(std::move(entry.second));
      return true;
    });
  }
  // Finish creation before the host device dies; destroy future-owned objects
  // outside texture_lock, even if creation failed halfway through.
  for (auto& future : pending) if (future.valid()) future.wait();
  std::vector<Commands> removed_commands;
  std::vector<std::shared_ptr<Image>> removed_images;
  std::vector<ScratchPool> removed_scratch;
  {
    std::lock_guard lock(compute_states_mutex);
    for (auto it = compute_states.begin(); it != compute_states.end();) {
      if (it->second->device != device) {
        ++it;
        continue;
      }
      it->second->owner.store(VK_NULL_HANDLE, std::memory_order_release);
      clear_compute_state(*it->second);
      free_compute_states.push_back(it->second);
      it = compute_states.erase(it);
    }
  }
  {
    std::lock_guard lock(texture_lock);
    std::erase_if(command_state, [&](auto& p) {
      if (command_device(p.first) != device) return false;
      removed_commands.push_back(std::move(p.second));
      return true;
    });
    // The device is idle at release; commands still retiring go with it.
    std::erase_if(retiring, [&](auto& p) {
      if (p.second.device != device) return false;
      removed_commands.push_back(std::move(p.second.commands));
      return true;
    });
    std::erase_if(images, [&](auto& p) {
      if (p.second->device != device) return false;
      removed_images.push_back(std::move(p.second));
      return true;
    });
    if (images.empty()) companion_images.clear();
    std::erase_if(depth_aliases, [&](const auto& p) { return p.second == device; });
    std::erase_if(scratch_trims, [&](const auto& p) { return p.first.first == device; });
    std::erase_if(scratch_pools, [&](auto& p) {
      if (p.first.first != device) return false;
      removed_scratch.push_back(std::move(p.second));
      return true;
    });
    scratch_budgets.erase(device);
    std::erase_if(companion_views, [&](const auto& entry) {
      auto image = entry.second.lock();
      return !image || image->device == device;
    });
    companion_view_count.store(companion_views.size(), std::memory_order_release);
    std::erase_if(descriptor_templates, [&](const auto& entry) { return entry.first.first == device; });
    lazy_devices.erase(device);
    source_workers.erase(device);
  }
  // Release image/command owners before the device's allocator registry entry.
  removed_commands.clear();
  removed_images.clear();
  release_texture_allocator(device);
}
void prepare_texture_device(VkDevice device) {
  if (texture_pipeline_options(device).small_groups)
    log::info("facts", "Texture buffer workgroups: 32 threads per ASTC block, 8x4 blocks for ETC2/EAC and BC7");
  // The debug report may be generated after the launcher settings changed.
  const int mode = compression_mode();
  log::info("facts", "Texture compression at launch: {}", mode == 0 ? "Off" : mode == 2 ? "Automatic" : "Always");
  alloc_failure::add_relief(release_idle_scratch);
  if (texture_buffer_address(device)) {
    log::info("facts", "Texture uploads: private buffer addresses for ASTC and ETC2/EAC");
    start_pipeline(device, astc_mode, TextureBinding::addresses);
    return;
  }
  const auto setting = texture_push_override();
  const auto binding = descriptor_binding(device, astc_mode);
  const auto label = [](TextureBinding b) { return b == TextureBinding::pushed ? "push" : "pooled (dynamic)"; };
  const auto override_note = setting ? std::format(" (VENTURE_TEXTURE_PUSH_DESCRIPTORS={})", int(*setting)) : "";
  log::info("facts", "Texture upload descriptors: ASTC buffers {}, ETC2/EAC {}{}",
            label(binding), label(descriptor_binding(device, etc2_decode_mode)), override_note);
  start_pipeline(device, astc_mode, binding);
}
VkPipeline wait_texture_pipeline(VkDevice device) {
  const auto binding = texture_buffer_address(device) ? TextureBinding::addresses : descriptor_binding(device, astc_mode);
  return start_pipeline(device, astc_mode, binding).get()->pipeline;
}
PFN_vkVoidFunction texture_proc(std::string_view name) {
#define FN(command, function) \
  if (name == #command) return reinterpret_cast<PFN_vkVoidFunction>(function)
  FN(vkCreateImage, create_image);
  FN(vkDestroyImage, destroy_image);
  FN(vkGetImageMemoryRequirements, image_requirements);
  FN(vkGetImageSubresourceLayout, subresource_layout);
  FN(vkGetImageMemoryRequirements2, image_requirements2);
  FN(vkGetImageMemoryRequirements2KHR, image_requirements2);
  FN(vkBindImageMemory, bind_image);
  FN(vkBindImageMemory2, bind_images);
  FN(vkBindImageMemory2KHR, bind_images);
  FN(vkAllocateMemory, allocate_guest_memory);
  // Only the census needs frees; without it the chain stays as it was.
  if (census::enabled()) FN(vkFreeMemory, free_guest_memory);
  FN(vkCreateImageView, create_view);
  FN(vkDestroyImageView, destroy_view);
  FN(vkUpdateDescriptorSets, update_descriptors);
  FN(vkUpdateDescriptorSetWithTemplate, update_template);
  FN(vkCmdExecuteCommands, execute_commands);
  FN(vkGetDeviceImageMemoryRequirements, device_image_requirements);
  FN(vkGetDeviceImageMemoryRequirementsKHR, device_image_requirements);
  FN(vkGetDeviceImageSparseMemoryRequirements, device_sparse_requirements);
  FN(vkCmdCopyBufferToImage, copy_buffer_image);
  FN(vkCmdCopyImageToBuffer, copy_image_buffer);
  FN(vkCmdCopyImage, copy_image);
  FN(vkCmdCopyBufferToImage2, copy_buffer_image2);
  FN(vkCmdCopyImageToBuffer2, copy_image_buffer2);
  FN(vkCmdCopyImage2, copy_image2);
  FN(vkBeginCommandBuffer, begin);
  FN(vkEndCommandBuffer, end);
  FN(vkResetCommandBuffer, reset);
  FN(vkCmdBindPipeline, bind_pipeline);
  FN(vkCmdPipelineBarrier, barrier);
  FN(vkCmdPipelineBarrier2, barrier2);
  FN(vkCmdWaitEvents, wait_events);
  FN(vkCmdSetEvent2, set_event2);
  FN(vkCmdWaitEvents2, wait_events2);
  FN(vkCmdBindDescriptorSets, bind_sets);
  FN(vkCmdPushConstants, push_constants);
  FN(vkCmdBindDescriptorSets2, bind_sets2);
  FN(vkCmdPushConstants2, push_constants2);
  FN(vkCmdPushDescriptorSet, push_descriptors);
  FN(vkCmdPushDescriptorSet2, push_descriptors2);
  FN(vkCreateDescriptorUpdateTemplate, create_template);
  FN(vkDestroyDescriptorUpdateTemplate, destroy_template);
  FN(vkCmdPushDescriptorSetWithTemplate, push_template);
  FN(vkCmdPushDescriptorSetWithTemplate2, push_template2);
  FN(vkGetPhysicalDeviceFormatProperties, format_properties);
  FN(vkGetPhysicalDeviceFormatProperties2, format_properties2);
  FN(vkGetPhysicalDeviceImageFormatProperties, image_properties);
  FN(vkGetPhysicalDeviceImageFormatProperties2, image_properties2);
  FN(vkGetPhysicalDeviceFeatures, features);
  FN(vkGetPhysicalDeviceFeatures2, features2);
#undef FN
  return nullptr;
}
void log_gpu_memory() {
  // GLES titles create no guest images; their frames come from the shared device.
  auto physical = last_physical.load(std::memory_order_relaxed);
  GpuMemory sample;
  if (!physical || !with_live_physical(physical, [&] { sample = gpu_memory(physical); })) {
    physical = gfx::gpu_device().physical_device;
    if (!physical) return;
    sample = gpu_memory(physical);
  }
  if (sample.limit)
    log::info("vulkan", "GPU memory in use now: {} of {} MiB", sample.usage >> 20, sample.limit >> 20);
}
}  // namespace venture::vulkan
