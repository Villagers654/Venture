#include <doctest/doctest.h>

#include "common/environment.h"
#include "common/paths.h"
#include "gfx/pipeline_history.h"
#include "gfx/pipeline_trace.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

namespace {
using namespace venture;
using namespace std::chrono_literals;
struct Directory {
  fs::path root = fs::temp_directory_path() /
      ("venture-pipeline-history-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Directory() { fs::create_directories(root); }
  void use() const {
#ifdef _WIN32
    _putenv_s("VENTURE_VK_PIPELINE_CACHE_DIR", paths::utf8(root).c_str());
#else
    setenv("VENTURE_VK_PIPELINE_CACHE_DIR", paths::utf8(root).c_str(), 1);
#endif
    environment::refresh();
  }
  ~Directory() { std::error_code error; fs::remove_all(root, error); }
};
template<class Handle> Handle handle(std::uintptr_t n) { return reinterpret_cast<Handle>(n); }

struct Driver {
  static inline std::atomic<unsigned> compiles{}, destroyed{};
  static inline std::atomic<bool> slow{true};
  static inline std::atomic<bool> hold{}, entered{}, timeout{};
  static inline VkShaderModule target{};
  static VkResult VKAPI_CALL graphics(VkDevice, VkPipelineCache, std::uint32_t, const VkGraphicsPipelineCreateInfo* info,
                                      const VkAllocationCallbacks*, VkPipeline* out) {
    *out = handle<VkPipeline>(0x400 + ++compiles);
    if (info->stageCount == 2 && info->pStages[1].module == target && !entered.exchange(true)) {
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (hold && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
      if (hold) timeout = true;
    }
    return VK_SUCCESS;
  }
  static VkResult VKAPI_CALL compute(VkDevice, VkPipelineCache, std::uint32_t, const VkComputePipelineCreateInfo*,
                                     const VkAllocationCallbacks*, VkPipeline* out) {
    *out = handle<VkPipeline>(0x400 + ++compiles);
    if (slow) std::this_thread::sleep_for(10ms);
    return VK_SUCCESS;
  }
  static void VKAPI_CALL destroy(VkDevice, VkPipeline, const VkAllocationCallbacks*) { ++destroyed; }
  static VkResult VKAPI_CALL cache(VkDevice, const VkPipelineCacheCreateInfo*, const VkAllocationCallbacks*, VkPipelineCache* out) {
    *out = handle<VkPipelineCache>(1);
    return VK_SUCCESS;
  }
  static VkResult VKAPI_CALL data(VkDevice, VkPipelineCache, std::size_t* size, void*) {
    *size = 0;  // no driver cache survives the restart
    return VK_SUCCESS;
  }
  static VkResult VKAPI_CALL merge(VkDevice, VkPipelineCache, std::uint32_t, const VkPipelineCache*) { return VK_SUCCESS; }
  static void VKAPI_CALL destroy_cache(VkDevice, VkPipelineCache, const VkAllocationCallbacks*) {}
  static PFN_vkVoidFunction VKAPI_CALL get(VkDevice, const char* name) {
    if (!std::strcmp(name, "vkCreateGraphicsPipelines")) return reinterpret_cast<PFN_vkVoidFunction>(graphics);
    if (!std::strcmp(name, "vkCreateComputePipelines")) return reinterpret_cast<PFN_vkVoidFunction>(compute);
    if (!std::strcmp(name, "vkDestroyPipeline")) return reinterpret_cast<PFN_vkVoidFunction>(destroy);
    if (!std::strcmp(name, "vkCreatePipelineCache")) return reinterpret_cast<PFN_vkVoidFunction>(cache);
    if (!std::strcmp(name, "vkGetPipelineCacheData")) return reinterpret_cast<PFN_vkVoidFunction>(data);
    if (!std::strcmp(name, "vkMergePipelineCaches")) return reinterpret_cast<PFN_vkVoidFunction>(merge);
    if (!std::strcmp(name, "vkDestroyPipelineCache")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_cache);
    return nullptr;
  }
};
void shader(gfx::PipelineHistory& history, VkShaderModule h, std::uint32_t value) {
  const std::uint32_t words[]{0x07230203, value};
  history.remember(h, VkShaderModuleCreateInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof(words), words});
}
void layout(gfx::PipelineHistory& history, VkPipelineLayout h, std::uint32_t size = 4) {
  VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, size};
  history.remember(h, VkPipelineLayoutCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 0, nullptr, 1, &range});
}
struct Session {
  void* dispatch = nullptr;
  VkDevice device = reinterpret_cast<VkDevice>(&dispatch);
  std::shared_ptr<gfx::PipelineHistory> history;
  VkShaderModule hot, trigger;
  VkPipelineLayout shared;
  explicit Session(unsigned n) : hot(handle<VkShaderModule>(n)), trigger(handle<VkShaderModule>(n + 1)),
                                 shared(handle<VkPipelineLayout>(n + 2)) {
    gfx::register_pipeline_device(device, Driver::get, false, profile::PipelineSource::guest, true);
#if __has_include("gfx/pipeline_library.h")
    // Exercise concurrent first builds of the same library when available.
    gfx::enable_pipeline_libraries(device);
    REQUIRE(gfx::pipeline_libraries_enabled(device));
#endif
    history = gfx::pipeline_history(device);
    REQUIRE(history);
    shader(*history, hot, 123);
    shader(*history, trigger, 456);
    layout(*history, shared);
  }
  ~Session() { gfx::release_pipeline_device(device); }
  auto create(VkShaderModule module) {
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.layout = shared;
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main"};
    VkPipeline p{};
    auto begin = std::chrono::steady_clock::now();
    REQUIRE(reinterpret_cast<PFN_vkCreateComputePipelines>(gfx::pipeline_proc("vkCreateComputePipelines"))(
                device, {}, 1, &info, nullptr, &p) == VK_SUCCESS);
    gfx::await_pipelines({&p, 1});
    const auto duration = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin);
    reinterpret_cast<PFN_vkDestroyPipeline>(gfx::pipeline_proc("vkDestroyPipeline"))(device, p, nullptr);
    return duration.count();
  }
};

