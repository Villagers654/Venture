#include <doctest/doctest.h>
#include "gfx/pipeline_library.h"
#include "gfx/pipeline_trace.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>

namespace {
using namespace venture;
struct Fake {
  static inline bool fast = false;
  static inline std::atomic<bool> refuse_build{}, refuse_link{};
  static inline std::atomic<unsigned> libraries{}, links{}, full{}, destroyed{}, bad{};
  static inline std::atomic<std::uintptr_t> next{1};
  static inline std::atomic<VkPipeline> last_library{}, last_destroyed{};
  static void VKAPI_CALL features(VkPhysicalDevice, VkPhysicalDeviceFeatures2* out) {
    static_cast<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT*>(out->pNext)->graphicsPipelineLibrary = VK_TRUE;
  }
  static void VKAPI_CALL properties(VkPhysicalDevice, VkPhysicalDeviceProperties2* out) {
    static_cast<VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT*>(out->pNext)->graphicsPipelineLibraryFastLinking = fast;
  }
  static VkResult VKAPI_CALL create(VkDevice, VkPipelineCache, std::uint32_t count,
                                    const VkGraphicsPipelineCreateInfo* info, const VkAllocationCallbacks*, VkPipeline* out) {
    if (count != 1) return VK_ERROR_UNKNOWN;
    if (info->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) {
      if (refuse_build) return VK_ERROR_INITIALIZATION_FAILED;
      ++libraries;
      if (info->stageCount != 2 || !info->pStages || info->pColorBlendState || info->pVertexInputState ||
          !info->pViewportState || !info->pDynamicState || info->pDynamicState->dynamicStateCount != 2) ++bad;
    } else if (!info->stageCount) {
      if (refuse_link) return VK_ERROR_INITIALIZATION_FAILED;
      ++links;
      if (!info->pNext || !info->pColorBlendState || !info->pVertexInputState || info->pRasterizationState ||
          !info->pDynamicState || info->pDynamicState->dynamicStateCount != 1) ++bad;
    } else ++full;
    *out = reinterpret_cast<VkPipeline>(next++);
    if (info->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) last_library = *out;
    return VK_SUCCESS;
  }
  static void VKAPI_CALL destroy(VkDevice, VkPipeline pipeline, const VkAllocationCallbacks*) {
    last_destroyed = pipeline;
    ++destroyed;
  }
  static void VKAPI_CALL retire(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}
  static PFN_vkVoidFunction VKAPI_CALL get(VkDevice, const char* name) {
    if (!std::strcmp(name, "vkCreateGraphicsPipelines")) return reinterpret_cast<PFN_vkVoidFunction>(create);
    if (!std::strcmp(name, "vkDestroyPipeline")) return reinterpret_cast<PFN_vkVoidFunction>(destroy);
    if (!std::strcmp(name, "vkDestroyShaderModule")) return reinterpret_cast<PFN_vkVoidFunction>(retire);
    return nullptr;
  }
};
struct Pipeline {
  VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  VkPipelineColorBlendAttachmentState color{};
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  std::array<VkDynamicState, 3> states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 3, states.data()};
  std::uint32_t value = 1;
  VkSpecializationMapEntry entry{0, 0, 4};
  VkSpecializationInfo spec{1, &entry, 4, &value};
  VkPipelineShaderStageCreateInfo stages[2]{
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
       reinterpret_cast<VkShaderModule>(11), "main", &spec},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
       reinterpret_cast<VkShaderModule>(12), "main"}};
  VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  Pipeline() {
    blend.attachmentCount = 1;
    blend.pAttachments = &color;
    viewport.viewportCount = viewport.scissorCount = 1;
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    info.layout = reinterpret_cast<VkPipelineLayout>(13);
    info.renderPass = reinterpret_cast<VkRenderPass>(14);
    info.pStages = stages;
    info.stageCount = 2;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
  }
};
}

TEST_CASE("Shader libraries require fast linking, both extensions and a free feature slot") {
  VkExtensionProperties extensions[]{{VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME}, {VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME}};
  gfx::LibraryRequest request;
  const char* names[]{VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME};
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.enabledExtensionCount = 1;
  info.ppEnabledExtensionNames = names;
  Fake::fast = false;
  CHECK_FALSE(request.enable({}, Fake::features, Fake::properties, extensions, info));
  Fake::fast = true;
  CHECK_FALSE(request.enable({}, Fake::features, Fake::properties, {extensions, 1}, info));
  REQUIRE(request.enable({}, Fake::features, Fake::properties, extensions, info));
  CHECK(request.info.enabledExtensionCount == 2);
  CHECK(request.info.pNext == &request.feature);
  CHECK(info.pNext == nullptr);
  CHECK(info.enabledExtensionCount == 1);
  CHECK_FALSE(request.enable({}, Fake::features, Fake::properties, extensions, request.info));
}

