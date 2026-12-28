#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

#include "common/environment.h"
#include "core/hle_runtime.h"
#include "core/thread_runtime.h"
#include "gfx/gpu_device.h"
#include "platform/profile.h"
#include "vulkan_test_support.h"

namespace {
using namespace venture;
using test::vk_call;

// Four arguments plus the guest device procedure. Each group executes inside
// an A64 loop to include guest dispatch, translation and real driver calls.
struct LifecycleCall {
  std::array<std::uint64_t, 4> args;
  GuestAddr entry;
  bool result = true;
  bool load_pool = false;
};
void replay_lifecycle(const char *name, unsigned buffers, const std::vector<LifecycleCall> &calls,
                      unsigned iterations) {
  auto &thread = GuestThread::adopt_current();
  auto &cpu = thread.cpu();
  const auto host = platform::profile_current_thread();
  REQUIRE(calls.size() * sizeof(LifecycleCall) <= 4096);
  std::vector<std::uint32_t> code;
  for (std::size_t i = 0; i < calls.size(); ++i) {
    const auto offset = static_cast<std::uint32_t>(i * sizeof(LifecycleCall));
    code.push_back(0x91000295u | (offset << 10));  // add x21, x20, #offset
    code.insert(code.end(), {0xa94006a0u, 0xa9410ea2u});  // ldp x0..x3
    if (calls[i].load_pool) code.push_back(0xf9400021u);  // ldr x1, [x1]
    code.insert(code.end(), {0xf94012b6u, 0xd63f02c0u});  // ldr x22, [x21, #32] / blr x22
    if (calls[i].result) code.push_back(0x2a000318u);  // orr w24, w24, w0
  }
  code.push_back(0xf1000673u);  // subs x19, x19, #1
  const auto loop = 0u - static_cast<std::uint32_t>(code.size());
  code.push_back(0x54000001u | ((loop & 0x7ffff) << 5));  // b.ne to first call
  code.push_back(0xd4000001u | (kSvcReturnToHost << 5));
  const auto entry = hle::code_stub(code, name);
  for (int sample = -1; sample < 8; ++sample) {
    const unsigned count = sample < 0 ? 16 : iterations;
    const auto sp = cpu.sp();
    cpu.set_x(19, count);
    cpu.set_x(20, h2g(calls.data()));
    cpu.set_x(24, 0);
    cpu.set_pc(entry);
    std::uint64_t begin{}, end{};
    const bool timed = platform::profile_cpu_time(host, begin);
    const auto start = std::chrono::steady_clock::now();
    thread.run_until_return(0);
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    const double cpu_ns = timed && platform::profile_cpu_time(host, end) && end >= begin ?
        double(end - begin) / count : -1.0;
    REQUIRE(cpu.x(19) == 0);
    REQUIRE(cpu.x(24) == VK_SUCCESS);
    REQUIRE(cpu.sp() == sp);
    if (sample >= 0)
      std::printf("VKPOOL %s %d %u %zu %u %.3f %.3f\n", name, sample, buffers, calls.size(), count,
                  elapsed.count() / count, cpu_ns);
  }
}

// Populate scissor, compute, texture and tracked-layout state outside the
// timed region. Keep a second pool's layout note live across every reset.
void replay_live_pool(test::VulkanDevice &gpu, VkCommandPool pool,
                      std::span<const VkCommandBuffer> buffers, VkImage eye) {
  const auto host = platform::profile_current_thread();
  auto &thread = GuestThread::adopt_current();
  const auto reset = vulkan::device_proc(gpu.device, "vkResetCommandPool");
  const auto begin = vulkan::device_proc(gpu.device, "vkBeginCommandBuffer");
  const auto scissor = vulkan::device_proc(gpu.device, "vkCmdSetScissor");
  const auto push = vulkan::device_proc(gpu.device, "vkCmdPushConstants");
  const auto end = vulkan::device_proc(gpu.device, "vkEndCommandBuffer");
  auto invoke = [&](GuestAddr entry, auto... args) {
    std::array<std::uint64_t, sizeof...(args)> words{test::vk_word(args)...};
    return thread.call(entry, {words, {}}).x0;
  };
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
  VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
  VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  li.pushConstantRangeCount = 1;
  li.pPushConstantRanges = &range;
  VkPipelineLayout layout{};
  REQUIRE(vk_call("vkCreatePipelineLayout", gpu.device, &li, nullptr, &layout) == VK_SUCCESS);
  const bool graphics = (vulkan::command_queue_flags(gpu.command) & VK_QUEUE_GRAPHICS_BIT) != 0;
  const VkRect2D area{{0, 0}, {8, 8}};
  const VkImageSubresourceRange sub{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vulkan::note_layout(gpu.command, eye, sub, VK_IMAGE_LAYOUT_GENERAL);
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = std::uint32_t(buffers.size());
  submit.pCommandBuffers = buffers.data();
  for (int sample = -1; sample < 8; ++sample) {
    for (auto command : buffers) {
      REQUIRE(invoke(begin, command, &bi) == VK_SUCCESS);
      if (graphics) invoke(scissor, command, 0u, 1u, &area);
      invoke(push, command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 4u, &sample);
      vulkan::note_layout(command, eye, sub, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      REQUIRE(invoke(end, command) == VK_SUCCESS);
    }
    std::uint64_t first{}, last{};
    const bool timed = platform::profile_cpu_time(host, first);
    const auto start = std::chrono::steady_clock::now();
    const auto result = invoke(reset, gpu.device, pool, 0u);
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    const double cpu_ns = timed && platform::profile_cpu_time(host, last) && last >= first ?
        double(last - first) : -1.0;
    REQUIRE(result == VK_SUCCESS);
    // Inspect only Venture's submission records. No reset buffer reaches the GPU.
    vulkan::submitted_layouts(1, &submit);
    REQUIRE(vulkan::tracked_layouts(eye).at(0) == VK_IMAGE_LAYOUT_UNDEFINED);
    if (sample >= 0)
      std::printf("VKPOOL populated %d %zu 1 1 %.3f %.3f\n", sample, buffers.size(), elapsed.count(), cpu_ns);
  }
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &gpu.command;
  vulkan::submitted_layouts(1, &submit);
  REQUIRE(vulkan::tracked_layouts(eye).at(0) == VK_IMAGE_LAYOUT_GENERAL);
  vk_call("vkDestroyPipelineLayout", gpu.device, layout, nullptr);
}

TEST_CASE("Vulkan command lifetime replay" * doctest::skip()) {
  test::VulkanDevice gpu;
  auto call = [&](const char *name, auto... args) {
    static_assert(sizeof...(args) <= 4);
    const auto entry = vulkan::device_proc(gpu.device, name);
    REQUIRE(entry);
    return LifecycleCall{{test::vk_word(args)...}, entry};
  };
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  const auto begin = call("vkBeginCommandBuffer", gpu.command, &bi);
  const auto end = call("vkEndCommandBuffer", gpu.command);
  const auto reset = call("vkResetCommandBuffer", gpu.command, 0u);
  replay_lifecycle("record", 1, {begin, end}, 1024);
  replay_lifecycle("rerecord", 1, {reset, begin, end}, 1024);
  replay_lifecycle("reset", 1, {reset}, 1024);
  const auto submit = call("vkQueueSubmit", gpu.queue, 0u, nullptr, nullptr);
  const auto idle = call("vkQueueWaitIdle", gpu.queue);
  replay_lifecycle("submit", 0, {submit}, 512);
  replay_lifecycle("idle", 0, {idle}, 512);

  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = gpu.family;
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VkCommandPool pool{};
  const auto create = call("vkCreateCommandPool", gpu.device, &pi, nullptr, &pool);
  auto destroy = call("vkDestroyCommandPool", gpu.device, &pool, nullptr);
  destroy.result = false;
  destroy.load_pool = true;
  replay_lifecycle("pools", 0, {create, destroy}, 512);
  REQUIRE(vk_call("vkCreateCommandPool", gpu.device, &pi, nullptr, &pool) == VK_SUCCESS);
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  std::array<VkCommandBuffer, 256> buffers{};
  for (unsigned count : {1u, 16u}) {
    ai.commandBufferCount = count;
    const auto alloc = call("vkAllocateCommandBuffers", gpu.device, &ai, buffers.data());
    auto free = call("vkFreeCommandBuffers", gpu.device, pool, count, buffers.data());
    free.result = false;
    replay_lifecycle(count == 1 ? "alloc1" : "alloc16", count, {alloc, free}, 512);
  }
  const auto reset_pool = call("vkResetCommandPool", gpu.device, pool, 0u);
  replay_lifecycle("empty", 0, {reset_pool}, 1024);
  unsigned allocated = 0;
  for (unsigned count : {1u, 32u, 256u}) {
    ai.commandBufferCount = count - allocated;
    REQUIRE(vk_call("vkAllocateCommandBuffers", gpu.device, &ai, buffers.data() + allocated) == VK_SUCCESS);
    allocated = count;
    const auto name = count == 1 ? "pool1" : count == 32 ? "pool32" : "pool256";
    replay_lifecycle(name, count, {reset_pool}, 512);
  }
  test::VulkanImage eye(gpu, VK_FORMAT_R8G8B8A8_UNORM, 8, 8);
  vulkan::track_layouts(eye.image, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  replay_lifecycle("tracked", allocated, {reset_pool}, 512);
  replay_live_pool(gpu, pool, buffers, eye.image);
  vulkan::untrack_layouts(eye.image);
  vk_call("vkDestroyCommandPool", gpu.device, pool, nullptr);
}

// Switch interception layers after all three lookup paths have been warmed.
// These tests run in their own process and restore the loader after device teardown.
struct PoolProbe {
  static inline PoolProbe* active{};
  PFN_vkGetInstanceProcAddr original = gfx::gpu_device().get_instance_proc_addr;
  PFN_vkGetPhysicalDeviceQueueFamilyProperties families{};
  PFN_vkGetDeviceProcAddr device_proc{};
  PFN_vkQueueSubmit submit{};
  PFN_vkResetCommandBuffer reset_command{};
  PFN_vkResetCommandPool reset_pool{};
  unsigned queries{}, submissions{}, command_resets{}, pool_resets{};
  bool fail = false;

  static void VKAPI_CALL query(VkPhysicalDevice physical, std::uint32_t* count, VkQueueFamilyProperties* out) {
    ++active->queries;
    active->families(physical, count, out);
  }
  static VkResult VKAPI_CALL submit_queue(VkQueue queue, std::uint32_t count, const VkSubmitInfo* info, VkFence fence) {
    ++active->submissions;
    return active->submit(queue, count, info, fence);
  }
  static VkResult VKAPI_CALL reset_one(VkCommandBuffer command, VkCommandBufferResetFlags flags) {
    ++active->command_resets;
    return active->reset_command(command, flags);
  }
  static VkResult VKAPI_CALL reset_many(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
    ++active->pool_resets;
    if (active->fail) return VK_ERROR_OUT_OF_HOST_MEMORY;
    return active->reset_pool(device, pool, flags);
  }
  static PFN_vkVoidFunction VKAPI_CALL intercept(VkDevice device, const char* name) {
    auto proc = active->device_proc(device, name);
    if (std::strcmp(name, "vkQueueSubmit") == 0) {
      active->submit = reinterpret_cast<PFN_vkQueueSubmit>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(submit_queue);
    }
    if (std::strcmp(name, "vkResetCommandBuffer") == 0) {
      active->reset_command = reinterpret_cast<PFN_vkResetCommandBuffer>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(reset_one);
    }
    if (std::strcmp(name, "vkResetCommandPool") == 0) {
      active->reset_pool = reinterpret_cast<PFN_vkResetCommandPool>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(reset_many);
    }
    return proc;
  }
  static PFN_vkVoidFunction VKAPI_CALL first(VkInstance instance, const char* name) {
    auto proc = active->original(instance, name);
    if (std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties") == 0) {
      active->families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(query);
    }
    return proc;
  }
  static PFN_vkVoidFunction VKAPI_CALL second(VkInstance instance, const char* name) {
    auto proc = first(instance, name);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
      active->device_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(intercept);
    }
    return proc;
  }
  PoolProbe() {
    active = this;
    gfx::gpu_device().get_instance_proc_addr = first;
  }
  ~PoolProbe() {
    gfx::gpu_device().get_instance_proc_addr = original;
    active = nullptr;
  }
};

TEST_CASE("Vulkan command pool loader and reset failure" * doctest::skip()) {
  PoolProbe probe;
  test::VulkanDevice gpu;
  test::VulkanImage eye(gpu, VK_FORMAT_R8G8B8A8_UNORM, 8, 8);
  auto create_and_destroy = [&] {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = gpu.family;
    VkCommandPool pool{};
    REQUIRE(vk_call("vkCreateCommandPool", gpu.device, &pi, nullptr, &pool) == VK_SUCCESS);
    vk_call("vkDestroyCommandPool", gpu.device, pool, nullptr);
  };
  auto reset_pool = [&] {
    return std::int32_t(vk_call("vkResetCommandPool", gpu.device, gpu.pool, 0u));
  };
  auto submit_and_reset = [&] {
    REQUIRE(vk_call("vkQueueSubmit", gpu.queue, 0u, nullptr, nullptr) == VK_SUCCESS);
    REQUIRE(vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  };

  const auto* ref = environment::getenv("VENTURE_VULKAN_FORWARDING_REFERENCE");
  const auto before = probe.queries;
  create_and_destroy();
  CHECK(probe.queries == before + (ref && std::strcmp(ref, "1") == 0 ? 2u : 0u));
  submit_and_reset();
  REQUIRE(reset_pool() == VK_SUCCESS);

  gfx::gpu_device().get_instance_proc_addr = PoolProbe::second;
  submit_and_reset();
  CHECK(probe.submissions == 1);
  CHECK(probe.command_resets == 1);
  const auto changed = probe.queries;
  create_and_destroy();
  CHECK(probe.queries == changed + 2);

  const VkImageSubresourceRange sub{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &gpu.command;
  vulkan::track_layouts(eye.image, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  vulkan::note_layout(gpu.command, eye.image, sub, VK_IMAGE_LAYOUT_GENERAL);
  probe.fail = true;
  REQUIRE(reset_pool() == VK_ERROR_OUT_OF_HOST_MEMORY);
  vulkan::submitted_layouts(1, &submit);
  CHECK(vulkan::tracked_layouts(eye.image).at(0) == VK_IMAGE_LAYOUT_GENERAL);
  vulkan::note_layout(gpu.command, eye.image, sub, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  probe.fail = false;
  REQUIRE(reset_pool() == VK_SUCCESS);
  vulkan::submitted_layouts(1, &submit);
  CHECK(vulkan::tracked_layouts(eye.image).at(0) == VK_IMAGE_LAYOUT_GENERAL);
  vulkan::untrack_layouts(eye.image);

  gfx::gpu_device().get_instance_proc_addr = PoolProbe::first;
  submit_and_reset();
  REQUIRE(reset_pool() == VK_SUCCESS);
  CHECK(probe.submissions == 1);
  CHECK(probe.command_resets == 1);
  CHECK(probe.pool_resets == 2);
}
}  // namespace