TEST_CASE("A previously blocking compute pipeline is ready after a driver-cache miss with fresh handles") {
  Directory directory;
  directory.use();
  const auto destroyed = Driver::destroyed.load(), compiled = Driver::compiles.load();
  Driver::slow = true;
  std::int64_t cold;
  {
    Session first(100);
    cold = first.create(first.hot);
    CHECK(first.history->stats().queued == 0);
  }
  REQUIRE(fs::exists(directory.root / "vk-waits-v1.txt"));
  CHECK_FALSE(fs::exists(directory.root / "vk-pipeline-cache.bin"));
  {
    Driver::slow = false;
    Session next(200);
    next.create(next.trigger);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!next.history->stats().built && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    REQUIRE(next.history->stats().built == 1);
    const auto before = Driver::compiles.load();
    const auto hit = next.create(next.hot);
    CHECK(next.history->stats().used == 1);
    CHECK(Driver::compiles.load() == before);
    next.create(next.hot);
    CHECK(Driver::compiles.load() == before + 1);  // never hand out the same pipeline twice
    MESSAGE("Simulated driver, 10 ms cold compile: first wait ", cold, " us, predicted wait ", hit,
            " us, demand compiles 1 -> 0");
  }
  CHECK(Driver::destroyed.load() - destroyed == Driver::compiles.load() - compiled);
}