TEST_CASE("A synchronous or missing device cannot start using graphics libraries") {
  void* dispatch = nullptr;
  auto d = reinterpret_cast<VkDevice>(&dispatch);
  gfx::register_pipeline_device(d, Fake::get, false, profile::PipelineSource::guest);
  gfx::enable_pipeline_libraries(d);
  CHECK_FALSE(gfx::pipeline_libraries_enabled(d));
  gfx::release_pipeline_device(d);
  gfx::enable_pipeline_libraries(d);
  CHECK_FALSE(gfx::pipeline_libraries_enabled(d));
}

TEST_CASE("Concurrent variants reuse shader libraries, retain specialization and fall back on rejection") {
  void* dispatch = nullptr;
  auto d = reinterpret_cast<VkDevice>(&dispatch);
  gfx::register_pipeline_device(d, Fake::get, false, profile::PipelineSource::guest, true);
  struct Release { VkDevice d; ~Release() { gfx::release_pipeline_device(d); } } release{d};
  CHECK_FALSE(gfx::pipeline_libraries_enabled(d));
  gfx::enable_pipeline_libraries(d);
  REQUIRE(gfx::pipeline_libraries_enabled(d));
  const auto create = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(gfx::pipeline_proc("vkCreateGraphicsPipelines"));
  const auto destroy = reinterpret_cast<PFN_vkDestroyPipeline>(gfx::pipeline_proc("vkDestroyPipeline"));
  const auto retire = reinterpret_cast<PFN_vkDestroyShaderModule>(gfx::pipeline_proc("vkDestroyShaderModule"));
  Pipeline p;
  const auto submit = [&](unsigned count) {
    std::vector<VkPipeline> pipelines(count);
    for (unsigned i = 0; i < count; ++i) {
      p.color.colorWriteMask = i % 16;
      p.assembly.topology = (i & 1) ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      REQUIRE(create(d, {}, 1, &p.info, nullptr, &pipelines[i]) == VK_SUCCESS);
    }
    gfx::await_pipelines(pipelines);
    for (auto pipeline : pipelines) destroy(d, pipeline, nullptr);
  };
  submit(16);
  gfx::enable_pipeline_libraries(d); // Repeated setup must retain the first library.
  submit(16);
  CHECK(Fake::libraries.load() == 1);
  CHECK(Fake::links.load() == 32);
  CHECK(Fake::full.load() == 0);
  p.value = 2;
  submit(1);
  p.raster.cullMode = VK_CULL_MODE_BACK_BIT;
  submit(1);
  p.info.subpass = 1;
  submit(1);
  CHECK(Fake::libraries.load() == 4);
  retire(d, p.stages[0].module, nullptr);
  submit(1);  // recycled input handle
  CHECK(Fake::libraries.load() == 5);
  Fake::refuse_link = true;
  submit(1);
  Fake::refuse_link = false;
  Fake::refuse_build = true;
  p.value = 3;
  submit(1);
  Fake::refuse_build = false;
  p.raster.rasterizerDiscardEnable = VK_TRUE;
  submit(1);
  CHECK(Fake::bad.load() == 0);
  CHECK(Fake::full.load() == 3);
  CHECK(Fake::links.load() == 36);
  retire(d, p.stages[0].module, nullptr);
  REQUIRE(Fake::destroyed.load() == 44);

  // A game can release the shader modules before the first bind. Neither
  // input retirement nor the first variant's destruction may free the library.
  Pipeline shared;
  VkPipeline variants[2]{};
  for (auto& variant : variants) {
    ++shared.color.colorWriteMask;
    REQUIRE(create(d, {}, 1, &shared.info, nullptr, &variant) == VK_SUCCESS);
  }
  gfx::await_pipelines(variants);
  REQUIRE(Fake::libraries.load() == 6);
  retire(d, shared.stages[0].module, nullptr);
  CHECK(Fake::destroyed.load() == 44);
  destroy(d, variants[0], nullptr);
  CHECK(Fake::destroyed.load() == 45);
  destroy(d, variants[1], nullptr);
  CHECK(Fake::destroyed.load() == 47);
  CHECK(Fake::last_destroyed.load() == Fake::last_library.load());
}

