#include "core/api_result_trace.h"
#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif
#include "android/native_window.h"
#include "common/json.h"
#include "hle/vulkan/timing.h"
#include "hle/vulkan/bound_commands.h"

#include "core/address_space.h"
#include "core/hle_runtime.h"
#include "platform/memory.h"
#include "gfx/gpu_device.h"
#include "hle/vulkan/callbacks.h"
#include "hle/vulkan/internal.h"
#include "vulkan_callbacks_test_support.h"
#include "vulkan_test_support.h"

namespace {
// The host floating-point controls and sticky flags: MXCSR on x64, FPCR and
// FPSR on AArch64.
#if defined(__x86_64__) || defined(_M_X64)
unsigned host_fp_control() { return _mm_getcsr(); }
void set_host_fp_control(unsigned value) { _mm_setcsr(value); }
void raise_host_fp_flags() { _mm_setcsr(_mm_getcsr() | 0x21); }  // invalid, inexact
// Round down, no FTZ/DAZ, no flags; the compared bits are the controls.
unsigned host_round_down(unsigned host) { return (host & ~0xe07fu) | 0x2000u; }
constexpr unsigned kHostFpControlMask = 0xffc0u;
#elif defined(__aarch64__)
unsigned host_fp_control() { std::uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return unsigned(v); }
void set_host_fp_control(unsigned value) {
  __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, xzr" : : "r"(std::uint64_t(value)));
}
void raise_host_fp_flags() {
  std::uint64_t v;
  __asm__ volatile("mrs %0, fpsr" : "=r"(v));
  __asm__ volatile("msr fpsr, %0" : : "r"(v | 0x11));  // invalid, inexact
}
// RMode toward minus infinity, no FZ/FZ16.
unsigned host_round_down(unsigned host) { return (host & ~((3u << 22) | (1u << 24) | (1u << 19))) | (2u << 22); }
constexpr unsigned kHostFpControlMask = ~0u;
#endif

struct Resolver {
  PFN_vkGetInstanceProcAddr original;
  // The texture worker and the test can request device procedures concurrently.
  std::atomic<PFN_vkGetDeviceProcAddr> gdpa{};
  PFN_vkCmdSetDeviceMask mask{};
  PFN_vkCmdPipelineBarrier barrier{};
  PFN_vkCmdSetViewport viewport{};
  PFN_vkGetPipelineCacheData cache_data{};
  PFN_vkFreeCommandBuffers free_commands{};
  PFN_vkDestroyCommandPool destroy_pool{};
  VkCommandBuffer retiring{};
  unsigned retirements{};
  std::size_t expected_records{};
  const VkMemoryBarrier* expected{};
  const VkAllocationCallbacks* allocator{};
  unsigned calls{}, fence_calls{}, borrowed{}, cache_calls{}, query_calls{}, viewport_mxcsr{};
  bool probe_fp = false, throw_fence = false, count_mask_only = false, count_barriers_only = false;
  VkResult fence_result = VK_NOT_READY;
  void check_retired() {
    // An allocation on a different pool can get the same handle as soon
    // as the host frees it, before Venture's outer call returns.
    CHECK_THROWS_AS(venture::vulkan::command_device(retiring), std::runtime_error);
    CHECK_THROWS_AS(venture::vulkan::command_pool(retiring), std::runtime_error);
    CHECK(venture::vulkan::bound_command_count() == expected_records);
    ++retirements;
  }
  static void VKAPI_CALL free_buffers(VkDevice device, VkCommandPool pool, std::uint32_t count,
                                     const VkCommandBuffer* buffers) {
    auto& self = *active;
    self.check_retired();
    self.free_commands(device, pool, count, buffers);
  }
  static void VKAPI_CALL destroy_commands(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks* alloc) {
    auto& self = *active;
    self.check_retired();
    self.destroy_pool(device, pool, alloc);
  }
  static void VKAPI_CALL set_viewport(VkCommandBuffer command, std::uint32_t first,
      std::uint32_t count, const VkViewport* views) {
    auto& self = *active;
    if (self.probe_fp) {
      self.viewport_mxcsr = host_fp_control();
    }
    self.viewport(command, first, count, views);
    if (self.probe_fp)
      raise_host_fp_flags(); // Driver invalid/inexact must not leak to guest FPSR.
  }
  static VkResult VKAPI_CALL pipeline_cache_data(VkDevice device, VkPipelineCache cache,
      std::size_t* size, void* data) {
    auto& self = *active;
    ++self.cache_calls;
    if (self.allocator) {
      auto* a = self.allocator;
      auto* memory = a->pfnAllocation(a->pUserData, 64, 16, VK_SYSTEM_ALLOCATION_SCOPE_CACHE);
      REQUIRE(memory);
      a->pfnFree(a->pUserData, memory);
    }
    return self.cache_data(device, cache, size, data);
  }
  static inline Resolver* active{};
  static void VKAPI_CALL set_mask(VkCommandBuffer command, std::uint32_t value) {
    auto& self = *active;
    ++self.calls;
    if (self.count_mask_only) return;
    // Force the same nested guest allocation that a recording driver is
    // permitted to make when this pool owns guest allocation callbacks.
    if (self.allocator) {
      auto* a = self.allocator;
      auto* memory = a->pfnAllocation(a->pUserData, 64, 16, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      REQUIRE(memory);
      a->pfnFree(a->pUserData, memory);
    }
    self.mask(command, value);
  }
  static void VKAPI_CALL pipeline_barrier(VkCommandBuffer command, VkPipelineStageFlags src,
      VkPipelineStageFlags dst, VkDependencyFlags flags, std::uint32_t memories, const VkMemoryBarrier* memory,
      std::uint32_t buffers, const VkBufferMemoryBarrier* buffer,
      std::uint32_t images, const VkImageMemoryBarrier* image) {
    auto& self = *active;
    if (memory == self.expected) ++self.borrowed;
    if (self.count_barriers_only) return;
    self.barrier(command, src, dst, flags, memories, memory, buffers, buffer, images, image);
  }
  static VkResult VKAPI_CALL fence_status(VkDevice, VkFence) {
    ++active->fence_calls;
    if (active->throw_fence) throw std::bad_alloc();
    if (active->allocator) {
      auto* a = active->allocator;
      auto* memory = a->pfnAllocation(a->pUserData, 64, 16, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      REQUIRE(memory);
      a->pfnFree(a->pUserData, memory);
    }
    return active->fence_result;
  }
  static VkResult VKAPI_CALL query_results(VkDevice, VkQueryPool, std::uint32_t,
      std::uint32_t, std::size_t, void*, VkDeviceSize, VkQueryResultFlags) {
    ++active->query_calls;
    return VK_SUCCESS;
  }
  static PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
    auto& self = *active;
    auto function = self.gdpa.load()(device, name);
    if (self.retiring && std::strcmp(name, "vkFreeCommandBuffers") == 0) {
      self.free_commands = reinterpret_cast<PFN_vkFreeCommandBuffers>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(free_buffers);
    }
    if (self.retiring && std::strcmp(name, "vkDestroyCommandPool") == 0) {
      self.destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(destroy_commands);
    }
    if (std::strcmp(name, "vkCmdSetDeviceMask") == 0) {
      self.mask = reinterpret_cast<PFN_vkCmdSetDeviceMask>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(set_mask);
    }
    if (std::strcmp(name, "vkCmdPipelineBarrier") == 0) {
      self.barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(pipeline_barrier);
    }
    if (std::strcmp(name, "vkGetFenceStatus") == 0)
      return reinterpret_cast<PFN_vkVoidFunction>(fence_status);
    if (std::strcmp(name, "vkGetQueryPoolResults") == 0)
      return reinterpret_cast<PFN_vkVoidFunction>(query_results);
    if (std::strcmp(name, "vkCmdSetViewport") == 0) {
      self.viewport = reinterpret_cast<PFN_vkCmdSetViewport>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(set_viewport);
    }
    if (std::strcmp(name, "vkGetPipelineCacheData") == 0) {
      self.cache_data = reinterpret_cast<PFN_vkGetPipelineCacheData>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(pipeline_cache_data);
    }
    return function;
  }
  static PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance instance, const char* name) {
    auto& self = *active;
    auto function = self.original(instance, name);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
      self.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(function);
      return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
    }
    return function;
  }
  Resolver() : original(venture::gfx::gpu_device().get_instance_proc_addr) {
    active = this;
    venture::gfx::gpu_device().get_instance_proc_addr = instance_proc;
  }
  ~Resolver() {
    venture::gfx::gpu_device().get_instance_proc_addr = original;
    active = nullptr;
  }
};
}

