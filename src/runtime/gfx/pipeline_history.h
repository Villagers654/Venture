#pragma once
// Per-game predictions for expensive Vulkan pipeline waits. The on-disk
// recipe consists only of fingerprints. All Vulkan inputs come from the
// current run, including the template for fixed state and the shader modules.
#include <vulkan/vulkan.h>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace venture::gfx {
class PipelineHistory {
 public:
  explicit PipelineHistory(const std::filesystem::path& directory);
  struct Recipe {
    std::string state, first, second;  // vertex + fragment, or compute + empty
    auto operator<=>(const Recipe&) const = default;
  };
  struct Prediction {
    Recipe recipe;
    VkShaderModule first, second;
  };
  void remember(VkShaderModule handle, const VkShaderModuleCreateInfo& info);
  void remember(VkDescriptorSetLayout handle, const VkDescriptorSetLayoutCreateInfo& info);
  void remember(VkPipelineLayout handle, const VkPipelineLayoutCreateInfo& info);
  void remember(VkRenderPass handle, const VkRenderPassCreateInfo& info);
  void forget(VkShaderModule handle);
  void forget(VkDescriptorSetLayout handle);
  void forget(VkPipelineLayout handle);
  void forget(VkRenderPass handle);
  // On submission, while all input objects are live. Empty for unsupported
  // state. These never read from disk or wait for the compiler.
  std::optional<Recipe> describe(const VkGraphicsPipelineCreateInfo& info);
  std::optional<Recipe> describe(const VkComputePipelineCreateInfo& info);
  // Select at most one previously slow sibling with the same fixed state.
  // The caller holds the async queue lock until all its inputs are pinned.
  std::optional<Prediction> predict(const Recipe& current);
  bool wanted(const Recipe& recipe);
  bool publish(const Recipe& recipe, VkPipeline pipeline);
  VkPipeline take(const Recipe& recipe);
  bool delayed(const Recipe& recipe, std::uint64_t wait_ns);
  void save() noexcept;
  void close(VkDevice device, PFN_vkDestroyPipeline destroy);
  struct Stats { unsigned queued{}, built{}, used{}; };
  Stats stats();

 private:
  std::filesystem::path file_;
  std::mutex mutex_;
  std::map<VkShaderModule, std::string> shaders_;
  std::map<std::string, std::set<VkShaderModule>> live_;  // only modules named by the previous run
  std::map<VkDescriptorSetLayout, std::string> sets_;
  std::map<VkPipelineLayout, std::string> layouts_;
  std::map<VkRenderPass, std::string> passes_;
  std::map<Recipe, std::uint64_t> waits_;
  std::vector<Recipe> previous_;
  std::set<Recipe> submitted_, demanded_;
  std::map<Recipe, VkPipeline> ready_;
  Stats stats_;
  bool dirty_ = false;
};

// Guest layer only. Null on devices without an asynchronous pipeline cache.
std::shared_ptr<PipelineHistory> pipeline_history(VkDevice device);
}  // namespace venture::gfx