namespace {
// Exercise the real library registry without charging driver compile time.
// Only the internal shader libraries have a lifetime in this fake driver.
struct LibraryDriver {
  static inline std::uintptr_t next = 1000;
  static inline std::size_t live = 0;
  static inline gfx::GraphicsLibraries* reenter = nullptr;
  static VkResult VKAPI_CALL create(VkDevice, VkPipelineCache, std::uint32_t,
                                    const VkGraphicsPipelineCreateInfo* info, const VkAllocationCallbacks*, VkPipeline* out) {
    if (info->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) ++live;
    *out = reinterpret_cast<VkPipeline>(++next);
    return VK_SUCCESS;
  }
  static void VKAPI_CALL destroy(VkDevice, VkPipeline, const VkAllocationCallbacks*) {
    --live;
    if (auto* registry = std::exchange(reenter, nullptr)) registry->forget(777);
  }
};
}  // namespace

TEST_CASE("Recycling inputs cannot replace a live pipeline's shader library") {
  gfx::GraphicsLibraries registry({}, LibraryDriver::create, LibraryDriver::destroy);
  Pipeline p;
  VkPipeline out{};
  auto first = registry.link({}, p.info, out);
  REQUIRE(first);
  registry.forget(reinterpret_cast<std::uintptr_t>(p.info.renderPass));
  auto second = registry.link({}, p.info, out);
  REQUIRE(second);
  CHECK(first != second);
  registry.clear();
  CHECK(LibraryDriver::live == 2);
  second.reset();
  CHECK(LibraryDriver::live == 1);
  first.reset();
  CHECK(LibraryDriver::live == 0);
}

TEST_CASE("Shader library input reuse and cross-type handle aliases") {
  gfx::GraphicsLibraries registry({}, LibraryDriver::create, LibraryDriver::destroy);
  Pipeline p;
  VkPipeline out{};
  REQUIRE(LibraryDriver::live == 0);
  REQUIRE(registry.link({}, p.info, out));
  // Four equal inputs in one library, one equal input in another.
  p.stages[0].module = p.stages[1].module = reinterpret_cast<VkShaderModule>(51);
  p.info.layout = reinterpret_cast<VkPipelineLayout>(51);
  p.info.renderPass = reinterpret_cast<VkRenderPass>(51);
  REQUIRE(registry.link({}, p.info, out));
  p.stages[0].module = reinterpret_cast<VkShaderModule>(52);
  p.stages[1].module = reinterpret_cast<VkShaderModule>(53);
  p.info.layout = reinterpret_cast<VkPipelineLayout>(54);
  REQUIRE(registry.link({}, p.info, out));
  REQUIRE(LibraryDriver::live == 3);
  registry.forget(51);
  REQUIRE(LibraryDriver::live == 1);
  registry.forget(52);
  registry.forget(51);
  REQUIRE(LibraryDriver::live == 1);
  REQUIRE(registry.link({}, p.info, out));  // Recycled render pass.
  Pipeline original;
  REQUIRE(registry.link({}, original.info, out));
  CHECK(registry.stats().built == 4);
  CHECK(registry.stats().reused == 1);
  registry.forget(53);  // Second module.
  REQUIRE(LibraryDriver::live == 1);
  registry.forget(13);  // Layout.
  CHECK(LibraryDriver::live == 0);
  REQUIRE(registry.link({}, original.info, out));
  registry.clear();
  CHECK(LibraryDriver::live == 0);
  REQUIRE(registry.link({}, original.info, out));
  registry.forget(11);
  CHECK(LibraryDriver::live == 0);
}

TEST_CASE("Shader library retirement matches a full scan through churn and handle reuse") {
  gfx::GraphicsLibraries registry({}, LibraryDriver::create, LibraryDriver::destroy);
  Pipeline p;
  VkPipeline out{};
  struct Record {
    std::uintptr_t vertex, fragment, layout, pass;
    bool live = false;
  };
  std::array<Record, 1024> model{};
  for (std::size_t i = 0; i < model.size(); ++i) {
    // Unique modules plus many shared inputs, including exact and bucket aliases.
    model[i] = {i + 1, 2000 + i % 127, 3000 + i % 31, 4000 + i % 11};
    if (i % 13 == 0) model[i].fragment = model[i].layout = model[i].pass = i + 1;
  }
  std::size_t live = 0, built = 0, reused = 0;
  const auto link = [&](Record& r) {
    p.stages[0].module = reinterpret_cast<VkShaderModule>(r.vertex);
    p.stages[1].module = reinterpret_cast<VkShaderModule>(r.fragment);
    p.info.layout = reinterpret_cast<VkPipelineLayout>(r.layout);
    p.info.renderPass = reinterpret_cast<VkRenderPass>(r.pass);
    REQUIRE(registry.link({}, p.info, out));
    if (r.live) ++reused;
    else { ++live; ++built; r.live = true; }
    REQUIRE(registry.stats().built == built);
    REQUIRE(registry.stats().reused == reused);
    REQUIRE(LibraryDriver::live == live);
  };
  const auto forget = [&](std::uintptr_t handle) {
    for (auto& r : model) {
      if (!r.live || (r.vertex != handle && r.fragment != handle && r.layout != handle && r.pass != handle)) continue;
      r.live = false;
      --live;
    }
    registry.forget(handle);
    REQUIRE(LibraryDriver::live == live);
  };
  for (int round = 0; round < 5; ++round) {
    for (std::size_t i = 0; i < model.size(); ++i) link(model[(i * 619 + round) % model.size()]);
    for (std::uintptr_t i = 1; i <= 1024; i += 5) forget(i);
    for (std::uintptr_t i = 2000; i < 2127; i += 4) forget(i);
    for (std::uintptr_t i = 3000; i < 3031; i += 3) forget(i);
    forget(4000 + round);
    forget(9999);
    if (round == 2) {
      registry.clear();
      REQUIRE(LibraryDriver::live == 0);
      for (auto& r : model) r.live = false;
      live = 0;
    }
  }
  registry.clear();
  REQUIRE(LibraryDriver::live == 0);
  // The driver can re-enter the registry during destruction.
  for (auto& r : model) r.live = false;
  live = 0;
  for (auto& r : model) link(r);
  LibraryDriver::reenter = &registry;
  registry.forget(101);
  REQUIRE(LibraryDriver::reenter == nullptr);
  REQUIRE(LibraryDriver::live == model.size() - 2);
  registry.clear();
  CHECK(LibraryDriver::live == 0);
}