TEST_CASE("Vulkan fixed-name device commands respect loader changes and dispatch invalidation") {
  using namespace venture;
  test::VulkanDevice guest, other;
  // Finish asynchronous procedure lookups before swapping the global loader.
  REQUIRE(vulkan::wait_texture_pipeline(guest.device));
  REQUIRE(vulkan::wait_texture_pipeline(other.device));
  const auto resolve = [](VkDevice device) {
    return vulkan::FixedDeviceProcedure::get<"vkCmdPipelineBarrier">(device);
  };
  const auto native = resolve(guest.device);
  REQUIRE(native);
  {
    Resolver resolver;
    const auto intercepted = reinterpret_cast<PFN_vkVoidFunction>(Resolver::pipeline_barrier);
    CHECK(resolve(guest.device) == intercepted);
    REQUIRE(resolver.barrier);
    resolver.barrier = nullptr;
    CHECK(resolve(guest.device) == intercepted);
    CHECK_FALSE(resolver.barrier);
    CHECK(resolve(other.device) == intercepted);
    CHECK(resolver.barrier);
    resolver.barrier = nullptr;
    vulkan::invalidate_layer_procedures();
    CHECK(resolve(guest.device) == intercepted);
    CHECK(resolver.barrier);
  }
  CHECK(resolve(guest.device) == native);
}

