#include "gfx/pipeline_library.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace venture::gfx {
bool LibraryRequest::enable(VkPhysicalDevice physical, PFN_vkGetPhysicalDeviceFeatures2 features,
                            PFN_vkGetPhysicalDeviceProperties2 properties, std::span<const VkExtensionProperties> extensions,
                            const VkDeviceCreateInfo& original) {
  if (!features || !properties) return false;
  constexpr const char* required[]{VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME};
  for (std::string_view name : required)
    if (std::ranges::none_of(extensions, [&](const auto& ext) { return name == ext.extensionName; })) return false;
  for (auto* p = static_cast<const VkBaseInStructure*>(original.pNext); p; p = p->pNext)
    if (p->sType == feature.sType) return false;  // The game controls this feature itself.
  VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT caps{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &caps};
  properties(physical, &props);
  if (!caps.graphicsPipelineLibraryFastLinking) return false;
  feature.pNext = nullptr;
  VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feature};
  features(physical, &query);
  if (!feature.graphicsPipelineLibrary) return false;
  names.clear();
  for (std::uint32_t i = 0; i < original.enabledExtensionCount; ++i) names.push_back(original.ppEnabledExtensionNames[i]);
  for (auto* name : required)
    if (std::ranges::find(names, std::string_view(name)) == names.end()) names.push_back(name);
  info = original;
  feature.pNext = const_cast<void*>(info.pNext);
  info.pNext = &feature;
  info.ppEnabledExtensionNames = names.data();
  info.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  return true;
}