TEST_CASE("A graphics recipe needs the same live shader inputs, multiview mask, layout and fixed state") {
  Directory dir;
  auto vert = handle<VkShaderModule>(11), frag = handle<VkShaderModule>(12), other = handle<VkShaderModule>(13);
  VkPipelineShaderStageCreateInfo stages[]{
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main"},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main"}};
  VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  VkViewport view{0, 0, 32, 32, 0, 1};
  VkRect2D clip{{0, 0}, {32, 32}};
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &view, 1, &clip};
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 0, 2, stages, &vertex,
                                    &assembly, nullptr, &viewport, &raster, &ms, nullptr, &blend};
  info.renderPass = handle<VkRenderPass>(19);
  info.layout = handle<VkPipelineLayout>(21);
  auto remember = [&](gfx::PipelineHistory& h, std::uint32_t mask) {
    shader(h, vert, 1);
    shader(h, frag, 2);
    shader(h, other, 3);
    layout(h, info.layout);
    VkRenderPassMultiviewCreateInfo view{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO, nullptr, 1, &mask};
    h.remember(info.renderPass, VkRenderPassCreateInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, &view});
  };
  gfx::PipelineHistory cold(dir.root);
  remember(cold, 3);
  auto first = cold.describe(info);
  REQUIRE(first);
  CHECK_FALSE(cold.delayed(*first, 999999));
  CHECK(cold.delayed(*first, 2000000));
  cold.save();
  stages[1].module = other;
  SUBCASE("A real graphics bind finishes while a matching prediction is still in the driver") {
    dir.use();
    Driver::target = frag;
    Driver::entered = Driver::timeout = false;
    Driver::hold = true;
    const auto destroyed = Driver::destroyed.load(), compiled = Driver::compiles.load();
    {
      Session session(300);
      struct Release { ~Release() { Driver::hold = false; } } release;
      remember(*session.history, 3);
      const auto request = [&] {
        VkPipeline pipeline{};
        const auto create = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(gfx::pipeline_proc("vkCreateGraphicsPipelines"));
        REQUIRE(create(session.device, {}, 1, &info, nullptr, &pipeline) == VK_SUCCESS);
        gfx::await_pipelines({&pipeline, 1});
        reinterpret_cast<PFN_vkDestroyPipeline>(gfx::pipeline_proc("vkDestroyPipeline"))(session.device, pipeline, nullptr);
      };
      request();
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (!Driver::entered && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
      REQUIRE(Driver::entered.load());
      stages[1].module = frag;
      request();
      CHECK_FALSE(Driver::timeout.load());
      CHECK(session.history->stats().used == 0);
      Driver::hold = false;
    }
    CHECK(Driver::destroyed.load() - destroyed == Driver::compiles.load() - compiled);
    const auto report = profile::pipeline_report();
    bool separate = false;
    for (const auto& row : report.at("per_thread"))
      if (row.at("source") == "prediction" && row.at("kind") == "graphics") separate = true;
    CHECK(separate);
  }
  SUBCASE("Mismatches and late publications fall back to real requests") {
    gfx::PipelineHistory history(dir.root);
    remember(history, 1);
    CHECK_FALSE(history.predict(history.describe(info).value()));
    remember(history, 3);
    layout(history, info.layout, 16);
    CHECK_FALSE(history.predict(history.describe(info).value()));
    layout(history, info.layout);
    raster.cullMode = VK_CULL_MODE_FRONT_BIT;
    CHECK_FALSE(history.predict(history.describe(info).value()));
    raster.cullMode = 0;
    history.forget(frag);
    CHECK_FALSE(history.predict(history.describe(info).value()));
    shader(history, frag, 2);
    auto guess = history.predict(history.describe(info).value());
    REQUIRE(guess);
    CHECK(guess->second == frag);
    CHECK(guess->first == vert);
    CHECK_FALSE(history.take(guess->recipe));  // real request wins a race
    CHECK_FALSE(history.publish(guess->recipe, handle<VkPipeline>(1)));
    info.pNext = &vertex;
    CHECK_FALSE(history.describe(info));
    info.pNext = nullptr;
    paths::atomic_write(dir.root / "vk-waits-v1.txt", "truncated");
    gfx::PipelineHistory damaged(dir.root);
    remember(damaged, 3);
    CHECK_FALSE(damaged.predict(damaged.describe(info).value()));
  }
}

TEST_CASE("Speculation caps, prioritizes real waits and discounts unused guesses on a different route") {
  Directory dir;
  auto shared = handle<VkPipelineLayout>(100);
  VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  info.layout = shared;
  info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, {}, "main"};
  auto prepare = [&](gfx::PipelineHistory& h) {
    layout(h, shared);
    for (unsigned n = 1; n <= 81; ++n) shader(h, handle<VkShaderModule>(n), n);
    info.stage.module = handle<VkShaderModule>(81);
    return h.describe(info).value();
  };
  gfx::PipelineHistory first(dir.root);
  prepare(first);
  for (unsigned n = 1; n <= 80; ++n) {
    info.stage.module = handle<VkShaderModule>(n);
    CHECK(first.delayed(first.describe(info).value(), 1'000'000 + n));
  }
  first.save();
  gfx::PipelineHistory second(dir.root);
  auto trigger = prepare(second);
  // The four highest scores get first refusal. On a new route we should
  // stop here, release all four and give other recipes a chance next time.
  for (unsigned n = 0; n < 4; ++n) {
    auto candidate = second.predict(trigger);
    REQUIRE(candidate);
    CHECK(candidate->first == handle<VkShaderModule>(80 - n));
    REQUIRE(second.publish(candidate->recipe, handle<VkPipeline>(200 + n)));
  }
  CHECK_FALSE(second.predict(trigger));
  unsigned destroyed = Driver::destroyed.load();
  second.close({}, Driver::destroy);
  CHECK(Driver::destroyed.load() == destroyed + 4);
  gfx::PipelineHistory third(dir.root);
  trigger = prepare(third);
  for (unsigned n = 0; n < 16; ++n) {
    auto candidate = third.predict(trigger);
    REQUIRE(candidate);
    CHECK(candidate->first == handle<VkShaderModule>(76 - n));
    auto pipeline = handle<VkPipeline>(300 + n);
    CHECK(third.publish(candidate->recipe, pipeline));
    CHECK(third.take(candidate->recipe) == pipeline);
  }
  CHECK_FALSE(third.predict(trigger));
  CHECK(third.stats().used == 16);
  MESSAGE("Route change stops at 4 guesses, all-hit workload stops at 16 per device");
}
}  // namespace
