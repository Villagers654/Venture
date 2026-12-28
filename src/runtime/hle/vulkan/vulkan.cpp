#include "common/environment.h"
#include "common/injected_modules.h"
#include "core/thread_lifetime.h"
#include "vulkan.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <future>
#include <thread>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "android/native_window.h"
#include "callbacks.h"
#include "chain.h"
#include "texture_companions.h"
#include "common/log.h"
#include "core/linker.h"
#include "core/api_result_trace.h"
#include "core/os_quit.h"
#include "core/process.h"
#include "core/signals.h"
#include "core/stall_watch.h"
#include "core/startup_stack.h"
#include "core/thread.h"
#include "core/thread_runtime.h"
#include "core/wait.h"
#include "platform/memory.h"
#include "gfx/foveation_vulkan.h"
#include "gfx/multiview_resolve.h"
#include "gfx/gpu_device.h"
#include "gfx/pipeline_trace.h"
#include "gfx/pipeline_library.h"
#include "gfx/queue_sync.h"
#include "gfx/shared_image.h"
#include "gfx/vulkan_enumerate.h"
#include "bound_commands.h"
#include "fault_markers.h"
#include "command_pool_reset.h"
#include "internal.h"
#include "timing.h"
#include "external.h"
#include "window_readback.h"
#include "sync_trace.h"
#include "serialized_queues.h"
#include "deferred_queue_submissions.h"
#include "deferred_recording.h"
#include "xr/api.h"
#include "xr/vulkan_extensions.h"
#include "xr/vulkan_layers.h"
#include "xr/display_override.h"
#include "gfx/queue_priority.h"

namespace venture::vulkan {
std::optional<std::pair<std::uint32_t, std::uint32_t>> private_texture_queue(
    std::span<const VkQueueFamilyProperties> families,
    std::span<const VkDeviceQueueCreateInfo> requested) {
  constexpr auto flags = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_SPARSE_BINDING_BIT;
  for (const auto& queue : requested) {
    if (queue.flags || queue.queueFamilyIndex >= families.size()) continue;
    const auto& family = families[queue.queueFamilyIndex];
    std::uint32_t count = 0;
    for (const auto& other : requested)
      if (other.queueFamilyIndex == queue.queueFamilyIndex) count += other.queueCount;
    if ((family.queueFlags & flags) == flags && count < family.queueCount)
      return std::pair{queue.queueFamilyIndex, queue.queueCount};
  }
  for (std::uint32_t family = 0; family < families.size(); ++family) {
    if (!families[family].queueCount || (families[family].queueFlags & flags) != flags)
      continue;
    if (std::ranges::none_of(requested, [=](const auto& queue) {
          return queue.queueFamilyIndex == family;
        }))
      return std::pair{family, 0u};
  }
  return std::nullopt;
}
std::uint32_t android_hardware_version() {
  // The native Vulkan marshaler currently implements the A64 wire ABI only.
  // PackageManager discovery must describe the guest API, not just the host
  // GPU: UE4 probes vkCreateInstance when this feature is advertised.
  if (process_config().isa() == GuestIsa::a32) return 0;
  try {
    auto& gpu = gfx::gpu_device();
    auto properties_fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gpu.get_instance_proc_addr(gpu.instance, "vkGetPhysicalDeviceProperties"));
    VkPhysicalDeviceProperties properties{};
    properties_fn(gpu.physical_device, &properties);
    // The flags describe the guest API, not the device type: a conformant CPU
    // implementation qualifies too (Android emulator images whose Vulkan runs
    // on SwiftShader declare them), so only the feature checks below apply.
    VkPhysicalDeviceFeatures features{};
    guest_texture_features(gpu.physical_device, features);
    if (!features.textureCompressionETC2) {
      if (venture::environment::getenv("VENTURE_TRACE_VULKAN"))
        log::info("vulkan", "Android Vulkan hardware version unavailable: ETC2 feature");
      return 0;
    }
    // Android PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL requires ETC2 at
    // level zero. FEATURE_VULKAN_HARDWARE_VERSION >= 1.1 additionally requires
    // VK_ANDROID_external_memory_android_hardware_buffer, SYNC_FD semaphores
    // and fences, and samplerYcbcrConversion (developer.android.com/reference/
    // android/content/pm/PackageManager#FEATURE_VULKAN_HARDWARE_VERSION).
    // SYNC_FD is always translated; hardware buffers need host external memory.
    // Android's published flags are 1.0.3 and 1.1.0 (frameworks/native/data/
    // etc/android.hardware.vulkan.version-*.xml). UE4 rejects exactly 1.0.0;
    // Unreal Engine 5 requires 1.1.
    constexpr auto android_1_0 = VK_MAKE_API_VERSION(0, 1, 0, 3), android_1_1 = VK_MAKE_API_VERSION(0, 1, 1, 0);
    if (properties.apiVersion >= android_1_1 && hardware_buffers_supported()) return android_1_1;
    return properties.apiVersion >= android_1_0 ? android_1_0 : 0;
  } catch (const std::exception& e) {
    log::warn("vulkan", "Android Vulkan feature query unavailable: {}", e.what());
    return 0;
  }
}
namespace {
// Diagnostic A/B arm: preserve the original forwarding work while sharing the
// same binary, JIT, layers and driver with the optimized arm.
const bool reference_forwarding = [] {
  const auto* value = venture::environment::getenv("VENTURE_VULKAN_FORWARDING_REFERENCE");
  return value && std::string_view(value) == "1";
}();
const bool forwarding_census_enabled = [] {
  const auto* value = venture::environment::getenv("VENTURE_VULKAN_FORWARD_CENSUS");
  return value && std::string_view(value) == "1";
}();
std::array<std::atomic<std::uint64_t>, 4> lifetime_events{};
struct ForwardingCounters {
  std::int32_t tid;
  std::atomic<std::uint64_t> sequence{};
  std::unique_ptr<std::atomic<std::uint64_t>[]> calls, in_jit;
  std::vector<std::array<std::uint64_t, 2>> previous, next;
  ForwardingCounters(std::int32_t tid, std::size_t count)
      : tid(tid), calls(std::make_unique<std::atomic<std::uint64_t>[]>(count)),
        in_jit(std::make_unique<std::atomic<std::uint64_t>[]>(count)), previous(count), next(count) {}
};
struct ForwardingRegistry {
  std::mutex mutex;
  std::vector<std::unique_ptr<ForwardingCounters>> threads;
  std::atomic<std::uint64_t> dropped_threads{};
};
ForwardingRegistry& forwarding_registry() {
  // Retain records through adopted host-thread teardown, like the HLE census.
  static auto* registry = new ForwardingRegistry;
  return *registry;
}
ForwardingCounters* forwarding_counters(GuestThread& thread, bool initialize) {
  thread_local ForwardingCounters* local = nullptr;
  thread_local bool attempted = false;
  thread_local std::int32_t tid = -1;
  if (tid != thread.tid()) {
    if (!initialize) return nullptr;
    tid = thread.tid(); local = nullptr; attempted = false;
  }
  if (initialize && !attempted) {
    attempted = true;
    auto& registry = forwarding_registry();
    try {
      auto record = std::make_unique<ForwardingCounters>(thread.tid(), command_count());
      std::lock_guard lock(registry.mutex);
      registry.threads.push_back(std::move(record));
      local = registry.threads.back().get();
    } catch (const std::bad_alloc&) {
      registry.dropped_threads.fetch_add(1, std::memory_order_relaxed);
    }
  }
  return local;
}
enum class Scope { global, instance, physical, device, queue, command_buffer };
struct Command {
  std::string_view name, canonical;
  Scope scope;
  std::uint32_t version;
  std::string_view extensions;
  hle::Handler handler;
  PFN_vkVoidFunction driver_observer;
  hle::Execution execution;
  hle::TryHandler try_handler;
};
struct Instance {
  bool host_properties2 = false;
  bool host_external_memory = false;
  bool host_device_groups = false;
  bool private_texture_properties2 = false;
  bool guest_callbacks = false;
  std::set<std::string, std::less<>> extensions;
  std::uint32_t version = VK_API_VERSION_1_0;
  struct DensityMaps {
    PFN_vkGetInstanceProcAddr loader;
    bool emulated;
  };
  std::map<VkPhysicalDevice, DensityMaps> density_maps;
};
struct Device {
  bool density_maps = false;
  PFN_vkGetBufferDeviceAddress texture_buffer_address{};
  TexturePipelineOptions texture_options;
  bool fault_enabled = false, fault_reported = false;
  // Vertex bindings a guest graphics command buffer starts with bound to VK_NULL_HANDLE.
  std::uint32_t null_vertex_bindings = 0;
  bool guest_callbacks = false;
  VkInstance instance{};
  VkPhysicalDevice physical{};
  std::set<std::string, std::less<>> extensions;
  std::uint32_t version = VK_API_VERSION_1_0;
  PFN_vkGetInstanceProcAddr procedure_loader = nullptr;
  std::shared_ptr<const std::vector<PFN_vkVoidFunction>> procedures;
  std::vector<VkQueueFamilyProperties> pool_families;  // immutable queueFlags from native creation
  std::map<std::uint32_t, std::uint32_t> shared_queues;  // family -> host queue count
};
std::recursive_mutex state_lock;
std::map<VkInstance, Instance> instances;
std::map<VkPhysicalDevice, VkInstance> physicals;
std::map<VkDevice, Device> devices;
// Bumped (under state_lock) whenever a device leaves `devices`, so a thread's
// cached "this guest VkDevice exists" answer is never reused past its destroy.
std::atomic<std::uint64_t> device_registry_epoch{1};
// The last host vkCreateDevice failure for a guest device (0: none).
std::atomic<int> guest_device_create_failure{0};
// Whether a guest VkDevice handle names a device Venture created for the guest.
// Every guest device is adopted into `devices` (create_device); anything else,
// such as the handle a failed vkCreateDevice left behind, must never reach the
// Vulkan loader, which aborts the process (0xC0000409) on an invalid device.
bool known_guest_device(GuestAddr handle) {
  thread_local GuestAddr known{};
  thread_local std::uint64_t known_epoch{};
  const auto epoch = device_registry_epoch.load(std::memory_order_acquire);
  if (handle && handle == known && epoch == known_epoch) return true;
  std::lock_guard lock(state_lock);
  if (!handle || !devices.contains(g2h<VkDevice_T>(handle))) return false;
  known = handle;
  known_epoch = epoch;
  return true;
}
std::map<VkQueue, QueueBinding> queues;
struct QueueFacade {
  VkQueue native;
  VkDevice device;
  std::shared_ptr<SerializedQueues> backend;
  std::shared_ptr<DeferredQueueSubmissions> deferred;
  std::uint32_t backend_index{}, deferred_index{};
  std::shared_ptr<std::recursive_mutex> caller_mutex = std::make_shared<std::recursive_mutex>();
};
using QueueFamily = std::pair<std::uint32_t, VkDeviceQueueCreateFlags>;
std::map<VkQueue, std::shared_ptr<QueueFacade>> queue_facades;
std::map<VkDevice, std::map<QueueFamily, std::vector<VkQueue>>> facade_families;
std::atomic<bool> queue_facades_active{false};
std::map<VkDevice, std::shared_ptr<DeferredQueueSubmissions>> deferred_devices;
std::shared_ptr<QueueFacade> queue_facade(VkQueue queue) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return {};
  std::lock_guard lock(state_lock);
  if (auto found = queue_facades.find(queue); found != queue_facades.end()) return found->second;
  return {};
}
std::shared_ptr<DeferredQueueSubmissions> deferred_device(VkDevice device) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return {};
  std::lock_guard lock(state_lock);
  if (auto found = deferred_devices.find(device); found != deferred_devices.end()) return found->second;
  return {};
}
// A native queue behind facades: its submits come from the deferred dispatcher.
bool facade_backend(VkQueue queue) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(state_lock);
  return std::ranges::any_of(queue_facades, [&](const auto& f) { return f.second->native == queue; });
}
VkResult VKAPI_CALL queue_submit(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence);
VkResult VKAPI_CALL queue_submit2(VkQueue, std::uint32_t, const VkSubmitInfo2*, VkFence);

void install_queue_facades(VkDevice, const VkDeviceCreateInfo&,
    const std::map<std::uint32_t, std::uint32_t>&);
void forget_queue_facades(VkDevice);
bool facade_queue(VkDevice, std::uint32_t family, std::uint32_t index,
    VkDeviceQueueCreateFlags flags, VkQueue*);
std::shared_ptr<std::recursive_mutex> guest_queue_mutex(VkQueue);

std::map<GuestAddr, VkDevice> children;
std::map<VkCommandBuffer, VkCommandPool> command_pools;
// The inverse of command_pools: a pool reset finds its buffers without a scan.
std::map<VkCommandPool, std::set<VkCommandBuffer>> pool_commands;
std::map<VkCommandPool, VkQueueFlags> pool_flags;
std::map<VkCommandPool, std::uint32_t> pool_null_vertex_bindings;
std::map<VkCommandPool, std::pair<VkDevice, bool>> pool_callbacks;
std::map<std::string, GuestAddr, std::less<>> thunks;
PFN_vkGetInstanceProcAddr loader() { return gfx::gpu_device().get_instance_proc_addr; }
const Command* find_command(std::string_view name);
std::size_t command_slot(const Command* command);
bool device_command(const Command& command) {
  return command.scope == Scope::device || command.scope == Scope::queue ||
         command.scope == Scope::command_buffer;
}
// vkGetDeviceProcAddr may return a pointer to a newer core command even
// though Vulkan forbids calling it. Extension spellings have version zero
// and remain available to the existing alias resolvers.
bool device_entry_supported(const Command& command, const Device& device) {
  return command.version <= std::max(device.version, VK_API_VERSION_1_0);
}
// Command allocation and retirement change ownership, never which layers
// intercept a command or which native functions a device exports. Keep those
// caches warm. Buffers sharing a bucket can only cause extra ownership misses:
// entries still match the full handle, loader and global dispatch generation.
auto& command_epoch(GuestAddr handle) {
  constexpr unsigned bits = 8;
  static std::array<std::atomic<std::uint64_t>, 1u << bits> epochs{};
  return epochs[(handle * 0x9e3779b97f4a7c15ULL) >> (64 - bits)];
}
std::uint64_t child_generation(Scope scope, GuestAddr handle) {
  return scope == Scope::command_buffer ? command_epoch(handle).load(std::memory_order_acquire) : 0;
}

struct DispatchCache {
  Scope scope{};
  GuestAddr handle{};
  std::uint64_t generation{};
  PFN_vkGetInstanceProcAddr loader{};
  std::shared_ptr<const std::vector<PFN_vkVoidFunction>> procedures;
  bool guest_callbacks = true;
  std::uint64_t child_generation{};
};
// A handful of active command buffers/device queries per thread. Cold entries
// are filled at the outer boundary only; table ownership is retained across
// invalidation, avoiding reclamation races and per-call shared_ptr operations.
DispatchCache& dispatch_cache(Scope scope, GuestAddr handle) {
  // Interleaved device queries and allocations must not evict a recording
  // buffer merely because its address happens to hash like the device's.
  auto& cache = thread_lifetime::local<std::array<std::array<DispatchCache, 4>, 2>, struct DispatchCaches>();
  auto& group = cache[scope == Scope::command_buffer];
  return group[((handle >> 4) ^ (handle >> 16) ^ static_cast<unsigned>(scope)) % group.size()];
}
bool cache_current(const DispatchCache& cache, Scope scope, GuestAddr handle) {
  return cache.scope == scope && cache.handle == handle && cache.procedures &&
      cache.generation == layer_procedure_generation.load(std::memory_order_acquire) &&
      cache.child_generation == child_generation(scope, handle) && cache.loader == loader();
}
void retain_device_allocator(VkDevice device, const VkAllocationCallbacks* allocator) {
  if (!allocator) return;
  // Child objects may retain their allocator for later queries/recording.
  // RunLoop-only creation quarantines this device before calling the driver;
  // invalidate warm TLS snapshots on every thread, not only this creator.
  std::lock_guard lock(state_lock);
  if (auto it = devices.find(device); it != devices.end() && !it->second.guest_callbacks) {
    it->second.guest_callbacks = true;
    invalidate_layer_procedures();
  }
}
PFN_vkVoidFunction indexed_host_proc(Scope scope, GuestAddr handle, std::size_t slot, const char* name,
                                    bool observe = false);