TEST_CASE("Vulkan skips the in-JIT lookup for run-loop-only commands") {
  using namespace venture;
  test::VulkanDevice gpu;
  const auto begin = vulkan::device_proc(gpu.device, "vkBeginCommandBuffer");
  const auto idle = vulkan::device_proc(gpu.device, "vkQueueWaitIdle");
  REQUIRE(begin);
  REQUIRE(idle);
  REQUIRE(test::vulkan_thunk_info(begin).try_handler);
  REQUIRE_FALSE(test::vulkan_thunk_info(idle).try_handler);
  gpu.begin();
  PFN_vkVoidFunction audit{};
  const bool begin_cached = vulkan::try_cached_layer_proc<vulkan::Layer::dispatch, "vkBeginCommandBuffer",
                                                         vulkan::jit_dispatch_proc>(audit);
  CHECK(begin_cached);
  REQUIRE(test::vk_call("vkEndCommandBuffer", gpu.command) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkQueueWaitIdle", gpu.queue) == VK_SUCCESS);
  const bool idle_cached = vulkan::try_cached_layer_proc<vulkan::Layer::dispatch, "vkQueueWaitIdle",
                                                        vulkan::jit_dispatch_proc>(audit);
  CHECK_FALSE(idle_cached);
}

TEST_CASE("Vulkan descriptor records follow live command buffers across pool turnover") {
  using namespace venture;
  const auto before = vulkan::bound_command_count();
  const auto tracked = vulkan::bound_sets_proc("vkBeginCommandBuffer") ? 1u : 0u;
  {
    test::VulkanDevice gpu;
    gpu.begin();
    REQUIRE(test::vk_call("vkEndCommandBuffer", gpu.command) == VK_SUCCESS);
    const auto retained = before + tracked;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = gpu.family;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 8;
    std::array<VkCommandPool, 4> pools{};
    std::array<std::array<VkCommandBuffer, 8>, 4> groups{};
    // Allocate first so all handles are distinct, even on a driver which
    // recycles the most recently released handle on every allocation.
    for (unsigned i = 0; i < pools.size(); ++i) {
      REQUIRE(test::vk_call("vkCreateCommandPool", gpu.device, &pi, nullptr, &pools[i]) == VK_SUCCESS);
      ai.commandPool = pools[i];
      REQUIRE(test::vk_call("vkAllocateCommandBuffers", gpu.device, &ai, groups[i].data()) == VK_SUCCESS);
    }
    CHECK(vulkan::bound_command_count() == retained);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    for (unsigned i = 0; i < pools.size(); ++i) {
      for (auto command : groups[i]) {
        REQUIRE(test::vk_call("vkBeginCommandBuffer", command, &bi) == VK_SUCCESS);
        REQUIRE(test::vk_call("vkEndCommandBuffer", command) == VK_SUCCESS);
      }
      CHECK(vulkan::bound_command_count() == retained + 8 * tracked);
      test::vk_call("vkFreeCommandBuffers", gpu.device, pools[i], 4u, groups[i].data());
      CHECK(vulkan::bound_command_count() == retained + 4 * tracked);
      test::vk_call("vkDestroyCommandPool", gpu.device, pools[i], nullptr);
      CHECK(vulkan::bound_command_count() == retained);
    }
  }
  CHECK(vulkan::bound_command_count() == before);
}

TEST_CASE("Vulkan retires command ownership before the host can reuse a handle") {
  using namespace venture;
  test::VulkanDevice gpu;
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = gpu.family;
  VkCommandPool pool{};
  REQUIRE(test::vk_call("vkCreateCommandPool", gpu.device, &pi, nullptr, &pool) == VK_SUCCESS);
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.commandBufferCount = 2;
  VkCommandBuffer commands[2]{};
  REQUIRE(test::vk_call("vkAllocateCommandBuffers", gpu.device, &ai, commands) == VK_SUCCESS);
  const auto before = vulkan::bound_command_count();
  const auto per_buffer = vulkan::bound_sets_proc("vkBeginCommandBuffer") ? 1u : 0u;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  for (auto command : commands) {
    REQUIRE(test::vk_call("vkBeginCommandBuffer", command, &bi) == VK_SUCCESS);
    REQUIRE(test::vk_call("vkEndCommandBuffer", command) == VK_SUCCESS);
  }
  CHECK(vulkan::bound_command_count() == before + 2 * per_buffer);
  // The resolver lives for only part of the device lifetime. Its callbacks
  // must not be installed or removed while the texture worker is resolving.
  REQUIRE(vulkan::wait_texture_pipeline(gpu.device));
  Resolver resolver;
  resolver.expected_records = before + per_buffer;
  resolver.retiring = commands[0];
  REQUIRE(vulkan::command_device(commands[0]) == gpu.device);
  test::vk_call("vkFreeCommandBuffers", gpu.device, pool, 1u, commands);
  CHECK(resolver.retirements == 1);
  resolver.expected_records = before;
  resolver.retiring = commands[1];
  REQUIRE(vulkan::command_device(commands[1]) == gpu.device);
  CHECK(vulkan::command_pool(commands[1]) == pool);
  test::vk_call("vkDestroyCommandPool", gpu.device, pool, nullptr);
  CHECK(resolver.retirements == 2);
  CHECK(vulkan::command_pool(gpu.command) == gpu.pool);
}

TEST_CASE("Vulkan fast forwarding admits warm scalar commands and declines interrupted or stale calls") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d;
  d.begin();
  const auto thunk = vulkan::device_proc(d.device, "vkCmdSetDeviceMask");
  REQUIRE(thunk);
  const auto& info = test::vulkan_thunk_info(thunk);
  REQUIRE(info.execution == hle::Execution::InJitFp);
  REQUIRE(info.try_handler);
  const auto width = vulkan::device_proc(d.device, "vkCmdSetLineWidth");
  const auto idle = vulkan::device_proc(d.device, "vkQueueWaitIdle");
  REQUIRE(width); REQUIRE(idle);
  CHECK(test::vulkan_thunk_info(width).execution == hle::Execution::InJitFp);
  CHECK(test::vulkan_thunk_info(idle).execution == hle::Execution::RunLoop);
  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command)); cpu.set_x(1, 1);
  hle::CallContext ctx(thread, cpu, info);
  CHECK_FALSE(info.try_handler(ctx)); // cold snapshot: no locking in the SVC callback
  CHECK(resolver.calls == 0);
  test::vk_call("vkCmdSetDeviceMask", d.command, 1u);
  CHECK(info.try_handler(ctx));
  CHECK(resolver.calls == 2);
  thread.interrupted.store(true);
  const auto declined = info.try_handler(ctx);
  thread.interrupted.store(false);
  CHECK_FALSE(declined);
  CHECK(cpu.x(0) == h2g(d.command));
  CHECK(resolver.calls == 2);
  vulkan::invalidate_layer_procedures();
  CHECK_FALSE(info.try_handler(ctx));
  test::vk_call("vkCmdSetDeviceMask", d.command, 1u);
  CHECK(info.try_handler(ctx));
  CHECK(resolver.calls == 4);
  REQUIRE(test::vk_call("vkEndCommandBuffer", d.command) == VK_SUCCESS);
}

