#pragma once
#include <vector>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <atomic>
#include <memory>
#include <mutex>
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

#include "vulkan.h"

namespace venture::vulkan {
// A layer's own Vulkan operation failed with `result`. The dispatch boundary
// returns that result from a command that has one; a command without one is
// skipped with a warning when the result is out of memory (a texture left
// blank instead of a fatal signal), and fails as before otherwise.
struct LayerFailure : std::runtime_error {
  VkResult result;
  LayerFailure(VkResult result, const std::string& what) : std::runtime_error(what), result(result) {}
};
inline bool out_of_memory_result(VkResult result) {
  return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY ||
         result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL ||
         result == VK_ERROR_FRAGMENTATION;
}
// Host allocation failures (texture.cpp): one line naming the likely limit
// (core/alloc_failure.h) with the memory type, its heap, the memory budget,
// the live allocation count and commit. memory_type past the device's type
// count reports no type (an object, not memory).
void report_gpu_memory_failure(VkDevice device, std::string_view what, VkDeviceSize size, std::uint32_t memory_type);
// The process's live vkAllocateMemory count as far as Venture sees it: the
// guest's allocations and the layers' own (texture pools, companions).
void note_device_memory(std::int64_t delta);
std::uint64_t live_device_memory();
// Optional per-thread call census plus cumulative lifetime invalidations.
// Timing samples turn the cumulative values into aligned per-frame deltas.
struct ForwardingCallSample {
  std::int32_t guest_tid;
  const char* command;
  std::uint64_t calls, in_jit;
};
struct ForwardingSample {
  std::uint64_t layer_generation;
  // allocate commands, free commands, create pool, destroy pool.
  std::array<std::uint64_t, 4> lifetime_events;
  std::uint64_t dropped_census_threads;
  std::uint64_t busy_census_threads = 0;
  std::vector<ForwardingCallSample> calls;
};
ForwardingSample forwarding_sample();
std::optional<std::pair<std::uint32_t, std::uint32_t>> private_texture_queue(
    std::span<const VkQueueFamilyProperties> families,
    std::span<const VkDeviceQueueCreateInfo> requested);
// A queue of the device for runtime-internal submissions, with the submission
// mutex shared by guest calls on that queue. Empty if the device has none.
struct InternalQueue {
  VkQueue queue;
  std::shared_ptr<std::recursive_mutex> mutex;
};
std::optional<InternalQueue> internal_queue(VkDevice device);
std::vector<std::uint32_t> device_queue_families(VkDevice device);
// The private queue has no guest submissions waiting on future guest signals.
void configure_lazy_texture_device(VkDevice device, VkQueue queue, std::uint32_t family,
                                    const VkPhysicalDeviceFeatures& features);
// Venture's texture passes and guest submissions so far, for a device-fault report.
std::string texture_pass_census();
VkResult texture_submit(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits,
                        VkFence fence, PFN_vkQueueSubmit native);
VkResult texture_submit2(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits,
                         VkFence fence, PFN_vkQueueSubmit2 native);
void texture_queue_idle(VkQueue queue);
void texture_queue_uncertain(VkQueue queue);

// VENTURE_VULKAN_ADDRESS_LOG diagnostic (address_log.cpp).
bool address_log_enabled();
void address_log_instance_extensions(std::vector<const char*>& names, const std::vector<VkExtensionProperties>& host);
void address_log_attach(VkInstance instance);
void address_log_detach(VkInstance instance);
bool address_log_device(const std::vector<VkExtensionProperties>& host);
// At a device fault: logs the live or recently unbound range holding the page
// of `address`, or that none did. Nothing when the diagnostic is off.
void address_log_describe(std::uint64_t address, std::uint64_t precision);
// The lines address_log_describe logs; tests feed bindings with address_log_note.
std::vector<std::string> address_log_matches(std::uint64_t address, std::uint64_t precision);
void address_log_note(bool bind, std::uint64_t base, std::uint64_t size, int type, std::uint64_t handle,
                      unsigned flags = 0);
void address_log_reset();

// Android surfaces and swapchains without a host surface (wsi.cpp).
// Emulated extensions are never enabled on the host; host WSI ones stay hidden.
bool emulated_wsi_extension(std::string_view name);
bool host_wsi_extension(std::string_view name);
void wsi_instance_extensions(std::vector<VkExtensionProperties>& values);
void wsi_device_extensions(std::vector<VkExtensionProperties>& values);
// Entry points that replace the host's, and the layer rewriting PRESENT_SRC_KHR.
PFN_vkVoidFunction wsi_override(std::string_view name);
PFN_vkVoidFunction wsi_proc(std::string_view name);
void release_wsi_device(VkDevice device);

// Guest vkFreeMemory waits for the work submitted before it (deferred_free.cpp).
PFN_vkVoidFunction deferred_free_proc(std::string_view name);
// Before each guest submission or sparse bind reaches the driver and after a
// successful one, with the queue held; and after vkQueueWaitIdle.
void deferred_free_submitting(VkQueue queue);
void deferred_free_submitted(VkQueue queue);
void deferred_free_queue_idle(VkQueue queue);
void release_deferred_free_device(VkDevice device);
// Private suballocations cannot be reused while preceding GPU work still runs.
void defer_gpu_release(VkDevice device, std::function<void()> release);
// The serial of the queue's latest guest submission (counted by deferred_free_submitting).
std::uint64_t deferred_free_serial(VkQueue queue);
// Makes a fence follow the queue's latest guest submission (one empty batch, unless one does already),
// so its completion is seen promptly. Not under texture_lock: it takes the queue's submission mutex.
void deferred_free_cover(VkQueue queue);
// Runs `release` at once if each queue has completed the given serial, else once it has; pending
// releases are checked at every guest submission and queue wait idle.
void defer_until_complete(VkDevice device, std::vector<std::pair<VkQueue, std::uint64_t>> waits,
                          std::function<void()> release);
// Tests: frees of the device still waiting for the GPU.
std::size_t deferred_free_pending(VkDevice device);

// Android SYNC_FD semaphore/fence payloads as guest sync-file descriptors.
PFN_vkVoidFunction sync_fd_proc(std::string_view name);
bool sync_fd_extension(std::string_view name);
void sync_fd_extensions(std::vector<VkExtensionProperties>& properties);
VkResult sync_fd_chain(VkBaseOutStructure* structure);
void release_sync_fd_device(VkDevice device);
// Guest semaphore waits in successful queue submissions.
void sync_fd_submitted(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits);
void sync_fd_submitted(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits);
// A binary semaphore the guest signals again while an earlier signal is still
// unwaited (Unity signals per-batch semaphores it never waits on, which Quest
// tolerates) breaks VUID-vkQueueSubmit-pSignalSemaphores-00067 and made the
// shared-queue dispatcher refuse the whole batch. Until a semaphore is first
// waited on, its repeated signals are dropped from the batches: it stays
// signaled. Waits are noted in every waiting command (submit, sparse binding,
// presentation, SYNC_FD export), so a semaphore that was ever waited on keeps
// every signal. Returns `submits` or a filtered copy in `storage`.
struct BinarySignalStorage {
  std::vector<VkSubmitInfo> submits;
  std::vector<VkSubmitInfo2> submits2;
  std::vector<std::vector<VkSemaphore>> signals;
  std::vector<std::vector<VkSemaphoreSubmitInfo>> signals2;
};
const VkSubmitInfo* filter_binary_signals(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits,
                                          BinarySignalStorage& storage);
const VkSubmitInfo2* filter_binary_signals(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits,
                                           BinarySignalStorage& storage);
void note_binary_waits(VkQueue queue, std::uint32_t count, const VkBindSparseInfo* binds);
// Tests: records kept for the device's semaphore exports, and host signals
// issued by SYNC_FD semaphore imports (all devices).
struct SyncFdState {
  std::size_t export_records = 0;
  std::uint64_t import_signals = 0;
};
SyncFdState sync_fd_state(VkDevice device);

// VK_ANDROID_external_memory_android_hardware_buffer (hardware_buffer.cpp).
bool hardware_buffers_supported();
bool hardware_buffer_extension(std::string_view name);
void hardware_buffer_extensions(std::vector<VkExtensionProperties>& properties);
// Host extension for a guest one, or nullptr when it is translated instead.
const char* hardware_buffer_host_extension(const char* name);
void hardware_buffer_chain(VkBaseOutStructure* structure);
PFN_vkVoidFunction hardware_buffer_proc(std::string_view name);
void release_hardware_buffer_device(VkDevice device);
// Runs for each guest VkDevice before the host vkDestroyDevice, while it is still
// valid, so other HLE libraries release the objects they created on it.
void add_device_release_hook(void (*hook)(VkDevice));
void register_hardware_buffer_allocator();

PFN_vkVoidFunction raw_device_proc(VkDevice device, const char* name);
// Capture while the device resolver is alive for teardown. Unlike raw_device_proc,
// this bypasses result-observer wrappers, which resolve the driver again at call time.
PFN_vkVoidFunction cleanup_device_proc(VkDevice device, const char* name);
PFN_vkVoidFunction raw_physical_proc(VkPhysicalDevice physical, const char* name);
std::uint32_t physical_instance_version(VkPhysicalDevice physical);
// Zero for unregistered physicals and reference forwarding, which bypass caches.
std::uint32_t physical_query_version(VkPhysicalDevice physical);
VkDevice command_device(VkCommandBuffer command);
VkCommandPool command_pool(VkCommandBuffer command);
VkPhysicalDevice device_physical(VkDevice device);
// Runs `use` while a device of `physical` is alive (and none can be destroyed);
// false, without running it, when none is.
bool with_live_physical(VkPhysicalDevice physical, const std::function<void()>& use);
bool device_density_maps_enabled(VkDevice device);
// Quest devices always have VK_EXT_fragment_density_map. On a host without it the
// guest is offered it anyway (VENTURE_VULKAN_QUEST_DENSITY_MAPS=0 opts out); its
// density maps are never read (chain.cpp renders those passes at full rate).
bool emulated_density_maps(VkPhysicalDevice physical);
inline constexpr VkExtent2D emulated_density_texel_min{8, 8}, emulated_density_texel_max{32, 32};
std::uint32_t device_api_version(VkDevice device);
PFN_vkGetBufferDeviceAddress texture_buffer_address(VkDevice device);
struct TexturePipelineOptions {
  bool small_groups = false;
  // An empty value keeps the driver's original cache key. Zero is the XGL base layout.
  std::optional<std::uint32_t> amd_layout;
};
TexturePipelineOptions texture_pipeline_options(VkDevice device);
VkInstance device_instance(VkDevice device);
bool command_supports_compute(VkCommandBuffer command);
// The queue flags of the family of the command buffer's pool (0: unknown).
VkQueueFlags command_queue_flags(VkCommandBuffer command);
// Vertex bindings a guest graphics command buffer starts with bound to VK_NULL_HANDLE
// (nullDescriptor), so a binding the guest never binds reads zero as on Quest; 0 when
// the device lacks nullDescriptor or the buffer's pool has no graphics.
inline constexpr std::uint32_t max_null_vertex_bindings = 32;
std::uint32_t command_null_vertex_bindings(VkCommandBuffer command);
// The pass-through layers between the guest's dispatch and the host, top first.
// A layer forwards a command it intercepts to the next layer below it that also
// intercepts it, else to the host, so every layer sees every call it hooks.
enum class Layer { dispatch, breadcrumbs, render_check, render_area, multiview, hardware_buffer, sync_fd, external, wsi, shader, bound_sets, texture, pipeline_inputs, pipeline, deferred_free, descriptor_fill, multiview_resolve, foveation };
PFN_vkVoidFunction pipeline_input_proc(std::string_view name);
// Whether the device has nullDescriptor enabled (VENTURE_VULKAN_NULL_DESCRIPTORS).
bool device_null_descriptor(VkDevice device);
// New descriptor sets start with null descriptors (descriptor_fill.cpp).
inline constexpr std::uint32_t max_null_fill_count = 256;  // larger arrays (descriptor indexing) stay unwritten
struct NullFillBinding {
  std::uint32_t binding = 0;
  VkDescriptorType type{};
  std::uint32_t count = 0;
  bool sampler = false;   // writes the shared default sampler
  bool variable = false;  // VARIABLE_DESCRIPTOR_COUNT: the allocation gives the count
};
// The bindings of a layout that get null descriptors, in binding order. Push
// descriptor layouts get none unless `push` (the unbound set guard pushes them).
std::vector<NullFillBinding> null_fill_plan(const VkDescriptorSetLayoutCreateInfo& info, bool push = false);
// Buffer bindings of a layout that the fill leaves unwritten (push descriptor and
// descriptor buffer layouts, arrays past max_null_fill_count), one entry each.
std::vector<std::string> unfilled_buffer_bindings(const VkDescriptorSetLayoutCreateInfo& info);
// What the null fill covered on a device, for a fault at a 0xdeadbeef fill address.
std::vector<std::string> descriptor_fill_fault_notes(VkDevice device);
PFN_vkVoidFunction descriptor_fill_proc(std::string_view name);
// Unbound descriptor sets (bound_sets.cpp). A pipeline bind whose layout has a
// set index nothing bound or pushed on that bind point binds (or pushes) a set
// of null descriptors there; a set the game never bound before the next
// pipeline bind or the end of recording is logged once per pipeline layout.
// Only sets 0..31 are tracked.
inline constexpr std::uint32_t max_tracked_sets = 32;
// Equal for identically defined set layouts (Vulkan's compatibility rule).
std::uint64_t set_layout_hash(const VkDescriptorSetLayoutCreateInfo& info);
struct SetLayoutShape {
  std::uint64_t hash = 0;
  bool used = false;  // has bindings, so a shader can read it
  bool push = false;  // push descriptor layout
};
struct PipelineLayoutShape {
  std::array<std::uint64_t, max_tracked_sets> prefix{};  // equal: compatible for set i
  std::uint32_t required = 0;                            // sets with bindings
  std::uint32_t push = 0;                                // push descriptor sets
  std::uint32_t count = 0;
};
PipelineLayoutShape pipeline_layout_shape(std::span<const SetLayoutShape> sets,
                                          std::span<const VkPushConstantRange> ranges);
// The sets bound on one bind point of a command buffer since it began.
struct BindPointSets {
  static constexpr std::uint64_t unknown = ~std::uint64_t(0);  // bound with a layout not tracked
  std::uint32_t bound = 0;
  std::array<std::uint64_t, max_tracked_sets> compat{};
  // A bind or push of sets [first, first + count) with `layout` (nullptr: unknown).
  void bind(const PipelineLayoutShape* layout, std::uint32_t first, std::uint32_t count);
  struct Unmet {
    std::uint32_t missing = 0;       // never bound or pushed
    std::uint32_t incompatible = 0;  // last bound with a layout not compatible for that set
  };
  Unmet unmet(const PipelineLayoutShape& pipeline) const;
};
PFN_vkVoidFunction bound_sets_proc(std::string_view name);
// A Venture compute pass (texture decode, depth conversion) recorded into a guest
// command buffer and replayed the guest's compute state after it.
void note_venture_compute_pass(VkCommandBuffer command);
// Unbound set hits and guard binds so far, for a device-fault report.
std::vector<std::string> bound_sets_fault_notes();
void release_descriptor_fill_device(VkDevice device);
PFN_vkVoidFunction shader_proc(std::string_view name);
// Empty means no change. Explicit initializers and nonnumeric types stay intact.
std::vector<std::uint32_t> initialize_shader_locals(std::span<const std::uint32_t> code);
// Drops every RelaxedPrecision decoration, so all stages run at full precision
// (see shader.cpp). Empty means no change.
std::vector<std::uint32_t> full_precision_shaders(std::span<const std::uint32_t> code);
// Declares storage images Format Unknown (adding the WithoutFormat capabilities)
// so loads and stores follow the bound view format, as Adreno does. A type whose
// rewrite would duplicate another declaration keeps its format. Empty: no change.
// Declarations whose SPIR-V Image Format is in `keep` stay as declared.
std::vector<std::uint32_t> formatless_storage_images(std::span<const std::uint32_t> code,
                                                     std::span<const std::uint32_t> keep = {});
// The VkFormat a SPIR-V storage Image Format names, or VK_FORMAT_UNDEFINED.
VkFormat storage_image_format(std::uint32_t spirv_format);
// Guest devices created with shaderStorageImage{Read,Write}WithoutFormat enabled.
bool storage_format_rewrite_enabled();
// `keep`: SPIR-V Image Formats whose VkFormat lacks STORAGE_{READ,WRITE}_WITHOUT_FORMAT
// on this device, so a declaration of that format must not become Unknown.
void set_storage_without_format(VkDevice device, bool enabled, std::vector<std::uint32_t> keep = {});
bool breadcrumbs_enabled();
PFN_vkVoidFunction breadcrumb_proc(std::string_view name);
// buffer_marker: VK_AMD_buffer_marker is enabled on the device (per-draw markers).
void prepare_breadcrumb_device(VkDevice device, bool checkpoints, bool buffer_marker);
// Guest submissions, in order, for the per-queue marker readout.
void note_breadcrumb_submits(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits);
void note_breadcrumb_submits(VkQueue queue, std::uint32_t count, const VkSubmitInfo2* submits);
void release_breadcrumb_device(VkDevice device);
void report_breadcrumbs(VkDevice device, VkQueue queue = VK_NULL_HANDLE);
// The first layer below `self` that intercepts `name`, or nullptr for the host.
// next_proc(Layer::dispatch, name) is the top of the stack.
PFN_vkVoidFunction next_proc(Layer self, std::string_view name);
// The dispatch-level entry for `name` when it is a layer function and every
// layer intercepting `name` is audited for in-JIT forwarding, else nullptr.
PFN_vkVoidFunction jit_dispatch_proc(Layer self, std::string_view name);
inline std::atomic<std::uint64_t> layer_procedure_generation{1};
inline void invalidate_layer_procedures() {
  layer_procedure_generation.fetch_add(1, std::memory_order_release);
}
template <std::size_t N> struct ProcedureName {
  char value[N];
  constexpr ProcedureName(const char (&name)[N]) {
    for (std::size_t i = 0; i < N; ++i) value[i] = name[i];
  }
};
// A literal command name identifies its own slot, so the hot path can
// skip dynamic-name hashing and string comparison. Keep device, loader
// and lifetime checks distinct from the layer-only cache below.
class FixedDeviceProcedure {
 public:
  template <ProcedureName Name> static PFN_vkVoidFunction get(VkDevice device) {
    thread_local FixedDeviceProcedure cache;
    return cache.lookup(device, Name.value);
  }