namespace {
// A byte-exact key of the state used by the shader library. No struct
// padding or array addresses. Changing vertex formats, blend or write masks
// changes only the final link. Dynamic state is split by its owning subset.
struct Parts {
  std::string key;
  std::array<VkDynamicState, 9> dynamic{};
  VkPipelineDynamicStateCreateInfo shader_dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  VkPipelineDynamicStateCreateInfo output_dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  VkDynamicState blend_constants = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
  VkGraphicsPipelineLibraryCreateInfoEXT library{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
  VkGraphicsPipelineLibraryCreateInfoEXT remaining{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
  VkGraphicsPipelineCreateInfo shader{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  VkGraphicsPipelineCreateInfo link{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};

  template<class... T> void add(const T&... fields) {
    static_assert(((std::is_scalar_v<T>) && ...));
    (key.append(reinterpret_cast<const char*>(&fields), sizeof(fields)), ...);
  }
  bool stage(const VkPipelineShaderStageCreateInfo& s) {
    if (!s.module || s.pNext || !s.pName) return false;
    add(s.flags, s.stage, s.module);
    key.append(s.pName, std::strlen(s.pName) + 1);
    const auto* spec = s.pSpecializationInfo;
    add(bool(spec));
    if (!spec) return true;
    if (spec->mapEntryCount > 256 || spec->dataSize > 4096) return false;
    add(spec->mapEntryCount, spec->dataSize);
    for (std::uint32_t i = 0; i < spec->mapEntryCount; ++i) {
      const auto& entry = spec->pMapEntries[i];
      add(entry.constantID, entry.offset, entry.size);
    }
    if (spec->dataSize) key.append(static_cast<const char*>(spec->pData), spec->dataSize);
    return true;
  }
  void stencil(const VkStencilOpState& s) {
    add(s.failOp, s.passOp, s.depthFailOp, s.compareOp, s.compareMask, s.writeMask, s.reference);
  }
  bool split(const VkGraphicsPipelineCreateInfo& in) {
    if (in.flags || !in.layout || !in.renderPass || in.stageCount != 2 || !in.pStages || in.pTessellationState ||
        !in.pVertexInputState || in.pVertexInputState->pNext || !in.pInputAssemblyState || in.pInputAssemblyState->pNext ||
        !in.pColorBlendState || in.pColorBlendState->pNext || !in.pViewportState || in.pViewportState->pNext ||
        !in.pMultisampleState || in.pMultisampleState->pNext || !in.pRasterizationState || in.pRasterizationState->pNext ||
        in.pRasterizationState->rasterizerDiscardEnable || (in.pDepthStencilState && in.pDepthStencilState->pNext))
      return false;
    if ((in.pStages[0].stage | in.pStages[1].stage) != (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT))
      return false;
    // The ordinary two-stage key, including depth and stencil, fits in
    // this allocation. Specialization constants may still grow the key.
    key.reserve(320);
    add(in.layout, in.renderPass, in.subpass);
    if (!stage(in.pStages[0]) || !stage(in.pStages[1])) return false;
    if (in.pNext) {
      // Venture's attachment-driven foveation uses this state in both
      // shader subsets. Other extension structures take the normal path.
      const auto* rate = static_cast<const VkPipelineFragmentShadingRateStateCreateInfoKHR*>(in.pNext);
      if (rate->sType != VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR || rate->pNext) return false;
      add(rate->sType, rate->fragmentSize.width, rate->fragmentSize.height, rate->combinerOps[0], rate->combinerOps[1]);
    } else add(VK_STRUCTURE_TYPE_MAX_ENUM);
    bool viewport = false, scissor = false;
    if (const auto* d = in.pDynamicState) {
      if (d->pNext || d->flags || d->dynamicStateCount > dynamic.size()) return false;
      for (std::uint32_t i = 0; i < d->dynamicStateCount; ++i) {
        const auto state = d->pDynamicStates[i];
        if (state == VK_DYNAMIC_STATE_BLEND_CONSTANTS) {
          output_dynamic.dynamicStateCount = 1;
          output_dynamic.pDynamicStates = &blend_constants;
          continue;
        }
        if (state < VK_DYNAMIC_STATE_VIEWPORT || state > VK_DYNAMIC_STATE_STENCIL_REFERENCE) return false;
        viewport |= state == VK_DYNAMIC_STATE_VIEWPORT;
        scissor |= state == VK_DYNAMIC_STATE_SCISSOR;
        dynamic[shader_dynamic.dynamicStateCount++] = state;
      }
    }
    shader_dynamic.pDynamicStates = dynamic.data();
    add(shader_dynamic.dynamicStateCount);
    for (std::uint32_t i = 0; i < shader_dynamic.dynamicStateCount; ++i) add(dynamic[i]);
    const auto& v = *in.pViewportState;
    if (v.viewportCount > 16 || v.scissorCount > 16 || (!viewport && !v.pViewports) || (!scissor && !v.pScissors)) return false;
    add(v.flags, v.viewportCount, v.scissorCount);
    if (!viewport) for (std::uint32_t i = 0; i < v.viewportCount; ++i) {
      const auto& r = v.pViewports[i];
      add(r.x, r.y, r.width, r.height, r.minDepth, r.maxDepth);
    }
    if (!scissor) for (std::uint32_t i = 0; i < v.scissorCount; ++i) {
      const auto& r = v.pScissors[i];
      add(r.offset.x, r.offset.y, r.extent.width, r.extent.height);
    }
    const auto& r = *in.pRasterizationState;
    add(r.flags, r.depthClampEnable, r.polygonMode, r.cullMode, r.frontFace, r.depthBiasEnable,
        r.depthBiasConstantFactor, r.depthBiasClamp, r.depthBiasSlopeFactor, r.lineWidth);
    const auto& m = *in.pMultisampleState;
    if (m.rasterizationSamples > VK_SAMPLE_COUNT_64_BIT) return false;
    add(m.flags, m.rasterizationSamples, m.sampleShadingEnable, m.minSampleShading, m.alphaToCoverageEnable,
        m.alphaToOneEnable, bool(m.pSampleMask));
    if (m.pSampleMask) for (std::uint32_t i = 0; i < (m.rasterizationSamples + 31u) / 32u; ++i) add(m.pSampleMask[i]);
    add(bool(in.pDepthStencilState));
    if (const auto* d = in.pDepthStencilState) {
      add(d->flags, d->depthTestEnable, d->depthWriteEnable, d->depthCompareOp, d->depthBoundsTestEnable,
          d->stencilTestEnable, d->minDepthBounds, d->maxDepthBounds);
      stencil(d->front);
      stencil(d->back);
    }
    library.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT |
                    VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    library.pNext = const_cast<void*>(in.pNext);
    shader.pNext = &library;
    shader.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    shader.stageCount = in.stageCount;
    shader.pStages = in.pStages;
    shader.pViewportState = in.pViewportState;
    shader.pRasterizationState = in.pRasterizationState;
    shader.pDepthStencilState = in.pDepthStencilState;
    if (shader_dynamic.dynamicStateCount) shader.pDynamicState = &shader_dynamic;
    remaining.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT |
                      VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
    link.pNext = &remaining;
    link.pVertexInputState = in.pVertexInputState;
    link.pInputAssemblyState = in.pInputAssemblyState;
    link.pColorBlendState = in.pColorBlendState;
    if (output_dynamic.dynamicStateCount) link.pDynamicState = &output_dynamic;
    shader.pMultisampleState = link.pMultisampleState = in.pMultisampleState;
    shader.layout = link.layout = in.layout;
    shader.renderPass = link.renderPass = in.renderPass;
    shader.subpass = link.subpass = in.subpass;
    return true;
  }
};
}  // namespace

struct GraphicsLibraries::Entry {
  VkDevice device;
  PFN_vkDestroyPipeline destroy;
  std::array<std::uintptr_t, 4> inputs;
  std::once_flag compile;
  VkPipeline pipeline{};
  std::shared_ptr<Entry> retired;
  Entry(VkDevice d, PFN_vkDestroyPipeline fn, const VkGraphicsPipelineCreateInfo& info)
      : device(d), destroy(fn), inputs{reinterpret_cast<std::uintptr_t>(info.pStages[0].module),
          reinterpret_cast<std::uintptr_t>(info.pStages[1].module), reinterpret_cast<std::uintptr_t>(info.layout),
          reinterpret_cast<std::uintptr_t>(info.renderPass)} {}
  ~Entry() { if (pipeline) destroy(device, pipeline, nullptr); }
};

// One bit per library per bucket. Confirm every match against the full
// inputs, so both hash collisions and aliases across types are harmless.
std::uint64_t& GraphicsLibraries::Group::mask(std::uintptr_t handle) {
  return masks[(handle * UINT64_C(0x9e3779b97f4a7c15)) >> 57];
}

void GraphicsLibraries::Group::add(Libraries::iterator it) {
  const auto slot = std::countr_one(used);
  const auto bit = UINT64_C(1) << slot;
  libraries[slot] = it;
  used |= bit;
  for (auto handle : it->second->inputs) mask(handle) |= bit;
}

GraphicsLibraries::Dependency GraphicsLibraries::link(VkPipelineCache cache, const VkGraphicsPipelineCreateInfo& info,
                                                      VkPipeline& out) noexcept {
  try {
    Parts parts;
    if (!create_ || !destroy_ || !parts.split(info)) return {};
    std::shared_ptr<Entry> entry;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = shaders_.find(parts.key); it != shaders_.end()) entry = it->second;
      else {
        if (shaders_.size() >= limit) return {};
        // Walk small registries directly. Before saving any iterators,
        // reserve the full bound so future insertions cannot rehash.
        if (groups_.empty() && shaders_.size() == 16) {
          shaders_.reserve(limit);
          groups_.reserve(limit / 64);
          auto& first = groups_.emplace_back();
          for (auto pos = shaders_.begin(); pos != shaders_.end(); ++pos) first.add(pos);
        }
        Group* group = nullptr;
        if (!groups_.empty()) {
          auto slot = std::ranges::find_if(groups_, [](const auto& g) { return g.used != UINT64_MAX; });
          group = slot == groups_.end() ? &groups_.emplace_back() : &*slot;
        }
        entry = std::make_shared<Entry>(device_, destroy_, info);
        const auto position = shaders_.emplace(std::move(parts.key), entry).first;
        if (group) group->add(position);
        const auto pass = reinterpret_cast<std::uintptr_t>(info.renderPass);
        if (shaders_.size() == 1) common_pass_ = pass;
        else if (pass != common_pass_) common_pass_ = 0;
      }
    }
    bool owner = false;
    std::call_once(entry->compile, [&] {
      owner = true;
      VkPipeline library{};
      if (create_(device_, cache, 1, &parts.shader, nullptr, &library) == VK_SUCCESS && library) {
        entry->pipeline = library;
        ++built_;
      } else ++rejected_;
    });
    if (!entry->pipeline) return {};
    if (!owner) ++reused_;
    VkPipelineLibraryCreateInfoKHR libraries{VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, nullptr, 1, &entry->pipeline};
    parts.remaining.pNext = &libraries;
    VkPipeline pipeline{};
    if (create_(device_, cache, 1, &parts.link, nullptr, &pipeline) != VK_SUCCESS || !pipeline) {
      ++rejected_;
      return {};
    }
    ++linked_;
    out = pipeline;
    return entry;
  } catch (...) {
    return {};
  }
}

void GraphicsLibraries::forget(std::uintptr_t object) {
  // Remove stale keys immediately, but release cache references outside the
  // registry lock. In-flight links and live pipelines own independent references.
  std::shared_ptr<Entry> retired;
  {
    std::unique_lock lock(mutex_);
    // A pass shared since the first insertion retires the whole registry.
    // Keep the buckets for smaller caches, where reallocation costs more
    // than walking the matches. Release driver objects outside the lock.
    if (shaders_.size() >= 128 && object && object == common_pass_) {
      Libraries all;
      groups_.clear();
      all.swap(shaders_);
      common_pass_ = 0;
      lock.unlock();
      return;
    }
    const auto matches = [&](const auto& item) {
      const auto& inputs = item.second->inputs;
      return std::ranges::find(inputs, object) != inputs.end();
    };
    const auto retire = [&](auto it) {
      it->second->retired = std::move(retired);
      retired = std::move(it->second);
      return shaders_.erase(it);
    };
    if (groups_.empty()) {
      for (auto it = shaders_.begin(); it != shaders_.end();) {
        if (matches(*it)) it = retire(it);
        else ++it;
      }
    }
    for (auto& group : groups_) {
      for (auto bits = group.mask(object); bits; bits &= bits - 1) {
        const auto slot = std::countr_zero(bits);
        const auto it = group.libraries[slot];
        if (!matches(*it)) continue;
        const auto bit = UINT64_C(1) << slot;
        for (auto handle : it->second->inputs) group.mask(handle) &= ~bit;
        group.used &= ~bit;
        retire(it);
      }
    }
  }
  while (retired) {
    auto next = std::move(retired->retired);
    retired = std::move(next);
  }
}

void GraphicsLibraries::clear() {
  decltype(shaders_) retired;
  decltype(groups_) inputs;
  std::lock_guard lock(mutex_);
  retired.swap(shaders_);
  inputs.swap(groups_);
  common_pass_ = 0;
}
}  // namespace venture::gfx