TEST_CASE("Vulkan command pool changes preserve layer lookups and retire command ownership") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d;
  const auto thunk = vulkan::device_proc(d.device, "vkCmdSetDeviceMask");
  REQUIRE(thunk);
  const auto& info = test::vulkan_thunk_info(thunk);
  REQUIRE(info.try_handler);
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command));
  cpu.set_x(1, 1);
  hle::CallContext ctx(GuestThread::adopt_current(), cpu, info);
  d.begin();
  test::vk_call("vkCmdSetDeviceMask", d.command, 1u);
  REQUIRE(info.try_handler(ctx));
  const auto before = vulkan::forwarding_sample();
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = d.family;
  VkCommandPool pool{};
  REQUIRE(test::vk_call("vkCreateCommandPool", d.device, &pi, nullptr, &pool) == VK_SUCCESS);
  CHECK(info.try_handler(ctx));
  REQUIRE(test::vk_call("vkEndCommandBuffer", d.command) == VK_SUCCESS);

  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.commandBufferCount = 1;
  VkCommandBuffer other{};
  REQUIRE(test::vk_call("vkAllocateCommandBuffers", d.device, &ai, &other) == VK_SUCCESS);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  REQUIRE(test::vk_call("vkBeginCommandBuffer", other, &bi) == VK_SUCCESS);
  cpu.set_x(0, h2g(other));
  test::vk_call("vkCmdSetDeviceMask", other, 1u);
  REQUIRE(info.try_handler(ctx));
  REQUIRE(test::vk_call("vkEndCommandBuffer", other) == VK_SUCCESS);
  REQUIRE(vulkan::command_device(other) == d.device);

  bool freed = false;
  SUBCASE("explicit free") {
    test::vk_call("vkFreeCommandBuffers", d.device, pool, 1u, &other);
    freed = true;
  }
  SUBCASE("pool destruction") { test::vk_call("vkDestroyCommandPool", d.device, pool, nullptr); }
  // A stale admission must not call the driver even if the handle would be
  // reused by another pool. Count an erroneous call without passing it on.
  resolver.count_mask_only = true;
  const auto calls = resolver.calls;
  CHECK_FALSE(info.try_handler(ctx));
  CHECK(resolver.calls == calls);
  CHECK_THROWS_AS(vulkan::command_device(other), std::runtime_error);
  if (freed) test::vk_call("vkDestroyCommandPool", d.device, pool, nullptr);
  const auto after = vulkan::forwarding_sample();
  CHECK(after.layer_generation == before.layer_generation);
  for (unsigned i = 0; i < after.lifetime_events.size(); ++i)
    CHECK(after.lifetime_events[i] - before.lifetime_events[i] == (i == 1 ? unsigned(freed) : 1u));
}