PFN_vkVoidFunction host_proc(Scope scope, GuestAddr handle, const char* name,
                            const Command* command = nullptr) {
  const auto gipa = loader();
  if (!gipa) return nullptr;
  if (scope == Scope::global) return gipa(nullptr, name);
  VkInstance instance = gfx::gpu_device().instance;
  VkDevice device = nullptr;
  {
    std::lock_guard lock(state_lock);
    if (scope == Scope::instance) instance = g2h<VkInstance_T>(handle);
    if (scope == Scope::physical) {
      auto it = physicals.find(g2h<VkPhysicalDevice_T>(handle));
      if (it != physicals.end()) instance = it->second;
    }
    if (scope == Scope::device) device = g2h<VkDevice_T>(handle);
    if (scope == Scope::queue || scope == Scope::command_buffer) {
      auto it = children.find(handle);
      if (it != children.end()) device = it->second;
    }
    if (device) {
      auto it = devices.find(device);
      if (it != devices.end()) {
        const auto& record = it->second;
        instance = record.instance;
        // Immutable dispatch snapshots belong to this device's lifetime. A
        // changed loader (including an interception layer) takes the original
        // resolver path; never reuse pointers from a different layer chain.
        if (!command) command = find_command(name);
        if (command && device_command(*command)) {
          if (record.procedure_loader == gipa && record.procedures)
            return (*record.procedures)[command_slot(command)];
          if (!device_entry_supported(*command, record)) return nullptr;
        }
      }
    }
  }
  if (device) {
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
    return gdpa ? gdpa(device, name) : nullptr;
  }
  return gipa(instance, name);
}
// Scoped to one guest call, including translation hooks. Native failures are
// observed before translation returns; success-only calls incur no logging.
struct ResultObservation {
  ResultObservation* previous;
  std::optional<VkResult> native_result;
  const char* native_function = nullptr;
  static thread_local ResultObservation* current;
  ResultObservation() : previous(current) { current = this; }
  ~ResultObservation() { current = previous; }
  void report(const char* name, VkResult result) const {
    // Positive results are statuses (VK_NOT_READY from a fence poll, VK_TIMEOUT,
    // VK_INCOMPLETE, VK_SUBOPTIMAL_KHR), not failures. A render thread polls
    // its fences every frame, and taking the log's lock for each one made it
    // wait on every log write another thread was doing.
    if (result >= VK_SUCCESS) return;
    if (native_result == result)
      log::warn("vulkan-result", "{} returned VkResult={} source=host driver ({})", name,
                static_cast<int>(result), native_function);
    else
      log::warn("vulkan-result", "{} returned VkResult={} source=Venture translation", name,
                static_cast<int>(result));
    // The common sink rate-limits identical warning text and reports repeats.
  }
};
thread_local ResultObservation* ResultObservation::current = nullptr;
PFN_vkVoidFunction observed_host_proc(Scope scope, GuestAddr handle, const char* name);
void report_device_fault_info(VkDevice device);
void report_device_fault(Scope scope, GuestAddr handle, const char* name) {
  VkDevice device{};
  {
    std::lock_guard lock(state_lock);
    if (scope == Scope::device) device = g2h<VkDevice_T>(handle);
    else if (scope == Scope::queue || scope == Scope::command_buffer) {
      if (auto it = children.find(handle); it != children.end()) device = it->second;
    }
    auto it = devices.find(device);
    if (it == devices.end() || it->second.fault_reported) return;
    it->second.fault_reported = true;
  }
  report_breadcrumbs(device, scope == Scope::queue ? native_queue(g2h<VkQueue_T>(handle)) : VK_NULL_HANDLE);
  report_device_fault_info(device);
  report_fault_markers(device);
  // The loss is reported asynchronously to the call that observed it, but
  // that call's guest frames, and every guest thread's, show which engine
  // thread submitted or waited and what it was doing.
  auto* thread = GuestThread::current();
  signals::log_guest_call_frames(thread, std::format("{} returned VK_ERROR_DEVICE_LOST", name));
  signals::try_log_guest_threads_raw("vulkan-device-lost", true);
}
const char* fault_address_kind(VkDeviceFaultAddressTypeEXT type) {
  switch (type) {
    case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return "none";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "invalid read";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "invalid write";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "invalid execute";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "shader instruction, not known to fault";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "invalid shader instruction";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "faulting shader instruction";
    default: return "unknown kind";
  }
}
// The lost device's name and driver: a PC with integrated and discrete GPUs
// lists both in a report, and only this says which one faulted.
std::string fault_device_name(VkDevice device) {
  VkPhysicalDevice physical{};
  { std::lock_guard lock(state_lock); physical = devices.at(device).physical; }
  VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
  VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  properties.pNext = &driver;
  if (auto query2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
          host_proc(Scope::physical, h2g(physical), "vkGetPhysicalDeviceProperties2"))) {
    query2(physical, &properties);
  } else if (auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                 host_proc(Scope::physical, h2g(physical), "vkGetPhysicalDeviceProperties"))) {
    query(physical, &properties.properties);
  }
  return std::format("{} (vendor=0x{:04x}, device=0x{:04x}), driver {} {}", properties.properties.deviceName,
                     properties.properties.vendorID, properties.properties.deviceID, driver.driverName,
                     driver.driverInfo);
}
void report_device_fault_info(VkDevice device) {
  { std::lock_guard lock(state_lock); if (!devices.at(device).fault_enabled) return; }
  auto query = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
      host_proc(Scope::device, h2g(device), "vkGetDeviceFaultInfoEXT"));
  if (!query) return;
  log::warn("vulkan-fault", "lost device: {}", fault_device_name(device));
  // VUID-device-07336: call only after a native VK_ERROR_DEVICE_LOST.
  // First obtain counts, then supply arrays of exactly those sizes. Binary
  // dumps are not requested; fault kinds and GPU addresses suffice here.
  VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
  auto r = query(device, &counts, nullptr);
  if (r != VK_SUCCESS) {
    log::warn("vulkan-fault", "vkGetDeviceFaultInfoEXT counts returned {}", int(r));
    return;
  }
  const auto binary_size = counts.vendorBinarySize;
  std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
  std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
  VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
  info.pAddressInfos = addresses.data();
  info.pVendorInfos = vendors.data();
  counts.vendorBinarySize = 0;
  r = query(device, &counts, &info);
  // VK_INCOMPLETE: a count was smaller than what the driver had. A driver with
  // a vendor binary dump, which Venture does not request, always returns it,
  // and still writes every address and vendor record asked for.
  std::string incomplete;
  if (r == VK_INCOMPLETE)
    incomplete = binary_size ? std::format("; VK_INCOMPLETE only because Venture does not request the driver's "
                                           "{}-byte vendor binary dump, every address and record is below",
                                           binary_size)
                             : std::string("; VK_INCOMPLETE: the driver had more records than it counted first");
  log::warn("vulkan-fault", "vkGetDeviceFaultInfoEXT returned {}: {} (addresses={}, vendor records={}{})", int(r),
            info.description[0] ? info.description : "no description", counts.addressInfoCount,
            counts.vendorInfoCount, incomplete);
  if (r != VK_SUCCESS && r != VK_INCOMPLETE) return;
  const auto count = std::min<std::size_t>(counts.addressInfoCount, addresses.size());
  // Shader instruction addresses of the waves in flight go on one line: dozens are common.
  std::string waves;
  std::size_t wave_count = 0;
  bool null_page = false, fill = false;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& a = addresses[i];
    if (a.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT) {
      waves += std::format("{}{:#x}", wave_count++ ? " " : "", a.reportedAddress);
      continue;
    }
    log::warn("vulkan-fault", "kind={} ({}) address={:#x} precision={:#x}", int(a.addressType),
              fault_address_kind(a.addressType), a.reportedAddress, a.addressPrecision);
    const bool access = a.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT ||
                        a.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT;
    // An access in the first 64 KiB went through an address of 0 plus an
    // offset: a descriptor or buffer device address of 0, a buffer with no
    // memory bound, or a set nothing bound on a driver that then reads a
    // descriptor of 0.
    if (access && a.reportedAddress < 0x10000) {
      null_page = true;
      log::warn("vulkan-fault", "address {:#x} is in the null page: the {} went through an address of 0 (a descriptor "
                "or buffer device address of 0, a buffer with no memory bound, or a descriptor set nothing bound)",
                a.reportedAddress, a.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT ? "write" : "read");
    }
    // 0xdeadbeef filling both halves of a 64-bit word reads as GPU address
    // 0xbeefdeadbeef (48 bits). AMD's driver (PAL InitPageFaultDebugSrd) puts
    // one buffer descriptor with base 0xdeadbeefdeadbeef and unlimited range
    // at the start of its descriptor-table address range, where a table
    // pointer of 0 lands: a shader that reads the first binding of a set no
    // command bound (or one a later bind disturbed) fetches from that address
    // plus its own offset. A descriptor the game left unwritten in a bound set
    // reads differently, so the null fill cannot prevent this one.
    constexpr std::uint64_t pattern = 0xbeefdeadbeefull;
    if (a.reportedAddress + a.addressPrecision >= pattern && a.reportedAddress < pattern + (std::uint64_t(1) << 24)) {
      fill = true;
      log::warn("vulkan-fault", "address {:#x} is {:#x} past 0xbeefdeadbeef, the 48-bit address of a 0xdeadbeef fill "
                "pattern: on AMD this is the debug descriptor behind descriptor sets that are not bound, so a draw "
                "or dispatch read the first binding of a set index nothing bound (or a later bind disturbed), as a "
                "buffer at about that offset; elsewhere an address read from memory holding that fill",
                a.reportedAddress, a.reportedAddress >= pattern ? a.reportedAddress - pattern : 0);
    }
    address_log_describe(a.reportedAddress, a.addressPrecision);
  }
  if (wave_count)
    log::warn("vulkan-fault", "kind={} ({}): {} addresses of shader waves in flight: {}",
              int(VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT),
              fault_address_kind(VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT), wave_count, waves);
  if (null_page || fill) {
    for (const auto& note : bound_sets_fault_notes()) log::warn("vulkan-fault", "unbound sets: {}", note);
    for (const auto& note : descriptor_fill_fault_notes(device)) log::warn("vulkan-fault", "fill suspects: {}", note);
    log::warn("vulkan-fault", "fill suspects: {}", texture_pass_census());
  }
  for (std::size_t i = 0; i < std::min<std::size_t>(counts.vendorInfoCount, vendors.size()); ++i) {
    const auto& v = vendors[i];
    log::warn("vulkan-fault", "{} code={:#x} data={:#x}", v.description, v.vendorFaultCode, v.vendorFaultData);
  }
}
// The guest submission a queue_submit is handing down on this thread, so the
// driver call's event names it (core/stall_watch.h).
struct GuestSubmission { std::uint64_t fence = 0, id = 0; };
thread_local GuestSubmission guest_submission;
template <class F> constexpr stall_watch::Kind stall_kind() {
  using K = stall_watch::Kind;
  if constexpr (std::is_same_v<F, PFN_vkQueueSubmit> || std::is_same_v<F, PFN_vkQueueSubmit2>) return K::submit;
  else if constexpr (std::is_same_v<F, PFN_vkWaitForFences> || std::is_same_v<F, PFN_vkWaitSemaphores> ||
                     std::is_same_v<F, PFN_vkAcquireNextImageKHR>) return K::wait;
  else if constexpr (std::is_same_v<F, PFN_vkQueuePresentKHR>) return K::present;
  else if constexpr (std::is_same_v<F, PFN_vkQueueWaitIdle> || std::is_same_v<F, PFN_vkDeviceWaitIdle>) return K::idle;
  else return K::none;
}
// Every native submit, wait, present and idle (the game's and Venture's own)
// as a call in progress for the stall finder, and fence status checks as polls.
// A clock read on entry and exit; status checks of the same fence only count.
template <class F> struct StallScope {
  static constexpr auto kind = stall_kind<F>();
  std::optional<stall_watch::Op> op;
  std::uint64_t queue = 0, object = 0;
  template <class... A> explicit StallScope(const char* name, A... args) noexcept {
    if constexpr (kind != stall_watch::Kind::none) {
      const auto a = std::tuple(args...);
      if constexpr (kind == stall_watch::Kind::submit || kind == stall_watch::Kind::present ||
                    std::is_same_v<F, PFN_vkQueueWaitIdle>)
        queue = sync_trace::handle(std::get<0>(a));
      if constexpr (std::is_same_v<F, PFN_vkQueueSubmit> || std::is_same_v<F, PFN_vkQueueSubmit2>)
        object = sync_trace::handle(std::get<3>(a));
      else if constexpr (std::is_same_v<F, PFN_vkWaitForFences>)
        object = std::get<1>(a) && std::get<2>(a) ? sync_trace::handle(std::get<2>(a)[0]) : 0;
      else if constexpr (std::is_same_v<F, PFN_vkAcquireNextImageKHR>)
        object = sync_trace::handle(std::get<1>(a));
      op.emplace(kind, name, object ? object : queue);
    }
  }
  template <class... A> void finish(const char* name, VkResult result, A... args) noexcept {
    if constexpr (std::is_same_v<F, PFN_vkGetFenceStatus>) {
      if (result == VK_SUCCESS || result == VK_NOT_READY)
        stall_watch::fence_checked(sync_trace::handle(std::get<1>(std::tuple(args...))), result == VK_SUCCESS);
    } else if constexpr (kind != stall_watch::Kind::none) {
      const auto a = std::tuple(args...);
      if constexpr (std::is_same_v<F, PFN_vkWaitForFences>) {
        const auto count = std::get<1>(a);
        const auto* fences = std::get<2>(a);
        if (fences && count && result == VK_TIMEOUT) stall_watch::fence_checked(sync_trace::handle(fences[0]), false);
        if (fences && result == VK_SUCCESS && (std::get<3>(a) || count == 1))
          for (std::uint32_t i = 0; i < count; ++i) stall_watch::fence_checked(sync_trace::handle(fences[i]), true);
      }
      const auto start = op ? op->started() : 0;
      const auto ns = stall_watch::now_ns() - start;
      op.reset();
      using E = stall_watch::Event;
      if constexpr (kind == stall_watch::Kind::submit) {
        const auto id = guest_submission.fence == object && object ? guest_submission.id : 0;
        stall_watch::event(E::submit, name, queue, object, id, start, ns, int(result));
      } else if (ns >= 1'000'000 || result != VK_SUCCESS) {
        const auto event = kind == stall_watch::Kind::present ? E::present
                           : kind == stall_watch::Kind::idle  ? E::idle : E::wait;
        stall_watch::event(event, name, queue, object, 0, start, ns, int(result));
      }
    }
  }
};
template <class F, std::size_t Slot, class... A>
VkResult driver_result(const char* name, Scope scope, GuestAddr handle, A... args) {
  auto function = reinterpret_cast<F>(indexed_host_proc(scope, handle, Slot, name));
  if (!function) throw std::runtime_error("native Vulkan function disappeared");
  StallScope<F> stall(name, args...);
  const auto trace = sync_trace::begin<F>(name, args...);
  std::unique_lock<std::recursive_mutex> physical_lock;
  auto unwrap = [&](auto value) {
    if constexpr (std::is_same_v<decltype(value), VkQueue>) {
      const auto native = native_queue(value);
      if (native != value) physical_lock = std::unique_lock(*gfx::queue_mutex(native));
      return native;
    } else return value;
  };
  auto result = api_result_trace::observe(name, api_result_trace::Phase::vulkan_native, [&](auto& observer) {
    const auto value = function(unwrap(args)...);
    observer.finish(value);
    return value;
  });
  if constexpr (sync_trace::supported<F>) sync_trace::end<F>(trace, result, args...);
  stall.finish(name, result, args...);
  if (ResultObservation::current) {
    ResultObservation::current->native_result = result;
    ResultObservation::current->native_function = name;
  }
  if (result == VK_ERROR_DEVICE_LOST) {
    try {
      report_device_fault(scope, handle, name);
    } catch (const std::exception& e) {
      // Diagnostics must preserve the native failure even if allocating their
      // output arrays fails on an already distressed machine.
      log::warn("vulkan-fault", "Device fault query unavailable: {}", e.what());
    }
    end_app_after_device_loss();
  }
  return result;
}
template <class F, std::size_t Slot, class... A>
void driver_queue_void(const char* name, GuestAddr handle, A... args) {
  auto function = reinterpret_cast<F>(indexed_host_proc(Scope::queue, handle, Slot, name));
  if (!function) throw std::runtime_error("native Vulkan queue function disappeared");
  std::unique_lock<std::recursive_mutex> physical_lock;
  auto unwrap = [&](auto value) {
    if constexpr (std::is_same_v<decltype(value), VkQueue>) {
      const auto native = native_queue(value);
      if (native != value) physical_lock = std::unique_lock(*gfx::queue_mutex(native));
      return native;
    } else return value;
  };
  function(unwrap(args)...);
}
template <class F, class H>
F host(H handle, const char* name) {
  constexpr Scope scope = std::is_same_v<H, VkInstance>         ? Scope::instance
                          : std::is_same_v<H, VkPhysicalDevice> ? Scope::physical
                          : std::is_same_v<H, VkQueue>          ? Scope::queue
                          : std::is_same_v<H, VkCommandBuffer>  ? Scope::command_buffer
                                                                : Scope::device;
  return reinterpret_cast<F>(observed_host_proc(scope, h2g(handle), name));
}
const Command* find_command(std::string_view name);
bool command_has_try_handler(std::size_t slot);
PFN_vkVoidFunction override_proc(std::string_view name);
PFN_vkVoidFunction dispatch_proc(Layer, std::string_view name) { return override_proc(name); }

template <class>
struct Signature;
template <class R, class... A>
struct Signature<R(VKAPI_PTR*)(A...)> {
  using Result = R;
  using Args = std::tuple<A...>;
};
template <std::size_t I, class F>
using Argument = std::tuple_element_t<I, typename Signature<F>::Args>;
VkCommandPool command_pool_of(deferred::Key command_buffer) {
  std::lock_guard lock(state_lock);
  const auto it = command_pools.find(g2h<VkCommandBuffer_T>(command_buffer));
  return it == command_pools.end() ? VK_NULL_HANDLE : it->second;
}

// These commands used to reach their first guest-memory read on the run
// loop. Probe every page before attempting a borrowed JIT call. A span of
// up to one guest page can straddle at most two pages. Larger batches and
// any extension chain retain the original translation and fault boundary.
bool readable_barrier_span(GuestAddr start, std::size_t bytes) {
  if (!start || (start & 7) || start + bytes < start) return false;
  std::uint32_t word;
  if (!platform::guarded_load32(start, word)) return false;
  return (start & (kGuestPageSize - 1)) + bytes <= kGuestPageSize ||
      platform::guarded_load32(start + bytes - sizeof(word), word);
}
template <class T>
bool flat_barriers(VkStructureType type, std::uint32_t count, const T* records) {
  if (!count) return true;
  if (count > kGuestPageSize / sizeof(T) || !readable_barrier_span(h2g(records), count * sizeof(T)))
    return false;
  for (std::uint32_t i = 0; i < count; ++i)
    if (records[i].sType != type || records[i].pNext) return false;
  return true;
}
bool flat_barriers(const VkDependencyInfo* info) {
  return flat_barriers(VK_STRUCTURE_TYPE_DEPENDENCY_INFO, 1, info) &&
      flat_barriers(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, info->memoryBarrierCount, info->pMemoryBarriers) &&
      flat_barriers(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, info->bufferMemoryBarrierCount,
                    info->pBufferMemoryBarriers) &&
      flat_barriers(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, info->imageMemoryBarrierCount,
                    info->pImageMemoryBarriers);
}

// A driver failure in the JIT is delivered through the normal invocation.
// The two specializations must see the same per-thread pending call.
struct Pending {
  bool active = false;
  std::size_t slot{};
  GuestAddr handle{};
  VkResult result{};
  bool native = false;
  std::exception_ptr exception;
};
Pending& pending_state() { return thread_lifetime::local<Pending, struct PendingInvocation>(); }

// The generated handler already knows which path it uses. In particular,
// a JIT call cannot own translated input arrays or perform slow dispatch.
template <bool Fast>
class Invocation {
 public:
  void host_context(VkPhysicalDevice physical) { chain_.set_physical(physical); }
  void host_context(VkDevice device) { chain_.set_device(device); }
  void depth_format(VkFormat& format) { chain_.translate_format(format); }
  void host_context(VkCommandBuffer command) { chain_.set_command(command); }
  void density_stages(VkPipelineStageFlags& flags) { chain_.translate_stages(flags); }
  void density_stages(VkPipelineStageFlags2& flags) { chain_.translate_stages(flags); }
  void density_layout(VkImageLayout& layout) { chain_.translate_layout(layout); }
  explicit Invocation(hle::CallContext& ctx) : ctx_(ctx), cursor_(ctx) {
    if (forwarding_census_enabled) counters_ = forwarding_counters(ctx.thread(), !Fast);
  }
  ~Invocation() {
    if (counters_ && completed_) {
      counters_->sequence.fetch_add(1, std::memory_order_acq_rel);
      counters_->calls[slot_].fetch_add(1, std::memory_order_relaxed);
      if (Fast) counters_->in_jit[slot_].fetch_add(1, std::memory_order_relaxed);
      counters_->sequence.fetch_add(1, std::memory_order_release);
    }
  }
  template <ProcedureName Name, std::size_t Slot>
  bool admit(Scope scope, GuestAddr handle) {
    if (forwarding_census_enabled && !counters_) return false;
    if (ctx_.thread().interrupted.load(std::memory_order_relaxed)) return false;
    PFN_vkVoidFunction layer{}, audited{};
    if (!try_cached_layer_proc<Layer::dispatch, Name, dispatch_proc>(layer)) return false;
    // A layered command enters the JIT only through a fully audited chain.
    if (layer && (!try_cached_layer_proc<Layer::dispatch, Name, jit_dispatch_proc>(audited) || audited != layer))
      return false;
    const auto& cache = dispatch_cache(scope, handle);
    if (!cache_current(cache, scope, handle) || cache.guest_callbacks) return false;
    fast_function_ = layer ? layer : (*cache.procedures)[Slot];
    return fast_function_ != nullptr;
  }
  template <class T>
  T read() {
    // vk.xml uses size_t/VkDeviceSize. AArch64 and host x64 are both 64-bit;
    // avoid the libc marshal's blanket 'long' rejection on LP64 POSIX hosts.
    if constexpr (std::is_same_v<T, float>)
      return cursor_.next_float();
    else if constexpr (std::is_same_v<T, double>)
      return cursor_.next_double();
    else if constexpr (std::is_pointer_v<T>)
      return reinterpret_cast<T>(cursor_.next_gpr());
    else if constexpr (std::is_enum_v<T>)
      return static_cast<T>(static_cast<std::underlying_type_t<T>>(cursor_.next_gpr()));
    else {
      static_assert(sizeof(T) <= 8);
      return static_cast<T>(cursor_.next_gpr());
    }
  }
  template <class T, class N>
  void prepare(T& arg, N count) {
    try {
      prepare_impl(arg, count);
    } catch (const std::bad_alloc&) {
      error_ = VK_ERROR_OUT_OF_HOST_MEMORY;
    } catch (const std::exception& e) {
      if constexpr (!Fast) log::error("vulkan", "argument translation: {}", e.what());
      error_ = VK_ERROR_INITIALIZATION_FAILED;
    }
  }
  template <class T, class N>
  void prepare_impl(T& arg, N count) {
    if constexpr (std::is_same_v<T, const VkAllocationCallbacks*>) {
      if constexpr (Fast) { error_ = VK_ERROR_INITIALIZATION_FAILED; return; }
      try {
        arg = translate_allocator(arg);
      } catch (...) {
        error_ = VK_ERROR_INITIALIZATION_FAILED;
      }
    } else if constexpr (std::is_pointer_v<T> && requires(T p) {
                           p->sType;
                           p->pNext;
                         }) {
      if (!arg) return;
      if constexpr (std::is_const_v<std::remove_pointer_t<T>>) {
        if constexpr (std::is_integral_v<N>) {
          if (count > 1048576) {
            error_ = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
          }
          using S = std::remove_const_t<std::remove_pointer_t<T>>;
          if (!reference_forwarding && borrowable_array(arg, count)) return;
          if constexpr (Fast) {
            error_ = VK_ERROR_INITIALIZATION_FAILED;
          } else {
            auto data = std::shared_ptr<S[]>(new S[count]);
            for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
              auto* copy = static_cast<const S*>(chain_.translate(arg + i));
              if (!copy) {
                error_ = chain_.result();
                return;
              }
              data[i] = *copy;
            }
            arg = data.get();
            storage_.push_back(std::move(data));
          }
        }
      } else {
        // Outputs are ABI-compatible and remain in guest memory. Vulkan's
        // "Valid Usage for Structure Pointer Chains" requires implementations
        // to skip unknown sTypes, including when a known node follows one.
        unsigned length = 0;
        for (auto* p = reinterpret_cast<VkBaseOutStructure*>(arg); p; p = p->pNext) {
          if (++length > 256) {
            error_ = VK_ERROR_UNKNOWN;
            break;
          }
          if (structure_size(p->sType) && !structure_translatable(p->sType)) {
            error_ = VK_ERROR_EXTENSION_NOT_PRESENT;
            break;
          }
        }
      }
    }
  }
  template <class F, ProcedureName Name, std::size_t Slot, class... A>
  bool invoke(Scope scope, GuestAddr handle, A... args) {
    using R = typename Signature<F>::Result;
    constexpr auto name = Name.value;
    slot_ = Slot;
    if (Fast && (error_ != VK_SUCCESS || !fast_function_)) return false;
    // Calls a deferred recording takes or flushes run at the outer boundary.
    if (Fast && deferred::needs_slow_path<Name, F>(handle, args...)) return false;
    // Inspect image payloads only after the generated argument checks,
    // translation requirements and deferred-recording gates have passed.
    if constexpr (Fast && deferred::is<Name>("vkCmdPipelineBarrier")) {
      const auto inputs = std::tie(args...);
      if (std::get<8>(inputs) && !jit_barriers(std::get<8>(inputs), std::get<9>(inputs))) return false;
    } else if constexpr (Fast && (deferred::is<Name>("vkCmdPipelineBarrier2") ||
                                  deferred::is<Name>("vkCmdPipelineBarrier2KHR"))) {
      if (!jit_barriers(std::get<1>(std::tie(args...)))) return false;
    }
    const auto phase = Fast ? api_result_trace::Phase::vulkan_fast :
        pending_state().active && pending_state().slot == Slot && pending_state().handle == handle ?
        api_result_trace::Phase::vulkan_delivery : api_result_trace::Phase::vulkan_slow;
    return api_result_trace::observe<std::is_same_v<R, VkResult>>(name, phase, [&](auto& trace) {
      return invoke_observed<F, Name, Slot>(scope, handle, trace, args...);
    });
  }
  template <class F, ProcedureName Name, std::size_t Slot, class Observer, class... A>
  bool invoke_observed(Scope scope, GuestAddr handle, Observer& trace, A... args) {
    using R = typename Signature<F>::Result;
    constexpr auto name = Name.value;
    if constexpr (Fast) {
      try {
        if constexpr (std::is_void_v<R>) reinterpret_cast<F>(fast_function_)(args...);
        else {
          auto result = reinterpret_cast<F>(fast_function_)(args...);
          if constexpr (std::is_same_v<R, VkResult>) {
            trace.finish(result);
            // Non-negative Vulkan statuses (VK_NOT_READY, VK_TIMEOUT, VK_INCOMPLETE,
            // VK_SUBOPTIMAL_KHR) are not errors and ResultObservation::report ignores
            // them; return them directly in-JIT instead of halting the JIT on every poll.
            if (result < VK_SUCCESS) {
              pending_state() = {true, Slot, handle, result, true, {}};
              return false;
            }
          }
          if constexpr (std::is_pointer_v<R>) ctx_.return_x(reinterpret_cast<GuestAddr>(result));
          else ctx_.return_x(static_cast<std::uint64_t>(result));
        }
        completed_ = true;
        return true;
      } catch (...) {
        pending_state() = {true, Slot, handle, VK_ERROR_INITIALIZATION_FAILED, false, std::current_exception()};
        return false;
      }
    }
    completed_ = true;
    // A native failure has already completed the driver call in the SVC
    // callback. Report/deliver it at the outer boundary without replaying any
    // side effects or losing driver-written outputs.
    if (pending_state().active && pending_state().slot == Slot && pending_state().handle == handle) {
      auto pending = std::exchange(pending_state(), {});
      if (pending.exception) {
        try { std::rethrow_exception(pending.exception); }
        catch (const std::bad_alloc&) { pending.result = VK_ERROR_OUT_OF_HOST_MEMORY; }
        catch (const LayerFailure& e) { log::error("vulkan", "{}: {}", name, e.what()); pending.result = e.result; }
        catch (const std::exception& e) { log::error("vulkan", "{}: {}", name, e.what()); }
      }
      if (pending.native) {
        observation_.native_result = pending.result;
        observation_.native_function = name;
        if (pending.result == VK_ERROR_DEVICE_LOST) {
          try { report_device_fault(scope, handle, name); }
          catch (const std::exception& e) { log::warn("vulkan-fault", "Device fault query unavailable: {}", e.what()); }
          end_app_after_device_loss();
        }
      }
      fail<R>(name, pending.result, trace);
      return true;
    }
    // The fast path needs a cached dispatch table, which only a known device has.
    // vkDestroyDevice(VK_NULL_HANDLE) is a valid no-op.
    if (scope == Scope::device && !(handle == 0 && std::string_view(name) == "vkDestroyDevice") &&
        !known_guest_device(handle)) {
      unknown_device<R>(name, handle, trace);
      return true;
    }
    try {
      auto fp = cached_layer_proc<Layer::dispatch, Name, dispatch_proc>();
      // Only a generated try handler can read the admission slot. A
      // run-loop-only override need not resolve the lower layers again.
      if (fp && command_has_try_handler(Slot)) cached_layer_proc<Layer::dispatch, Name, jit_dispatch_proc>();
      if (!fp) fp = indexed_host_proc(scope, handle, Slot, name, true);
      if (!fp || error_ != VK_SUCCESS) {
        fail<R>(name, error_ != VK_SUCCESS ? error_ : VK_ERROR_EXTENSION_NOT_PRESENT, trace);
        return true;
      }
      if (deferred::intercept<Name>(handle, command_pool_of, reinterpret_cast<F>(fp), args...)) return true;
      std::shared_ptr<std::recursive_mutex> queue_mutex;
      std::unique_lock<std::recursive_mutex> queue_lock;
      std::optional<gfx::DeviceQueueLock> device_lock;
      if (scope == Scope::queue) {
        queue_mutex = guest_queue_mutex(g2h<VkQueue_T>(handle));
        queue_lock = std::unique_lock(*queue_mutex);
      } else if (scope == Scope::device && std::string_view(name) == "vkDeviceWaitIdle" &&
                 !deferred_device(g2h<VkDevice_T>(handle))) {
        device_lock.emplace(g2h<VkDevice_T>(handle));
      }
      if constexpr (std::is_void_v<R>)
        reinterpret_cast<F>(fp)(args...);
      else {
        auto result = reinterpret_cast<F>(fp)(args...);
        if constexpr (std::is_same_v<R, VkResult>) observation_.report(name, result);
        if constexpr (std::is_pointer_v<R>)
          ctx_.return_x(reinterpret_cast<GuestAddr>(result));
        else
          ctx_.return_x(static_cast<std::uint64_t>(result));
        if constexpr (std::is_same_v<R, VkResult>) trace.finish(result);
      }
    } catch (const std::bad_alloc&) {
      fail<R>(name, VK_ERROR_OUT_OF_HOST_MEMORY, trace);
    } catch (const LayerFailure& e) {
      log::error("vulkan", "{}: {}", name, e.what());
      fail<R>(name, e.result, trace);
    } catch (const std::exception& e) {
      log::error("vulkan", "{}: {}", name, e.what());
      fail<R>(name, VK_ERROR_INITIALIZATION_FAILED, trace);
    }
    return true;
  }

 private:
  // A guest call on a VkDevice that does not exist (a game that goes on after its
  // vkCreateDevice failed: AC Nexus called vkGetDeviceQueue after the host driver
  // returned VK_ERROR_INITIALIZATION_FAILED, and the loader aborted the process).
  // The app ends with an error the launcher shows; embedded fixtures, and an app
  // already quitting, get a failed call that never reaches the driver.
  template <class R, class Observer>
  void unknown_device(const char* name, GuestAddr handle, Observer& trace) {
    log::error("vulkan", "{} called on VkDevice {:#x}, which no vkCreateDevice created", name, handle);
    if (auto* thread = GuestThread::current(); thread && terminal_guest_process_exit() && !os_quit::requested()) {
      const int failure = guest_device_create_failure.load(std::memory_order_relaxed);
      if (failure)
        log::error("runtime", "The GPU driver could not create the game's Vulkan device (vkCreateDevice returned {}{}), "
                   "so the game cannot render and was closed. Low GPU memory or too many apps using the GPU cause "
                   "this: close other games and GPU-heavy apps, then try again.", failure,
                   failure == VK_ERROR_INITIALIZATION_FAILED ? ", VK_ERROR_INITIALIZATION_FAILED" :
                   failure == VK_ERROR_OUT_OF_DEVICE_MEMORY ? ", VK_ERROR_OUT_OF_DEVICE_MEMORY" : "");
      else
        log::error("runtime", "The game used a Vulkan device that does not exist ({}) and was closed.", name);
      record_guest_process_failure(1);
      exit_guest_process(1);
    }
    if constexpr (std::is_same_v<R, VkResult>) {
      observation_.report(name, VK_ERROR_DEVICE_LOST);
      ctx_.return_x(static_cast<std::uint64_t>(VK_ERROR_DEVICE_LOST));
      trace.finish(VK_ERROR_DEVICE_LOST);
    } else if constexpr (!std::is_void_v<R>) {
      ctx_.return_x(0);
    }
  }
  template <class R, class Observer>
  void fail(const char* name, VkResult error, Observer& trace) {
    if constexpr (std::is_void_v<R>) {
      // The guest cannot see a failed internal allocation of a command without
      // a result (RE4's texture uploads on an 8 GB card ended the game with
      // SIGSYS): the command is left out and the game keeps running.
      if (out_of_memory_result(error)) {
        log::warn("vulkan", "{} skipped: out of memory ({}); the game continues without it", name,
                  static_cast<int>(error));
        return;
      }
    }
    if constexpr (std::is_same_v<R, VkResult>) observation_.report(name, error);
    else log::error("vulkan", "{} rejected ({})", name, static_cast<int>(error));
    if constexpr (std::is_same_v<R, VkResult>) {
      ctx_.return_x(static_cast<std::uint64_t>(error));
      trace.finish(error);
    }
    else if constexpr (!std::is_void_v<R>)
      ctx_.return_x(0);
    else
      signals::deliver_synchronous(ctx_.thread(), {signals::kSigSys});
  }
  ResultObservation observation_;
  hle::CallContext& ctx_;
  hle::ArgCursor cursor_;
  std::conditional_t<Fast, TranslationContext, Chain> chain_;
  VkResult error_ = VK_SUCCESS;
  struct Borrowed {};
  std::conditional_t<Fast, Borrowed, std::vector<std::shared_ptr<void>>> storage_;
  PFN_vkVoidFunction fast_function_{};
  ForwardingCounters* counters_{};
  std::size_t slot_{};
  bool completed_ = false;
};

