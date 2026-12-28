#pragma once
#include <array>
#include <span>
#include <vector>

#include "fault_markers.h"
#include "vulkan.h"

namespace venture::vulkan {
struct TextureFormat {
  VkFormat compressed{};
  VkFormat decoded{};
  std::uint32_t width{}, height{}, block_bytes{}, texel_bytes{};
  explicit operator bool() const { return block_bytes != 0; }
};
TextureFormat texture_format(VkFormat format);

// Host storage for a guest image of an emulated compressed format. A guest
// image created with VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT may be viewed with any
// format of its compatibility class (Vulkan spec "Format Compatibility
// Classes": UNORM/SRGB for ETC2 and ASTC, UNORM/SNORM for EAC), restricted to
// VkImageFormatListCreateInfo::pViewFormats when that list is not empty.
struct TextureStorage {
  // One host image per decode the permitted views need. planes[0] is bound to
  // the guest's VkImage; later planes are private companion images kept in the
  // guest image's layouts, or GENERAL for sparse companions.
  struct Plane {
    VkFormat format{};    // host image and primary view
    VkFormat guest{};     // compressed format served by that view
    VkFormat decode{};    // compressed format whose decode rules fill the plane
    std::uint32_t texel_bytes{};
    // ETC2 can share one mutable image between the two formats of its
    // compatibility class. Other planes each serve just one format.
    VkFormat alternate_guest{}, alternate_format{};
    bool shared() const { return alternate_guest != VK_FORMAT_UNDEFINED; }
  };

  // The supported compatibility classes contain at most two guest formats.
  static constexpr std::size_t max_planes = 2;
  TextureStorage() = default;
  explicit TextureStorage(Plane first) : backing{first}, count(1) {}
  TextureStorage(Plane first, Plane second) : backing{first, second}, count(2) {}
  std::span<Plane> planes() { return std::span(backing).first(count); }
  std::span<const Plane> planes() const { return std::span(backing).first(count); }
  explicit operator bool() const { return count != 0; }

 private:
  std::array<Plane, max_planes> backing{};
  std::size_t count{};
};
// Empty when the format is not decoded, or a view format is outside the class.
// compressed: 8-bit planes (ASTC LDR, ETC2) are re-encoded as BC7, a quarter
// of RGBA8, for GPU memory pressure (create_image).
TextureStorage texture_storage(VkFormat format, bool mutable_format, std::span<const VkFormat> view_formats,
                               bool compressed = false);
inline bool bc7_format(VkFormat format) {
  return format == VK_FORMAT_BC7_UNORM_BLOCK || format == VK_FORMAT_BC7_SRGB_BLOCK;
}
// Bytes of one decoded mip slice of a plane: tight texels, or BC7 4x4 blocks.
inline VkDeviceSize plane_bytes(const TextureStorage::Plane& plane, std::uint32_t width, std::uint32_t height) {
  if (bc7_format(plane.format)) return VkDeviceSize((width + 3) / 4) * ((height + 3) / 4) * 16;
  return VkDeviceSize(width) * height * plane.texel_bytes;
}
struct TextureView {
  std::size_t plane{};
  VkFormat format{};
};
// Host view of the storage that reads as the guest view format would, or
// nullopt when the image does not permit a view of that format.
std::optional<TextureView> texture_view(const TextureStorage& storage, VkFormat format,
                                        VkFormat decode_mode = VK_FORMAT_UNDEFINED);
struct SparseImageBindings {
  VkDeviceSize bytes{};
  std::vector<VkSparseImageMemoryBind> tiles;
  std::vector<VkSparseMemoryBind> tails;
};
// Physical pages for every color subresource, including per-layer or shared
// mip tails. Metadata aspects require eager backing and do not use this path.
SparseImageBindings sparse_image_bindings(const VkImageCreateInfo& image,
    const VkMemoryRequirements& memory, const VkSparseImageMemoryRequirements& sparse);

// Standalone compute decoder, also used by the image-copy translator. Inputs
// must be storage buffers. The caller owns resource lifetime and inserts memory
// barriers. This records no host reads and works with GPU-produced source data.
struct DecodeRegion {
  TextureFormat format;
  std::uint32_t width{}, height{}, row_blocks{}, source_word{};
  // Direct image output only. Buffer output starts at the beginning of scratch.
  VkOffset2D image_offset{};
};
// Decode whole source blocks and, for BC7, whole destination blocks too.
VkRect2D decode_window(TextureFormat format, bool bc7, VkExtent3D mip, VkOffset3D at, VkExtent3D changed);
struct DecodeResources;
// An optional BC7 output records both passes with the same descriptor set.
std::shared_ptr<DecodeResources> record_decode(VkDevice device, VkCommandBuffer command, VkBuffer source,
                                               VkDeviceSize source_size, VkBuffer destination,
                                               VkDeviceSize destination_size, const DecodeRegion& region,
                                               const fault_markers::Site& site = {},
                                               VkDescriptorBufferInfo encoded = {});
// BC7 blocks of an RGBA8 image (tight 4-byte texels, as record_decode writes
// them): ceil(width / 4) blocks per row, 16 bytes each.
std::shared_ptr<DecodeResources> record_encode_bc7(VkDevice device, VkCommandBuffer command, VkBuffer source,
    VkDeviceSize source_size, VkBuffer destination, VkDeviceSize destination_size, std::uint32_t width,
    std::uint32_t height, const fault_markers::Site& site = {});
// Direct ASTC image decode. A zero activation word performs no image accesses;
// this keeps recorded uploads valid when a sparse companion is backed later.
// The destination is a GENERAL storage view of one mip (2D array or 3D).
std::shared_ptr<DecodeResources> record_decode_image(VkDevice device, VkCommandBuffer command,
    VkBuffer source, VkDeviceSize source_size, VkImageView destination, VkBuffer activation,
    const DecodeRegion& region, bool volume, std::uint32_t slice, const fault_markers::Site& site = {});
}  // namespace venture::vulkan