 private:
  struct Entry {
    VkDevice device{};
    std::uint64_t generation{};
    PFN_vkGetInstanceProcAddr loader{};
    PFN_vkVoidFunction function{};
  };
  std::array<Entry, 4> entries{};
  PFN_vkVoidFunction lookup(VkDevice device, const char* name);
};
// Only layer entry points are cached here. Native procedures retain their
// device/loader-scoped resolver and observation wrappers.
template <Layer Self, ProcedureName Name, auto Resolve = next_proc>
struct LayerProcedureSlot {
  struct Entry {
    std::uint64_t generation = 0;
    PFN_vkVoidFunction function = nullptr;
  };
  inline static std::mutex mutex;
  inline static Entry shared;
  static Entry& local() { thread_local Entry entry; return entry; }
};
template <Layer Self, ProcedureName Name,
          auto Resolve = next_proc> PFN_vkVoidFunction cached_layer_proc() {
  using Slot = LayerProcedureSlot<Self, Name, Resolve>;
  auto& local = Slot::local();
  const auto generation = layer_procedure_generation.load(std::memory_order_acquire);
  if (local.generation == generation) return local.function;
  std::lock_guard lock(Slot::mutex);
  if (Slot::shared.generation != generation)
    Slot::shared = {generation, Resolve(Self, Name.value)};
  local = Slot::shared;
  return local.function;
}
// In-JIT admission must never initialize a slot or wait for its slow owner.
template <Layer Self, ProcedureName Name, auto Resolve = next_proc>
bool try_cached_layer_proc(PFN_vkVoidFunction& function) {
  const auto& entry = LayerProcedureSlot<Self, Name, Resolve>::local();
  if (entry.generation != layer_procedure_generation.load(std::memory_order_acquire)) return false;
  function = entry.function;
  return true;
}
PFN_vkVoidFunction texture_proc(std::string_view name);
// Keeps rendering inside every attachment: clamps host framebuffers and render
// areas to the smallest attachment and dynamic scissors to the render area.
PFN_vkVoidFunction render_area_proc(std::string_view name);
// Whether a multiview subpass input reads the current view's layer, as a
// render on the device shows (subpass_input_probe.cpp).
enum class SubpassInputProbe { own_layer, other_layer, unavailable };
// Renders a two-view pass whose second subpass copies the first's color out
// with subpassLoad and reads back what view 1 got. Uses a graphics queue the
// device was created with (queues[0] of a family without create flags) before
// anything else submits to it. Never throws: unavailable on any failure.
// Writes the elapsed time to `milliseconds` when given. Keep startup
// bounded to one second. Explicit readback tests can request a longer wait.
SubpassInputProbe probe_subpass_inputs(VkPhysicalDevice physical, VkDevice device,
                                       std::span<const VkDeviceQueueCreateInfo> queues,
                                       double* milliseconds = nullptr, PFN_vkCreateGraphicsPipelines create = nullptr,
                                       std::uint64_t wait_ns = 1'000'000'000);
// The probe's file in `directory`, one per driver: vendor, device and driver version.
std::filesystem::path subpass_input_probe_file(const std::filesystem::path& directory, std::uint32_t vendor_id,
                                               std::uint32_t device_id, std::uint32_t driver_version);
// The result stored in `file`; unavailable when missing or unreadable.
SubpassInputProbe cached_subpass_input_probe(const std::filesystem::path& file);
// Stores a conclusive result (unavailable is not stored). Never throws.
void cache_subpass_input_probe(const std::filesystem::path& file, SubpassInputProbe result);
// Whether a single-layer shading-rate view in a two-view pass gives view 1 the
// rates of the view's next layer, as a render on the device shows
// (rate_layer_probe.cpp): next_layer on a GPU that reads rate images layered
// though it reports no layered rate attachments, same_layer as the
// specification has it.
enum class RateLayerProbe { next_layer, same_layer, unavailable };
// Renders the two-view pass with `texel`-pixel rate texels on a graphics queue
// the device was created with, before anything else submits to it. Never
// throws: unavailable on any failure.
RateLayerProbe probe_rate_layers(VkPhysicalDevice physical, VkDevice device,
                                 std::span<const VkDeviceQueueCreateInfo> queues, std::uint32_t texel,
                                 double* milliseconds = nullptr);
std::filesystem::path rate_layer_probe_file(const std::filesystem::path& directory, std::uint32_t vendor_id,
                                            std::uint32_t device_id, std::uint32_t driver_version);
RateLayerProbe cached_rate_layer_probe(const std::filesystem::path& file);
void cache_rate_layer_probe(const std::filesystem::path& file, RateLayerProbe result);
// Subpass inputs read as sampled images (input_attachments.cpp): on when the
// probe shows a multiview subpass input reading another view's layer (AMD's
// and Intel's Windows drivers read the first view's), or, when the probe
// could not run, on AMD's Windows driver.
bool sampled_input_reads();
void set_sampled_input_reads(bool on);  // tests
bool sampled_input_driver(std::uint32_t driver_id, bool multiview, SubpassInputProbe probe);
// VENTURE_VULKAN_SAMPLED_INPUTS: "1" forces sampled inputs on, "0" off, else unset.
std::optional<bool> sampled_input_override();
// <Venture data>/cache/gpu-probes; empty when the data folder is unknown.
std::filesystem::path gpu_probe_cache_directory();
// Probes once per driver: the result is kept in `cache_directory` (empty: not kept).
// Never throws.
void choose_sampled_input_reads(VkPhysicalDevice physical, VkDevice device, const VkDeviceCreateInfo& info,
                                const std::filesystem::path& cache_directory);
// INPUT_ATTACHMENT becomes SAMPLED_IMAGE while sampled_input_reads().
VkDescriptorType sampled_input_type(VkDescriptorType type);
// The module with its subpass inputs read as sampled 2D array layers at
// ViewIndex; empty when it has none or cannot be rewritten.
std::vector<std::uint32_t> sample_subpass_inputs(std::span<const std::uint32_t> code);
// The module with each multisampled subpass input (subpassInputMS) whose input
// attachment index is set in `single_sampled` read as single-sampled: its image
// type loses MS and its subpassLoad its Sample operand. Empty when no such input
// can be changed. A one-sample attachment read through an MS type is invalid
// (VUID-RuntimeSpirv-samples-08726 once read as a sampled image).
std::vector<std::uint32_t> single_sample_subpass_inputs(std::span<const std::uint32_t> code,
                                                        std::uint32_t single_sampled);
// The input attachments of a render pass's subpass that have one sample, as a
// mask of input attachment indices below 32 (render_area.cpp); 0 when none or
// the render pass is unknown.
std::uint32_t single_sampled_subpass_inputs(VkRenderPass pass, std::uint32_t subpass);
// The one-layer 2D array view standing in for a 2D view written to an input
// attachment descriptor (render_area.cpp), else the view itself.
VkImageView sampled_input_view(VkImageView view);
// Subpass dependencies a render pass lacks for its attachment accesses and
// layout transitions between subpasses (subpass_sync.cpp); empty when the
// guest's own dependencies cover them.
std::vector<VkSubpassDependency> missing_subpass_dependencies(const VkRenderPassCreateInfo& info);
std::vector<VkSubpassDependency2> missing_subpass_dependencies(const VkRenderPassCreateInfo2& info);
// Preserve constant per-view shader values across rasterizer interpolation.
PFN_vkVoidFunction multiview_proc(std::string_view name);
void release_render_commands(VkCommandBuffer command);
// Images whose current layout Venture needs where it records its own work
// after the guest's on a queue (VrApi eye images; tracked_layouts.cpp). The
// guest's layout transitions (barriers, render pass final layouts) are noted per
// command buffer as recorded and take effect when a submission is accepted.
void track_layouts(VkImage image, std::uint32_t mips, std::uint32_t layers, VkImageLayout layout);
void untrack_layouts(VkImage image);
bool layouts_tracked(VkImage image);
void note_layout(VkCommandBuffer command, VkImage image, const VkImageSubresourceRange& range, VkImageLayout layout);
void note_layouts(VkCommandBuffer command, std::uint32_t count, const VkImageMemoryBarrier* barriers);
void note_layouts(VkCommandBuffer command, const VkDependencyInfo* info);
void note_executed_layouts(VkCommandBuffer primary, std::uint32_t count, const VkCommandBuffer* secondaries);
void forget_command_layouts(VkCommandBuffer command);
void submitted_layouts(std::uint32_t count, const VkSubmitInfo* submits);
void submitted_layouts(std::uint32_t count, const VkSubmitInfo2* submits);
// The game's own vkQueueSubmit call (before any deferral): checks watched
// zero-copy images against their ImageOwnership.
void guest_submitting_layouts(std::uint32_t count, const VkSubmitInfo* submits);
void guest_submitting_layouts(std::uint32_t count, const VkSubmitInfo2* submits);
// Per subresource, mip-major ([mip * layers + layer]); empty if untracked.
std::vector<VkImageLayout> tracked_layouts(VkImage image);
// A tracked image that alternates between the game and an XR runtime (OpenXR
// zero-copy eye images). `guest` is false while the XR runtime has it; a
// submission that changes its layout or ends a render pass on it then sets
// `violated` and records the layout. untrack_layouts also unwatches.
struct ImageOwnership {
  std::atomic<bool> guest{false};
  std::atomic<bool> violated{false};
  std::atomic<int> violation_layout{0};
};
void watch_ownership(VkImage image, std::shared_ptr<ImageOwnership> owner);
// Attachment images created outside the guest's vkCreateImage (XR eye images).
void note_image(VkImage image, const VkImageCreateInfo& info);
void forget_image(VkImage image);
// Tests: the extent recorded for an attachment image, or 0x0.
VkExtent2D attachment_extent(VkImage image);
// Tests: whether resolve sources get SwiftShader's stand-ins regardless of the
// driver; nullopt restores the driver check.
void force_resolve_stand_ins(std::optional<bool> enabled);
// VENTURE_TRACE_VULKAN: render-target bounds checks wrapping the commands above.
PFN_vkVoidFunction render_check_proc(std::string_view name);
void release_texture_device(VkDevice device);
// Start the decoder on a worker at device setup. First use shares its result;
// device release joins it before destroying any Vulkan objects.
void prepare_texture_device(VkDevice device);
std::optional<bool> texture_push_override();
VkPipeline wait_texture_pipeline(VkDevice device);
// A reset, free or re-recording of `command`: Venture's objects recorded into it
// (descriptor pools, scratch, sources) are released once the device's queues
// have completed the work submitted before this call (defer_gpu_release).
void release_texture_commands(VkDevice device, VkCommandBuffer command);
// Tests: released command buffers of the device whose passes may still run.
std::size_t texture_commands_retiring(VkDevice device);
void trim_texture_pool(VkDevice device, VkCommandPool pool);
// Returns only bytes of idle private scratch handed back to its allocator.
std::uint64_t trim_idle_decode_buffers(VkDevice device, VkDeviceSize keep);
void texture_extensions(VkPhysicalDevice physical, std::vector<VkExtensionProperties>& extensions);
void guest_texture_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures& features);
VkResult host_texture_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures& requested);
// The anisotropy Venture gives the game's samplers on this GPU, or 0 for the
// game's own (gfx/anisotropy.h); host_texture_features enables samplerAnisotropy for it.
float guest_anisotropy(VkPhysicalDevice physical);
// VK_EXT_texture_compression_astc_hdr, reported like a Quest's Adreno and decoded
// to FP16 where the host lacks it; host_astc_hdr clears the guest's request.
bool guest_astc_hdr(VkPhysicalDevice physical);
bool host_astc_hdr(VkPhysicalDevice physical);
void host_astc_hdr_features(VkPhysicalDevice physical, const void* chain);
// Tests: decode compressed formats even where the host samples them natively
// (SwiftShader has ASTC and ETC2), so suites exercise the emulated path.
void force_texture_emulation(bool forced);
// Tests: the host is taken to refuse every LINEAR image of a compressed format it
// samples (SwiftShader accepts them; most GPUs do not), so those images are decoded.
void force_linear_compressed_refusal(bool forced);
// Tests: 1 stores every eligible decoded texture as BC7, 0 never, 2 by GPU memory threshold, -1 as configured.
void force_texture_compression(int mode);
// Install an idle test queue only when the host has no private texture queue.
void ensure_texture_source_test_queue(VkDevice device, VkQueue queue, std::uint32_t family);
void force_pageable_texture_sources(bool forced);
// Test hooks use the same retirement path, bypassing only its idle deadline.
void trim_texture_sources(VkDevice device);
void wait_texture_sources(VkDevice device);
bool texture_source_gpu_resident(VkImage image);
void set_texture_source_worker_hook(std::function<void()> hook);
// Tests: called after the first chunk while the worker owns the source copy guard.
void set_texture_source_copy_hook(std::function<void()> hook);
std::size_t texture_source_scan_count(VkDevice device);
// Tests: the host images backing an emulated compressed image (TextureStorage
// planes), or none when the handle has no emulated-texture record.
std::vector<VkImage> emulated_texture_planes(VkImage image);
}  // namespace venture::vulkan