#include "vk_commands.inc"

bool command_has_try_handler(std::size_t slot) { return commands[slot].try_handler != nullptr; }

const Command* find_command(std::string_view name) {
  auto it = std::lower_bound(std::begin(commands), std::end(commands), name,
                             [](const Command& c, std::string_view n) { return c.name < n; });
  return it != std::end(commands) && it->name == name ? it : nullptr;
}
std::size_t command_slot(const Command* command) {
  return static_cast<std::size_t>(command - std::begin(commands));
}
PFN_vkVoidFunction indexed_host_proc(Scope scope, GuestAddr handle, std::size_t slot, const char* name, bool observe) {
  if (reference_forwarding) {
    const auto* command = find_command(name);
    const auto native = host_proc(scope, handle, name, command);
    return observe && native && command && command->driver_observer ? command->driver_observer : native;
  }
  const auto& command = commands[slot];
  if (scope == Scope::physical && !observe) {
    // A VkResult observer calls the driver on every query, including error
    // paths. Reuse just its native entry point, never a VkResult or payload.
    struct Entry {
      GuestAddr handle{};
      std::size_t slot{};
      std::uint64_t generation{};
      PFN_vkGetInstanceProcAddr loader{};
      PFN_vkVoidFunction proc{};
    };
    thread_local std::array<Entry, 8> cache;
    auto& entry = cache[slot % cache.size()];
    const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
    const auto gipa = loader();
    if (entry.handle == handle && entry.slot == slot && entry.generation == generation && entry.loader == gipa)
      return entry.proc;
    auto native = host_proc(scope, handle, name, &command);
    if (native && physical_query_version(g2h<VkPhysicalDevice_T>(handle)))
      entry = {handle, slot, generation, gipa, native};
    return native;
  }
  if (device_command(command)) {
    auto& cache = dispatch_cache(scope, handle);
    if (!cache_current(cache, scope, handle)) {
      std::lock_guard lock(state_lock);
      VkDevice device{};
      if (scope == Scope::device) device = g2h<VkDevice_T>(handle);
      else if (auto it = children.find(handle); it != children.end()) device = it->second;
      if (auto it = devices.find(device); it != devices.end()) {
        const auto& record = it->second;
        bool callbacks = record.guest_callbacks;
        if (scope == Scope::command_buffer) {
          auto pool = command_pools.find(g2h<VkCommandBuffer_T>(handle));
          if (pool == command_pools.end()) callbacks = true;
          else {
            auto allocator = pool_callbacks.find(pool->second);
            callbacks |= allocator == pool_callbacks.end() || allocator->second.second;
          }
        }
        cache = {scope, handle, layer_procedure_generation.load(std::memory_order_acquire),
                 record.procedure_loader, record.procedures, callbacks, child_generation(scope, handle)};
      }
    }
    if (cache_current(cache, scope, handle)) {
      const auto native = (*cache.procedures)[slot];
      return observe && native && command.driver_observer ? command.driver_observer : native;
    }
  }
  const auto native = host_proc(scope, handle, name, &command);
  return observe && native && command.driver_observer ? command.driver_observer : native;
}
PFN_vkVoidFunction observed_host_proc(Scope scope, GuestAddr handle, const char* name) {
  auto* command = find_command(name);
  auto native = host_proc(scope, handle, name, command);
  if (!native) return nullptr;
  return command && command->driver_observer ? command->driver_observer : native;
}

// Hand-written queue and pool handlers use the same device snapshots,
// loader checks and result observers as generated commands. Only the
// command's immutable table slot is looked up once per spelling.
template <class F, ProcedureName Name, class H>
F lifecycle_proc(H handle) {
  static_assert(std::is_same_v<H, VkDevice> || std::is_same_v<H, VkQueue>);
  constexpr Scope scope = std::is_same_v<H, VkDevice> ? Scope::device : Scope::queue;
  static const auto* const command = find_command(Name.value);
  if (!command) return host<F>(handle, Name.value);
  return reinterpret_cast<F>(indexed_host_proc(scope, h2g(handle), command_slot(command), Name.value, true));
}

template <class T>
VkResult enumerate(const std::vector<T>& values, std::uint32_t* count, T* out) {
  if (!count) return VK_ERROR_UNKNOWN;
  if (!out) {
    *count = static_cast<std::uint32_t>(values.size());
    return VK_SUCCESS;
  }
  auto n = std::min(*count, static_cast<std::uint32_t>(values.size()));
  std::copy_n(values.begin(), n, out);
  *count = n;
  return n < values.size() ? VK_INCOMPLETE : VK_SUCCESS;
}
// A list that keeps changing between the count and fill calls is accepted as
// last returned (gfx/vulkan_enumerate.h), not dropped.
template <class F>
std::vector<VkExtensionProperties> extensions(F query) {
  std::vector<VkExtensionProperties> values;
  gfx::enumerate_vulkan(values, [&](std::uint32_t* n, VkExtensionProperties* p) { return query(n, p); });
  return values;
}
std::vector<VkExtensionProperties> native_instance_extensions() {
  auto f = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
      observed_host_proc(Scope::global, 0, "vkEnumerateInstanceExtensionProperties"));
  if (!f) return {};
  return extensions([&](auto n, auto p) { return f(nullptr, n, p); });
}
std::vector<VkExtensionProperties> instance_extensions() {
  auto values = native_instance_extensions();
  std::erase_if(values, [](auto& p) { return !extension_translatable(p.extensionName); });
  wsi_instance_extensions(values);
  return values;
}
VkResult VKAPI_CALL enumerate_instance_extensions(const char* layer, std::uint32_t* count,
                                                  VkExtensionProperties* out) {
  if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
  return enumerate(instance_extensions(), count, out);
}
VkResult VKAPI_CALL enumerate_device_extensions(VkPhysicalDevice physical, const char* layer,
                                                std::uint32_t* count, VkExtensionProperties* out) {
  if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
  auto f = host<PFN_vkEnumerateDeviceExtensionProperties>(physical, "vkEnumerateDeviceExtensionProperties");
  auto values = extensions([&](auto n, auto p) { return f(physical, nullptr, n, p); });
  external_extensions(values);
  sync_fd_extensions(values);
  hardware_buffer_extensions(values);
  texture_extensions(physical, values);
  std::erase_if(values, [](auto& p) { return !extension_translatable(p.extensionName); });
  wsi_device_extensions(values);
  if (emulated_density_maps(physical)) {
    VkExtensionProperties density{};
    std::strcpy(density.extensionName, VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME);
    density.specVersion = VK_EXT_FRAGMENT_DENSITY_MAP_SPEC_VERSION;
    values.push_back(density);
  }
  return enumerate(values, count, out);
}
VkResult VKAPI_CALL enumerate_layers(std::uint32_t* count, VkLayerProperties* out) {
  return enumerate(std::vector<VkLayerProperties>{}, count, out);
}
VkResult VKAPI_CALL enumerate_device_layers(VkPhysicalDevice, std::uint32_t* count, VkLayerProperties* out) {
  return enumerate_layers(count, out);
}
VkResult VKAPI_CALL enumerate_version(std::uint32_t* version) {
  if (!version) return VK_ERROR_UNKNOWN;
  auto f = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
      observed_host_proc(Scope::global, 0, "vkEnumerateInstanceVersion"));
  VkResult r = VK_SUCCESS;
  *version = VK_API_VERSION_1_0;
  if (f) r = f(version);
  *version = std::min(*version, VK_API_VERSION_1_4);
  return r;
}
bool allowed_names(std::uint32_t count, const char* const* names) {
  for (std::uint32_t i = 0; i < count; ++i) {
    if (!names || !names[i] || !extension_translatable(names[i])) {
      log::error("vulkan", "unsupported requested extension: {}", names && names[i] ? names[i] : "<null>");
      return false;
    }
  }
  return true;
}
bool native_xr_extensions(bool device, bool enable2, std::vector<std::string>& names) {
  // enable2 already supplies its final native list through XrResolverScope.
  // Flat mode and runtimes with only enable2 need no legacy requirements.
  if (enable2) return true;
  auto& xr = venture::xr::host_xr();
  if (!xr.available || !xr.enabled_extensions.contains("XR_KHR_vulkan_enable")) return true;
  const auto result = venture::xr::vulkan_extension_requirements(xr.instance, xr.system, device, names);
  if (XR_FAILED(result))
    log::error("vulkan", "Host XR Vulkan {} extension query failed: {}", device ? "device" : "instance", int(result));
  return XR_SUCCEEDED(result);
}
VkResult create_instance_impl(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* alloc,
                              VkInstance* out, bool xr) {
  if (!info || !out) return VK_ERROR_INITIALIZATION_FAILED;
  *out = VK_NULL_HANDLE;
  // A game's own layers are not available; under xrCreateVulkanInstanceKHR the
  // list is also the host XR stack's additions, which Venture leaves out
  // (xr/vulkan_layers.h).
  if (info->enabledLayerCount && !xr) return VK_ERROR_LAYER_NOT_PRESENT;
  auto layered = *info;
  venture::xr::HostAddedVulkanLayers layers;
  if (xr) {
    layers = venture::xr::leave_out_host_added_vulkan_layers(layered, "the game's Vulkan instance");
    info = &layered;
  }
  if (!xr && !allowed_names(info->enabledExtensionCount, info->ppEnabledExtensionNames))
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  std::vector<const char*> names;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    auto* n = info->ppEnabledExtensionNames[i];
    if (!emulated_wsi_extension(n)) names.push_back(n);  // wsi.cpp, without the host
  }
  std::vector<std::string> required;
  if (!native_xr_extensions(false, xr, required)) return VK_ERROR_INITIALIZATION_FAILED;
  for (const auto& name : required)
    if (std::ranges::find(names, std::string_view(name)) == names.end()) names.push_back(name.c_str());
  auto copy = *info;
  // Host diagnostics also work for Vulkan 1.0 guests. Checkpoints require
  // properties2 even when verbose tracing is off. Keep the
  // internal instance extension out of the guest's advertised capabilities.
  const auto available = native_instance_extensions();
  const auto supports = [&](std::string_view name) {
    return std::ranges::any_of(available, [&](const auto& e) { return name == e.extensionName; });
  };
  const auto enable = [&](const char* name) {
    if (std::ranges::find(names, std::string_view(name)) == names.end()) names.push_back(name);
  };
  // A Vulkan 1.0 game can still export the desktop mirror on a modern GPU.
  // Request the promoted dependencies by their KHR names on the host only.
  const bool legacy = !info->pApplicationInfo || info->pApplicationInfo->apiVersion < VK_API_VERSION_1_1;
  const bool legacy_mirror = legacy &&
      venture::xr::mirror_mode() != venture::xr::MirrorMode::off &&
      supports(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME) &&
      supports(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  const bool host_properties2 = legacy_mirror ||
      ((venture::environment::getenv("VENTURE_TRACE_VULKAN") || breadcrumbs_enabled()) &&
       supports(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));
  if (host_properties2) enable(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  if (legacy_mirror) enable(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
  address_log_instance_extensions(names, available);
  // VK_KHR_buffer_device_address needs the device group extensions on
  // Vulkan 1.0. Keep these host-only additions independent of diagnostics.
  const auto original_count = names.size();
  bool legacy_groups = legacy && !texture_push_override().has_value() &&
      supports(VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME) &&
      supports(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  bool private_properties2 = false;
  if (legacy_groups) {
    enable(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    private_properties2 = names.size() != original_count;
    enable(VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME);
  }
  copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  copy.ppEnabledExtensionNames = names.data();
  auto f = reinterpret_cast<PFN_vkCreateInstance>(observed_host_proc(Scope::global, 0, "vkCreateInstance"));
  if (!f) return VK_ERROR_INITIALIZATION_FAILED;
  auto r = f(&copy, alloc, out);
  if (r == VK_ERROR_EXTENSION_NOT_PRESENT && names.size() != original_count) {
    legacy_groups = false;
    copy.enabledExtensionCount = static_cast<std::uint32_t>(original_count);
    r = f(&copy, alloc, out);
  }
  if (r == VK_SUCCESS) {
    address_log_attach(*out);
    adopt_instance(*out, *info, alloc != nullptr);
    std::lock_guard lock(state_lock);
    instances.at(*out).host_properties2 = host_properties2;
    instances.at(*out).host_external_memory = legacy_mirror;
    instances.at(*out).host_device_groups = legacy_groups;
    instances.at(*out).private_texture_properties2 = legacy_groups && private_properties2;
    if (host_properties2) invalidate_layer_procedures();
  }
  return r;
}
VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                    VkInstance* out) {
  return create_instance_impl(info, alloc, out, XrResolverScope::active());
}
void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks* alloc) {
  if (!instance) return;
  address_log_detach(instance);
  venture::xr::forget_runtime_created_instance(instance);
  host<PFN_vkDestroyInstance>(instance, "vkDestroyInstance")(instance, alloc);
  std::lock_guard lock(state_lock);
  instances.erase(instance);
  invalidate_layer_procedures();
  std::erase_if(physicals, [&](auto& p) { return p.second == instance; });
}
bool same_gpu(VkInstance instance, VkPhysicalDevice physical) {
  const auto& shared = gfx::gpu_device();
  if (!shared.physical_device) return true;
  if (instance == shared.instance) return physical == shared.physical_device;
  bool core_ids = false, extension_ids = false;
  {
    std::lock_guard lock(state_lock);
    if (auto it = instances.find(instance); it != instances.end()) {
      core_ids = it->second.version >= VK_API_VERSION_1_1;
      const auto& extensions = it->second.extensions;
      extension_ids = extensions.contains("VK_KHR_get_physical_device_properties2") &&
          (extensions.contains("VK_KHR_external_memory_capabilities") ||
           extensions.contains("VK_KHR_external_fence_capabilities") ||
           extensions.contains("VK_KHR_external_semaphore_capabilities"));
    }
  }
  // A non-null loader procedure does not enable Vulkan 1.1 or its ID pNext
  // structure on a 1.0 instance. Khronos vkGetPhysicalDeviceProperties2 and
  // VkPhysicalDeviceIDProperties require 1.1 or the corresponding KHR extensions.
  // UE4's extension-free 1.0 driver probe must use the 1.0 properties below.
  auto query = core_ids || extension_ids ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      loader()(instance, core_ids ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR")) : nullptr;
  auto shared_query = shared.api_version >= VK_API_VERSION_1_1 ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      loader()(shared.instance, "vkGetPhysicalDeviceProperties2")) : nullptr;
  if (query && shared_query) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceIDProperties shared_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    VkPhysicalDeviceProperties2 sp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &shared_id};
    query(physical, &p);
    shared_query(shared.physical_device, &sp);
    return std::memcmp(id.deviceUUID, shared_id.deviceUUID, VK_UUID_SIZE) == 0;
  }
  // Vulkan 1.0 cannot disambiguate identical adapters; reject ambiguity rather
  // than accidentally binding an XR session to a different physical GPU.
  VkPhysicalDeviceProperties p{}, sp{};
  reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(loader()(instance, "vkGetPhysicalDeviceProperties"))(
      physical, &p);
  reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      loader()(shared.instance, "vkGetPhysicalDeviceProperties"))(shared.physical_device, &sp);
  return p.vendorID == sp.vendorID && p.deviceID == sp.deviceID &&
         std::memcmp(p.pipelineCacheUUID, sp.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}
// Two installed Vulkan drivers can both offer one GPU: an AMD PC with the
// discrete card's driver and the integrated GPU's driver listed the RX 9070 XT
// twice with one device UUID, and H3VR2 got no VR session ("selected GPU is
// ambiguous"). Entries with the shared device's UUID are that one GPU: keep the
// one with the shared device's driver (driverUUID), else the first. Without
// device UUIDs (Vulkan 1.0) identical adapters stay ambiguous.
std::vector<VkPhysicalDevice> same_gpu_one_driver(VkInstance instance, std::vector<VkPhysicalDevice> values) {
  const auto& shared = gfx::gpu_device();
  bool ids = false;
  {
    std::lock_guard lock(state_lock);
    if (auto it = instances.find(instance); it != instances.end()) {
      const auto& extensions = it->second.extensions;
      ids = it->second.version >= VK_API_VERSION_1_1 ||
            (extensions.contains("VK_KHR_get_physical_device_properties2") &&
             (extensions.contains("VK_KHR_external_memory_capabilities") ||
              extensions.contains("VK_KHR_external_fence_capabilities") ||
              extensions.contains("VK_KHR_external_semaphore_capabilities")));
    }
  }
  if (!ids || shared.api_version < VK_API_VERSION_1_1) return values;
  std::uint32_t version = VK_API_VERSION_1_0;
  {
    std::lock_guard lock(state_lock);
    if (auto it = instances.find(instance); it != instances.end()) version = it->second.version;
  }
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(loader()(
      instance, version >= VK_API_VERSION_1_1 ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR"));
  auto shared_query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      loader()(shared.instance, "vkGetPhysicalDeviceProperties2"));
  if (!query || !shared_query) return values;
  // Images shared with the host device need the same driver (driverUUID).
  VkPhysicalDeviceIDProperties wanted_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 wanted{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &wanted_id};
  shared_query(shared.physical_device, &wanted);
  auto chosen = values.front();
  for (auto p : values) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 candidate{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    query(p, &candidate);
    if (std::memcmp(id.driverUUID, wanted_id.driverUUID, VK_UUID_SIZE) == 0) {
      chosen = p;
      break;
    }
  }
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true))
    log::warn("vulkan", "{} Vulkan drivers offer the shared GPU ({}); using the one with the shared device's driver",
              values.size(), wanted.properties.deviceName);
  return {chosen};
}
// Called with state_lock held. A physical handle may have been adopted from
// another instance with different API version or extension visibility.
void register_physical(VkInstance instance, VkPhysicalDevice physical) {
  auto& owner = physicals[physical];
  if (owner == instance) return;
  owner = instance;
  invalidate_layer_procedures();
}
VkResult VKAPI_CALL enumerate_physicals(VkInstance instance, std::uint32_t* count, VkPhysicalDevice* out) {
  auto f = host<PFN_vkEnumeratePhysicalDevices>(instance, "vkEnumeratePhysicalDevices");
  std::vector<VkPhysicalDevice> values;
  // VK_INCOMPLETE from the host still lists valid handles (gfx/vulkan_enumerate.h).
  if (auto r = gfx::enumerate_vulkan(values, [&](std::uint32_t* n, VkPhysicalDevice* p) { return f(instance, n, p); });
      r < 0) {
    if (count) *count = 0;
    return r;
  }
  std::erase_if(values, [&](auto p) { return !same_gpu(instance, p); });
  if (values.size() > 1 && gfx::gpu_device().physical_device) values = same_gpu_one_driver(instance, std::move(values));
  if (values.size() > 1 && gfx::gpu_device().physical_device) {
    log::error("vulkan", "selected GPU is ambiguous without a unique device UUID");
    if (count) *count = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  {
    std::lock_guard lock(state_lock);
    for (auto p : values) register_physical(instance, p);
  }
  return enumerate(values, count, out);
}
VkResult VKAPI_CALL enumerate_groups(VkInstance instance, std::uint32_t* count,
                                     VkPhysicalDeviceGroupProperties* out) {
  std::vector<VkPhysicalDevice> selected;
  if (auto r = gfx::enumerate_vulkan(
          selected, [&](std::uint32_t* n, VkPhysicalDevice* p) { return enumerate_physicals(instance, n, p); });
      r < 0)
    return r;
  std::vector<VkPhysicalDeviceGroupProperties> groups;
  for (auto p : selected) {
    VkPhysicalDeviceGroupProperties group{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES};
    group.physicalDeviceCount = 1;
    group.physicalDevices[0] = p;
    groups.push_back(group);
  }
  // This broker exposes only its selected adapter. A single physical device is
  // always a valid logical-device configuration, including in a linked group.
  if (!out) return enumerate(groups, count, out);
  auto written = std::min(*count, static_cast<std::uint32_t>(groups.size()));
  for (std::uint32_t i = 0; i < written; ++i) {
    out[i].physicalDeviceCount = 1;
    out[i].physicalDevices[0] = groups[i].physicalDevices[0];
    out[i].subsetAllocation = VK_FALSE;
  }
  *count = written;
  return written < groups.size() ? VK_INCOMPLETE : VK_SUCCESS;
}
// Whether the GPU reads a one-layer shading-rate view layered in a multiview
// pass (rate_layer_probe.cpp), on a GPU without layered rate attachments. Once
// per driver: a result in the probe cache stands until the driver changes.
bool rates_read_next_layer(VkPhysicalDevice physical, VkDevice device, const VkDeviceCreateInfo& info) try {
  auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      raw_physical_proc(physical, "vkGetPhysicalDeviceProperties2"));
  if (!get) return false;
  VkPhysicalDeviceFragmentShadingRatePropertiesKHR rates{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR};
  VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &rates};
  get(physical, &properties);
  if (rates.layeredShadingRateAttachments) return false;
  const auto& p = properties.properties;
  const auto directory = gpu_probe_cache_directory();
  const auto file = directory.empty() ? std::filesystem::path{}
                                      : rate_layer_probe_file(directory, p.vendorID, p.deviceID, p.driverVersion);
  auto probe = file.empty() ? RateLayerProbe::unavailable : cached_rate_layer_probe(file);
  const bool cached = probe != RateLayerProbe::unavailable;
  double milliseconds = 0;
  if (!cached) {
    probe = probe_rate_layers(physical, device, std::span(info.pQueueCreateInfos, info.queueCreateInfoCount),
                              gfx::foveation::rate_texel_size(rates), &milliseconds);
    if (!file.empty()) cache_rate_layer_probe(file, probe);
  }
  if (probe != RateLayerProbe::unavailable)
    log::info("vulkan", "Shading-rate layer probe ({}): view 1 read {} on {}",
              cached ? std::string("cached") : std::format("{:.1f} ms", milliseconds),
              probe == RateLayerProbe::next_layer ? "the one-layer view's next layer" : "the view's own layer",
              p.deviceName);
  return probe == RateLayerProbe::next_layer;
} catch (...) {
  return false;
}
// Enable addresses for Venture's private texture buffers on the host copy
// only. A device can already have the feature in either of two structures.
struct TextureAddressRequest {
  VkPhysicalDeviceBufferDeviceAddressFeatures features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
  VkBool32* existing{};
  const char* proc{};
  bool added_feature{}, added_extension{}, added_group{};

