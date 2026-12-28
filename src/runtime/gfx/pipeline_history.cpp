#include "gfx/pipeline_history.h"

#include "common/digest.h"
#include "common/paths.h"

#include <algorithm>
#include <cstring>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

namespace venture::gfx {
namespace {
constexpr std::size_t retained = 64, attempts = 16;
constexpr std::uint64_t threshold = 1'000'000;  // at least a millisecond of real demand
using Recipe = PipelineHistory::Recipe;
std::string hash(std::string_view value) {
  return digest::sha256({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
}
// Encode only scalar fields and counted arrays. Struct padding, ignored
// pointers and Vulkan object handles must never enter a persistent key.
struct Key {
  std::string bytes;
  template<class... T> void add(const T&... fields) {
    static_assert(((std::is_arithmetic_v<T> || std::is_enum_v<T>) && ...));
    (bytes.append(reinterpret_cast<const char*>(&fields), sizeof(fields)), ...);
  }
  void id(const std::string& digest) { bytes += digest; }
  std::string finish() const { return hash(bytes); }
};
template<class T> bool plain(const T* p) { return p && !p->flags && !p->pNext; }
bool stage(const VkPipelineShaderStageCreateInfo& s) {
  return !s.flags && !s.pNext && s.module && s.pName && !std::strcmp(s.pName, "main") && !s.pSpecializationInfo;
}
void stencil(Key& k, const VkStencilOpState& s) {
  k.add(s.failOp, s.passOp, s.depthFailOp, s.compareOp, s.compareMask, s.writeMask, s.reference);
}
bool graphics(Key& k, const VkGraphicsPipelineCreateInfo& i) {
  // Limit predictions to simple two-stage render-pass pipelines. Every
  // candidate gets the exact state of another real pipeline in this run.
  if (!plain(&i) || !i.layout || !i.renderPass || i.stageCount != 2 || !i.pStages || i.pTessellationState ||
      i.pStages[0].stage != VK_SHADER_STAGE_VERTEX_BIT || i.pStages[1].stage != VK_SHADER_STAGE_FRAGMENT_BIT ||
      !stage(i.pStages[0]) || !stage(i.pStages[1]) || !plain(i.pVertexInputState) || !plain(i.pInputAssemblyState) ||
      !plain(i.pViewportState) || !plain(i.pRasterizationState) || i.pRasterizationState->rasterizerDiscardEnable ||
      !plain(i.pMultisampleState) || !plain(i.pColorBlendState) ||
      (i.pDepthStencilState && !plain(i.pDepthStencilState)) || (i.pDynamicState && !plain(i.pDynamicState))) return false;
  k.add(i.sType, i.subpass);
  bool viewport = false, scissor = false;
  const auto* d = i.pDynamicState;
  k.add(d ? d->dynamicStateCount : 0u);
  if (d) for (std::uint32_t n = 0; n < d->dynamicStateCount; ++n) {
    const auto s = d->pDynamicStates[n];
    if (s < VK_DYNAMIC_STATE_VIEWPORT || s > VK_DYNAMIC_STATE_STENCIL_REFERENCE) return false;
    viewport |= s == VK_DYNAMIC_STATE_VIEWPORT;
    scissor |= s == VK_DYNAMIC_STATE_SCISSOR;
    k.add(s);
  }
  const auto& v = *i.pVertexInputState;
  k.add(v.vertexBindingDescriptionCount, v.vertexAttributeDescriptionCount);
  for (std::uint32_t n = 0; n < v.vertexBindingDescriptionCount; ++n) {
    const auto& b = v.pVertexBindingDescriptions[n];
    k.add(b.binding, b.stride, b.inputRate);
  }
  for (std::uint32_t n = 0; n < v.vertexAttributeDescriptionCount; ++n) {
    const auto& a = v.pVertexAttributeDescriptions[n];
    k.add(a.location, a.binding, a.format, a.offset);
  }
  k.add(i.pInputAssemblyState->topology, i.pInputAssemblyState->primitiveRestartEnable);
  const auto& vp = *i.pViewportState;
  k.add(vp.viewportCount, vp.scissorCount);
  if (!viewport) for (std::uint32_t n = 0; n < vp.viewportCount; ++n) {
    const auto& r = vp.pViewports[n];
    k.add(r.x, r.y, r.width, r.height, r.minDepth, r.maxDepth);
  }
  if (!scissor) for (std::uint32_t n = 0; n < vp.scissorCount; ++n) {
    const auto& r = vp.pScissors[n];
    k.add(r.offset.x, r.offset.y, r.extent.width, r.extent.height);
  }
  const auto& r = *i.pRasterizationState;
  k.add(r.depthClampEnable, r.polygonMode, r.cullMode, r.frontFace, r.depthBiasEnable, r.depthBiasConstantFactor,
        r.depthBiasClamp, r.depthBiasSlopeFactor, r.lineWidth);
  const auto& m = *i.pMultisampleState;
  k.add(m.rasterizationSamples, m.sampleShadingEnable, m.minSampleShading, m.alphaToCoverageEnable,
        m.alphaToOneEnable, bool(m.pSampleMask));
  if (m.pSampleMask) for (std::uint32_t n = 0; n < (m.rasterizationSamples + 31u) / 32u; ++n) k.add(m.pSampleMask[n]);
  k.add(bool(i.pDepthStencilState));
  if (const auto* z = i.pDepthStencilState) {
    k.add(z->depthTestEnable, z->depthWriteEnable, z->depthCompareOp, z->depthBoundsTestEnable,
          z->stencilTestEnable, z->minDepthBounds, z->maxDepthBounds);
    stencil(k, z->front);
    stencil(k, z->back);
  }
  const auto& b = *i.pColorBlendState;
  k.add(b.logicOpEnable, b.logicOp, b.attachmentCount);
  for (std::uint32_t n = 0; n < b.attachmentCount; ++n) {
    const auto& a = b.pAttachments[n];
    k.add(a.blendEnable, a.srcColorBlendFactor, a.dstColorBlendFactor, a.colorBlendOp,
          a.srcAlphaBlendFactor, a.dstAlphaBlendFactor, a.alphaBlendOp, a.colorWriteMask);
  }
  for (auto c : b.blendConstants) k.add(c);
  return true;
}
}  // namespace

PipelineHistory::PipelineHistory(const std::filesystem::path& directory) : file_(directory / "vk-waits-v1.txt") {
  try {
    const auto bytes = paths::read(file_, 32 << 10);
    if (bytes.size() < 65 || bytes[64] != '\n' || hash(std::string_view(bytes).substr(65)) != bytes.substr(0, 64)) return;
    std::istringstream in(bytes.substr(65));
    std::uint64_t ns;
    Recipe key;
    while (previous_.size() < retained && in >> ns >> key.state >> key.first >> key.second) {
      if (key.second == "-") key.second.clear();
      if (ns < threshold || key.state.size() != 64 || key.first.size() != 64 ||
          (!key.second.empty() && key.second.size() != 64)) continue;
      waits_[key] = ns;
      live_.try_emplace(key.first);
      if (!key.second.empty()) live_.try_emplace(key.second);
      previous_.push_back(key);
    }
    std::ranges::sort(previous_, [&](const Recipe& a, const Recipe& b) { return waits_.at(a) > waits_.at(b); });
  } catch (...) {}  // Cold, unreadable and truncated files are ordinary cache misses.
}

void PipelineHistory::remember(VkShaderModule handle, const VkShaderModuleCreateInfo& info) {
  if (!plain(&info) || !info.pCode || !info.codeSize || info.codeSize % 4) return;
  auto id = hash({reinterpret_cast<const char*>(info.pCode), info.codeSize});
  std::lock_guard lock(mutex_);
  if (auto it = live_.find(id); it != live_.end()) it->second.insert(handle);
  shaders_[handle] = std::move(id);
}
void PipelineHistory::remember(VkDescriptorSetLayout handle, const VkDescriptorSetLayoutCreateInfo& info) {
  if (!plain(&info)) return;
  Key k;
  k.add(info.sType, info.bindingCount);
  for (std::uint32_t n = 0; n < info.bindingCount; ++n) {
    const auto& b = info.pBindings[n];
    if ((b.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER || b.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
        && b.pImmutableSamplers) return;
    k.add(b.binding, b.descriptorType, b.descriptorCount, b.stageFlags);
  }
  auto id = k.finish();
  std::lock_guard lock(mutex_);
  sets_[handle] = std::move(id);
}
void PipelineHistory::remember(VkPipelineLayout handle, const VkPipelineLayoutCreateInfo& info) {
  if (!plain(&info)) return;
  Key k;
  k.add(info.sType, info.setLayoutCount, info.pushConstantRangeCount);
  for (std::uint32_t n = 0; n < info.pushConstantRangeCount; ++n) {
    const auto& r = info.pPushConstantRanges[n];
    k.add(r.stageFlags, r.offset, r.size);
  }
  std::lock_guard lock(mutex_);
  for (std::uint32_t n = 0; n < info.setLayoutCount; ++n) {
    const auto it = sets_.find(info.pSetLayouts[n]);
    if (it == sets_.end()) return;
    k.id(it->second);
  }
  layouts_[handle] = k.finish();
}
void PipelineHistory::remember(VkRenderPass handle, const VkRenderPassCreateInfo& info) {
  Key k;
  k.add(info.sType, info.flags, info.attachmentCount, info.subpassCount, info.dependencyCount, bool(info.pNext));
  if (info.pNext) {
    const auto& m = *static_cast<const VkRenderPassMultiviewCreateInfo*>(info.pNext);
    if (m.sType != VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO || m.pNext) return;
    k.add(m.subpassCount, m.dependencyCount, m.correlationMaskCount);
    for (std::uint32_t n = 0; n < m.subpassCount; ++n) k.add(m.pViewMasks[n]);
    for (std::uint32_t n = 0; n < m.dependencyCount; ++n) k.add(m.pViewOffsets[n]);
    for (std::uint32_t n = 0; n < m.correlationMaskCount; ++n) k.add(m.pCorrelationMasks[n]);
  }
  for (std::uint32_t n = 0; n < info.attachmentCount; ++n) {
    const auto& a = info.pAttachments[n];
    k.add(a.flags, a.format, a.samples, a.loadOp, a.storeOp, a.stencilLoadOp, a.stencilStoreOp, a.initialLayout, a.finalLayout);
  }
  const auto refs = [&](const VkAttachmentReference* a, std::uint32_t count) {
    k.add(bool(a));
    if (a) for (std::uint32_t n = 0; n < count; ++n) k.add(a[n].attachment, a[n].layout);
  };
  for (std::uint32_t n = 0; n < info.subpassCount; ++n) {
    const auto& s = info.pSubpasses[n];
    k.add(s.flags, s.pipelineBindPoint, s.inputAttachmentCount, s.colorAttachmentCount, s.preserveAttachmentCount);
    refs(s.pInputAttachments, s.inputAttachmentCount);
    refs(s.pColorAttachments, s.colorAttachmentCount);
    refs(s.pResolveAttachments, s.colorAttachmentCount);
    refs(s.pDepthStencilAttachment, 1);
    for (std::uint32_t j = 0; j < s.preserveAttachmentCount; ++j) k.add(s.pPreserveAttachments[j]);
  }
  for (std::uint32_t n = 0; n < info.dependencyCount; ++n) {
    const auto& d = info.pDependencies[n];
    k.add(d.srcSubpass, d.dstSubpass, d.srcStageMask, d.dstStageMask, d.srcAccessMask, d.dstAccessMask, d.dependencyFlags);
  }
  auto id = k.finish();
  std::lock_guard lock(mutex_);
  passes_[handle] = std::move(id);
}
void PipelineHistory::forget(VkShaderModule h) {
  std::lock_guard lock(mutex_);
  if (const auto it = shaders_.find(h); it != shaders_.end()) {
    if (const auto live = live_.find(it->second); live != live_.end()) live->second.erase(h);
    shaders_.erase(it);
  }
}
void PipelineHistory::forget(VkDescriptorSetLayout h) { std::lock_guard lock(mutex_); sets_.erase(h); }
void PipelineHistory::forget(VkPipelineLayout h) { std::lock_guard lock(mutex_); layouts_.erase(h); }
void PipelineHistory::forget(VkRenderPass h) { std::lock_guard lock(mutex_); passes_.erase(h); }

std::optional<Recipe> PipelineHistory::describe(const VkGraphicsPipelineCreateInfo& info) {
  Key k;
  if (!graphics(k, info)) return {};
  std::lock_guard lock(mutex_);
  const auto layout = layouts_.find(info.layout);
  const auto pass = passes_.find(info.renderPass);
  const auto vertex = shaders_.find(info.pStages[0].module), fragment = shaders_.find(info.pStages[1].module);
  if (layout == layouts_.end() || pass == passes_.end() || vertex == shaders_.end() || fragment == shaders_.end()) return {};
  k.id(layout->second);
  k.id(pass->second);
  return Recipe{k.finish(), vertex->second, fragment->second};
}
std::optional<Recipe> PipelineHistory::describe(const VkComputePipelineCreateInfo& info) {
  if (!plain(&info) || !stage(info.stage) || info.stage.stage != VK_SHADER_STAGE_COMPUTE_BIT) return {};
  std::lock_guard lock(mutex_);
  const auto layout = layouts_.find(info.layout);
  const auto shader = shaders_.find(info.stage.module);
  if (layout == layouts_.end() || shader == shaders_.end()) return {};
  return Recipe{layout->second, shader->second, {}};
}

std::optional<PipelineHistory::Prediction> PipelineHistory::predict(const Recipe& current) {
  if (previous_.empty()) return {};
  std::lock_guard lock(mutex_);
  // Four unproven guesses at a time. Another hit earns room for another
  // prediction. All work is capped even on a game with thousands of variants.
  if (stats_.queued >= attempts || stats_.queued >= stats_.used + 4) return {};
  for (const auto& candidate : previous_) {
    if (candidate.state != current.state || candidate.second.empty() != current.second.empty() || candidate == current ||
        demanded_.contains(candidate) || submitted_.contains(candidate)) continue;
    const auto lookup = [&](const std::string& id) -> VkShaderModule {
      const auto it = live_.find(id);
      return it != live_.end() && !it->second.empty() ? *it->second.begin() : VK_NULL_HANDLE;
    };
    const auto first = lookup(candidate.first), second = lookup(candidate.second);
    if (!first || (!second && !candidate.second.empty())) continue;
    submitted_.insert(candidate);
    ++stats_.queued;
    return Prediction{candidate, first, second};
  }
  return {};
}
bool PipelineHistory::wanted(const Recipe& recipe) {
  std::lock_guard lock(mutex_);
  return submitted_.contains(recipe) && !demanded_.contains(recipe);
}
bool PipelineHistory::publish(const Recipe& recipe, VkPipeline pipeline) {
  std::lock_guard lock(mutex_);
  if (!pipeline || demanded_.contains(recipe) || !submitted_.contains(recipe)) return false;
  if (!ready_.emplace(recipe, pipeline).second) return false;
  ++stats_.built;
  return true;
}
VkPipeline PipelineHistory::take(const Recipe& recipe) {
  if (previous_.empty()) return {};
  std::lock_guard lock(mutex_);
  if (std::ranges::find(previous_, recipe) == previous_.end()) return {};
  demanded_.insert(recipe);
  const auto found = ready_.find(recipe);
  if (found == ready_.end()) return {};
  auto pipeline = found->second;
  ready_.erase(found);
  ++stats_.used;
  return pipeline;
}
bool PipelineHistory::delayed(const Recipe& recipe, std::uint64_t wait_ns) {
  if (wait_ns < threshold) return false;
  std::lock_guard lock(mutex_);
  auto& score = waits_[recipe];
  score = std::max(score, wait_ns);
  if (waits_.size() > retained)
    waits_.erase(std::ranges::min_element(waits_, {}, [](const auto& item) { return item.second; }));
  dirty_ = true;
  return true;
}
void PipelineHistory::save() noexcept {
  try {
    std::map<Recipe, std::uint64_t> snapshot;
    {
      std::lock_guard lock(mutex_);
      if (!dirty_) return;
      snapshot = waits_;
      dirty_ = false;
    }
    std::string payload;
    for (const auto& [key, ns] : snapshot)
      payload += std::to_string(ns) + " " + key.state + " " + key.first + " " + (key.second.empty() ? "-" : key.second) + "\n";
    paths::atomic_write(file_, hash(payload) + "\n" + payload);
  } catch (...) {
    std::lock_guard lock(mutex_);
    dirty_ = true;
  }
}
void PipelineHistory::close(VkDevice device, PFN_vkDestroyPipeline destroy) {
  // The queue is drained. Discount guesses which were never requested,
  // so a changed route cannot monopolize future launches.
  decltype(ready_) unused;
  {
    std::lock_guard lock(mutex_);
    unused.swap(ready_);
    for (const auto& [key, _] : unused) {
      const auto it = waits_.find(key);
      if (it != waits_.end() && (it->second /= 2) < threshold) waits_.erase(it);
      dirty_ = true;
    }
  }
  for (const auto& [_, pipeline] : unused) destroy(device, pipeline, nullptr);
  save();
}
PipelineHistory::Stats PipelineHistory::stats() { std::lock_guard lock(mutex_); return stats_; }
}  // namespace venture::gfx