TEST_CASE("Vulkan borrowed barriers admit whole batches and preserve submitted image layouts") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d(true);
  test::VulkanImage image(d, VK_FORMAT_R8G8B8A8_UNORM, 8, 8, 2, 2);
  test::VulkanBuffer buffer(d, 64);
  vulkan::track_layouts(image.image, 2, 2, VK_IMAGE_LAYOUT_UNDEFINED);
  struct Untrack {
    VkImage image;
    ~Untrack() { vulkan::untrack_layouts(image); }
  } untrack{image.image};
  d.begin();
  auto& thread = GuestThread::adopt_current();
  const auto legacy = vulkan::device_proc(d.device, "vkCmdPipelineBarrier");
  REQUIRE(legacy);
  const auto& info = test::vulkan_thunk_info(legacy);
  REQUIRE(info.try_handler);
  VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  resolver.expected = &memory;
  test::vk_call("vkCmdPipelineBarrier", d.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0u, 1u, &memory, 0u, nullptr, 0u, nullptr);
  REQUIRE(resolver.borrowed == 1);
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command));
  cpu.set_x(1, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
  cpu.set_x(2, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  cpu.set_x(4, 1);
  cpu.set_x(5, h2g(&memory));
  std::uint64_t stack[2]{};
  cpu.use_stack(stack);
  hle::CallContext ctx(thread, cpu, info);
  REQUIRE(info.try_handler(ctx));
  CHECK(resolver.borrowed == 2);
  VkBufferMemoryBarrier buf{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  buf.buffer = buffer.buffer;
  buf.size = VK_WHOLE_SIZE;
  buf.srcQueueFamilyIndex = buf.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  cpu.set_x(6, 1);
  cpu.set_x(7, h2g(&buf));
  VkImageMemoryBarrier first{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  first.image = image.image;
  first.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 2, 0, 1};
  first.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  first.srcQueueFamilyIndex = first.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  std::array batch{first, first};
  batch[1].subresourceRange.baseArrayLayer = 1;
  stack[0] = batch.size();
  stack[1] = h2g(batch.data());
  REQUIRE(info.try_handler(ctx));
  CHECK(resolver.borrowed == 3);

  // A rejected second barrier must not record a layout note for the first.
  // Block invalid examples at the resolver too, even if admission regresses.
  resolver.count_barriers_only = true;
  batch[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  batch[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  batch[1].image = VK_NULL_HANDLE;
  CHECK_FALSE(info.try_handler(ctx));
  batch[1].image = image.image;
  batch[1].srcQueueFamilyIndex = d.family;
  CHECK_FALSE(info.try_handler(ctx));
  batch[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  batch[1].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  CHECK_FALSE(info.try_handler(ctx));
  batch[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  batch[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  CHECK_FALSE(info.try_handler(ctx));
  batch[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  VkBaseInStructure unknown{VK_STRUCTURE_TYPE_MAX_ENUM, nullptr};
  batch[1].pNext = &unknown;
  CHECK_FALSE(info.try_handler(ctx));
  batch[1].pNext = nullptr;
  memory.srcAccessMask = VK_ACCESS_FRAGMENT_DENSITY_MAP_READ_BIT_EXT;
  CHECK_FALSE(info.try_handler(ctx));
  memory.srcAccessMask = 0;
  stack[1] = 0;
  CHECK_FALSE(info.try_handler(ctx));
  CHECK(resolver.borrowed == 3);
  resolver.count_barriers_only = false;

  // A synchronization2 transition overlaps both earlier layers at mip 1.
  const auto sync = vulkan::device_proc(d.device, "vkCmdPipelineBarrier2");
  REQUIRE(sync);
  const auto& sync_info = test::vulkan_thunk_info(sync);
  REQUIRE(sync_info.try_handler);
  VkMemoryBarrier2 memory2{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  memory2.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
  memory2.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
  VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dep.memoryBarrierCount = 1;
  dep.pMemoryBarriers = &memory2;
  test::vk_call("vkCmdPipelineBarrier2", d.command, &dep);
  cpu.set_x(1, h2g(&dep));
  hle::CallContext ctx2(thread, cpu, sync_info);
  CHECK(sync_info.try_handler(ctx2));
  memory2.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_DENSITY_PROCESS_BIT_EXT;
  CHECK_FALSE(sync_info.try_handler(ctx2));
  memory2.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
  VkImageMemoryBarrier2 transition{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  transition.image = image.image;
  transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 0, 2};
  transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  transition.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  transition.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  dep.imageMemoryBarrierCount = 1;
  dep.pImageMemoryBarriers = &transition;
  dep.pNext = &unknown;
  CHECK_FALSE(sync_info.try_handler(ctx2));
  dep.pNext = nullptr;
  REQUIRE(sync_info.try_handler(ctx2));

  // The copying path skips the unknown node without mutating guest storage.
  transition.subresourceRange.layerCount = 1;
  transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  transition.pNext = &unknown;
  CHECK_FALSE(sync_info.try_handler(ctx2));
  sync_info.handler(ctx2);
  CHECK(transition.pNext == &unknown);
  CHECK(vulkan::tracked_layouts(image.image) == std::vector<VkImageLayout>(4, VK_IMAGE_LAYOUT_UNDEFINED));
  d.submit();
  CHECK(vulkan::tracked_layouts(image.image) == std::vector<VkImageLayout>{
      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
}

TEST_CASE("Vulkan barrier admission declines malformed and partially readable batches") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d(true);
  d.begin();
  const auto legacy = vulkan::device_proc(d.device, "vkCmdPipelineBarrier");
  const auto sync = vulkan::device_proc(d.device, "vkCmdPipelineBarrier2");
  REQUIRE(legacy);
  REQUIRE(sync);
  const auto& info = test::vulkan_thunk_info(legacy);
  const auto& sync_info = test::vulkan_thunk_info(sync);
  REQUIRE(info.try_handler);
  REQUIRE(sync_info.try_handler);
  test::vk_call("vkCmdPipelineBarrier", d.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0u, 0u, nullptr, 0u, nullptr, 0u, nullptr);
  VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  test::vk_call("vkCmdPipelineBarrier2", d.command, &dep);

  constexpr GuestAddr size = 65536;
  const auto base = platform::reserve(0, 2 * size, false);
  REQUIRE(base);
  struct Release {
    GuestAddr base;
    ~Release() { platform::release(base, 2 * size); }
  } release{base};
  REQUIRE(platform::commit(base, size, kProtRead | kProtWrite));
  const auto guard = base + size;  // second half remains inaccessible
  const auto prefix = guard - sizeof(VkBaseInStructure);
  auto header = [&](VkStructureType type) {
    const VkBaseInStructure node{type, nullptr};
    std::memcpy(g2h(prefix), &node, sizeof(node));
  };

  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command));
  cpu.set_x(1, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
  cpu.set_x(2, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  hle::CallContext ctx(thread, cpu, info);
  resolver.count_barriers_only = true;
  cpu.set_sp(guard - 8);
  CHECK_FALSE(info.try_handler(ctx));
  std::uint64_t stack[]{0, guard};
  cpu.use_stack(stack);
  // Zero counts ignore pointers, including an inaccessible address.
  REQUIRE(info.try_handler(ctx));
  stack[0] = 1;
  CHECK_FALSE(info.try_handler(ctx));
  stack[1] = prefix;
  header(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
  CHECK_FALSE(info.try_handler(ctx));
  stack[0] = 0;
  cpu.set_x(4, 1);
  cpu.set_x(5, prefix);
  header(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
  CHECK_FALSE(info.try_handler(ctx));
  cpu.set_x(4, 0xffffffffu);
  CHECK_FALSE(info.try_handler(ctx));
  cpu.set_x(4, 1);
  VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  const auto split = base + kGuestPageSize - sizeof(VkBaseInStructure);
  std::memcpy(g2h(split), &memory, sizeof(memory));
  cpu.set_x(5, split);
  REQUIRE(info.try_handler(ctx));  // two readable pages
  memory.sType = VK_STRUCTURE_TYPE_MAX_ENUM;
  cpu.set_x(5, h2g(&memory));
  CHECK_FALSE(info.try_handler(ctx));
  memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  memory.pNext = g2h(guard);
  CHECK_FALSE(info.try_handler(ctx));

  hle::CallContext ctx2(thread, cpu, sync_info);
  cpu.set_x(1, 0);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  cpu.set_x(1, guard);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  header(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  cpu.set_x(1, prefix);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  cpu.set_x(1, h2g(&dep));
  dep.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  CHECK_FALSE(sync_info.try_handler(ctx2));
  dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep.pNext = g2h(guard);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  dep.pNext = nullptr;
  dep.bufferMemoryBarrierCount = 1;
  dep.pBufferMemoryBarriers = g2h<VkBufferMemoryBarrier2>(prefix);
  header(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  dep.bufferMemoryBarrierCount = 0;
  dep.imageMemoryBarrierCount = 1;
  dep.pImageMemoryBarriers = g2h<VkImageMemoryBarrier2>(prefix);
  header(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  CHECK_FALSE(sync_info.try_handler(ctx2));
  REQUIRE(test::vk_call("vkEndCommandBuffer", d.command) == VK_SUCCESS);
}

TEST_CASE("Vulkan borrowed barriers admit the synchronization2 extension spelling") {
  using namespace venture;
  test::VulkanDevice d(true, false, false, false, VK_API_VERSION_1_2);
  d.begin();
  const auto thunk = vulkan::device_proc(d.device, "vkCmdPipelineBarrier2KHR");
  REQUIRE(thunk);
  const auto& info = test::vulkan_thunk_info(thunk);
  REQUIRE(info.try_handler);
  VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  test::vk_call("vkCmdPipelineBarrier2KHR", d.command, &dep);
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command));
  cpu.set_x(1, h2g(&dep));
  hle::CallContext ctx(GuestThread::adopt_current(), cpu, info);
  CHECK(info.try_handler(ctx));
  d.submit();
}

TEST_CASE("Vulkan native pointer-argument forwards isolate host FP state from guest FPCR and FPSR") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d;
  d.begin();
  const auto thunk = vulkan::device_proc(d.device, "vkCmdSetViewport");
  REQUIRE(thunk);
  const auto& info = test::vulkan_thunk_info(thunk);
  REQUIRE(info.execution == hle::Execution::InJitFp);
  VkViewport view{0, 0, 64, 64, 0, 1};
  test::vk_call("vkCmdSetViewport", d.command, 0u, 1u, &view);
  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.command)); cpu.set_x(1, 0); cpu.set_x(2, 1); cpu.set_x(3, h2g(&view));
  hle::CallContext ctx(thread, cpu, info);
  REQUIRE(info.try_handler(ctx)); // Warm admission is available for the real JIT call below.
  const auto saved_fpcr = thread.cpu().fpcr(), saved_fpsr = thread.cpu().fpsr();
  const auto saved_host = host_fp_control();
  struct Restore {
    GuestThread& thread;
    std::uint32_t fpcr, fpsr;
    unsigned host;
    ~Restore() { thread.cpu().set_fpcr(fpcr); thread.cpu().set_fpsr(fpsr); set_host_fp_control(host); }
  } restore{thread, saved_fpcr, saved_fpsr, saved_host};
  // GuestThread::call restores its saved CPU state, which would hide leaked
  // guest flags. Run an actual BLR/SVC stub and inspect FPSR before restoration.
  constexpr std::array code{0xd63f0280u, 0xd4000001u | (kSvcReturnToHost << 5)};
  const auto entry = hle::code_stub(code, "Vulkan native FP-state probe");
  const auto host_mode = host_round_down(saved_host);
  thread.cpu().set_fpcr(0x01400000); // Guest round up and flush to zero.
  thread.cpu().set_fpsr(2);
  resolver.probe_fp = true;
  set_host_fp_control(host_mode);
  thread.cpu().set_x(0, h2g(d.command)); thread.cpu().set_x(1, 0);
  thread.cpu().set_x(2, 1); thread.cpu().set_x(3, h2g(&view));
  thread.cpu().set_x(20, thunk); thread.cpu().set_pc(entry);
  thread.run_until_return(0);
  const auto result_fpcr = thread.cpu().fpcr(), result_fpsr = thread.cpu().fpsr();
  set_host_fp_control(saved_host);
  thread.cpu().set_fpcr(saved_fpcr); thread.cpu().set_fpsr(saved_fpsr);
  resolver.probe_fp = false;
  CHECK((resolver.viewport_mxcsr & kHostFpControlMask) == (host_mode & kHostFpControlMask));
  CHECK(result_fpcr == 0x01400000);
  CHECK(result_fpsr == 2);
  REQUIRE(test::vk_call("vkEndCommandBuffer", d.command) == VK_SUCCESS);
}

TEST_CASE("Vulkan fast forwarding completes non-error statuses in-JIT and defers errors without repeating") {
  using namespace venture;
  Resolver resolver;
  test::VulkanDevice d;
  const auto thunk = vulkan::device_proc(d.device, "vkGetFenceStatus");
  REQUIRE(thunk);
  const auto& info = test::vulkan_thunk_info(thunk);
  REQUIRE(info.try_handler);
  // Warm snapshot via outer boundary; non-error VK_NOT_READY completes directly in-JIT.
  CHECK(test::vk_call("vkGetFenceStatus", d.device, VK_NULL_HANDLE) == static_cast<std::uint64_t>(VK_NOT_READY));
  const auto before_status = resolver.fence_calls;
  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  cpu.set_x(0, h2g(d.device)); cpu.set_x(1, 0);
  hle::CallContext ctx(thread, cpu, info);
  CHECK(info.try_handler(ctx));
  CHECK(cpu.x(0) == VK_NOT_READY);
  CHECK(resolver.fence_calls == before_status + 1);
  // Negative driver errors still defer to outer-boundary reporting without replaying the driver call.
  resolver.fence_result = VK_ERROR_OUT_OF_HOST_MEMORY;
  const auto before = resolver.fence_calls;
  auto* result_ring = api_result_trace::enabled() ? api_result_trace::thread_ring() : nullptr;
  const auto result_start = result_ring ? result_ring->total() : 0;
  cpu.set_x(0, h2g(d.device)); cpu.set_x(1, 0);
  CHECK_FALSE(info.try_handler(ctx));
  CHECK(resolver.fence_calls == before + 1);
  CHECK(cpu.x(0) == h2g(d.device)); // no consumed arguments on decline
  info.handler(ctx);
  CHECK(static_cast<VkResult>(static_cast<std::int32_t>(cpu.x(0))) == VK_ERROR_OUT_OF_HOST_MEMORY);
  CHECK(resolver.fence_calls == before + 1);
  CHECK(static_cast<VkResult>(static_cast<std::int32_t>(thread.call(thunk, {h2g(d.device), 0}))) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
  CHECK(resolver.fence_calls == before + 2);
  if (result_ring) {
    std::vector<api_result_trace::Record> records;
    result_ring->visit([&](const auto& r) {
      if (r.sequence > result_start && r.api == api_result_trace::api_id("vkGetFenceStatus"))
        records.push_back(r);
    });
    REQUIRE(records.size() == 4); // Two fast calls, each followed by result delivery; no native replay.
    for (std::size_t i = 0; i < records.size(); ++i) {
      CHECK(records[i].state == api_result_trace::State::returned);
      CHECK(records[i].result == VK_ERROR_OUT_OF_HOST_MEMORY);
      CHECK(records[i].phase == (i % 2 ? api_result_trace::Phase::vulkan_delivery : api_result_trace::Phase::vulkan_fast));
    }
  }
}

TEST_CASE("Vulkan retained guest allocators force recording and child queries through RunLoop") {
  using namespace venture;
  bool child_cache = false;
  SUBCASE("command pool allocator") {}
  SUBCASE("pipeline cache allocator on an otherwise callback-free device") { child_cache = true; }
  struct Allocation { std::size_t size, alignment; };
  std::mutex mutex;
  std::map<void*, Allocation> allocations;
  std::atomic<unsigned> callback_calls{};
  test::set_vulkan_callback([&](GuestAddr fn, const GuestCallArgs& args) {
    std::lock_guard lock(mutex);
    ++callback_calls;
    const auto& words = args.integers;
    if (fn == 3) {
      auto* memory = g2h(words[1]);
      if (memory) {
        auto it = allocations.find(memory);
        REQUIRE(it != allocations.end());
        ::operator delete(memory, std::align_val_t(it->second.alignment));
        allocations.erase(it);
      }
      return GuestCallResult{};
    }
    const bool realloc = fn == 2;
    const auto size = static_cast<std::size_t>(words[realloc ? 2 : 1]);
    const auto alignment = std::max<std::size_t>(alignof(std::max_align_t), words[realloc ? 3 : 2]);
    auto* memory = ::operator new(std::max<std::size_t>(size, 1), std::align_val_t(alignment));
    allocations[memory] = {size, alignment};
    if (realloc && words[1]) {
      auto* old = g2h(words[1]);
      auto it = allocations.find(old);
      REQUIRE(it != allocations.end());
      std::memcpy(memory, old, std::min(size, it->second.size));
      ::operator delete(old, std::align_val_t(it->second.alignment));
      allocations.erase(it);
    }
    return GuestCallResult{h2g(memory)};
  });
  struct ResetCallback { ~ResetCallback() { test::set_vulkan_callback({}); } } reset_callback;
  {
    Resolver resolver;
    test::VulkanDevice d;
    VkAllocationCallbacks guest{};
    guest.pfnAllocation = reinterpret_cast<PFN_vkAllocationFunction>(test::vulkan_callback_thunk(1, 4));
    guest.pfnReallocation = reinterpret_cast<PFN_vkReallocationFunction>(test::vulkan_callback_thunk(2, 5));
    guest.pfnFree = reinterpret_cast<PFN_vkFreeFunction>(test::vulkan_callback_thunk(3, 2));
    if (child_cache) {
      VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
      VkPipelineCache normal{}, retained{};
      REQUIRE(test::vk_call("vkCreatePipelineCache", d.device, &ci, nullptr, &normal) == VK_SUCCESS);
      std::size_t size = 0;
      const auto thunk = vulkan::device_proc(d.device, "vkGetPipelineCacheData");
      const auto& info = test::vulkan_thunk_info(thunk);
      REQUIRE(info.try_handler);
      test::vk_call("vkGetPipelineCacheData", d.device, normal, &size, nullptr);
      test::FakeCpu cpu;
      cpu.set_x(0, h2g(d.device)); cpu.set_x(1, test::vk_word(normal));
      cpu.set_x(2, h2g(&size)); cpu.set_x(3, 0);
      hle::CallContext ctx(GuestThread::adopt_current(), cpu, info);
      REQUIRE(info.try_handler(ctx)); // A warm, clean device was eligible before child creation.
      REQUIRE(test::vk_call("vkCreatePipelineCache", d.device, &ci, &guest, &retained) == VK_SUCCESS);
      cpu.set_x(0, h2g(d.device));
      CHECK_FALSE(info.try_handler(ctx)); // Reject the previously warm snapshot.
      test::vk_call("vkGetPipelineCacheData", d.device, retained, &size, nullptr);
      cpu.set_x(1, test::vk_word(retained));
      const auto before = resolver.cache_calls;
      CHECK_FALSE(info.try_handler(ctx)); // Refilling must retain the device quarantine.
      CHECK(resolver.cache_calls == before);
      resolver.allocator = vulkan::translate_allocator(&guest);
      const auto callbacks_before = callback_calls.load();
      REQUIRE(GuestThread::adopt_current().call(thunk,
          {h2g(d.device), test::vk_word(retained), h2g(&size), 0}) == VK_SUCCESS);
      CHECK(resolver.cache_calls == before + 1);
      CHECK(callback_calls > callbacks_before); // Real guest callback through the outer boundary.
      resolver.allocator = nullptr;
      test::vk_call("vkDestroyPipelineCache", d.device, retained, &guest);
      test::vk_call("vkGetPipelineCacheData", d.device, normal, &size, nullptr);
      cpu.set_x(0, h2g(d.device)); cpu.set_x(1, test::vk_word(normal));
      CHECK_FALSE(info.try_handler(ctx)); // Destroying the child does not re-enable the device.
      d.begin();
      test::vk_call("vkCmdSetDeviceMask", d.command, 1u);
      const auto& mask_info = test::vulkan_thunk_info(vulkan::device_proc(d.device, "vkCmdSetDeviceMask"));
      cpu.set_x(0, h2g(d.command)); cpu.set_x(1, 1);
      hle::CallContext mask_ctx(GuestThread::adopt_current(), cpu, mask_info);
      CHECK_FALSE(mask_info.try_handler(mask_ctx)); // Quarantine also covers unrelated recording.
      REQUIRE(test::vk_call("vkEndCommandBuffer", d.command) == VK_SUCCESS);
      test::vk_call("vkDestroyPipelineCache", d.device, normal, nullptr);
    } else {
      VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pool_info.queueFamilyIndex = d.family;
      VkCommandPool pool{};
      REQUIRE(test::vk_call("vkCreateCommandPool", d.device, &pool_info, &guest, &pool) == VK_SUCCESS);
      VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      allocation.commandPool = pool; allocation.commandBufferCount = 1;
      VkCommandBuffer command{};
      REQUIRE(test::vk_call("vkAllocateCommandBuffers", d.device, &allocation, &command) == VK_SUCCESS);
      VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      REQUIRE(test::vk_call("vkBeginCommandBuffer", command, &begin) == VK_SUCCESS);
      resolver.allocator = vulkan::translate_allocator(&guest);
      test::vk_call("vkCmdSetDeviceMask", command, 1u); // warm ownership snapshot
      const auto thunk = vulkan::device_proc(d.device, "vkCmdSetDeviceMask");
      REQUIRE(thunk);
      const auto& info = test::vulkan_thunk_info(thunk);
      test::FakeCpu cpu;
      cpu.set_x(0, h2g(command)); cpu.set_x(1, 1);
      hle::CallContext ctx(GuestThread::adopt_current(), cpu, info);
      const auto before = resolver.calls;
      REQUIRE(info.try_handler);
      CHECK_FALSE(info.try_handler(ctx));
      CHECK(resolver.calls == before);
      GuestThread::adopt_current().call(thunk, {h2g(command), 1});
      CHECK(resolver.calls == before + 1);
      CHECK(callback_calls > 0);
      REQUIRE(test::vk_call("vkEndCommandBuffer", command) == VK_SUCCESS);
      resolver.allocator = nullptr;
      test::vk_call("vkDestroyCommandPool", d.device, pool, &guest);
    }
  }
  test::set_vulkan_callback({});
  CHECK(allocations.empty());
}