  void enable(VkPhysicalDevice physical, std::uint32_t version, PFN_vkGetPhysicalDeviceFeatures2 query,
              bool has_khr, VkDeviceCreateInfo& info, std::vector<const char*>& names) {
    if (!query || texture_push_override().has_value()) return;
    if (std::ranges::find(names, std::string_view(VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME)) != names.end()) return;
    auto* head = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(info.pNext));
    for (auto* p = head; p; p = p->pNext) {
      if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT) return;
      // Multiple physical devices also require bufferDeviceAddressMultiDevice.
      if (p->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO &&
          reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(p)->physicalDeviceCount > 1) return;
      if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
        existing = &reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(p)->bufferDeviceAddress;
      if (p->sType == features.sType)
        existing = &reinterpret_cast<VkPhysicalDeviceBufferDeviceAddressFeatures*>(p)->bufferDeviceAddress;
    }
    VkPhysicalDeviceProperties properties{};
    host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
    const auto api = std::min(properties.apiVersion, version);
    if (properties.apiVersion < VK_API_VERSION_1_1 || (api < VK_API_VERSION_1_2 && !has_khr)) return;
    VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features};
    query(physical, &supported);
    if (!features.bufferDeviceAddress) return;
    added_feature = !existing || !*existing;
    if (existing) {
      *existing = VK_TRUE;
    } else {
      features.bufferDeviceAddressCaptureReplay = features.bufferDeviceAddressMultiDevice = VK_FALSE;
      features.pNext = const_cast<void*>(info.pNext);
      info.pNext = &features;
    }
    proc = api >= VK_API_VERSION_1_2 ? "vkGetBufferDeviceAddress" : "vkGetBufferDeviceAddressKHR";
    constexpr std::string_view extension = VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
    constexpr std::string_view group = VK_KHR_DEVICE_GROUP_EXTENSION_NAME;
    added_group = api < VK_API_VERSION_1_1 && std::ranges::find(names, group) == names.end();
    if (added_group) names.push_back(group.data());
    added_extension = api < VK_API_VERSION_1_2 && std::ranges::find(names, extension) == names.end();
    if (added_extension) names.push_back(extension.data());
  }

  void remove(VkDeviceCreateInfo& info, std::vector<const char*>& names) {
    if (existing) *existing = VK_FALSE;
    else info.pNext = features.pNext;
    if (added_extension) std::erase(names, std::string_view(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME));
    if (added_group) std::erase(names, std::string_view(VK_KHR_DEVICE_GROUP_EXTENSION_NAME));
    proc = nullptr;
  }
};
TexturePipelineOptions choose_texture_pipeline_options(VkPhysicalDevice physical,
                                                       const VkPhysicalDeviceProperties& properties,
                                                       const VkDeviceCreateInfo& host_info) {
  if (properties.vendorID != 0x1002 || properties.apiVersion < VK_API_VERSION_1_3) return {};
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      raw_physical_proc(physical, "vkGetPhysicalDeviceProperties2"));
  if (!query) return {};
  VkPhysicalDeviceSubgroupSizeControlProperties sizes{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
  VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, &sizes};
  VkPhysicalDeviceProperties2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
  query(physical, &info);
  if (driver.driverID != VK_DRIVER_ID_AMD_PROPRIETARY && driver.driverID != VK_DRIVER_ID_AMD_OPEN_SOURCE) return {};

  // XGL can reuse a compute register map from another device layout,
  // shifting even the two halves of a texture buffer address. Dynamic
  // vertex input and graphics libraries share one reserved word. Transform
  // feedback reserves a separate word in the compact layout.
  const std::span names(host_info.ppEnabledExtensionNames, host_info.enabledExtensionCount);
  const auto enabled = [&](std::string_view name) { return std::ranges::find(names, name) != names.end(); };
  const bool vertex = enabled(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
  const bool library = enabled(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
  const bool xfb = enabled(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
  const std::uint32_t layout = (vertex || library ? 1u : 0u) | (xfb ? 2u : 0u);
  log::info("facts", "AMD texture pipeline layout {} (dynamic vertex input={}, graphics pipeline library={}, "
                     "transform feedback={})", layout, vertex, library, xfb);

  // With 32 invocations per group, LLPC for Navi 48 can keep the ASTC block
  // in one wave32 and use fewer scalar registers for BC7 and ETC2. Other GPU
  // families can use more vector registers. No subgroup feature is enabled,
  // and correct output does not depend on the driver's choice of wave size.
  const bool small = properties.deviceID == 0x7550 && driver.driverID == VK_DRIVER_ID_AMD_PROPRIETARY &&
      sizes.minSubgroupSize == 32 && (sizes.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT);
  return {small, layout};
}
VkResult create_device_impl(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                            const VkAllocationCallbacks* alloc, VkDevice* out, bool xr) {
  if (!info || !out) return VK_ERROR_INITIALIZATION_FAILED;
  *out = VK_NULL_HANDLE;
  if (!xr && !allowed_names(info->enabledExtensionCount, info->ppEnabledExtensionNames))
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  auto f = host<PFN_vkCreateDevice>(physical, "vkCreateDevice");
  auto copy = *info;
  std::vector<const char*> names;
  std::set<std::string_view> unique_names;
  auto enumerate_host = host<PFN_vkEnumerateDeviceExtensionProperties>(physical, "vkEnumerateDeviceExtensionProperties");
  const auto host_extensions = extensions([&](auto n, auto p) { return enumerate_host(physical, nullptr, n, p); });
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const char* guest = info->ppEnabledExtensionNames[i];
    if (emulated_wsi_extension(guest)) continue;  // wsi.cpp, without the host
    if (std::string_view(guest) == VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME && emulated_density_maps(physical))
      continue;
    if (std::string_view(guest) == VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME && !host_astc_hdr(physical))
      continue;  // Decoded to FP16 (texture.cpp).
    auto* name = hardware_buffer_extension(guest) ? hardware_buffer_host_extension(guest)
                                                  : external_host_extension(guest);
    if (!name) continue;
    // SYNC_FD objects are runtime sync files; the host extension is optional.
    if (sync_fd_extension(guest) &&
        !std::ranges::any_of(host_extensions, [&](auto& e) { return std::string_view(e.extensionName) == name; }))
      continue;
    if (unique_names.insert(name).second) names.push_back(name);
  }
  std::vector<std::string> required;
  if (!native_xr_extensions(true, xr, required)) return VK_ERROR_INITIALIZATION_FAILED;
  for (const auto& name : required)
    if (unique_names.insert(name).second) names.push_back(name.c_str());
  if (std::ranges::any_of(host_extensions, [](const auto& e) {
        return std::string_view(e.extensionName) == VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME;
      }) && unique_names.insert(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME).second)
    names.push_back(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
  copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  copy.ppEnabledExtensionNames = names.data();
  VkPhysicalDeviceFeatures features{};
  if (info->pEnabledFeatures) {
    features = *info->pEnabledFeatures;
    auto r = host_texture_features(physical, features);
    if (r != VK_SUCCESS) return r;
    copy.pEnabledFeatures = &features;
  }
  Chain chain;
  copy.pNext = chain.translate(info->pNext);
  if (chain.result() != VK_SUCCESS) return chain.result();
  host_astc_hdr_features(physical, copy.pNext);
  if (emulated_density_maps(physical))
    for (auto** link = reinterpret_cast<VkBaseOutStructure**>(const_cast<void**>(&copy.pNext)); *link;) {
      if ((*link)->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT)
        *link = (*link)->pNext;
      else
        link = &(*link)->pNext;
    }
  bool buffer_update_after_bind = false;
  VkPhysicalDeviceFeatures2* base_features{};
  VkPhysicalDeviceRobustness2FeaturesEXT* requested_robust2{};
  VkPhysicalDeviceImageRobustnessFeatures* requested_image{};
  VkPhysicalDeviceVulkan13Features* requested_v13{};
  for (auto* next = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(copy.pNext)); next;
       next = next->pNext) {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
      base_features = reinterpret_cast<VkPhysicalDeviceFeatures2*>(next);
      auto r = host_texture_features(physical, base_features->features);
      if (r != VK_SUCCESS) return r;
    }
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES) {
      const auto& d = *reinterpret_cast<const VkPhysicalDeviceDescriptorIndexingFeatures*>(next);
      buffer_update_after_bind |= d.descriptorBindingUniformBufferUpdateAfterBind || d.descriptorBindingStorageBufferUpdateAfterBind ||
          d.descriptorBindingUniformTexelBufferUpdateAfterBind || d.descriptorBindingStorageTexelBufferUpdateAfterBind;
    }
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
      const auto& d = *reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(next);
      buffer_update_after_bind |= d.descriptorBindingUniformBufferUpdateAfterBind || d.descriptorBindingStorageBufferUpdateAfterBind ||
          d.descriptorBindingUniformTexelBufferUpdateAfterBind || d.descriptorBindingStorageTexelBufferUpdateAfterBind;
    }
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)
      requested_robust2 = reinterpret_cast<VkPhysicalDeviceRobustness2FeaturesEXT*>(next);
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES)
      requested_image = reinterpret_cast<VkPhysicalDeviceImageRobustnessFeatures*>(next);
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
      requested_v13 = reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(next);
    if ((next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES &&
         reinterpret_cast<VkPhysicalDeviceVulkan14Features*>(next)->hostImageCopy) ||
        (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES &&
         reinterpret_cast<VkPhysicalDeviceHostImageCopyFeatures*>(next)->hostImageCopy))
      return VK_ERROR_FEATURE_NOT_PRESENT;
  }
  if (!info->pEnabledFeatures && !base_features) {
    if (auto r = host_texture_features(physical, features); r != VK_SUCCESS) return r;
    copy.pEnabledFeatures = &features;
  }
  // A private sparse/compute queue lets first-use initialization wait for
  // completed texture producers without waiting for unrelated guest work.
  VkPhysicalDeviceFeatures native_features{};
  host<PFN_vkGetPhysicalDeviceFeatures>(physical, "vkGetPhysicalDeviceFeatures")(physical, &native_features);
  std::uint32_t family_count = 0;
  const auto family_loader = loader();
  auto family_query = host<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(physical,
      "vkGetPhysicalDeviceQueueFamilyProperties");
  family_query(physical, &family_count, nullptr);
  std::vector<VkQueueFamilyProperties> families(family_count);
  family_query(physical, &family_count, families.data());
  // VENTURE_VULKAN_GRAPHICS_QUEUES=<n> (diagnostic): use at most n queues of
  // each graphics family, as on AMD and RADV (one), so their shared-queue and
  // private texture queue placement can be reproduced on other GPUs.
  static const std::uint32_t graphics_queue_limit = [] {
    const char* value = venture::environment::getenv("VENTURE_VULKAN_GRAPHICS_QUEUES");
    const long n = value ? std::strtol(value, nullptr, 10) : 0;
    return n > 0 ? static_cast<std::uint32_t>(n) : 0u;
  }();
  if (graphics_queue_limit)
    for (auto& family : families)
      if (family.queueFlags & VK_QUEUE_GRAPHICS_BIT) family.queueCount = std::min(family.queueCount, graphics_queue_limit);
  // Quest's Adreno offers three graphics queues and titles request them
  // without checking (HITMAN: 3 on family 0); RADV offers one. Create what the
  // host has; the extra guest queues share those host queues, whose
  // submissions are serialized by the shared-queue dispatcher. It retains
  // future timeline waits until their producers can enter the native FIFO.
  std::vector<VkDeviceQueueCreateInfo> fitted_queues;
  std::map<std::uint32_t, std::uint32_t> shared_queues;
  for (std::uint32_t i = 0; i < copy.queueCreateInfoCount; ++i) {
    const auto& queue = copy.pQueueCreateInfos[i];
    if (queue.queueFamilyIndex >= families.size() ||
        queue.queueCount <= families[queue.queueFamilyIndex].queueCount) continue;
    if (fitted_queues.empty()) fitted_queues.assign(copy.pQueueCreateInfos, copy.pQueueCreateInfos + copy.queueCreateInfoCount);
    fitted_queues[i].queueCount = families[queue.queueFamilyIndex].queueCount;
    shared_queues[queue.queueFamilyIndex] = fitted_queues[i].queueCount;
    log::warn("vulkan", "Guest requested {} queues in family {}; the host has {}, which the others share",
              queue.queueCount, queue.queueFamilyIndex, fitted_queues[i].queueCount);
  }
  if (!fitted_queues.empty()) {
    copy.pQueueCreateInfos = fitted_queues.data();
    // Only a device with timeline semaphores can wait before a signal is submitted.
    bool timeline = false;
    for (auto* next = static_cast<const VkBaseInStructure*>(copy.pNext); next; next = next->pNext) {
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
        timeline |= reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(next)->timelineSemaphore;
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
        timeline |= reinterpret_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(next)->timelineSemaphore;
    }
    log::warn("vulkan", "Guest timeline semaphores on shared queues: {}", timeline ? "enabled" : "not enabled");
  }
  // Protected command streams cannot use the ordinary shared-queue broker.
  // Preserve native protected support on devices that need no queue sharing.
  if (!shared_queues.empty()) {
    for (std::uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
      if (info->pQueueCreateInfos[i].flags & VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    for (auto* node = static_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext)
      if ((node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES &&
           reinterpret_cast<const VkPhysicalDeviceProtectedMemoryFeatures*>(node)->protectedMemory) ||
          (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES &&
           reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(node)->protectedMemory))
        return VK_ERROR_FEATURE_NOT_PRESENT;
  }
  std::vector<VkDeviceQueueCreateInfo> native_queues;
  std::vector<float> private_priorities;
  std::optional<std::pair<std::uint32_t, std::uint32_t>> private_queue;
  if (native_features.sparseBinding &&
      (native_features.sparseResidencyImage2D || native_features.sparseResidencyImage3D)) {
    private_queue = private_texture_queue(families,
        {copy.pQueueCreateInfos, copy.queueCreateInfoCount});
    if (private_queue) {
      native_queues.assign(copy.pQueueCreateInfos, copy.pQueueCreateInfos + copy.queueCreateInfoCount);
      auto existing = std::ranges::find_if(native_queues, [&](const auto& queue) {
        return !queue.flags && queue.queueFamilyIndex == private_queue->first;
      });
      if (existing != native_queues.end()) {
        private_priorities.assign(existing->pQueuePriorities,
            existing->pQueuePriorities + existing->queueCount);
        private_priorities.push_back(0.5f);
        existing->queueCount++;
        existing->pQueuePriorities = private_priorities.data();
      } else {
        private_priorities.push_back(0.5f);
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueFamilyIndex = private_queue->first;
        queue.queueCount = 1;
        queue.pQueuePriorities = private_priorities.data();
        native_queues.push_back(queue);
      }
      copy.queueCreateInfoCount = static_cast<std::uint32_t>(native_queues.size());
      copy.pQueueCreateInfos = native_queues.data();
      auto enable = [&](VkPhysicalDeviceFeatures& enabled) {
        enabled.sparseBinding = VK_TRUE;
        enabled.sparseResidencyImage2D = native_features.sparseResidencyImage2D;
        enabled.sparseResidencyImage3D = native_features.sparseResidencyImage3D;
      };
      bool feature_chain = false;
      for (auto* node = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(copy.pNext));
           node; node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) continue;
        enable(reinterpret_cast<VkPhysicalDeviceFeatures2*>(node)->features);
        feature_chain = true;
      }
      if (!feature_chain) { enable(features); copy.pEnabledFeatures = &features; }
    }
  }
  // Unity/HLSL compute shaders declare storage images Rgba32f while binding
  // R16G16B16A16_SFLOAT or B10G11R11_UFLOAT views; such loads and stores are
  // undefined and differ between hosts. With the formatless features enabled,
  // create_shader declares them Unknown so every host follows the view format.
  const bool formatless = storage_format_rewrite_enabled() &&
      native_features.shaderStorageImageReadWithoutFormat && native_features.shaderStorageImageWriteWithoutFormat;
  // With VK_KHR_format_feature_flags2 (core in 1.3) the host also says per
  // format whether storage access without a declared format works. A storage
  // format lacking it keeps its declarations as the guest wrote them: making
  // them Unknown would break shaders whose views do match.
  std::vector<std::uint32_t> formatless_keep;
  if (formatless) {
    VkPhysicalDeviceProperties properties{};
    host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
    const bool flags2 = properties.apiVersion >= VK_API_VERSION_1_3 || std::ranges::any_of(host_extensions,
        [](const auto& e) { return std::string_view(e.extensionName) == VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME; });
    // A 1.0 game instance has only the KHR alias (lavapipe's loader dispatch is null for the core name).
    auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(
        raw_physical_proc(physical, "vkGetPhysicalDeviceFormatProperties2"));
    std::string kept;
    for (std::uint32_t declared = 1; flags2 && query && declared < 64; ++declared) {
      const auto format = storage_image_format(declared);
      if (format == VK_FORMAT_UNDEFINED) continue;
      VkFormatProperties3 features3{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
      VkFormatProperties2 features2{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &features3};
      query(physical, format, &features2);
      constexpr VkFormatFeatureFlags2 without = VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                                                VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
      const auto supported = features3.optimalTilingFeatures;
      if ((supported & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) && (supported & without) != without) {
        formatless_keep.push_back(declared);
        kept += (kept.empty() ? "" : ", ") + std::to_string(int(format));
      }
    }
    if (!kept.empty())
      log::info("vulkan", "Storage images of VkFormat {} keep their declared format: the host lacks storage "
                "access without a format for them", kept);
  }
  if (formatless) {
    auto enable = [](VkPhysicalDeviceFeatures& enabled) {
      enabled.shaderStorageImageReadWithoutFormat = VK_TRUE;
      enabled.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    };
    bool feature_chain = false;
    for (auto* node = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(copy.pNext));
         node; node = node->pNext) {
      if (node->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) continue;
      enable(reinterpret_cast<VkPhysicalDeviceFeatures2*>(node)->features);
      feature_chain = true;
    }
    if (!feature_chain) { enable(features); copy.pEnabledFeatures = &features; }
  }
  if (venture::environment::getenv("VENTURE_TRACE_VULKAN"))
    log::info("vulkan-robustness", "Guest requested buffer={} buffer2={} image={} image2={} nullDescriptor={}",
        bool(base_features ? base_features->features.robustBufferAccess : features.robustBufferAccess),
        bool(requested_robust2 && requested_robust2->robustBufferAccess2),
        bool((requested_image && requested_image->robustImageAccess) || (requested_v13 && requested_v13->robustImageAccess)),
        bool(requested_robust2 && requested_robust2->robustImageAccess2),
        bool(requested_robust2 && requested_robust2->nullDescriptor));
  VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
  PFN_vkGetPhysicalDeviceFeatures2 query_features{};
  bool legacy_external_memory = false, legacy_groups = false;
  std::uint32_t instance_version{};
  VkInstance host_instance{};
  {
    std::lock_guard lock(state_lock);
    auto pi = physicals.find(physical);
    host_instance = pi != physicals.end() ? pi->second : gfx::gpu_device().instance;
    auto ii = instances.find(host_instance);
    legacy_external_memory = ii != instances.end() && ii->second.host_external_memory;
    legacy_groups = ii != instances.end() && ii->second.host_device_groups;
    instance_version = ii != instances.end() ? ii->second.version : gfx::gpu_device().api_version;
    const bool core = ii != instances.end() ? ii->second.version >= VK_API_VERSION_1_1
                                           : gfx::gpu_device().api_version >= VK_API_VERSION_1_1;
    const bool khr = ii != instances.end() && (ii->second.host_properties2 ||
        ii->second.extensions.contains(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));
    if (core || khr)
      query_features = host<PFN_vkGetPhysicalDeviceFeatures2>(physical,
          core ? "vkGetPhysicalDeviceFeatures2" : "vkGetPhysicalDeviceFeatures2KHR");
  }
  if (query_features && std::ranges::any_of(host_extensions, [](const auto& e) {
        return std::string_view(e.extensionName) == VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
      })) {
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fault};
    query_features(physical, &query);
  }
  const bool fault_enabled = fault.deviceFault;
  VkPhysicalDeviceRobustness2FeaturesEXT robust2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
  VkPhysicalDeviceImageRobustnessFeatures image_robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES};
  // Games built for Quest can read past a buffer or image: Adreno returns zeros, a PC GPU
  // without robustness takes a page fault and loses the device (H3VR2 on AMD when an NPC
  // is shot). On by default; VENTURE_VULKAN_ROBUST_ACCESS=0 turns it off. Preserve
  // guest-requested features when off, and keep internal extensions and feature changes
  // out of guest capabilities.
  if (const auto* setting = venture::environment::getenv("VENTURE_VULKAN_ROBUST_ACCESS"); !setting || std::string_view(setting) != "0") {
    VkPhysicalDeviceFeatures supported{};
    host<PFN_vkGetPhysicalDeviceFeatures>(physical, "vkGetPhysicalDeviceFeatures")(physical, &supported);
    auto& enabled = base_features ? base_features->features : features;
    // VUID-VkDeviceCreateInfo-robustBufferAccess-10247: enabling robustness
    // must not make the guest's update-after-bind feature combination invalid.
    if (buffer_update_after_bind && query_features) {
      VkPhysicalDeviceDescriptorIndexingProperties indexing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
      VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &indexing};
      auto query_properties = host<PFN_vkGetPhysicalDeviceProperties2>(physical,
          instance_version >= VK_API_VERSION_1_1 ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR");
      if (query_properties) query_properties(physical, &properties);
      if (!indexing.robustBufferAccessUpdateAfterBind) supported.robustBufferAccess = VK_FALSE;
    }
    auto has_extension = [&](const char* name) {
      return std::ranges::any_of(host_extensions, [&](const auto& e) { return std::string_view(e.extensionName) == name; });
    };
    VkPhysicalDeviceProperties properties{};
    host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
    // A GPU whose out-of-bounds accesses are already bounded without any
    // robustness feature (VK_EXT_pipeline_robustness defaults: Turnip on the
    // Steam Frame's Adreno) only pays for the features: robustBufferAccess2
    // adds bounds checks to its shaders. Venture adds what the GPU lacks.
    bool default_buffers = false, default_images = false;
    if (query_features && (has_extension(VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME) ||
                           (instance_version >= VK_API_VERSION_1_4 && properties.apiVersion >= VK_API_VERSION_1_4))) {
      VkPhysicalDevicePipelineRobustnessPropertiesEXT defaults{
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_PROPERTIES_EXT};
      VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &defaults};
      auto query_properties = host<PFN_vkGetPhysicalDeviceProperties2>(physical,
          instance_version >= VK_API_VERSION_1_1 ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR");
      if (query_properties) {
        query_properties(physical, &properties2);
        const auto bounded = [](VkPipelineRobustnessBufferBehaviorEXT b) {
          return b == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT ||
                 b == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT;
        };
        default_buffers = bounded(defaults.defaultRobustnessStorageBuffers) &&
                          bounded(defaults.defaultRobustnessUniformBuffers) &&
                          bounded(defaults.defaultRobustnessVertexInputs);
        default_images = defaults.defaultRobustnessImages == VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_EXT ||
                         defaults.defaultRobustnessImages == VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_2_EXT;
      }
    }
    if (!default_buffers) enabled.robustBufferAccess |= supported.robustBufferAccess;
    if (!base_features) copy.pEnabledFeatures = &features;
    const bool has_robust2 = query_features && has_extension(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    const bool has_image = query_features && (has_extension(VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME) ||
        (instance_version >= VK_API_VERSION_1_3 && properties.apiVersion >= VK_API_VERSION_1_3));
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (has_robust2) { robust2.pNext = query.pNext; query.pNext = &robust2; }
    if (has_image) { image_robust.pNext = query.pNext; query.pNext = &image_robust; }
    if (query.pNext) query_features(physical, &query);
    auto add_extension = [&](const char* name) {
      if (unique_names.insert(name).second) names.push_back(name);
    };
    // robustBufferAccess2 requires robustBufferAccess (VUID-04000).
    robust2.robustBufferAccess2 &= enabled.robustBufferAccess;
    if (default_buffers) robust2.robustBufferAccess2 = VK_FALSE;
    if (default_images) {
      robust2.robustImageAccess2 = VK_FALSE;
      image_robust.robustImageAccess = VK_FALSE;
    }
    if (has_robust2 && (robust2.robustBufferAccess2 || robust2.robustImageAccess2)) {
      if (requested_robust2) {
        requested_robust2->robustBufferAccess2 |= robust2.robustBufferAccess2;
        requested_robust2->robustImageAccess2 |= robust2.robustImageAccess2;
      } else {
        robust2.nullDescriptor = VK_FALSE;
        robust2.pNext = const_cast<void*>(copy.pNext);
        copy.pNext = &robust2;
      }
      add_extension(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    }
    if (has_image && image_robust.robustImageAccess) {
      if (requested_v13) requested_v13->robustImageAccess = VK_TRUE;
      else if (requested_image) requested_image->robustImageAccess = VK_TRUE;
      else {
        image_robust.pNext = const_cast<void*>(copy.pNext);
        copy.pNext = &image_robust;
      }
      if (has_extension(VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME))
        add_extension(VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME);
    }
    log::info("vulkan-robustness", "GPU bounds checks enabled buffer={} buffer2={} image={} image2={}{}{}",
        bool(enabled.robustBufferAccess), bool(robust2.robustBufferAccess2),
        bool(image_robust.robustImageAccess), bool(robust2.robustImageAccess2),
        default_buffers ? "; the GPU bounds buffer accesses without them" : "",
        default_images ? "; the GPU bounds image accesses without them" : "");
  }
  // Unbound vertex bindings read zero, as on Quest. Without this, AMD's Windows
  // driver fetches a binding the guest never bound through a 0xdeadbeef-poisoned
  // descriptor and loses the device (issue 91/23). nullDescriptor costs nothing;
  // the texture layer binds VK_NULL_HANDLE to each vertex binding when a guest
  // graphics command buffer begins. VENTURE_VULKAN_NULL_DESCRIPTORS=0 opts out.
  VkPhysicalDeviceRobustness2FeaturesEXT null_robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
  std::uint32_t null_vertex_bindings = 0;
  const auto* null_setting = venture::environment::getenv("VENTURE_VULKAN_NULL_DESCRIPTORS");
  if (query_features && !(null_setting && std::string_view(null_setting) == "0")) {
    auto has_extension = [&](const char* name) {
      return std::ranges::any_of(host_extensions, [&](const auto& e) { return std::string_view(e.extensionName) == name; });
    };
    const char* robust_extension = has_extension(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) ? VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
        : has_extension(VK_KHR_ROBUSTNESS_2_EXTENSION_NAME) ? VK_KHR_ROBUSTNESS_2_EXTENSION_NAME : nullptr;
    VkPhysicalDeviceRobustness2FeaturesEXT supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    if (robust_extension) {
      VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &supported};
      query_features(physical, &query);
    }
    if (supported.nullDescriptor) {
      VkPhysicalDeviceRobustness2FeaturesEXT* existing{};
      for (auto* next = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(copy.pNext)); next;
           next = next->pNext)
        if (next->sType == null_robust.sType) existing = reinterpret_cast<VkPhysicalDeviceRobustness2FeaturesEXT*>(next);
      if (existing) existing->nullDescriptor = VK_TRUE;
      else {
        null_robust.nullDescriptor = VK_TRUE;
        null_robust.pNext = const_cast<void*>(copy.pNext);
        copy.pNext = &null_robust;
      }
      if (!unique_names.contains(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) &&
          !unique_names.contains(VK_KHR_ROBUSTNESS_2_EXTENSION_NAME) && unique_names.insert(robust_extension).second)
        names.push_back(robust_extension);
      VkPhysicalDeviceProperties properties{};
      host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
      null_vertex_bindings = std::min(properties.limits.maxVertexInputBindings, max_null_vertex_bindings);
    }
  }
  if (fault_enabled) {
    fault.deviceFaultVendorBinary = VK_FALSE;
    VkPhysicalDeviceFaultFeaturesEXT* existing{};
    for (auto* next = const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(copy.pNext)); next;
         next = next->pNext)
      if (next->sType == fault.sType) existing = reinterpret_cast<VkPhysicalDeviceFaultFeaturesEXT*>(next);
    if (existing) existing->deviceFault = VK_TRUE;
    else {
      fault.pNext = const_cast<void*>(copy.pNext);
      copy.pNext = &fault;
    }
    if (unique_names.insert(VK_EXT_DEVICE_FAULT_EXTENSION_NAME).second)
      names.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
  }
  VkPhysicalDeviceAddressBindingReportFeaturesEXT address_report{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT};
  if (address_log_device(host_extensions) && unique_names.insert(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME).second) {
    names.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
    address_report.reportAddressBinding = VK_TRUE;
    address_report.pNext = const_cast<void*>(copy.pNext);
    copy.pNext = &address_report;
  }
  // GPU fault breadcrumbs (fault_markers.cpp) wherever the driver offers them;
  // the opt-in per-draw breadcrumbs use every marker extension there is.
  auto fault_markers = fault_markers_for(host_extensions);
  bool checkpoints = breadcrumbs_enabled() && std::ranges::any_of(host_extensions, [](const auto& e) {
    return std::string_view(e.extensionName) == VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME;
  });
  // Per-draw markers that need no barriers, wherever the driver offers them.
  bool buffer_marker = breadcrumbs_enabled() && std::ranges::any_of(host_extensions, [](const auto& e) {
    return std::string_view(e.extensionName) == VK_AMD_BUFFER_MARKER_EXTENSION_NAME;
  });
  // Marker extensions Venture added, dropped again if the driver refuses them.
  std::vector<const char*> marker_names;
  for (const char* name : {checkpoints || fault_markers == FaultMarkers::checkpoints
                               ? VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME : nullptr,
                           buffer_marker || fault_markers == FaultMarkers::buffer_marker
                               ? VK_AMD_BUFFER_MARKER_EXTENSION_NAME : nullptr})
    if (name && unique_names.insert(name).second) {
      names.push_back(name);
      marker_names.push_back(name);
    }
  // ETC2/EAC and direct image decodes can push descriptors. The KHR
  // extension requires core 1.1 or KHR_get_physical_device_properties2.
  const bool texture_push = query_features && std::ranges::any_of(host_extensions, [](const auto& e) {
    return std::string_view(e.extensionName) == VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
  });
  if (texture_push && unique_names.insert(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME).second)
    names.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
  // XR Surface swapchains import decoded video pictures from the media
  // decoder's device on this GPU (gfx/shared_image.h). Host-only; enabling it
  // changes nothing else.
  const auto can_enable = [&](std::string_view name) {
    return std::ranges::any_of(host_extensions, [&](const auto& e) { return name == e.extensionName; });
  };
  constexpr const char* legacy_dependencies[] = {
      VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
      VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME};
  const bool shared_images = can_enable(gfx::shared_image_extension) &&
      (instance_version >= VK_API_VERSION_1_1 ||
       (legacy_external_memory && std::ranges::all_of(legacy_dependencies, can_enable)));
  if (shared_images) {
    if (instance_version < VK_API_VERSION_1_1)
      for (const auto* name : legacy_dependencies)
        if (unique_names.insert(name).second) names.push_back(name);
    if (unique_names.insert(gfx::shared_image_extension).second) names.push_back(gfx::shared_image_extension);
  }
  TextureAddressRequest addresses;
  const bool can_address = can_enable(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) &&
      (instance_version >= VK_API_VERSION_1_1 || (legacy_groups && can_enable(VK_KHR_DEVICE_GROUP_EXTENSION_NAME)));
  auto address_query = query_features;
  if (!address_query && can_address && legacy_groups)
    address_query = host<PFN_vkGetPhysicalDeviceFeatures2>(physical, "vkGetPhysicalDeviceFeatures2KHR");
  addresses.enable(physical, instance_version, address_query, can_address, copy, names);
  copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  copy.ppEnabledExtensionNames = names.data();
  const bool trace = venture::environment::getenv("VENTURE_TRACE_VULKAN") != nullptr;
  if (trace) {
    for (std::uint32_t i = 0; i < copy.enabledExtensionCount; ++i)
      log::info("vulkan-device", "Host device extension: {}", copy.ppEnabledExtensionNames[i]);
    for (auto* next = static_cast<const VkBaseInStructure*>(copy.pNext); next; next = next->pNext)
      log::info("vulkan-device", "Host device structure: {}", int(next->sType));
    for (std::uint32_t i = 0; i < copy.queueCreateInfoCount; ++i)
      log::info("vulkan-device", "Host queue family {} count {} flags {}", copy.pQueueCreateInfos[i].queueFamilyIndex,
                copy.pQueueCreateInfos[i].queueCount, copy.pQueueCreateInfos[i].flags);
    log::info("vulkan-device", "Host allocator {}", alloc != nullptr);
  }
  // Global queue priority (gfx/queue_priority.h).
  gfx::QueuePriority priority;
  if (gfx::apply_queue_priority(copy, host_extensions, priority) &&
      unique_names.insert(priority.extension).second) {
    names.push_back(priority.extension);
    copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
    copy.ppEnabledExtensionNames = names.data();
  }
  // Foveated rendering's shading-rate attachments (gfx/foveation_vulkan.h).
  gfx::foveation::DeviceAdditions foveated;
  gfx::foveation::add_to_device(loader(), host_instance, physical, copy, foveated);
  gfx::LibraryRequest library_request;
  bool libraries = false;
  if (gfx::pipeline_libraries_requested() && gfx::async_pipeline_extensions_allowed(unique_names) && query_features) {
    auto library_properties = host<PFN_vkGetPhysicalDeviceProperties2>(physical,
        instance_version >= VK_API_VERSION_1_1 ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR");
    libraries = library_request.enable(physical, query_features, library_properties, host_extensions, foveated.info);
  }
  auto r = f(physical, libraries ? &library_request.info : &foveated.info, alloc, out);
  if (libraries && r != VK_SUCCESS) {
    log::warn("vulkan-device", "vkCreateDevice returned {} with shader libraries, retrying without them", int(r));
    libraries = false;
    r = f(physical, &foveated.info, alloc, out);
  }
  if (priority.applied && r != VK_SUCCESS) {
    log::warn("vulkan-device", "Queue priority {}: vkCreateDevice returned {}; creating the device without it",
              gfx::queue_priority_name(priority.level), int(r));
    gfx::drop_queue_priority(copy, names, priority);
    gfx::foveation::add_to_device(loader(), host_instance, physical, copy, foveated);
    r = f(physical, &foveated.info, alloc, out);
  } else if (priority.applied && r == VK_SUCCESS)
    log::info("vulkan-device", "Queue priority {} granted ({})", gfx::queue_priority_name(priority.level),
              priority.extension);
  if ((r == VK_ERROR_EXTENSION_NOT_PRESENT || r == VK_ERROR_FEATURE_NOT_PRESENT) && !marker_names.empty()) {
    // Diagnostics never cost the game its device.
    log::warn("vulkan", "vkCreateDevice returned {} with GPU breadcrumb extensions; creating it without them", int(r));
    std::erase_if(names, [&](const char* n) { return std::ranges::find(marker_names, n) != marker_names.end(); });
    copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
    copy.ppEnabledExtensionNames = names.data();
    fault_markers = FaultMarkers::none;
    checkpoints = buffer_marker = false;
    gfx::foveation::add_to_device(loader(), host_instance, physical, copy, foveated);
    r = f(physical, &foveated.info, alloc, out);
  }
  if ((r == VK_ERROR_EXTENSION_NOT_PRESENT || r == VK_ERROR_FEATURE_NOT_PRESENT) && addresses.added_feature) {
    log::warn("vulkan", "vkCreateDevice returned {} with texture buffer addresses; retrying with descriptors", int(r));
    addresses.remove(copy, names);
    copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
    copy.ppEnabledExtensionNames = names.data();
    gfx::foveation::add_to_device(loader(), host_instance, physical, copy, foveated);
    r = f(physical, &foveated.info, alloc, out);
  }
  if (trace) log::info("vulkan-device", "Host vkCreateDevice returned {}", int(r));
  if (r != VK_SUCCESS) {
    guest_device_create_failure.store(int(r), std::memory_order_relaxed);
    log::error("vulkan", "vkCreateDevice returned {}", int(r));
    for (std::uint32_t i = 0; i < copy.enabledExtensionCount; ++i)
      log::error("vulkan", "Requested device extension: {}", copy.ppEnabledExtensionNames[i]);
    for (auto* next = static_cast<const VkBaseInStructure*>(copy.pNext); next; next = next->pNext)
      log::error("vulkan", "Requested device feature structure: {}", int(next->sType));
  }
  if (r == VK_SUCCESS) {
    try {
      adopt_device(physical, *out, *info, alloc != nullptr, shared_queues);
      const auto texture_address = addresses.proc
          ? reinterpret_cast<PFN_vkGetBufferDeviceAddress>(raw_device_proc(*out, addresses.proc)) : nullptr;
      choose_sampled_input_reads(physical, *out, *info, gpu_probe_cache_directory());
      {
        std::lock_guard lock(state_lock);
        auto& record = devices.at(*out);
        record.null_vertex_bindings = null_vertex_bindings;
        record.texture_buffer_address = texture_address;
        if (record.procedure_loader == family_loader) record.pool_families = std::move(families);
        gfx::note_shared_image_device(*out, shared_images);
      }
      install_queue_facades(*out, *info, shared_queues);
    } catch (...) {
      const auto created = *out;
      forget_queue_facades(created);
      {
        std::lock_guard lock(state_lock);
        std::erase_if(queues, [&](const auto& q) { return q.second.device == created; });
        std::erase_if(children, [&](const auto& child) { return child.second == created; });
        devices.erase(created);
        device_registry_epoch.fetch_add(1, std::memory_order_release);
        invalidate_layer_procedures();
      }
      gfx::forget_device_queues(created);
      host<PFN_vkDestroyDevice>(physical, "vkDestroyDevice")(created, alloc);
      *out = VK_NULL_HANDLE;
      throw;
    }
    if (trace) log::info("vulkan-device", "Guest device adopted");
    if (private_queue) {
      VkQueue queue{};
      host<PFN_vkGetDeviceQueue>(*out, "vkGetDeviceQueue")(
          *out, private_queue->first, private_queue->second, &queue);
      gfx::register_queue(*out, queue);
      {
        std::lock_guard lock(state_lock);
        children[h2g(queue)] = *out;
        const auto& device = devices.at(*out);
        queues[queue] = {device.instance, device.physical, *out, private_queue->first,
            private_queue->second, gfx::queue_mutex(queue)};
      }
      configure_lazy_texture_device(*out, queue, private_queue->first, native_features);
    }
    {
      std::lock_guard lock(state_lock);
      devices.at(*out).fault_enabled = fault_enabled;
    }
    set_storage_without_format(*out, formatless, formatless_keep);
    if (venture::environment::getenv("VENTURE_TRACE_VULKAN"))
      log::info("vulkan-fault", "Host device fault diagnostics enabled={}", fault_enabled);
    VkPhysicalDeviceProperties properties{};
    host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
    // Use the successful host request, including optional libraries and any retries.
    const auto texture_options = instance_version >= VK_API_VERSION_1_1
        ? choose_texture_pipeline_options(physical, properties, libraries ? library_request.info : foveated.info)
        : TexturePipelineOptions{};
    std::uint32_t version;
    {
      std::lock_guard lock(state_lock);
      auto& record = devices.at(*out);
      version = record.version;
      record.texture_options = texture_options;
    }
    const bool feedback = unique_names.contains(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME) ||
        (properties.apiVersion >= VK_API_VERSION_1_3 && version >= VK_API_VERSION_1_3);
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(loader()(device_instance(*out), "vkGetDeviceProcAddr"));
    gfx::register_pipeline_device(*out, gdpa, feedback, profile::PipelineSource::guest,
                                  gfx::async_pipeline_extensions_allowed(unique_names));
    // Density-map eye passes keep their maps, which Venture fills, and every
    // other pass takes a shading-rate attachment. Where shading-rate
    // attachments are enabled too, the maps are kept only when Venture writes
    // them from the CPU (host image copies): a driver may read a density map on
    // the CPU while it records the pass (Turnip does), so a map rewritten on
    // the GPU each frame was read mid-copy. A device foveating with density
    // maps (a tiler's, foveated.density) has density maps whether or not the
    // game asked for them, and no shading-rate attachments to probe.
    gfx::foveation::register_device(*out, physical, loader(), device_instance(*out), gdpa, foveated.added,
                                    (device_density_maps_enabled(*out) || foveated.density) &&
                                        (!foveated.added || foveated.host_copy),
                                    foveated.host_copy,
                                    foveated.added && !foveated.density && rates_read_next_layer(physical, *out, *info),
                                    foveated.density);
    gfx::multiview_resolve::register_device(*out, physical, loader(), device_instance(*out), gdpa, *info);
    if (libraries) gfx::enable_pipeline_libraries(*out);
    invalidate_layer_procedures();
    if (trace) log::info("vulkan-device", "Guest device queue configured");
    prepare_texture_device(*out);
    if (trace) log::info("vulkan-device", "Guest device textures prepared");
    if (breadcrumbs_enabled()) prepare_breadcrumb_device(*out, checkpoints, buffer_marker);
    prepare_fault_markers(*out, fault_markers);
    log::info("vulkan", "Guest device: {} (vendor=0x{:04x}, device=0x{:04x})",
              properties.deviceName, properties.vendorID, properties.deviceID);
  }
  return r;
}
VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                  const VkAllocationCallbacks* alloc, VkDevice* out) {
  return create_device_impl(physical, info, alloc, out, XrResolverScope::active());
}
std::mutex release_hooks_lock;
std::vector<void (*)(VkDevice)> release_hooks;
void release_device_resources(VkDevice device) {
  std::vector<void (*)(VkDevice)> hooks;
  {
    std::lock_guard lock(release_hooks_lock);
    hooks = release_hooks;
  }
  for (auto* hook : hooks) hook(device);
  release_timing_device(device);
  release_texture_device(device);
  release_breadcrumb_device(device);
  release_fault_markers(device);
  gfx::release_pipeline_device(device);
  gfx::foveation::release_device(device);
  gfx::multiview_resolve::release_device(device);
  release_sync_fd_device(device);
  release_hardware_buffer_device(device);
  release_external_device(device);
  release_wsi_device(device);
  release_window_exports(device);
  release_deferred_free_device(device);
  release_descriptor_fill_device(device);
  forget_queue_facades(device);
}
void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks* alloc) {
  if (!device) return;
  release_device_resources(device);
  host<PFN_vkDestroyDevice>(device, "vkDestroyDevice")(device, alloc);
  gfx::forget_device_queues(device);
  std::lock_guard lock(state_lock);
  devices.erase(device);
  gfx::note_shared_image_device(device, false);
  device_registry_epoch.fetch_add(1, std::memory_order_release);
  set_storage_without_format(device, false);
  std::erase_if(pool_callbacks, [&](const auto& pool) {
    if (pool.second.first != device) return false;
    pool_flags.erase(pool.first);
    pool_null_vertex_bindings.erase(pool.first);
    return true;
  });
  invalidate_layer_procedures();
  std::erase_if(queues, [&](auto& p) { return p.second.device == device; });
  std::erase_if(command_pools, [&](auto& p) {
    auto it = children.find(h2g(p.first));
    if (it == children.end() || it->second != device) return false;
    if (auto owner = pool_commands.find(p.second); owner != pool_commands.end()) {
      owner->second.erase(p.first);
      if (owner->second.empty()) pool_commands.erase(owner);
    }
    return true;
  });
  std::erase_if(children, [&](auto& p) { return p.second == device; });
}
void VKAPI_CALL get_queue(VkDevice device, std::uint32_t family, std::uint32_t index, VkQueue* out) {
  if (facade_queue(device, family, index, 0, out)) return;
  index = host_queue_index(device, family, index);
  host<PFN_vkGetDeviceQueue>(device, "vkGetDeviceQueue")(device, family, index, out);
  if (out && *out) {
    std::lock_guard lock(state_lock);
    children[h2g(*out)] = device;
    const auto& d = devices.at(device);
    auto& q = queues[*out];
    q.submission_mutex = gfx::queue_mutex(*out);
    q.instance = d.instance; q.physical = d.physical; q.device = device;
    q.family = family; q.index = index;
  }
  if (out && *out) timing_queue(device, *out, family);
  if (out && *out) gfx::register_queue(device, *out);
}
void VKAPI_CALL get_queue2(VkDevice device, const VkDeviceQueueInfo2* guest, VkQueue* out) {
  if (!guest) { if (out) *out = VK_NULL_HANDLE; return; }
  if (facade_queue(device, guest->queueFamilyIndex, guest->queueIndex, guest->flags, out)) return;
  auto query = *guest;
  query.queueIndex = host_queue_index(device, query.queueFamilyIndex, query.queueIndex);
  const auto* info = &query;
  host<PFN_vkGetDeviceQueue2>(device, "vkGetDeviceQueue2")(device, info, out);
  if (out && *out) {
    std::lock_guard lock(state_lock);
    children[h2g(*out)] = device;
    const auto& d = devices.at(device);
    auto& q = queues[*out];
    q.submission_mutex = gfx::queue_mutex(*out);
    q.instance = d.instance; q.physical = d.physical; q.device = device;
    q.family = info->queueFamilyIndex; q.index = info->queueIndex;
  }
  if (out && *out && !info->flags) timing_queue(device, *out, info->queueFamilyIndex);
  if (out && *out) gfx::register_queue(device, *out);
}
// The stall finder's record of a guest submission: held by the deferred
// dispatcher (a facade queue), given to the driver by it (its native queue),
// or straight from the game. Names the submission for the driver call's event.
struct NoteGuestSubmission {
  GuestSubmission previous = guest_submission;
  NoteGuestSubmission(VkQueue queue, VkFence fence) {
    const auto f = sync_trace::handle(fence), q = sync_trace::handle(queue);
    guest_submission = {f, facade_backend(queue) ? stall_watch::native_submit(q, f) : stall_watch::guest_submit(q, f, false)};
  }
  ~NoteGuestSubmission() { guest_submission = previous; }
};
// Set while a deferred queue dispatcher issues facade work to its native queue
// through queue_submit/queue_submit2: that is not the game's own call.
static thread_local bool facade_dispatch = false;
static VkResult VKAPI_CALL dispatch_submit(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
  facade_dispatch = true;
  const auto result = queue_submit(queue, count, submits, fence);
  facade_dispatch = false;
  return result;
}
static VkResult VKAPI_CALL dispatch_submit2(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
  facade_dispatch = true;
  const auto result = queue_submit2(queue, count, submits, fence);
  facade_dispatch = false;
  return result;
}
VkResult VKAPI_CALL queue_submit(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
  if (!facade_dispatch) guest_submitting_layouts(count, submits);
  // The dispatcher's issue of facade work was filtered when the game submitted
  // it; filtering again would see that signal as a repeat and drop it.
  BinarySignalStorage filtered;
  if (!facade_dispatch) submits = filter_binary_signals(queue, count, submits, filtered);
  if (auto facade = queue_facade(queue)) {
    stall_watch::guest_submit(sync_trace::handle(queue), sync_trace::handle(fence), true);
    return facade->deferred->submit(facade->deferred_index, count, submits, fence);
  }
  NoteGuestSubmission noted(queue, fence);
  // Facade work is noted when the dispatcher submits it here to its native
  // queue, in that queue's execution order.
  note_breadcrumb_submits(queue, count, submits);
  fault_markers_submit(queue, count, submits);
  deferred_free_submitting(queue);
  const auto submit = lifecycle_proc<PFN_vkQueueSubmit, "vkQueueSubmit">(queue);
  auto r = texture_submit(queue, count, submits, fence, submit);
  if (r == VK_SUCCESS) sync_fd_submitted(queue, count, submits);
  if (r == VK_SUCCESS) deferred_free_submitted(queue);
  return r;
}
VkResult VKAPI_CALL queue_submit2(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
  if (!facade_dispatch) guest_submitting_layouts(count, submits);
  // The dispatcher's issue of facade work was filtered when the game submitted
  // it; filtering again would see that signal as a repeat and drop it.
  BinarySignalStorage filtered;
  if (!facade_dispatch) submits = filter_binary_signals(queue, count, submits, filtered);
  if (auto facade = queue_facade(queue)) {
    stall_watch::guest_submit(sync_trace::handle(queue), sync_trace::handle(fence), true);
    return facade->deferred->submit2(facade->deferred_index, count, submits, fence);
  }
  NoteGuestSubmission noted(queue, fence);
  note_breadcrumb_submits(queue, count, submits);
  fault_markers_submit(queue, count, submits);
  auto fn = lifecycle_proc<PFN_vkQueueSubmit2, "vkQueueSubmit2">(queue);
  if (!fn) fn = lifecycle_proc<PFN_vkQueueSubmit2, "vkQueueSubmit2KHR">(queue);
  if (!fn) return VK_ERROR_EXTENSION_NOT_PRESENT;
  deferred_free_submitting(queue);
  auto r = texture_submit2(queue, count, submits, fence, fn);
  if (r == VK_SUCCESS) sync_fd_submitted(queue, count, submits);
  if (r == VK_SUCCESS) deferred_free_submitted(queue);
  return r;
}
VkResult VKAPI_CALL queue_wait_idle(VkQueue queue) {
  if (auto facade = queue_facade(queue)) return facade->deferred->wait_idle(facade->deferred_index);
  auto r = lifecycle_proc<PFN_vkQueueWaitIdle, "vkQueueWaitIdle">(queue)(queue);
  if (r == VK_SUCCESS) texture_queue_idle(queue);
  if (r == VK_SUCCESS) deferred_free_queue_idle(queue);
  return r;
}
VkResult VKAPI_CALL queue_bind_sparse(VkQueue queue, std::uint32_t count,
    const VkBindSparseInfo* binds, VkFence fence) {
  note_binary_waits(queue, count, binds);
  if (auto facade = queue_facade(queue))
    return facade->deferred->submit_sparse(facade->deferred_index, count, binds, fence, queue_bind_sparse);
  texture_queue_uncertain(queue);
  // Sparse binding is queue work: later frees of the memory wait for it.
  deferred_free_submitting(queue);
  return lifecycle_proc<PFN_vkQueueBindSparse, "vkQueueBindSparse">(queue)(queue, count, binds, fence);
}
template<class F> F next_device(VkDevice device, const char* name) {
  if (auto next = next_proc(Layer::dispatch, name)) return reinterpret_cast<F>(next);
  if (auto fn = host<F>(device, name)) return fn;
  if (std::string_view(name) == "vkWaitSemaphores" || std::string_view(name) == "vkSignalSemaphore" ||
      std::string_view(name) == "vkGetSemaphoreCounterValue") {
    const auto alias = std::string(name) + "KHR";
    if (auto fn = host<F>(device, alias.c_str())) return fn;
  }
  throw std::runtime_error("native device function unavailable");
}
VkResult VKAPI_CALL create_semaphore(VkDevice device, const VkSemaphoreCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkSemaphore* out) {
  auto result = next_device<PFN_vkCreateSemaphore>(device, "vkCreateSemaphore")(device, info, allocator, out);
  if (result != VK_SUCCESS) return result;
  if (auto dispatcher = deferred_device(device)) {
    bool timeline = false;
    for (auto* node = static_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext)
      if (node->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO)
        timeline = reinterpret_cast<const VkSemaphoreTypeCreateInfo*>(node)->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE;
    try { dispatcher->add_semaphore(*out, timeline); }
    catch (...) {
      next_device<PFN_vkDestroySemaphore>(device, "vkDestroySemaphore")(device, *out, allocator);
      *out = VK_NULL_HANDLE;
      throw;
    }
  }
  return result;
}
void VKAPI_CALL destroy_semaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks* allocator) {
  if (auto dispatcher = deferred_device(device)) dispatcher->remove_semaphore(semaphore);
  next_device<PFN_vkDestroySemaphore>(device, "vkDestroySemaphore")(device, semaphore, allocator);
}
template<class Operation> VkResult wait_with_dispatch(VkDevice device, std::uint64_t timeout, Operation operation) {
  auto dispatcher = deferred_device(device);
  if (!dispatcher) return operation(timeout);
  const auto start = std::chrono::steady_clock::now();
  for (;;) {
    auto result = dispatcher->flush();
    if (result != VK_SUCCESS) return result;
    const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count());
    const auto remaining = timeout > elapsed ? timeout - elapsed : 0;
    result = operation(std::min(remaining, std::uint64_t{1'000'000}));
    if (result != VK_TIMEOUT) return result;
    if (timeout != UINT64_MAX && static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - start).count()) >= timeout) return VK_TIMEOUT;
  }
}
VkResult VKAPI_CALL wait_fences(VkDevice device, std::uint32_t count, const VkFence* fences,
    VkBool32 all, std::uint64_t timeout) {
  auto fn = next_device<PFN_vkWaitForFences>(device, "vkWaitForFences");
  return wait_with_dispatch(device, timeout, [&](std::uint64_t slice) { return fn(device, count, fences, all, slice); });
}
VkResult VKAPI_CALL fence_status(VkDevice device, VkFence fence) {
  if (auto dispatcher = deferred_device(device)) {
    auto result = dispatcher->flush();
    if (result != VK_SUCCESS) return result;
  }
  return next_device<PFN_vkGetFenceStatus>(device, "vkGetFenceStatus")(device, fence);
}
VkResult VKAPI_CALL wait_semaphores(VkDevice device, const VkSemaphoreWaitInfo* info, std::uint64_t timeout) {
  auto fn = next_device<PFN_vkWaitSemaphores>(device, "vkWaitSemaphores");
  return wait_with_dispatch(device, timeout, [&](std::uint64_t slice) { return fn(device, info, slice); });
}
VkResult VKAPI_CALL semaphore_value(VkDevice device, VkSemaphore semaphore, std::uint64_t* out) {
  if (auto dispatcher = deferred_device(device)) {
    auto result = dispatcher->flush();
    if (result != VK_SUCCESS) return result;
  }
  return next_device<PFN_vkGetSemaphoreCounterValue>(device, "vkGetSemaphoreCounterValue")(device, semaphore, out);
}
VkResult VKAPI_CALL signal_semaphore(VkDevice device, const VkSemaphoreSignalInfo* info) {
  auto result = next_device<PFN_vkSignalSemaphore>(device, "vkSignalSemaphore")(device, info);
  if (result == VK_SUCCESS) if (auto dispatcher = deferred_device(device)) result = dispatcher->flush();
  return result;
}
VkResult VKAPI_CALL device_wait_idle(VkDevice device) {
  auto dispatcher = deferred_device(device);
  if (dispatcher) {
    for (std::uint32_t i = 0; i < dispatcher->queue_count(); ++i) {
      auto result = dispatcher->wait_submitted(i);
      if (result != VK_SUCCESS) return result;
    }
    gfx::DeviceQueueLock lock(device);
    return next_device<PFN_vkDeviceWaitIdle>(device, "vkDeviceWaitIdle")(device);
  }
  return next_device<PFN_vkDeviceWaitIdle>(device, "vkDeviceWaitIdle")(device);
}
VkResult VKAPI_CALL allocate_commands(VkDevice device, const VkCommandBufferAllocateInfo* info,
                                      VkCommandBuffer* out) {
  auto r = lifecycle_proc<PFN_vkAllocateCommandBuffers, "vkAllocateCommandBuffers">(device)(device, info, out);
  if (r == VK_SUCCESS) {
    std::lock_guard lock(state_lock);
    for (std::uint32_t i = 0; i < info->commandBufferCount; ++i) {
      children[h2g(out[i])] = device;
      command_pools[out[i]] = info->commandPool;
      pool_commands[info->commandPool].insert(out[i]);
      command_epoch(h2g(out[i])).fetch_add(1, std::memory_order_release);
    }
    lifetime_events[0].fetch_add(1, std::memory_order_relaxed);
  }
  return r;
}
VkQueueFlags pool_family_flags(VkDevice device, std::uint32_t family) {
  const auto current_loader = loader();
  VkPhysicalDevice physical{};
  {
    std::lock_guard lock(state_lock);
    auto it = devices.find(device);
    if (it == devices.end()) throw std::runtime_error("untracked Vulkan device");
    const auto& record = it->second;
    if (!reference_forwarding && record.procedure_loader == current_loader && family < record.pool_families.size())
      return record.pool_families[family].queueFlags;
    physical = record.physical;
  }
  // Adopted devices and a replaced interception layer use the original query.
  auto query = host<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(physical,
                                                                 "vkGetPhysicalDeviceQueueFamilyProperties");
  std::uint32_t count = 0;
  query(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  query(physical, &count, families.data());
  return families.at(family).queueFlags;
}
VkResult VKAPI_CALL create_pool(VkDevice device, const VkCommandPoolCreateInfo* info,
                                const VkAllocationCallbacks* alloc, VkCommandPool* out) {
  auto r = lifecycle_proc<PFN_vkCreateCommandPool, "vkCreateCommandPool">(device)(device, info, alloc, out);
  if (r != VK_SUCCESS) return r;
  const auto flags = pool_family_flags(device, info->queueFamilyIndex);
  std::lock_guard lock(state_lock);
  pool_flags[*out] = flags;
  if (auto it = devices.find(device); it != devices.end() && it->second.null_vertex_bindings &&
      (pool_flags[*out] & VK_QUEUE_GRAPHICS_BIT))
    pool_null_vertex_bindings[*out] = it->second.null_vertex_bindings;
  pool_callbacks[*out] = {device, alloc != nullptr};
  lifetime_events[2].fetch_add(1, std::memory_order_relaxed);
  return r;
}
void VKAPI_CALL free_commands(VkDevice device, VkCommandPool pool, std::uint32_t count,
                              const VkCommandBuffer* cmds) {
  // Another thread can allocate the same command handle from a different
  // pool as soon as the driver releases it. Retire all records first, and
  // keep state_lock out of both resource cleanup and the host call.
  const auto free = host<PFN_vkFreeCommandBuffers>(device, "vkFreeCommandBuffers");
  for (std::uint32_t i = 0; i < count; ++i) {
    release_texture_commands(device, cmds[i]);
    release_render_commands(cmds[i]);
    fault_markers_free(cmds[i]);
  }
  release_bound_commands({cmds, count});
  {
    std::lock_guard lock(state_lock);
    for (std::uint32_t i = 0; i < count; ++i) {
      if (!cmds[i]) continue;
      children.erase(h2g(cmds[i]));
      command_pools.erase(cmds[i]);
      command_epoch(h2g(cmds[i])).fetch_add(1, std::memory_order_release);
      if (auto owner = pool_commands.find(pool); owner != pool_commands.end()) owner->second.erase(cmds[i]);
    }
    lifetime_events[1].fetch_add(1, std::memory_order_relaxed);
  }
  free(device, pool, count, cmds);
}
VkResult VKAPI_CALL reset_pool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
  auto r = lifecycle_proc<PFN_vkResetCommandPool, "vkResetCommandPool">(device)(device, pool, flags);
  if (r != VK_SUCCESS) return r;
  std::vector<VkCommandBuffer> commands;
  {
    std::lock_guard lock(state_lock);
    if (auto owner = pool_commands.find(pool); owner != pool_commands.end()) {
      commands.reserve(owner->second.size());
      for (auto command : owner->second) commands.push_back(command);
    }
  }
  if (!commands.empty()) {
    release_texture_commands(device, commands);
    release_render_commands(commands);
  }
  if (flags & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) trim_texture_pool(device, pool);
  return r;
}
void VKAPI_CALL trim_pool(VkDevice device, VkCommandPool pool, VkCommandPoolTrimFlags flags) {
  auto fn = lifecycle_proc<PFN_vkTrimCommandPool, "vkTrimCommandPool">(device);
  if (!fn) fn = lifecycle_proc<PFN_vkTrimCommandPool, "vkTrimCommandPoolKHR">(device);
  if (!fn) throw std::runtime_error("missing Vulkan command vkTrimCommandPool");
  fn(device, pool, flags);
  trim_texture_pool(device, pool);
}
void VKAPI_CALL destroy_pool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks* alloc) {
  // As with free_commands, the driver can recycle the pool and all of
  // its command handles before this call returns.
  const auto destroy = host<PFN_vkDestroyCommandPool>(device, "vkDestroyCommandPool");
  std::vector<VkCommandBuffer> removed;
  {
    std::lock_guard lock(state_lock);
    pool_flags.erase(pool);
    pool_null_vertex_bindings.erase(pool);
    pool_callbacks.erase(pool);
    if (auto owner = pool_commands.find(pool); owner != pool_commands.end()) {
      for (auto command : owner->second) {
        removed.push_back(command);
        command_pools.erase(command);
        children.erase(h2g(command));
        command_epoch(h2g(command)).fetch_add(1, std::memory_order_release);
      }
      pool_commands.erase(owner);
    }
    lifetime_events[3].fetch_add(1, std::memory_order_relaxed);
  }
  for (auto command : removed) {
    release_texture_commands(device, command);
    release_render_commands(command);
    fault_markers_free(command);
  }
  release_bound_commands(removed);
  trim_texture_pool(device, pool);
  destroy(device, pool, alloc);
}
// The emulated Quest's Adreno is an integrated GPU, and a CPU implementation's
// unified, host-visible memory matches that class; Unity never selects a
// CPU-type device. Hardware GPUs keep their reported type. Name, IDs, memory
// types and the other limits stay the host's.
// Uniform buffer limits are Quest's where the host is more permissive (RADV:
// 4 GiB ranges at 4-byte offsets). Applications size uniform descriptors and
// dynamic offsets from these; with RADV's values HITMAN's uniform descriptors
// overran their buffers (validation), while NVIDIA reports Quest's values.
void present_device_type(VkPhysicalDeviceProperties& properties) {
  if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
    properties.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  auto& limits = properties.limits;
  limits.maxUniformBufferRange = std::min(limits.maxUniformBufferRange, 65536u);
  limits.minUniformBufferOffsetAlignment = std::max(limits.minUniformBufferOffsetAlignment, VkDeviceSize(64));
}
void VKAPI_CALL physical_properties(VkPhysicalDevice physical, VkPhysicalDeviceProperties* out) {
  host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, out);
  present_device_type(*out);
}
void VKAPI_CALL physical_properties2(VkPhysicalDevice physical, VkPhysicalDeviceProperties2* out) {
  auto f = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      raw_physical_proc(physical, "vkGetPhysicalDeviceProperties2"));
  if (f)
    f(physical, out);
  else
    host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &out->properties);
  present_device_type(out->properties);
  if (emulated_density_maps(physical))
    for (auto* next = static_cast<VkBaseOutStructure*>(out->pNext); next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_PROPERTIES_EXT) {
        auto& density = *reinterpret_cast<VkPhysicalDeviceFragmentDensityMapPropertiesEXT*>(next);
        density.minFragmentDensityTexelSize = emulated_density_texel_min;
        density.maxFragmentDensityTexelSize = emulated_density_texel_max;
        density.fragmentDensityInvocations = VK_FALSE;
      }
}
bool queue_property_trace_enabled() {
  static const bool enabled = [] {
    const auto* value = venture::environment::getenv("VENTURE_VULKAN_QUEUE_TRACE");
    const bool on = value && std::string_view(value) == "1";
    if (on) log::info("vk-queue", "Guest queue family trace enabled");
    return on;
  }();
  return enabled;
}
// Quest exposes three graphics queues and titles require them (HITMAN). Requests beyond the host's
// count are fitted to it and served by distinct facades over the shared queues.
void VKAPI_CALL queue_families(VkPhysicalDevice physical, std::uint32_t* count, VkQueueFamilyProperties* out) {
  host<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(physical, "vkGetPhysicalDeviceQueueFamilyProperties")(physical, count, out);
  if (out && count) for (std::uint32_t i = 0; i < *count; ++i)
    if (out[i].queueCount && (out[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
      out[i].queueCount = std::max(out[i].queueCount, 3u);
  if (!queue_property_trace_enabled()) return;
  static std::atomic<unsigned> calls{};
  if (calls.fetch_add(1) >= 8 || !count) return;
  if (!out) log::info("vk-queue", "Guest queue families count-only result={}", *count);
  else for (std::uint32_t i = 0; i < *count; ++i)
    log::info("vk-queue", "Guest queue family={} returned_count={} returned_flags={}", i, out[i].queueCount, out[i].queueFlags);
}
void VKAPI_CALL queue_families2(VkPhysicalDevice physical, std::uint32_t* count, VkQueueFamilyProperties2* out) {
  auto fn = host<PFN_vkGetPhysicalDeviceQueueFamilyProperties2>(physical, "vkGetPhysicalDeviceQueueFamilyProperties2");
  if (!fn) fn = host<PFN_vkGetPhysicalDeviceQueueFamilyProperties2>(physical, "vkGetPhysicalDeviceQueueFamilyProperties2KHR");
  fn(physical, count, out);
  if (out && count) for (std::uint32_t i = 0; i < *count; ++i) {
    auto& family = out[i].queueFamilyProperties;
    if (family.queueCount && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT))
      family.queueCount = std::max(family.queueCount, 3u);
  }
  if (!queue_property_trace_enabled()) return;
  static std::atomic<unsigned> calls{};
  if (calls.fetch_add(1) >= 8 || !count) return;
  if (!out) log::info("vk-queue", "Guest queue families2 count-only result={}", *count);
  else for (std::uint32_t i = 0; i < *count; ++i)
    log::info("vk-queue", "Guest queue family2={} returned_count={} returned_flags={}", i, out[i].queueFamilyProperties.queueCount, out[i].queueFamilyProperties.queueFlags);
}
PFN_vkVoidFunction VKAPI_CALL guest_gipa(VkInstance instance, const char* name) {
  return reinterpret_cast<PFN_vkVoidFunction>(instance_proc(instance, name));
}
PFN_vkVoidFunction VKAPI_CALL guest_gdpa(VkDevice device, const char* name) {
  return reinterpret_cast<PFN_vkVoidFunction>(device_proc(device, name));
}
PFN_vkVoidFunction override_proc(std::string_view name) {
  const auto* c = find_command(name);
  if (!c) return nullptr;
  name = c->canonical;
#define OVERRIDE(vk, fn) \
  if (name == #vk) return reinterpret_cast<PFN_vkVoidFunction>(fn)
  OVERRIDE(vkGetInstanceProcAddr, guest_gipa);
  OVERRIDE(vkGetDeviceProcAddr, guest_gdpa);
  OVERRIDE(vkCreateInstance, create_instance);
  OVERRIDE(vkDestroyInstance, destroy_instance);
  OVERRIDE(vkCreateDevice, create_device);
  OVERRIDE(vkDestroyDevice, destroy_device);
  OVERRIDE(vkEnumerateInstanceExtensionProperties, enumerate_instance_extensions);
  OVERRIDE(vkEnumerateDeviceExtensionProperties, enumerate_device_extensions);
  OVERRIDE(vkEnumerateInstanceLayerProperties, enumerate_layers);
  OVERRIDE(vkEnumerateDeviceLayerProperties, enumerate_device_layers);
  OVERRIDE(vkEnumerateInstanceVersion, enumerate_version);
  OVERRIDE(vkEnumeratePhysicalDevices, enumerate_physicals);
  OVERRIDE(vkEnumeratePhysicalDeviceGroups, enumerate_groups);
  OVERRIDE(vkGetPhysicalDeviceProperties, physical_properties);
  OVERRIDE(vkGetPhysicalDeviceProperties2, physical_properties2);
  OVERRIDE(vkGetPhysicalDeviceQueueFamilyProperties, queue_families);
  OVERRIDE(vkGetPhysicalDeviceQueueFamilyProperties2, queue_families2);
  OVERRIDE(vkGetDeviceQueue, get_queue);
  OVERRIDE(vkGetDeviceQueue2, get_queue2);
  OVERRIDE(vkQueueSubmit, queue_submit);
  OVERRIDE(vkQueueSubmit2, queue_submit2);
  OVERRIDE(vkQueueWaitIdle, queue_wait_idle);
  OVERRIDE(vkQueueBindSparse, queue_bind_sparse);
  if (queue_facades_active.load(std::memory_order_acquire)) {
    OVERRIDE(vkCreateSemaphore, create_semaphore);
    OVERRIDE(vkDestroySemaphore, destroy_semaphore);
    OVERRIDE(vkWaitForFences, wait_fences);
    OVERRIDE(vkGetFenceStatus, fence_status);
    OVERRIDE(vkWaitSemaphores, wait_semaphores);
    OVERRIDE(vkGetSemaphoreCounterValue, semaphore_value);
    OVERRIDE(vkSignalSemaphore, signal_semaphore);
    OVERRIDE(vkDeviceWaitIdle, device_wait_idle);
  }
  OVERRIDE(vkAllocateCommandBuffers, allocate_commands);
  OVERRIDE(vkFreeCommandBuffers, free_commands);
  OVERRIDE(vkResetCommandPool, reset_pool);
  OVERRIDE(vkTrimCommandPool, trim_pool);
  OVERRIDE(vkDestroyCommandPool, destroy_pool);
  OVERRIDE(vkCreateCommandPool, create_pool);
#undef OVERRIDE
  if (auto f = wsi_override(name)) return f;
  return next_proc(Layer::dispatch, name);
}
bool command_allowed(const Command& c) {
  if (c.version) return true;
  std::string_view list = c.extensions;
  while (!list.empty()) {
    auto end = list.find(',');
    if (extension_translatable(list.substr(0, end))) return true;
    if (end == list.npos) break;
    list.remove_prefix(end + 1);
  }
  return false;
}
bool enabled_command(const Command& c, const Device& device) {
  if (c.version && c.version <= device.version) return true;
  auto list = c.extensions;
  while (!list.empty()) {
    auto end = list.find(',');
    if (device.extensions.contains(list.substr(0, end))) return true;
    if (end == list.npos) break;
    list.remove_prefix(end + 1);
  }
  return false;
}
GuestAddr thunk(const Command& c) {
  std::lock_guard lock(state_lock);
  auto& addr = thunks[std::string(c.name)];
  if (!addr) {
    const auto execution = process_config().isa() == GuestIsa::a64 && !reference_forwarding
        ? c.execution : hle::Execution::RunLoop;
    addr = hle::make_thunk("libvulkan.so", c.name, c.handler, nullptr, execution,
                           execution == hle::Execution::RunLoop ? nullptr : c.try_handler);
  }
  return addr;
}
}  // namespace
bool emulated_density_maps(VkPhysicalDevice physical) {
  static const bool requested = [] {
    // A guest offered XR foveation on a device without density maps is in a state
    // Quest never presents (Deadpool rebuilt its eye framebuffers every frame).
    const auto* value = venture::environment::getenv("VENTURE_VULKAN_QUEST_DENSITY_MAPS");
    return !value || std::string_view(value) != "0";
  }();
  if (!requested || !physical) return false;
  // Physical handles can be reused after instance teardown. Cache only a
  // complete enumeration from this owner and loader, and leave state_lock
  // before entering the driver (or a layer that can re-enter us).
  auto owner = [&] {
    auto p = physicals.find(physical);
    return p == physicals.end() ? instances.end() : instances.find(p->second);
  };
  const auto gipa = loader();
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  // Image support probes often visit many formats on one physical device.
  struct Recent {
    VkPhysicalDevice physical{};
    std::uint64_t generation{};
    Instance::DensityMaps maps{};
  };
  thread_local Recent recent;
  if (recent.physical == physical && recent.generation == generation && recent.maps.loader == gipa)
    return recent.maps.emulated;
  VkInstance instance{};
  {
    std::lock_guard lock(state_lock);
    if (auto i = owner(); i != instances.end()) {
      instance = i->first;
      const auto& cache = i->second.density_maps;
      if (auto it = cache.find(physical); it != cache.end() && it->second.loader == gipa) {
        recent = {physical, generation, it->second};
        return it->second.emulated;
      }
    }
  }
  auto f = host<PFN_vkEnumerateDeviceExtensionProperties>(physical, "vkEnumerateDeviceExtensionProperties");
  if (!f) return false;
  std::vector<VkExtensionProperties> values;
  auto result = gfx::enumerate_vulkan(values, [&](auto n, auto p) { return f(physical, nullptr, n, p); });
  if (result < 0) return false;
  const bool emulated = std::ranges::none_of(values, [](const auto& e) {
    return std::string_view(e.extensionName) == VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME;
  });
  bool inserted = false;
  if (result == VK_SUCCESS && instance && gipa == loader()) {
    std::lock_guard lock(state_lock);
    if (auto i = owner(); i != instances.end() && i->first == instance &&
        generation == layer_procedure_generation.load(std::memory_order_acquire)) {
      recent = {physical, generation, {gipa, emulated}};
      inserted = i->second.density_maps.insert_or_assign(physical, recent.maps).second;
    }
  }
  if (inserted && emulated)
    log::info("vulkan", "Guests are offered fragment density maps as on Quest; the host renders at full rate");
  return emulated;
}
ForwardingSample forwarding_sample() {
  ForwardingSample result{layer_procedure_generation.load(std::memory_order_acquire), {}, 0, 0, {}};
  for (std::size_t i = 0; i < lifetime_events.size(); ++i)
    result.lifetime_events[i] = lifetime_events[i].load(std::memory_order_relaxed);
  if (!forwarding_census_enabled) return result;
  auto& registry = forwarding_registry();
  std::lock_guard lock(registry.mutex);
  result.dropped_census_threads = registry.dropped_threads.load(std::memory_order_relaxed);
  for (auto& thread : registry.threads) {
    // Never wait for a recording thread. If an update overlaps the snapshot,
    // retain its previous baseline and collect that thread at the next frame.
    const auto sequence = thread->sequence.load(std::memory_order_acquire);
    if (sequence & 1) { ++result.busy_census_threads; continue; }
    const auto first = result.calls.size();
    for (std::size_t slot = 0; slot < std::size(commands); ++slot) {
      const auto calls = thread->calls[slot].load(std::memory_order_relaxed);
      const auto in_jit = thread->in_jit[slot].load(std::memory_order_relaxed);
      auto& previous = thread->previous[slot];
      thread->next[slot] = {calls, in_jit};
      if (calls != previous[0] || in_jit != previous[1]) {
        result.calls.push_back({thread->tid, commands[slot].name.data(), calls - previous[0], in_jit - previous[1]});
      }
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (thread->sequence.load(std::memory_order_relaxed) != sequence) {
      result.calls.resize(first);
      ++result.busy_census_threads;
    } else thread->previous.swap(thread->next);
  }
  return result;
}
// The render layers observe the guest's calls and forward them unchanged, so
// they sit above the layers that translate them.
constexpr std::pair<Layer, PFN_vkVoidFunction (*)(std::string_view)> layer_chain[] = {
    {Layer::breadcrumbs, breadcrumb_proc},
    {Layer::render_check, render_check_proc},
    {Layer::render_area, render_area_proc},
    {Layer::multiview, multiview_proc},
    {Layer::hardware_buffer, hardware_buffer_proc},
    {Layer::sync_fd, sync_fd_proc},
    {Layer::external, external_proc},
    {Layer::wsi, wsi_proc},
    {Layer::shader, shader_proc},
    {Layer::bound_sets, bound_sets_proc},
    {Layer::texture, texture_proc},
    {Layer::pipeline_inputs, pipeline_input_proc},
    {Layer::pipeline, gfx::pipeline_proc},
    {Layer::deferred_free, deferred_free_proc},
    {Layer::descriptor_fill, descriptor_fill_proc},
    // Explicit resolves of multiview passes on drivers that resolve only view 0.
    {Layer::multiview_resolve, gfx::multiview_resolve::proc},
    // Lowest: adds foveation's attachment to the host's render passes, after
    // every layer above has translated them, and calls the driver.
    {Layer::foveation, gfx::foveation::proc},
};
// Layer functions that run in the JIT: host bookkeeping under a short lock
// (never across a GPU wait) around the next call, no guest callbacks, no
// blocking waits. Failures throw and are reported by the outer boundary
// without replay, as for the native driver call.
constexpr std::pair<Layer, std::string_view> jit_layer_functions[] = {
    // Invocation admits only flat borrowed barriers with simple image
    // transitions. Both layers still process and track the layouts.
    {Layer::wsi, "vkCmdPipelineBarrier"},     {Layer::wsi, "vkCmdPipelineBarrier2"},
    {Layer::texture, "vkCmdPipelineBarrier"}, {Layer::texture, "vkCmdPipelineBarrier2"},
    {Layer::render_area, "vkCmdBindPipeline"}, {Layer::render_area, "vkCmdSetScissor"},
    {Layer::texture, "vkCmdBindPipeline"},     {Layer::texture, "vkCmdBindDescriptorSets"},
    {Layer::texture, "vkCmdPushConstants"},    {Layer::texture, "vkUpdateDescriptorSets"},
    // Binding a background-created pipeline that is not ready creates it or
    // waits for its worker: CPU work the game's own creation call did before.
    {Layer::pipeline, "vkCmdBindPipeline"},
    // Writes null descriptors into the new sets: one host update, no waits.
    {Layer::descriptor_fill, "vkAllocateDescriptorSets"},
    // Bound-set masks without locks; a pipeline bind that finds a set nothing
    // bound may create one descriptor pool and set (host calls, no waits).
    // Draws and dispatches are not hooked.
    {Layer::bound_sets, "vkCmdBindPipeline"},
    {Layer::bound_sets, "vkCmdBindDescriptorSets"},
    {Layer::bound_sets, "vkCmdBindDescriptorSets2"},
    {Layer::bound_sets, "vkCmdPushDescriptorSet"},
    {Layer::bound_sets, "vkCmdPushDescriptorSet2"},
    {Layer::bound_sets, "vkCmdPushDescriptorSetWithTemplate"},
    {Layer::bound_sets, "vkCmdPushDescriptorSetWithTemplate2"},
};
PFN_vkVoidFunction next_proc(Layer self, std::string_view name) {
  for (const auto& [layer, proc] : layer_chain)
    if (layer > self)
      if (auto f = proc(name)) return f;
  return nullptr;
}
PFN_vkVoidFunction jit_dispatch_proc(Layer self, std::string_view name) {
  const auto* command = find_command(name);
  if (!command) return nullptr;
  name = command->canonical;
  // Overrides that are not layer functions (instance/device/WSI entry points) stay outside.
  const auto top = dispatch_proc(self, name);
  if (!top || top != next_proc(Layer::dispatch, name)) return nullptr;
  for (const auto& [layer, proc] : layer_chain)
    if (proc(name) && std::find(std::begin(jit_layer_functions), std::end(jit_layer_functions),
                                std::pair{layer, name}) == std::end(jit_layer_functions))
      return nullptr;
  return top;
}

bool extension_translatable(std::string_view name) {
  if (emulated_wsi_extension(name)) return true;
  if (host_wsi_extension(name)) return false;
  if (external_extension(name) || sync_fd_extension(name) || hardware_buffer_extension(name)) return true;
  // r3b report: Gorilla/Epic probe AHB, QCOM and density maps. Advertising
  // unsupported Android/Adreno paths makes Unity choose unusable render paths.
  if (name.starts_with("VK_QCOM_") || name.starts_with("VK_ANDROID_") || name == "VK_GOOGLE_display_timing" ||
      name == "VK_EXT_device_memory_report" || name == "VK_LUNARG_direct_driver_loading" ||
      name == "VK_EXT_external_memory_host" || name == "VK_NV_cuda_kernel_launch" ||
      name.starts_with("VK_NVX_") || name == "VK_EXT_descriptor_buffer" || name == "VK_EXT_descriptor_heap" ||
      name == "VK_EXT_shader_object" || name == "VK_EXT_host_image_copy" ||
      name == "VK_EXT_queue_family_foreign" || name.ends_with("_fd") || name.find("_win32") != name.npos ||
      name == "VK_EXT_external_memory_dma_buf" || name == "VK_EXT_image_drm_format_modifier")
    return false;
  return std::binary_search(std::begin(registry_extensions), std::end(registry_extensions), name);
}
void adopt_instance(VkInstance instance, const VkInstanceCreateInfo& info, bool allocation_callbacks) {
  Instance record;
  record.guest_callbacks = allocation_callbacks;
  record.version = info.pApplicationInfo && info.pApplicationInfo->apiVersion
                       ? info.pApplicationInfo->apiVersion
                       : VK_API_VERSION_1_0;
  for (std::uint32_t i = 0; i < info.enabledExtensionCount; ++i)
    record.extensions.emplace(info.ppEnabledExtensionNames[i]);
  record.guest_callbacks |= record.extensions.contains(VK_EXT_DEBUG_UTILS_EXTENSION_NAME) ||
                            record.extensions.contains(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
  std::lock_guard lock(state_lock);
  instances[instance] = std::move(record);
  invalidate_layer_procedures();
}
void adopt_device(VkPhysicalDevice physical, VkDevice device, const VkDeviceCreateInfo& info, bool allocation_callbacks,
                  const std::map<std::uint32_t, std::uint32_t>& shared) {
  Device record;
  record.shared_queues = shared;
  record.guest_callbacks = allocation_callbacks;
  record.physical = physical;
  {
    std::lock_guard lock(state_lock);
    auto it = physicals.find(physical);
    record.instance = it != physicals.end() ? it->second : gfx::gpu_device().instance;
    auto ii = instances.find(record.instance);
    record.version = ii != instances.end() ? ii->second.version : gfx::gpu_device().api_version;
    record.guest_callbacks |= ii == instances.end() || ii->second.guest_callbacks;
  }
  for (std::uint32_t i = 0; i < info.enabledExtensionCount; ++i)
    record.extensions.emplace(info.ppEnabledExtensionNames[i]);
  if (record.extensions.contains("VK_EXT_fragment_density_map") && !emulated_density_maps(physical))
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext)
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT)
        record.density_maps = reinterpret_cast<const VkPhysicalDeviceFragmentDensityMapFeaturesEXT*>(node)->fragmentDensityMap;
  record.procedure_loader = loader();
  auto gdpa = record.procedure_loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      record.procedure_loader(record.instance, "vkGetDeviceProcAddr")) : nullptr;
  if (gdpa) {
    try {
      auto procedures = std::make_shared<std::vector<PFN_vkVoidFunction>>(std::size(commands));
      for (const auto& command : commands)
        if (device_command(command) && device_entry_supported(command, record))
          (*procedures)[command_slot(&command)] = gdpa(device, command.name.data());
      record.procedures = std::move(procedures);
    } catch (const std::bad_alloc&) {
      // Optional acceleration must not turn a successfully created native
      // device into a guest allocation failure; retain ordinary resolution.
      record.procedures.reset();
    }
  }
  {
    std::lock_guard lock(state_lock);
    devices[device] = std::move(record);
    invalidate_layer_procedures();
  }
  // Device idle synchronizes even queues the application has not retrieved.
  for (std::uint32_t i = 0; i < info.queueCreateInfoCount; ++i) {
    const auto& requested = info.pQueueCreateInfos[i];
    const auto found = shared.find(requested.queueFamilyIndex);
    const auto count = found == shared.end() ? requested.queueCount : found->second;
    for (std::uint32_t index = 0; index < count; ++index) {
      VkQueue queue{};
      if (requested.flags) {
        VkDeviceQueueInfo2 query{VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2, nullptr,
            requested.flags, requested.queueFamilyIndex, index};
        host<PFN_vkGetDeviceQueue2>(device, "vkGetDeviceQueue2")(device, &query, &queue);
      } else {
        host<PFN_vkGetDeviceQueue>(device, "vkGetDeviceQueue")(
            device, requested.queueFamilyIndex, index, &queue);
      }
      gfx::register_queue(device, queue);
      std::lock_guard lock(state_lock);
      children[h2g(queue)] = device;
      const auto& d = devices.at(device);
      queues[queue] = {d.instance, d.physical, device, requested.queueFamilyIndex,
          index, gfx::queue_mutex(queue)};
    }
  }
}
std::uint32_t host_queue_index(VkDevice device, std::uint32_t family, std::uint32_t index) {
  std::lock_guard lock(state_lock);
  const auto d = devices.find(device);
  if (d == devices.end()) return index;
  const auto f = d->second.shared_queues.find(family);
  return f == d->second.shared_queues.end() ? index : index % f->second;
}
void adopt_physical_device(VkInstance instance, VkPhysicalDevice physical) {
  std::lock_guard lock(state_lock);
  register_physical(instance, physical);
}
VkPhysicalDevice shared_physical_device_in(VkInstance instance) {
  if (!instance || !gfx::gpu_device().physical_device) return VK_NULL_HANDLE;
  std::uint32_t count = 1;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  // Filtered to the shared GPU; more than one match is refused there.
  if (enumerate_physicals(instance, &count, &physical) != VK_SUCCESS || count != 1) return VK_NULL_HANDLE;
  return physical;
}
std::string physical_device_name(VkPhysicalDevice physical) {
  VkPhysicalDeviceProperties properties{};
  host<PFN_vkGetPhysicalDeviceProperties>(physical, "vkGetPhysicalDeviceProperties")(physical, &properties);
  return properties.deviceName;
}
std::optional<QueueBinding> queue_binding(VkQueue queue) {
  std::lock_guard lock(state_lock);
  if (auto it = queues.find(queue); it != queues.end()) return it->second;
  return std::nullopt;
}
// Logical identity is separate from native queue ownership. Guest callers
// synchronize per facade; actual driver calls retain the physical queue mutex.
VkQueue native_queue(VkQueue queue) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return queue;
  std::lock_guard lock(state_lock);
  if (auto found = queue_facades.find(queue); found != queue_facades.end()) return found->second->native;
  return queue;
}
namespace {
std::shared_ptr<std::recursive_mutex> guest_queue_mutex(VkQueue queue) {
  if (queue_facades_active.load(std::memory_order_acquire)) {
    std::lock_guard lock(state_lock);
    if (auto found = queue_facades.find(queue); found != queue_facades.end()) return found->second->caller_mutex;
  }
  return gfx::queue_mutex(queue);
}
}  // namespace
VkResult native_queue_work(VkQueue queue, const std::function<VkResult(VkQueue)>& operation) {
  auto facade = queue_facade(queue);
  if (!facade) return operation(queue);
  auto result = facade->deferred->wait_submitted(facade->deferred_index);
  if (result != VK_SUCCESS) return result;
  return facade->backend->submit(facade->backend_index, operation);
}
VkResult native_queue_work(VkQueue queue, std::span<const VkSemaphore> waits,
    std::span<const VkSemaphore> signals, const std::function<VkResult(VkQueue)>& operation,
    const bool* waits_issued) {
  auto facade = queue_facade(queue);
  return facade ? facade->deferred->native_work(facade->deferred_index, waits, signals, operation, waits_issued)
                : operation(queue);
}
VkResult external_semaphore_signal(VkDevice device, VkSemaphore semaphore) {
  auto dispatcher = deferred_device(device);
  return dispatcher ? dispatcher->external_signal(semaphore) : VK_SUCCESS;
}
VkResult external_queue_work(VkDevice device, VkQueue queue, std::span<const VkSemaphore> waits,
    std::span<const VkSemaphore> signals, const std::function<VkResult(VkQueue)>& operation) {
  std::shared_ptr<QueueFacade> facade;
  if (queue_facades_active.load(std::memory_order_acquire)) {
    std::lock_guard lock(state_lock);
    for (const auto& [handle, candidate] : queue_facades)
      if (candidate->device == device && candidate->native == queue) { facade = candidate; break; }
  }
  return facade ? facade->deferred->native_work(facade->deferred_index, waits, signals, operation)
                : operation(queue);
}
VkResult flush_queue_submissions(VkQueue queue) {
  auto facade = queue_facade(queue);
  if (!facade) return VK_SUCCESS;
  // A guest may host-signal a timeline only after xrEndFrame returns. Avoid
  // trapping the compositor on that future host call; native waits remain.
  const auto result = facade->deferred->wait_submitted(facade->deferred_index, 100'000'000);
  if (result == VK_TIMEOUT) {
    log::warn("vulkan", "Image handoff still has deferred queue work after 100 ms");
    return VK_SUCCESS;
  }
  return result;
}
VkResult flush_queue_submissions(VkDevice device, std::uint32_t family, std::uint32_t index) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return VK_SUCCESS;
  VkQueue queue{};
  {
    std::lock_guard lock(state_lock);
    if (auto d = facade_families.find(device); d != facade_families.end())
      if (auto f = d->second.find({family, 0}); f != d->second.end() && index < f->second.size())
        queue = f->second[index];
  }
  return flush_queue_submissions(queue);
}
namespace {
bool facade_queue(VkDevice device, std::uint32_t family, std::uint32_t index,
    VkDeviceQueueCreateFlags flags, VkQueue* out) {
  if (!queue_facades_active.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(state_lock);
  auto d = facade_families.find(device);
  if (d == facade_families.end()) return false;
  auto f = d->second.find({family, flags});
  if (f == d->second.end()) return false;
  if (out) *out = index < f->second.size() ? f->second[index] : VK_NULL_HANDLE;
  return true;
}
void install_queue_facades(VkDevice device, const VkDeviceCreateInfo& info,
    const std::map<std::uint32_t, std::uint32_t>& shared) {
  if (shared.empty()) return;
  auto vk = [&](const char* name) { return cleanup_device_proc(device, name); };
  SerializedQueues::Driver driver{
      reinterpret_cast<PFN_vkCreateFence>(vk("vkCreateFence")),
      reinterpret_cast<PFN_vkDestroyFence>(vk("vkDestroyFence")),
      reinterpret_cast<PFN_vkResetFences>(vk("vkResetFences")),
      reinterpret_cast<PFN_vkGetFenceStatus>(vk("vkGetFenceStatus")),
      reinterpret_cast<PFN_vkWaitForFences>(vk("vkWaitForFences")),
      reinterpret_cast<PFN_vkQueueSubmit>(vk("vkQueueSubmit")),
      reinterpret_cast<PFN_vkQueueWaitIdle>(vk("vkQueueWaitIdle"))};
  std::map<VkQueue, std::shared_ptr<SerializedQueues>> backends;
  std::vector<std::shared_ptr<QueueFacade>> facades;
  std::vector<DeferredQueueSubmissions::Binding> bindings;
  std::set<VkQueue> timed;
  // Track every guest producer on this device, including unshared families:
  // their signals can release waits retained on a shared family.
  for (std::uint32_t n = 0; n < info.queueCreateInfoCount; ++n) {
    const auto& requested = info.pQueueCreateInfos[n];
    // Shared devices reject protected queues before installation; flags are
    // zero here, so vkGetDeviceQueue is sufficient for every native queue.
    for (std::uint32_t index = 0; index < requested.queueCount; ++index) {
      VkQueue native{};
      host<PFN_vkGetDeviceQueue>(device, "vkGetDeviceQueue")(
          device, requested.queueFamilyIndex, host_queue_index(device, requested.queueFamilyIndex, index), &native);
      if (timed.insert(native).second) timing_queue(device, native, requested.queueFamilyIndex);
      auto& backend = backends[native];
      if (!backend) backend = std::make_shared<SerializedQueues>(device, native,
          requested.queueCount, gfx::queue_mutex(native), driver, false);
      auto facade = std::make_shared<QueueFacade>();
      facade->native = native; facade->device = device;
      facade->backend = backend; facade->backend_index = index;
      facade->deferred_index = static_cast<std::uint32_t>(bindings.size());
      bindings.push_back({backend, index});
      const auto handle = reinterpret_cast<VkQueue>(facade.get());
      // Physical exclusion belongs to the backend; caller exclusion stays on
      // this existing facade, never in the native DeviceQueueLock registry.
      {
        std::lock_guard lock(state_lock);
        children[h2g(handle)] = device;
        queues[handle] = queues.at(native);
        queue_facades.emplace(handle, facade);
        facade_families[device][{requested.queueFamilyIndex, requested.flags}].push_back(handle);
      }
      facades.push_back(std::move(facade));
    }
  }
  auto counter = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(vk("vkGetSemaphoreCounterValue"));
  if (!counter) counter = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(vk("vkGetSemaphoreCounterValueKHR"));
  if (!counter) counter = +[](VkDevice, VkSemaphore, std::uint64_t*) -> VkResult {
    return VK_ERROR_FEATURE_NOT_PRESENT;
  };
  auto dispatcher = std::make_shared<DeferredQueueSubmissions>(device, std::move(bindings),
      dispatch_submit, counter, dispatch_submit2);
  for (auto& facade : facades) facade->deferred = dispatcher;
  {
    std::lock_guard lock(state_lock);
    deferred_devices.emplace(device, dispatcher);
    queue_facades_active.store(true, std::memory_order_release);
    invalidate_layer_procedures();
  }
  log::info("vulkan", "Deferred guest queue facades: {}", facades.size());
}
void forget_queue_facades(VkDevice device) {
  std::lock_guard lock(state_lock);
  std::erase_if(queue_facades, [&](const auto& row) { return row.second->device == device; });
  facade_families.erase(device);
  deferred_devices.erase(device);
  invalidate_layer_procedures();
  queue_facades_active.store(!queue_facades.empty(), std::memory_order_release);
}
}  // namespace
// adopt_device registers every created queue, so one exists before any vkGetDeviceQueue.
std::optional<InternalQueue> internal_queue(VkDevice device) {
  std::lock_guard lock(state_lock);
  for (auto& [queue, binding] : queues)
    if (binding.device == device && !queue_facades.contains(queue)) return InternalQueue{queue, binding.submission_mutex};
  return std::nullopt;
}
std::vector<std::uint32_t> device_queue_families(VkDevice device) {
  std::lock_guard lock(state_lock);
  std::set<std::uint32_t> families;
  for (const auto& [queue, binding] : queues)
    if (binding.device == device) families.insert(binding.family);
  return {families.begin(), families.end()};
}
GuestAddr instance_proc(VkInstance instance, const char* name) {
  if (!name) return 0;
  auto missing = [&](const char* reason) -> GuestAddr {
    if (venture::environment::getenv("VENTURE_TRACE_VULKAN"))
      log::info("vulkan", "vkGetInstanceProcAddr returned null: {} ({})", name, reason);
    return 0;
  };
  auto* c = find_command(name);
  if (!c || !command_allowed(*c)) return missing("unavailable command");
  if (!instance && c->scope != Scope::global) return missing("requires an instance");
  if (instance && c->name == "vkCreateAndroidSurfaceKHR") {
    std::lock_guard lock(state_lock);
    auto it = instances.find(instance);
    if (it == instances.end() || !it->second.extensions.contains("VK_KHR_android_surface"))
      return missing("Android surface extension not enabled");
  } else if (!override_proc(name)) {
    // A Vulkan 1.0 guest can use proc availability to choose between the
    // legacy and KHR queries. Keep its original view of the host resolver.
    if (c->extensions == VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) {
      std::lock_guard lock(state_lock);
      auto it = instances.find(instance);
      if (it != instances.end() && it->second.private_texture_properties2)
        return missing("host-only texture extension");
    }
    if (!loader() || !loader()(instance, name)) return missing("host resolver");
  }
  return thunk(*c);
}
GuestAddr device_proc(VkDevice device, const char* name) {
  if (!name) return 0;
  auto missing = [&](const char* reason) -> GuestAddr {
    if (venture::environment::getenv("VENTURE_TRACE_VULKAN"))
      log::info("vulkan", "vkGetDeviceProcAddr returned null: {} ({})", name, reason);
    return 0;
  };
  if (!device) return missing("requires a device");
  auto* c = find_command(name);
  if (!c || !command_allowed(*c) ||
      (c->scope != Scope::device && c->scope != Scope::queue && c->scope != Scope::command_buffer))
    return missing("unavailable command or device scope");
  {
    std::lock_guard lock(state_lock);
    auto it = devices.find(device);
    if (it != devices.end() && !enabled_command(*c, it->second)) return missing("capability not enabled");
  }
  if (!host_proc(Scope::device, h2g(device), name) && !override_proc(name)) return missing("host resolver");
  return thunk(*c);
}
std::shared_ptr<HleLibrary> create_library() {
  auto library = std::make_shared<HleLibrary>("libvulkan.so", std::vector<std::string>{"libvulkan.so.1"});
  // Register translated entry points without creating a GPU device. The loader
  // exports dispatch stubs; vkGet*ProcAddr and each call validate host support.
  for (const auto& c : commands) {
    if (!command_allowed(c)) continue;
    library->add_function(c.name, thunk(c));
  }
  return library;
}
void register_library() {
  // Vulkan structures are translated for LP64 only. A 32-bit process sees a
  // device without Vulkan, as ARM32 GLES-only phones were, so engines take GLES.
  if (process_config().isa() == GuestIsa::a64) Linker::get().register_hle_library(create_library());
  register_hardware_buffer_allocator();
}
hle::Handler command_handler(std::string_view name) {
  auto* c = find_command(name);
  return c && command_allowed(*c) ? c->handler : nullptr;
}
std::size_t command_count() { return std::size(commands); }

void add_device_release_hook(void (*hook)(VkDevice)) {
  std::lock_guard lock(release_hooks_lock);
  if (std::find(release_hooks.begin(), release_hooks.end(), hook) == release_hooks.end())
    release_hooks.push_back(hook);
}
// Layer functions resolve their next command on every forwarded call. Resolved
// pointers are kept per thread and dropped with the dispatch snapshots, so a
// warm call takes no state_lock. The pointer only selects the entry; the
// retained text decides a hit, so a reused name buffer resolves its contents.
struct RawProcCache {
  VkDevice device{};
  const char* name{};
  std::string text;
  std::uint64_t generation{};
  PFN_vkGetInstanceProcAddr loader{};
  PFN_vkVoidFunction proc{};
};
PFN_vkVoidFunction raw_device_proc_uncached(VkDevice device, const char* name);
PFN_vkVoidFunction raw_device_proc(VkDevice device, const char* name) {
  auto& cache = thread_lifetime::local<std::array<RawProcCache, 32>, struct RawProcCaches>();
  const auto key = reinterpret_cast<std::uintptr_t>(name) ^ reinterpret_cast<std::uintptr_t>(device);
  auto& entry = cache[((key >> 3) ^ (key >> 11)) % cache.size()];
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  const auto gipa = loader();
  if (entry.device == device && entry.name == name && entry.generation == generation && entry.loader == gipa &&
      entry.text == name)
    return entry.proc;
  auto p = raw_device_proc_uncached(device, name);
  if (p) {
    entry.device = device;
    entry.name = name;
    entry.text = name;
    entry.generation = generation;
    entry.loader = gipa;
    entry.proc = p;
  }
  return p;
}
PFN_vkVoidFunction raw_device_proc_uncached(VkDevice device, const char* name) {
  auto p = observed_host_proc(Scope::device, h2g(device), name);
  if (p) return p;
  for (const auto& c : commands)
    if (c.canonical == name && c.name != name) {
      p = observed_host_proc(Scope::device, h2g(device), c.name.data());
      if (p) return p;
    }
  return nullptr;
}
PFN_vkVoidFunction FixedDeviceProcedure::lookup(VkDevice device, const char* name) {
  if (reference_forwarding) return raw_device_proc(device, name);
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  const auto gipa = loader();
  // Keep a few devices warm together. The general cache handles the
  // rest without evicting an existing entry on each device switch.
  for (auto& entry : entries) {
    if (entry.generation == generation && entry.loader == gipa) {
      if (entry.device == device) return entry.function;
      continue;
    }
    auto function = raw_device_proc_uncached(device, name);
    if (function) entry = {device, generation, gipa, function};
    return function;
  }
  return raw_device_proc(device, name);
}
PFN_vkVoidFunction cleanup_device_proc(VkDevice device, const char* name) {
  return host_proc(Scope::device, h2g(device), name);
}
PFN_vkVoidFunction raw_physical_proc_uncached(VkPhysicalDevice physical, const char* name) {
  // Pointer availability does not permit a core 1.1 query on a 1.0 instance.
  // Our decode and resolve layers must use the enabled KHR alias there too.
  constexpr std::array<std::pair<const char*, const char*>, 7> properties2{{
      {"vkGetPhysicalDeviceFeatures2", "vkGetPhysicalDeviceFeatures2KHR"},
      {"vkGetPhysicalDeviceProperties2", "vkGetPhysicalDeviceProperties2KHR"},
      {"vkGetPhysicalDeviceFormatProperties2", "vkGetPhysicalDeviceFormatProperties2KHR"},
      {"vkGetPhysicalDeviceImageFormatProperties2", "vkGetPhysicalDeviceImageFormatProperties2KHR"},
      {"vkGetPhysicalDeviceQueueFamilyProperties2", "vkGetPhysicalDeviceQueueFamilyProperties2KHR"},
      {"vkGetPhysicalDeviceMemoryProperties2", "vkGetPhysicalDeviceMemoryProperties2KHR"},
      {"vkGetPhysicalDeviceSparseImageFormatProperties2", "vkGetPhysicalDeviceSparseImageFormatProperties2KHR"},
  }};
  for (auto [core, khr] : properties2) {
    if (std::string_view(name) != core && std::string_view(name) != khr) continue;
    std::uint32_t version = gfx::gpu_device().api_version;
    bool extension = false;
    {
      std::lock_guard lock(state_lock);
      if (auto p = physicals.find(physical); p != physicals.end())
        if (auto i = instances.find(p->second); i != instances.end()) {
          version = i->second.version;
          extension = i->second.host_properties2 || i->second.extensions.contains(
              VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        }
    }
    if (version < VK_API_VERSION_1_1 && !extension) return nullptr;
    return observed_host_proc(Scope::physical, h2g(physical),
                              version >= VK_API_VERSION_1_1 ? core : khr);
  }
  auto p = observed_host_proc(Scope::physical, h2g(physical), name);
  if (p) return p;
  for (const auto& c : commands)
    if (c.canonical == name && c.name != name) {
      p = observed_host_proc(Scope::physical, h2g(physical), c.name.data());
      if (p) return p;
    }
  return nullptr;
}
std::uint32_t physical_instance_version(VkPhysicalDevice physical) {
  std::lock_guard lock(state_lock);
  if (auto p = physicals.find(physical); p != physicals.end())
    if (auto i = instances.find(p->second); i != instances.end()) return i->second.version;
  return 0;
}
std::uint32_t physical_query_version(VkPhysicalDevice physical) {
  return reference_forwarding ? 0 : physical_instance_version(physical);
}
PFN_vkVoidFunction raw_physical_proc(VkPhysicalDevice physical, const char* name) {
  if (reference_forwarding) return raw_physical_proc_uncached(physical, name);
  // Cache only successful lookups for registered instances. Their lifetime,
  // enabled aliases and physical mappings are covered by the layer generation.
  // The name may be a mutable caller buffer. Retain the registry's spelling.
  struct Entry {
    VkPhysicalDevice physical{};
    std::string_view name;
    std::uint64_t generation{};
    PFN_vkGetInstanceProcAddr loader{};
    PFN_vkVoidFunction proc{};
  };
  // Alternate image and format probes must not evict each other depending
  // on the placement of string literals. Allow two spellings of equal length.
  thread_local std::array<std::array<Entry, 2>, 8> cache;
  const std::string_view requested{name};
  const auto key = reinterpret_cast<std::uintptr_t>(physical);
  auto& entries = cache[(requested.size() ^ (key >> 3) ^ (key >> 11)) % cache.size()];
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  const auto gipa = loader();
  for (const auto& entry : entries)
    if (entry.physical == physical && entry.generation == generation && entry.loader == gipa && entry.name == requested)
      return entry.proc;
  const auto proc = raw_physical_proc_uncached(physical, name);
  if (!proc) return nullptr;
  const auto* command = find_command(requested);
  if (command && command->scope == Scope::physical && physical_query_version(physical)) {
    if (entries[0].physical != physical || entries[0].name != requested) entries[1] = entries[0];
    entries[0] = {physical, command->name, generation, gipa, proc};
  }
  return proc;
}
VkDevice command_device(VkCommandBuffer command) {
  // The device generation covers teardown. A freed buffer, including
  // implicit retirement with its pool, changes its own bucket as well.
  struct Entry {
    VkCommandBuffer command{};
    std::uint64_t generation{}, epoch{};
    VkDevice device{};
  };
  thread_local std::array<Entry, 8> cache;
  const auto key = reinterpret_cast<std::uintptr_t>(command);
  auto& entry = cache[((key >> 4) ^ (key >> 16)) % cache.size()];
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  const auto epoch = command_epoch(key).load(std::memory_order_acquire);
  if (entry.command == command && entry.generation == generation && entry.epoch == epoch) return entry.device;
  std::lock_guard lock(state_lock);
  auto it = children.find(h2g(command));
  if (it == children.end()) throw std::runtime_error("untracked Vulkan command buffer");
  entry = {command, generation, epoch, it->second};
  return it->second;
}
VkCommandPool command_pool(VkCommandBuffer command) {
  std::lock_guard lock(state_lock);
  auto it = command_pools.find(command);
  if (it == command_pools.end()) throw std::runtime_error("untracked Vulkan command buffer");
  return it->second;
}
bool with_live_physical(VkPhysicalDevice physical, const std::function<void()>& use) {
  std::lock_guard lock(state_lock);
  for (const auto& [device, record] : devices)
    if (record.physical == physical) {
      use();
      return true;
    }
  return false;
}
VkPhysicalDevice device_physical(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  if (it == devices.end()) throw std::runtime_error("untracked Vulkan device");
  return it->second.physical;
}
bool device_density_maps_enabled(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  return it != devices.end() && it->second.density_maps;
}
VkInstance device_instance(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  if (it == devices.end()) throw std::runtime_error("untracked Vulkan device");
  return it->second.instance;
}
std::uint32_t device_api_version(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  if (it == devices.end()) throw std::runtime_error("untracked Vulkan device");
  return it->second.version;
}
PFN_vkGetBufferDeviceAddress texture_buffer_address(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  return it == devices.end() ? nullptr : it->second.texture_buffer_address;
}
TexturePipelineOptions texture_pipeline_options(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  return it != devices.end() ? it->second.texture_options : TexturePipelineOptions{};
}
bool device_null_descriptor(VkDevice device) {
  std::lock_guard lock(state_lock);
  auto it = devices.find(device);
  return it != devices.end() && it->second.null_vertex_bindings;
}
std::uint32_t command_null_vertex_bindings(VkCommandBuffer command) {
  std::lock_guard lock(state_lock);
  auto it = command_pools.find(command);
  if (it == command_pools.end()) return 0;
  auto bindings = pool_null_vertex_bindings.find(it->second);
  return bindings == pool_null_vertex_bindings.end() ? 0 : bindings->second;
}
VkQueueFlags command_queue_flags(VkCommandBuffer command) {
  std::lock_guard lock(state_lock);
  auto it = command_pools.find(command);
  if (it == command_pools.end()) return 0;
  auto flags = pool_flags.find(it->second);
  return flags != pool_flags.end() ? flags->second : 0;
}
bool command_supports_compute(VkCommandBuffer command) {
  return command_queue_flags(command) & VK_QUEUE_COMPUTE_BIT;
}

// XR invokes host ABI functions. Unlike generated guest handlers, these need
// their own translation scope before entering the same creation implementation.
static VkResult VKAPI_CALL xr_create_instance(const VkInstanceCreateInfo* info,
                                              const VkAllocationCallbacks* alloc, VkInstance* out) {
  try {
    if (!info) return VK_ERROR_INITIALIZATION_FAILED;
    Chain chain;
    auto copy = *info;
    copy.pNext = chain.translate(info->pNext);
    if (chain.result() != VK_SUCCESS) return chain.result();
    return create_instance_impl(&copy, translate_allocator(alloc), out, true);
  } catch (const std::bad_alloc&) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  } catch (const std::exception& e) {
    log::error("vulkan", "XR Vulkan instance creation: {}", e.what());
    return VK_ERROR_INITIALIZATION_FAILED;
  }
}
static VkResult VKAPI_CALL xr_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* alloc, VkDevice* out) {
  try {
    if (!info) return VK_ERROR_INITIALIZATION_FAILED;
    Chain chain;
    auto copy = *info;
    copy.pNext = chain.translate(info->pNext);
    if (chain.result() != VK_SUCCESS) return chain.result();
    return create_device_impl(physical, &copy, translate_allocator(alloc), out, true);
  } catch (const std::bad_alloc&) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  } catch (const std::exception& e) {
    log::error("vulkan", "XR Vulkan device creation: {}", e.what());
    return VK_ERROR_INITIALIZATION_FAILED;
  }
}
PFN_vkVoidFunction VKAPI_CALL xr_host_proc(VkInstance instance, const char* name) {
  if (!name) return nullptr;
  if (std::string_view(name) == "vkCreateInstance")
    return reinterpret_cast<PFN_vkVoidFunction>(xr_create_instance);
  if (std::string_view(name) == "vkCreateDevice")
    return reinterpret_cast<PFN_vkVoidFunction>(xr_create_device);
  if (std::string_view(name) == "vkEnumeratePhysicalDevices")
    return reinterpret_cast<PFN_vkVoidFunction>(enumerate_physicals);
  auto fn = loader() ? loader()(instance, name) : nullptr;
  if (!fn) venture::xr::note_unresolved_vulkan_proc(name);
  return fn;
}