TEST_CASE("Large shared render pass retirement keeps mixed and recycled handles distinct") {
  gfx::GraphicsLibraries registry({}, LibraryDriver::create, LibraryDriver::destroy);
  Pipeline p;
  VkPipeline out{};
  const auto fill = [&](unsigned n) {
    for (std::uintptr_t i = 0; i < n; ++i) {
      p.stages[0].module = reinterpret_cast<VkShaderModule>(1000 + i);
      REQUIRE(registry.link({}, p.info, out));
    }
  };
  fill(128);
  LibraryDriver::reenter = &registry;
  registry.forget(14);
  CHECK(LibraryDriver::reenter == nullptr);
  REQUIRE(LibraryDriver::live == 0);
  fill(256);
  p.info.renderPass = reinterpret_cast<VkRenderPass>(99);
  fill(128);
  registry.forget(14);
  REQUIRE(LibraryDriver::live == 128);
  fill(128);
  CHECK(registry.stats().reused == 128);
  registry.forget(99);
  REQUIRE(LibraryDriver::live == 0);
  fill(128);
  registry.forget(99);
  CHECK(LibraryDriver::live == 0);
}

TEST_CASE("Shader library retirement benchmark" * doctest::skip()) {
  for (unsigned count : {1u, 32u, 256u, 1024u}) {
    for (int sample = -1; sample < 7; ++sample) {
      gfx::GraphicsLibraries registry({}, LibraryDriver::create, LibraryDriver::destroy);
      Pipeline p;
      VkPipeline out{};
      const auto link = [&](unsigned index) {
        p.stages[0].module = reinterpret_cast<VkShaderModule>(std::uintptr_t(65536 + index));
        return bool(registry.link({}, p.info, out));
      };
      auto measure = [&](const char* name, unsigned n, auto work) {
        const auto start = std::chrono::steady_clock::now();
        work();
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        if (sample >= 0)
          std::printf("VKLIB %s %u %d %u %.3f\n", name, count, sample, n, elapsed.count() / n);
      };
      unsigned linked = 0;
      measure("fill", count, [&] {
        for (unsigned i = 0; i < count; ++i) linked += link(i);
      });
      REQUIRE(linked == count);
      REQUIRE(LibraryDriver::live == count);
      if (count == 1024) REQUIRE_FALSE(link(count));
      constexpr unsigned repeats = 4096;
      measure("reuse", repeats, [&] {
        for (unsigned i = 0; i < repeats; ++i) linked += link(i & (count - 1));
      });
      REQUIRE(linked == count + repeats);
      REQUIRE(registry.stats().reused == repeats);
      measure("absent", repeats, [&] {
        for (unsigned i = 0; i < repeats; ++i) registry.forget(131072 + i);
      });
      REQUIRE(LibraryDriver::live == count);
      measure("individual", count, [&] {
        for (unsigned i = 0; i < count; ++i)
          registry.forget(65536 + ((i * 619) & (count - 1)));
      });
      REQUIRE(LibraryDriver::live == 0);
      for (unsigned i = 0; i < count; ++i) linked += link(i);
      REQUIRE(linked == 2 * count + repeats);
      REQUIRE(LibraryDriver::live == count);
      measure("shared", count, [&] { registry.forget(14); });
      REQUIRE(LibraryDriver::live == 0);
    }
  }
}
