#pragma once
// Optional VK_EXT_graphics_pipeline_library path for direct Vulkan games.
// A library holds pre-rasterization and fragment shader state together.
// Input and output state come from each individual pipeline at link time.
#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace venture::gfx {
struct LibraryRequest {
  VkDeviceCreateInfo info{};
  VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT feature{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
  std::vector<const char*> names;

  // Shadow the final host request. A retry without the two extensions uses
  // the original request, including the game's unmodified feature chain.
  bool enable(VkPhysicalDevice physical, PFN_vkGetPhysicalDeviceFeatures2 features,
              PFN_vkGetPhysicalDeviceProperties2 properties, std::span<const VkExtensionProperties> extensions,
              const VkDeviceCreateInfo& original);
};

class GraphicsLibraries {
  struct Entry;

 public:
  using Dependency = std::shared_ptr<const Entry>;

  GraphicsLibraries(VkDevice device, PFN_vkCreateGraphicsPipelines create, PFN_vkDestroyPipeline destroy)
      : device_(device), create_(create), destroy_(destroy) {}

  // A linked pipeline keeps its library in use (Vulkan, Pipeline Libraries).
  // Hold the returned reference through vkDestroyPipeline. An empty result
  // means the caller must create the full pipeline.
  [[nodiscard]] Dependency link(VkPipelineCache cache, const VkGraphicsPipelineCreateInfo& info, VkPipeline& out) noexcept;
  // After all jobs referencing this object have completed, before the
  // driver can recycle its handle. May evict extra entries on handle alias.
  void forget(std::uintptr_t object);
  void clear();
  struct Stats { std::uint64_t built, reused, linked, rejected; };
  Stats stats() const { return {built_.load(), reused_.load(), linked_.load(), rejected_.load()}; }

 private:
  VkDevice device_;
  PFN_vkCreateGraphicsPipelines create_;
  PFN_vkDestroyPipeline destroy_;
  std::mutex mutex_;
  using Libraries = std::unordered_map<std::string, std::shared_ptr<Entry>>;
  static constexpr std::size_t limit = 1024;
  struct Group {
    std::array<Libraries::iterator, 64> libraries;
    std::array<std::uint64_t, 128> masks{};
    std::uint64_t used{};
    std::uint64_t& mask(std::uintptr_t handle);
    void add(Libraries::iterator it);
  };
  std::uintptr_t common_pass_{};
  Libraries shaders_;
  std::vector<Group> groups_;
  std::atomic<std::uint64_t> built_{}, reused_{}, linked_{}, rejected_{};
};
}  // namespace venture::gfx