thread_local XrResolverScope* XrResolverScope::current_ = nullptr;
XrResolverScope::XrResolverScope(GuestAddr resolver) : previous_(current_), resolver_(resolver) {
  current_ = this;
}
XrResolverScope::~XrResolverScope() { current_ = previous_; }
const VkAllocationCallbacks* XrResolverScope::allocator(const VkAllocationCallbacks* guest) {
  guest_allocator_ = guest;
  try {
    host_allocator_ = translate_allocator(guest);
  } catch (const std::exception& e) {
    log::warn("vulkan", "The game's XR Vulkan allocator is unusable ({}); the runtime allocates for itself", e.what());
    host_allocator_ = nullptr;
  }
  return host_allocator_;
}
bool XrResolverScope::active() { return current_ != nullptr; }
PFN_vkVoidFunction VKAPI_CALL XrResolverScope::proc(VkInstance instance, const char* name) {
  if (!name) return nullptr;
  // OpenXR may retain this resolver for the instance lifetime and query
  // platform commands that are intentionally absent from the Android table.
  // Only creation needs the guest application's synchronous enable2 hooks.
  if (!current_ || (std::string_view(name) != "vkCreateInstance" &&
                    std::string_view(name) != "vkCreateDevice"))
    return xr_host_proc(instance, name);
  try {
    auto fn = GuestThread::adopt_current().call(current_->resolver_, {h2g(instance), h2g(name)});
    if (!fn) return nullptr;
    if (std::string_view(name) == "vkCreateInstance") {
      current_->instance_create_ = fn;
      return reinterpret_cast<PFN_vkVoidFunction>(create_instance_callback);
    }
    if (std::string_view(name) == "vkCreateDevice") {
      current_->device_create_ = fn;
      return reinterpret_cast<PFN_vkVoidFunction>(create_device_callback);
    }
  } catch (const std::exception& e) {
    log::error("vulkan", "XR Vulkan resolver callback failed: {}", e.what());
  }
  return nullptr;
}
VkResult VKAPI_CALL XrResolverScope::create_instance_callback(const VkInstanceCreateInfo* info,
    const VkAllocationCallbacks* alloc, VkInstance* out) {
  if (!current_ || !current_->instance_create_) return VK_ERROR_INITIALIZATION_FAILED;
  try {
    return static_cast<VkResult>(GuestThread::adopt_current().call(
        current_->instance_create_, {h2g(info), h2g(current_->guest_allocator(alloc)), h2g(out)}));
  } catch (const std::exception& e) {
    log::error("vulkan", "XR guest vkCreateInstance callback failed: {}", e.what());
    return VK_ERROR_INITIALIZATION_FAILED;
  }
}
VkResult VKAPI_CALL XrResolverScope::create_device_callback(VkPhysicalDevice physical,
    const VkDeviceCreateInfo* info, const VkAllocationCallbacks* alloc, VkDevice* out) {
  if (!current_ || !current_->device_create_) return VK_ERROR_INITIALIZATION_FAILED;
  ++current_->device_calls_;
  try {
    return static_cast<VkResult>(GuestThread::adopt_current().call(
        current_->device_create_, {h2g(physical), h2g(info), h2g(current_->guest_allocator(alloc)), h2g(out)}));
  } catch (const std::exception& e) {
    log::error("vulkan", "XR guest vkCreateDevice callback failed: {}", e.what());
    return VK_ERROR_INITIALIZATION_FAILED;
  }
}
void end_app_after_device_loss() {
  // North Star kept submitting after an amdgpu page fault lost its device; the
  // driver's GTT grew to 32 GB in a minute and the host OOM killer took other
  // desktop applications. OS quit already accepts loss in its own wait.
  // Embedded fixtures keep exception control of their simulated losses.
  auto* thread = GuestThread::current();
  if (!thread || os_quit::requested() || !terminal_guest_process_exit()) return;
  // Injected capture and overlay tools are a known cause; the launcher names them.
  injected_modules::log_loaded(true);
  log::error("vulkan-fault", "Native Vulkan device lost on guest tid {}; ending the app as a fatal error", thread->tid());
  record_guest_process_failure(1);
  exit_guest_process(1);
}
stall_finder::GpuEvidence stall_evidence() {
  stall_finder::GpuEvidence e;
  e.summary = live_fault_markers(e.lines);
  std::vector<std::pair<VkQueue, std::shared_ptr<QueueFacade>>> facades;
  {
    std::unique_lock lock(state_lock, std::try_to_lock);
    if (!lock.owns_lock()) e.lines.push_back("Vulkan state lock busy: Venture's queue dispatcher not read");
    else for (const auto& [queue, facade] : queue_facades) facades.emplace_back(queue, facade);
  }
  for (const auto& [queue, facade] : facades) {
    if (!facade->deferred) continue;
    const auto held = facade->deferred->try_pending(facade->deferred_index);
    if (!held) e.lines.push_back(std::format("queue {:#x}: Venture's queue dispatcher busy (a thread is inside it)",
                                             sync_trace::handle(queue)));
    else if (*held)
      e.lines.push_back(std::format("queue {:#x}: Venture's queue dispatcher holds {} submissions until the "
                                    "semaphores they wait for are signalled", sync_trace::handle(queue), *held));
  }
  for (const auto& [queue, owner] : gfx::held_queue_locks()) e.held_queue_locks.emplace_back(sync_trace::handle(queue), owner);
  return e;
}
static std::atomic<bool> quit_device_lost{false};
bool os_quit_device_lost() { return quit_device_lost.load(); }
namespace {
// One thread, started early, that runs the quit's bounded wait (see vulkan.h).
struct OsQuitWorker {
  std::mutex mutex;
  std::condition_variable ready;
  std::function<void()> job;
  bool started = false, taken = false;
};
OsQuitWorker& os_quit_worker() {
  static auto* worker = new OsQuitWorker;  // a detached thread may outlive exit
  return *worker;
}
}  // namespace
void prestart_os_quit_worker() {
  auto& w = os_quit_worker();
  std::lock_guard lock(w.mutex);
  if (w.started) return;
  try {
    std::thread([&w] {
      std::unique_lock lock(w.mutex);
      w.ready.wait(lock, [&] { return bool(w.job); });
      auto job = std::move(w.job);
      lock.unlock();
      job();
    }).detach();
    w.started = true;
  } catch (const std::system_error& error) {
    log::warn("launch", "OS quit Vulkan worker not started early: {}", error.what());
  }
}
bool wait_devices_for_os_quit(std::chrono::milliseconds bound) {
  // Guest execution must already be stopped. Snapshot the dispatch pointers;
  // never retain the registry lock while acquiring queue locks or in a driver.
  std::vector<std::pair<VkDevice, PFN_vkDeviceWaitIdle>> pending;
  {
    std::unique_lock lock(state_lock, std::try_to_lock);
    if (!lock.owns_lock()) {
      log::error("launch", "OS quit Vulkan registry is still held by a host call");
      return false;
    }
    for (const auto& [device, record] : devices)
      pending.emplace_back(device, reinterpret_cast<PFN_vkDeviceWaitIdle>(
          host_proc(Scope::device, h2g(device), "vkDeviceWaitIdle")));
    auto shared = gfx::gpu_device().device;
    if (shared && !devices.contains(shared))
      pending.emplace_back(shared, reinterpret_cast<PFN_vkDeviceWaitIdle>(
          host_proc(Scope::device, h2g(shared), "vkDeviceWaitIdle")));
  }
  // Vulkan has no cancellable DeviceWaitIdle. An OS-backed future bounds both
  // queue acquisition and driver waits. On timeout the caller records P1 and
  // ends the worker; it must never destroy a device still used by this helper.
  auto task = std::make_shared<std::packaged_task<bool()>>([pending = std::move(pending)] {
    for (const auto& [device, idle] : pending) {
      if (!idle) {
        log::error("launch", "OS quit Vulkan device={} has no native wait-idle", h2g(device));
        return false;
      }
      if (auto dispatcher = deferred_device(device)) {
        auto result = dispatcher->flush();
        if (result != VK_SUCCESS) return false;
        for (std::uint32_t i = 0; i < dispatcher->queue_count(); ++i)
          if (dispatcher->pending(i)) {
            log::error("launch", "OS quit deferred Vulkan queue {} has unissued work", i);
            return false;
          }
      }
      log::info("launch", "OS quit Vulkan device={} waiting for queue locks and device idle", h2g(device));
      VkResult result;
      {
        gfx::DeviceQueueLock queues(device);
        log::info("launch", "OS quit Vulkan device={} queue locks held; waiting for device idle", h2g(device));
        result = idle(device);
      }
      log::info("launch", "OS quit Vulkan device={} wait-idle result={} device_lost={}",
          h2g(device), int(result), result == VK_ERROR_DEVICE_LOST);
      if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return false;
      if (result == VK_ERROR_DEVICE_LOST) quit_device_lost = true;
      // Device loss is already a terminal native state. Record it, without
      // invoking guest fault callbacks or trying to destroy its child objects.
    }
    return true;
  });
  auto complete = task->get_future();
  std::thread worker;
  {
    auto& w = os_quit_worker();
    std::unique_lock lock(w.mutex);
    if (w.started && !w.taken) {
      w.taken = true;
      w.job = [task] { (*task)(); };
      lock.unlock();
      w.ready.notify_one();
    } else {
      lock.unlock();
      worker = std::thread([task] { (*task)(); });
    }
  }
  if (complete.wait_for(bound) != std::future_status::ready) {
    if (worker.joinable()) worker.detach();
    log::error("launch", "OS quit Vulkan queue/device idle timed out after {} ms (P1)", bound.count());
    for (const auto& [queue, owner] : gfx::held_queue_locks())
      log::error("launch", "OS quit Vulkan queue={} lock still held by thread {}", sync_trace::handle(queue), owner);
    return false;
  }
  if (worker.joinable()) worker.join();
  try { return complete.get(); }
  catch (const std::exception& error) {
    log::error("launch", "OS quit Vulkan idle exception: {}", error.what());
    return false;
  }
}
void release_os_device_resources(VkDevice device) { release_device_resources(device); }
}  // namespace venture::vulkan
