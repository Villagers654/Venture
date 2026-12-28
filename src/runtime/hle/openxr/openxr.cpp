#include "core/wait.h"
#include "core/session_timeline.h"
#include "core/xr_call_trace.h"
#include <utility>
#include <atomic>
#include "xr/haptic_sequence.h"
#include "xr/haptic_output.h"
#include "xr/menu_chord.h"
#include "xr/clock.h"
#include "xr/reference_spaces.h"
#include "xr/display_override.h"
#include "xr/desktop_mirror.h"
#include "xr/panel_window.h"
#include "common/environment.h"
#include "common/first_frame_progress.h"
#include "common/log.h"
#include "core/engine_policy.h"
#include "core/process.h"
#include "core/thread.h"
#include "core/shutdown_trace.h"
#include "core/signals.h"
#include "core/thread_runtime.h"
#include "gfx/gpu_device.h"
#include "hle/openxr/state.h"
#include "hle/openxr/controller_layer.h"
#include "xr/presentation.h"
#include "xr/subimage_rect.h"
#include "hle/openxr/passthrough.h"
#include "hle/openxr/sphere_layers.h"
#include "hle/openxr/layer_layout.h"
#include "hle/vulkan/vulkan.h"
#include "hle/vulkan/timing.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <memory_resource>
#include <mutex>
#include <numbers>
#include <optional>
#include <thread>

namespace venture::hle::openxr {
namespace {
// The two translation passes and field-of-view crops need stable addresses
// until xrEndFrame returns. Large frames spill to the upstream resource.
// Asynchronous submission still takes its own deep copy via OwnedFrameEnd.
class LayerStorage {
 public:
  std::pmr::memory_resource* resource() { return &arena_; }
  std::byte* copy(const void* source, std::size_t size) {
    return static_cast<std::byte*>(std::memcpy(arena_.allocate(size), source, size));
  }

 private:
  alignas(std::max_align_t) std::byte local_[1024];
  std::pmr::monotonic_buffer_resource arena_{local_, sizeof(local_)};
};

// XR_KHR_opengl_es_enable: a GLES subimage rect has its origin at the image's
// bottom-left corner. The GLES image bridge flips every image vertically
// (gfx/xr_images.cpp), so the host must sample the mirrored rows. Host copies
// of layer structures get y' = height - y - h for each XrSwapchainSubImage of a
// bridged swapchain, including projection views and their next chains.
// XR_FB_composition_layer_image_layout is applied here, not by the host: a
// VERTICAL_FLIP layer's chains are copied with reversed rows, which mirrors
// their rects again, and the node never reaches the host. For bottom-up surfaces,
// VERTICAL_FLIP cancels the default row reversal.
// Guest handles are replaced by lazy host presentation handles in these
// copies; application structures and private image handles stay unchanged.
class PresentationLayers {
 public:
  explicit PresentationLayers(LayerStorage& storage, bool host = false)
      : submitted(storage.resource()), flipped(storage.resource()), storage_(storage), host_(host) {}
  FrameSwapchains submitted, flipped;
  // One application layer; collects its swapchains into `flipped` on request.
  const void* layer(const void* node) {
    flip_ = false;
    return chain(node);
  }
  const void* chain(const void* node, bool explicit_depth = false) {
    if (!node) return nullptr;
    auto base = static_cast<const XrBaseInStructure*>(node);
    if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW && full_rate_composition())
      explicit_depth = has_explicit_depth(base->next);
    return structure(base, next(base->next, explicit_depth), explicit_depth);
  }

 private:
  LayerStorage& storage_;
  bool host_, flip_ = false;
  static bool has_explicit_depth(const void* node) {
    if (!node || !full_rate_composition() || !enabled("XR_KHR_composition_layer_depth")) return false;
    for (auto* p = static_cast<const XrBaseInStructure*>(node); p; p = p->next)
      if (p->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) return true;
    return false;
  }
  static bool guest_only_depth(const XrBaseInStructure* p) {
    XrSwapchain chain{};
    if (p->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR)
      chain = reinterpret_cast<const XrCompositionLayerDepthInfoKHR*>(p)->subImage.swapchain;
    else if (p->type == XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB)
      chain = reinterpret_cast<const XrCompositionLayerSpaceWarpInfoFB*>(p)->depthSubImage.swapchain;
    else
      return false;
    const auto found = state().swapchains.find(chain);
    return found != state().swapchains.end() && found->second.guest_only;
  }
  // OpenXR "Valid Usage for Structure Pointer Chains": runtimes ignore
  // next-chain nodes of extensions the application did not enable. Host
  // copies omit them so the host never reads them either; OVRPlugin attaches
  // XrCompositionLayerSpaceWarpInfoFB without enabling XR_FB_space_warp.
  const void* next(const void* node, bool explicit_depth) {
    // The collection pass already filtered guest nodes and may have synthesized
    // host-native depth. Preserve that normalized chain during handle mapping.
    if (host_) return chain(node, explicit_depth);
    for (auto p = static_cast<const XrBaseInStructure*>(node); p; p = p->next) {
      if (p->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB) {
        if (enabled("XR_FB_composition_layer_image_layout") &&
            (reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(p)->flags &
             XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB))
          flip_ = true;
        continue;
      }
      // Non-identity transforms were drawn locally. An identity node must
      // not cost a copy of the eyes or reach a host lacking the extension.
      if (p->type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR &&
          !host_xr().enabled_extensions.contains("XR_KHR_composition_layer_color_scale_bias")) continue;
      // Depth in a chain the host has no format for stays the guest's.
      if (guest_only_depth(p)) continue;
      const auto* metadata = fields(p->type);
      if (!metadata && full_rate_composition()) continue;
      if (!metadata || !*metadata->extension || enabled(metadata->extension)) return chain(p, explicit_depth);
    }
    return nullptr;
  }

 public:
  // Per structure type: its size and the offsets of XrSwapchainSubImage members
  // and of projection-view arrays with their uint32 count, from registry metadata.
  struct Fields {
    std::size_t size = 0;
    const char* extension = "";
    std::vector<std::size_t> subimages;
    std::vector<std::size_t> swapchains;
    std::vector<std::pair<std::size_t, std::size_t>> views;  // pointer, count
  };
  static const Fields* fields(XrStructureType type) {
    static const auto table = [] {
      std::map<XrStructureType, Fields> out;
      for (const auto& s : structure_metadata()) {
        Fields f{s.size, s.extension};
        for (const auto& m : member_metadata()) {
          if (std::string_view(m.structure) != s.name) continue;
          if (!m.pointer && std::string_view(m.type) == "XrSwapchainSubImage")
            f.subimages.push_back(m.offset);
          else if (!m.pointer && std::string_view(m.type) == "XrSwapchain")
            f.swapchains.push_back(m.offset);
          else if (m.pointer && m.length && std::string_view(m.type) == "XrCompositionLayerProjectionView")
            for (const auto& count : member_metadata())
              if (std::string_view(count.structure) == s.name && std::string_view(count.name) == m.length &&
                  count.size == sizeof(std::uint32_t))
                f.views.emplace_back(m.offset, count.offset);
        }
        out.emplace(s.type, std::move(f));
      }
      return out;
    }();
    auto it = table.find(type);
    return it == table.end() ? nullptr : &it->second;
  }

 private:
  const void* structure(const XrBaseInStructure* source, const void* next, bool explicit_depth = false) {
    if (source->type == XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB &&
        full_rate_composition() && !host_xr().enabled_extensions.contains("XR_FB_space_warp")) {
      // Every application frame is presented at the host's native cadence.
      // Preserve usable depth for native reprojection; never forward a mobile
      // motion-vector structure to a host that did not enable its extension.
      // An explicit KHR depth node takes precedence over the lower-resolution
      // depth carried for motion-vector extrapolation.
      if (explicit_depth) return next;
      for (auto* p = static_cast<const XrBaseInStructure*>(next); p; p = p->next)
        if (p->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) return next;
      if (!host_xr().enabled_extensions.contains("XR_KHR_composition_layer_depth")) return next;
      const auto& warp = *reinterpret_cast<const XrCompositionLayerSpaceWarpInfoFB*>(source);
      const auto found = state().swapchains.find(warp.depthSubImage.swapchain);
      const auto& rect = warp.depthSubImage.imageRect;
      if (found == state().swapchains.end() ||
          warp.depthSubImage.imageArrayIndex >= found->second.info.arraySize ||
          rect.offset.x < 0 || rect.offset.y < 0 || rect.extent.width <= 0 || rect.extent.height <= 0 ||
          std::int64_t(rect.offset.x) + rect.extent.width > found->second.info.width ||
          std::int64_t(rect.offset.y) + rect.extent.height > found->second.info.height ||
          !std::isfinite(warp.minDepth) || !std::isfinite(warp.maxDepth) ||
          warp.minDepth < 0 || warp.maxDepth > 1 || warp.minDepth > warp.maxDepth ||
          !(warp.nearZ > 0) || !(warp.farZ > 0) || warp.nearZ == warp.farZ) {
        static std::atomic_flag reported = ATOMIC_FLAG_INIT;
        if (!reported.test_and_set(std::memory_order_relaxed))
          log::warn("xr", "Ignoring unusable optional motion depth on a full-rate host");
        return next;
      }
      XrCompositionLayerDepthInfoKHR depth{XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR, next,
          warp.depthSubImage, warp.minDepth, warp.maxDepth, warp.nearZ, warp.farZ};
      auto* node = storage_.copy(&depth, sizeof(depth));
      return structure(reinterpret_cast<const XrBaseInStructure*>(node), next);
    }
    const auto* f = fields(source->type);
    if (!f) return source;
    const auto* bytes = reinterpret_cast<const std::byte*>(source);
    std::byte* copy = nullptr;
    auto writable = [&] {
      if (!copy) copy = storage_.copy(source, f->size);
      return copy;
    };
    if (next != source->next)
      reinterpret_cast<XrBaseInStructure*>(writable())->next = static_cast<const XrBaseInStructure*>(next);
    for (auto offset : f->subimages) {
      XrSwapchainSubImage sub;
      std::memcpy(&sub, bytes + offset, sizeof(sub));
      if (map_subimage(sub)) std::memcpy(writable() + offset, &sub, sizeof(sub));
    }
    for (auto offset : f->swapchains) {
      XrSwapchain handle;
      std::memcpy(&handle, bytes + offset, sizeof(handle));
      if (auto it = state().swapchains.find(handle); it != state().swapchains.end()) {
        if (host_) {
          handle = presented_handle(it->second);
          std::memcpy(writable() + offset, &handle, sizeof(handle));
        } else {
          submitted.insert(handle);
          if (flip_) flipped.insert(handle);
        }
      }
    }
    for (auto [pointer, length] : f->views) {
      const XrCompositionLayerProjectionView* views;
      std::uint32_t count;
      std::memcpy(&views, bytes + pointer, sizeof(views));
      std::memcpy(&count, bytes + length, sizeof(count));
      if (!views || !count) continue;
      // A projection view contains one subimage and a next chain. Translate
      // both into a single array copy, created only on the first edit.
      XrCompositionLayerProjectionView* copies = nullptr;
      const auto writable_views = [&] {
        if (!copies)
          copies = reinterpret_cast<XrCompositionLayerProjectionView*>(storage_.copy(views, count * sizeof(*views)));
        return copies;
      };
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto& view = views[i];
        if (view.type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW) {
          if (const auto* mapped = chain(&view); mapped != &view)
            std::memcpy(writable_views() + i, mapped, sizeof(view));
          continue;
        }
        const void* tail = view.next ? this->next(view.next, has_explicit_depth(view.next)) : nullptr;
        auto sub = view.subImage;
        const bool remapped = map_subimage(sub);
        if (!remapped && tail == view.next) continue;
        auto& changed = writable_views()[i];
        changed.next = tail;
        if (remapped) changed.subImage = sub;
      }
      if (copies) std::memcpy(writable() + pointer, &copies, sizeof(copies));
    }
    return copy ? static_cast<const void*>(copy) : source;
  }
  bool map_subimage(XrSwapchainSubImage& sub) {
    auto it = state().swapchains.find(sub.swapchain);
    if (it == state().swapchains.end()) return false;
    // Only the collection pass supplies swapchain sets to the presenter.
    if (!host_) {
      submitted.insert(sub.swapchain);
      if (flip_) flipped.insert(sub.swapchain);
      return false;
    }
    sub.swapchain = presented_handle(it->second);
    const auto& image = it->second.info;
    if (auto clipped = venture::xr::clipped_subimage(sub.imageRect, image.width, image.height)) {
      const auto& r = sub.imageRect;
      if (!std::exchange(it->second.rect_clipped, true))
        log::warn("xr", "Clipping a layer rect {}x{}+{}+{} to its {}x{} swapchain", r.extent.width,
                  r.extent.height, r.offset.x, r.offset.y, image.width, image.height);
      sub.imageRect = *clipped;
    }
    // A zero-copy image is the game's own: no flip and no scaling.
    if (it->second.present_direct) return true;
    if (it->second.textures.empty() == it->second.host_flip) {
      const auto y = std::int64_t(it->second.info.height) - sub.imageRect.offset.y -
                     sub.imageRect.extent.height;
      // An out-of-bounds rect stays as submitted for the host to reject.
      if (y < 0 || y > INT32_MAX) return false;
      sub.imageRect.offset.y = static_cast<std::int32_t>(y);
    }
    // A guest chain over the host maximum is presented through a smaller host
    // chain (prepare_swapchains): map the rect's edges into its pixels.
    const auto& guest = it->second.info;
    const auto& host = it->second.host_info;
    if (host.width && host.height && (host.width != guest.width || host.height != guest.height)) {
      sub.imageRect = map_presentation_rect(sub.imageRect, {guest.width, guest.height}, {host.width, host.height});
    }
    return true;
  }
};

// An owned deep copy of a host frame submission, for a host xrEndFrame made
// after the guest call returns (xr::Session asynchronous submission). Nodes are
// copied by their registry size. A structure with a non-null pointer member
// other than next and its projection views is not copied: that frame submits
// synchronously.
class OwnedFrameEnd {
 public:
  bool copy(const XrFrameEndInfo& source) {
    info = source;
    layers_.resize(source.layerCount);
    for (std::uint32_t i = 0; i < source.layerCount; ++i)
      layers_[i] = static_cast<const XrCompositionLayerBaseHeader*>(node(source.layers[i]));
    info.next = node(source.next);
    info.layers = layers_.data();
    return ok_;
  }
  XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};

 private:
  struct Pointer { std::size_t offset, count = 0; bool next = false, views = false; };
  struct Layout { std::size_t size = 0; std::vector<Pointer> pointers; };
  static const Layout* layout(XrStructureType type) {
    static const auto table = [] {
      std::map<XrStructureType, Layout> out;
      for (const auto& s : structure_metadata()) {
        Layout l{s.size};
        for (const auto& m : member_metadata()) {
          if (!m.pointer || std::string_view(m.structure) != s.name) continue;
          Pointer p{m.offset};
          p.next = std::string_view(m.name) == "next";
          if (!p.next && std::string_view(m.type) == "XrCompositionLayerProjectionView" && *m.length)
            for (const auto& count : member_metadata())
              if (std::string_view(count.structure) == s.name && std::string_view(count.name) == m.length &&
                  count.size == sizeof(std::uint32_t)) {
                p.views = true;
                p.count = count.offset;
              }
          l.pointers.push_back(p);
        }
        out.emplace(s.type, std::move(l));
      }
      return out;
    }();
    // Host-only layer (passthrough.cpp), outside the guest registry tables.
    static const Layout passthrough_htc{sizeof(XrCompositionLayerPassthroughHTC),
        {Pointer{offsetof(XrCompositionLayerPassthroughHTC, next), 0, true}}};
    if (type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_HTC) return &passthrough_htc;
    auto it = table.find(type);
    return it == table.end() ? nullptr : &it->second;
  }
  const void* node(const void* source) {
    if (!source || !ok_) return nullptr;
    const auto* l = layout(static_cast<const XrBaseInStructure*>(source)->type);
    if (!l) { ok_ = false; return nullptr; }
    auto& bytes = storage_.emplace_back(l->size);
    std::memcpy(bytes.data(), source, l->size);
    for (const auto& p : l->pointers) {
      const void* pointer;
      std::memcpy(&pointer, bytes.data() + p.offset, sizeof(pointer));
      if (!pointer) continue;
      if (p.next) {
        pointer = node(pointer);
      } else if (p.views) {
        std::uint32_t count;
        std::memcpy(&count, bytes.data() + p.count, sizeof(count));
        auto& array = storage_.emplace_back(count * sizeof(XrCompositionLayerProjectionView));
        std::memcpy(array.data(), pointer, array.size());
        auto* views = reinterpret_cast<XrCompositionLayerProjectionView*>(array.data());
        for (std::uint32_t i = 0; i < count; ++i)
          views[i].next = node(views[i].next);
        pointer = array.data();
      } else {
        ok_ = false;
      }
      std::memcpy(bytes.data() + p.offset, &pointer, sizeof(pointer));
    }
    return bytes.data();
  }
  std::vector<const XrCompositionLayerBaseHeader*> layers_;
  std::deque<std::vector<std::byte>> storage_;
  bool ok_ = true;
};

// A game that quits tears OpenXR down and then ends its own process. On a Quest a
// process whose engine teardown stalls lingers unseen once its activity is gone; on a
// PC it leaves the game's window and runtime open (H3VR2 stopped after OVRManager's
// OnDestroy). When the instance of a session that ran is destroyed and no new instance
// follows within the grace, log what each guest thread is doing and end the process as
// a finished quit. Startup re-creation (OVRPlugin's preinitialize instance) never ran a
// session, and a re-created instance cancels the deadline.
constexpr auto quit_grace = std::chrono::seconds(10);
std::mutex quit_mutex;
std::condition_variable quit_changed;
std::uint64_t quit_generation = 0;
bool quit_session_ran = false;
void note_session_ran() {
  std::lock_guard lock(quit_mutex);
  quit_session_ran = true;
}
void cancel_quit_deadline() {
  {
    std::lock_guard lock(quit_mutex);
    ++quit_generation;
  }
  quit_changed.notify_all();
}
void arm_quit_deadline() {
  if (!terminal_guest_process_exit()) return;
  std::uint64_t armed;
  {
    std::lock_guard lock(quit_mutex);
    if (!quit_session_ran) return;
    quit_session_ran = false;
    armed = ++quit_generation;
  }
  std::thread([armed] {
    std::unique_lock lock(quit_mutex);
    if (quit_changed.wait_for(lock, quit_grace, [&] { return quit_generation != armed; })) return;
    lock.unlock();
    if (guest_process_exit_status() >= 0) return;
    log::warn("runtime", "The game destroyed its OpenXR instance {} s ago and is still running; ending it as a finished quit",
              quit_grace.count());
    signals::log_guest_threads("quit did not finish after the OpenXR instance was destroyed");
    exit_guest_process(0);
  }).detach();
}
}  // namespace
}  // namespace venture::hle::openxr

namespace venture::hle::openxr::guest {
XrResult xrEnumerateApiLayerProperties(std::uint32_t capacity, std::uint32_t *count,
                                       XrApiLayerProperties *properties) {
  if (!count || (capacity && !properties))
    return XR_ERROR_VALIDATION_FAILURE;
  *count = 0;
  return XR_SUCCESS;
}
XrResult xrEnumerateInstanceExtensionProperties(const char *layer, std::uint32_t capacity,
                                                std::uint32_t *count, XrExtensionProperties *out) {
  std::lock_guard lock(state().mutex);
  if (layer && *layer)
    return XR_ERROR_API_LAYER_NOT_PRESENT;
  if (!count || (capacity && !out))
    return XR_ERROR_VALIDATION_FAILURE;
  auto caps = capabilities();
  *count = static_cast<std::uint32_t>(caps.size());
  if (!capacity)
    return XR_SUCCESS;
  if (capacity < caps.size())
    return XR_ERROR_SIZE_INSUFFICIENT;
  std::uint32_t i = 0;
  for (const auto &[name, version] : caps) {
    if (out[i].type != XR_TYPE_EXTENSION_PROPERTIES || out[i].next)
      return XR_ERROR_VALIDATION_FAILURE;
    std::strcpy(out[i].extensionName, name.c_str());
    out[i++].extensionVersion = version;
  }
  return XR_SUCCESS;
}
XrResult xrInitializeLoaderKHR(const XrLoaderInitInfoBaseHeaderKHR *header) {
  std::lock_guard lock(state().mutex);
  if (!header || header->type != XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR || header->next)
    return XR_ERROR_VALIDATION_FAILURE;
  const auto &info = *reinterpret_cast<const AndroidInit *>(header);
  if (!info.vm || !info.context)
    return XR_ERROR_VALIDATION_FAILURE;
  state().vm = info.vm;
  state().context = info.context;
  log::debug("xr", "Stored guest Android loader context");
  return XR_SUCCESS;
}
XrResult xrNegotiateLoaderRuntimeInterface(const NegotiateLoaderInfo *info, NegotiateRuntimeRequest *request) {
  // XR_LOADER_INTERFACE_STRUCT_LOADER_INFO = 1, _RUNTIME_REQUEST = 3, each at struct version 1.
  if (!info || !request || info->struct_type != 1 || info->struct_version != 1 ||
      info->struct_size != sizeof(NegotiateLoaderInfo) || request->struct_type != 3 ||
      request->struct_version != 1 || request->struct_size != sizeof(NegotiateRuntimeRequest) ||
      info->min_interface_version > 1 || info->max_interface_version < 1 ||
      info->min_api_version > XR_MAKE_VERSION(1, 1, 0) || XR_VERSION_MAJOR(info->max_api_version) < 1)
    return XR_ERROR_INITIALIZATION_FAILED;
  // xrCreateInstance accepts 1.0 and 1.1 applications.
  request->runtime_interface_version = 1;
  request->runtime_api_version = std::min<XrVersion>(info->max_api_version, XR_CURRENT_API_VERSION);
  request->get_instance_proc_addr = command_thunk("xrGetInstanceProcAddr");
  log::info("xr", "A Khronos loader in the game negotiated with Venture's runtime (API {}.{})",
            XR_VERSION_MAJOR(request->runtime_api_version), XR_VERSION_MINOR(request->runtime_api_version));
  return XR_SUCCESS;
}
XrResult xrCreateInstance(const XrInstanceCreateInfo *info, XrInstance *out) {
  cancel_quit_deadline();
  std::lock_guard lock(state().mutex);
  if (!out)
    return XR_ERROR_VALIDATION_FAILURE;
  *out = XR_NULL_HANDLE;
  if (!info || info->type != XR_TYPE_INSTANCE_CREATE_INFO || info->createFlags)
    return XR_ERROR_VALIDATION_FAILURE;
  const auto minor = XR_VERSION_MINOR(info->applicationInfo.apiVersion);
  // xrLocateSpaces has a 1.0-host fallback. LOCAL_FLOOR is the additional
  // mandatory reference space in 1.1, so require its real host implementation.
  if (XR_VERSION_MAJOR(info->applicationInfo.apiVersion) != 1 || minor > 1 ||
      (minor == 1 && !host_xr().enabled_extensions.contains("XR_EXT_local_floor"))) {
    log::error("xr", "Unsupported guest OpenXR version {}.{}.{}",
               XR_VERSION_MAJOR(info->applicationInfo.apiVersion), minor,
               XR_VERSION_PATCH(info->applicationInfo.apiVersion));
    return XR_ERROR_API_VERSION_UNSUPPORTED;
  }
  if (state().instance_live)
    return XR_ERROR_LIMIT_REACHED;
  if (info->enabledApiLayerCount)
    return XR_ERROR_API_LAYER_NOT_PRESENT;
  if (info->enabledExtensionCount && !info->enabledExtensionNames)
    return XR_ERROR_VALIDATION_FAILURE;
  const auto caps = capabilities();
  std::set<std::string, std::less<>> requested;
  std::string missing;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const char *name = info->enabledExtensionNames[i];
    if (!name)
      return XR_ERROR_VALIDATION_FAILURE;
    log::info("xr", "Guest requests {}", name);
    if (!caps.contains(name))
      missing += missing.empty() ? name : std::string(", ") + name;
    requested.insert(name);
  }
  // Every unavailable name in one line, so one launch shows the whole gap.
  if (!missing.empty()) {
    log::error("xr", "Guest instance requires unavailable extensions: {}", missing);
    return XR_ERROR_EXTENSION_NOT_PRESENT;
  }
  // OVRPlugin requests both sampler extensions for a Vulkan-only instance.
  // Accept the unused API's declaration: Get/Update still require the actual
  // session graphics binding, and both sampler extensions need the base API.
  for (const char* sampler : {"XR_FB_swapchain_update_state_vulkan",
                             "XR_FB_swapchain_update_state_opengl_es"}) {
    if (requested.contains(sampler) && !requested.contains("XR_FB_swapchain_update_state"))
      return XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED;
  }
  if (requested.contains("XR_FB_foveation") && !requested.contains("XR_FB_swapchain_update_state"))
    return XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED;
  if (requested.contains("XR_FB_foveation_configuration") && !requested.contains("XR_FB_foveation"))
    return XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED;
  const AndroidInstance *android = nullptr;
  unsigned nodes = 0;
  for (auto p = static_cast<const XrBaseInStructure *>(info->next); p; p = p->next) {
    if (++nodes > 64)
      return XR_ERROR_VALIDATION_FAILURE;
    if (p->type == XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR && !android) {
      android = reinterpret_cast<const AndroidInstance *>(p);
      if (!requested.contains("XR_KHR_android_create_instance") || !android->vm || !android->activity)
        return XR_ERROR_VALIDATION_FAILURE;
      continue;
    }
    // XR_EXT_debug_utils: a messenger for instance creation itself. Its callback
    // is not called; messages go to the log (debug_utils.cpp).
    if (p->type == XR_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT && requested.contains("XR_EXT_debug_utils"))
      continue;
    return XR_ERROR_VALIDATION_FAILURE;
  }
  if (android) {
    state().vm = android->vm;
    state().context = android->activity;
  }
  auto &h = host_xr();
  if (!h.instance)
    return XR_ERROR_RUNTIME_UNAVAILABLE;
  state().enabled = std::move(requested);
  state().api_version = info->applicationInfo.apiVersion;
  state().instance_live = true;
  *out = h.instance;
  track_handle(*out, "XrInstance", static_cast<XrInstance>(nullptr));
  state().timespec_instance.store(enabled("XR_KHR_convert_timespec_time") ? *out : XrInstance{},
                                  std::memory_order_release);
  invalidate_host_procedures();
  // Runtime-gate query logging is deliberately separate from host identity.
  log::info("xr", "Guest instance created for {} on {}", process_config().package, h.runtime_name);
  return XR_SUCCESS;
}
XrResult xrDestroyInstance(XrInstance instance) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (state().reconnect.guest) {
    auto result = guest::xrDestroySession(state().reconnect.guest);
    if (XR_FAILED(result))
      return result;
  }
  controls::destroy_instance();
  state().timespec_instance.store(XrInstance{}, std::memory_order_release);
  forget_handle(instance);
  state().enabled.clear();
  state().instance_live = false;
  state().events.clear();
  invalidate_host_procedures();
  if (shutdown_trace::enabled) log::info("shutdown", "xrDestroyInstance returned success");
  arm_quit_deadline();
  return XR_SUCCESS;
}
XrResult xrGetInstanceProperties(XrInstance instance, XrInstanceProperties *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (XR_FAILED(validate_struct(out, XR_TYPE_INSTANCE_PROPERTIES)))
    return XR_ERROR_VALIDATION_FAILURE;
  auto result = ::xrGetInstanceProperties(instance, out);
  if (XR_SUCCEEDED(result)) {
    // Verified in owned V-Speedway OVRPlugin SHA256
    // eba967f29a2bfec7a3e2c5b8cee6671406373d0689b9d9dc9c821ffe4e8ac32a:
    // @0x1b5794 sets XR_TYPE_INSTANCE_PROPERTIES (32), @0x1b57b0 queries it,
    // @0x1b595c passes runtimeName (+24) to @0x1b7450. The helper lowercases
    // up to 128 bytes and strstr-tests "oculus" (@0x8303d) or "meta" (@0x90d02).
    // Failed test branches @0x1b5964 to the rejection at @0x1b689c. r4-xr's
    // candidate reference is thus a runtimeName gate, not an extension test.
    std::snprintf(out->runtimeName, sizeof(out->runtimeName), "%s", "Oculus");
    log::debug("xr", "Guest runtime identity queried: {}", out->runtimeName);
  }
  return result;
}
XrResult xrGetSystem(XrInstance instance, const XrSystemGetInfo *info, XrSystemId *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (!out || XR_FAILED(validate_struct(info, XR_TYPE_SYSTEM_GET_INFO)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY)
    return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
  *out = host_xr().system;
  return static_cast<XrResult>(host_xr().system_result);
}
// The host's views, at the size the Display settings choose (display_override.h).
XrResult xrEnumerateViewConfigurationViews(XrInstance instance, XrSystemId system, XrViewConfigurationType type,
                                           std::uint32_t capacity, std::uint32_t *count, XrViewConfigurationView *views) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance")) return XR_ERROR_HANDLE_INVALID;
  if (!count) return XR_ERROR_VALIDATION_FAILURE;
  auto result = host_call<PFN_xrEnumerateViewConfigurationViews, "xrEnumerateViewConfigurationViews">(
      instance, system, type, capacity, count, views);
  if (XR_SUCCEEDED(result) && capacity && views &&
      (type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO))
    xr::apply_display_override(views, std::min(capacity, *count));
  return result;
}
XrResult xrGetSystemProperties(XrInstance instance, XrSystemId system, XrSystemProperties *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_SYSTEM_PROPERTIES)
    return XR_ERROR_VALIDATION_FAILURE;
  // The fallback reports its assumed Rec709 display; native color-space
  // properties remain in the host chain when the host supports the extension.
  // Clone understood nodes, then copy back payload only, preserving next pointers.
  struct Node {
    XrBaseOutStructure *guest;
    std::vector<std::uint64_t> storage;
    std::size_t size;
  };
  std::vector<Node> nodes;
  std::set<void *> seen;
  std::set<XrStructureType> types;
  for (auto p = static_cast<XrBaseOutStructure *>(out->next); p; p = p->next) {
    if (!seen.insert(p).second || seen.size() > 64)
      return XR_ERROR_VALIDATION_FAILURE;
    // OpenXR fundamentals, "Valid Usage for Structure Pointer Chains": skip
    // unrecognized/disabled nodes and process only the first occurrence of a
    // type. Loader/API layers may prepend a replacement for an existing node.
    if (!types.insert(p->type).second) continue;
    if (passthrough_properties(p)) continue;
    // The guest identity's headset id, never the host headset's.
    if (p->type == XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META && enabled("XR_META_headset_id")) {
      const auto &id = process_config().device_identity->headset_id;
      std::memcpy(reinterpret_cast<XrSystemHeadsetIdPropertiesMETA *>(p)->id.data, id.data(), id.size());
      continue;
    }
    if (p->type == XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META && enabled("XR_META_boundary_visibility")) {
      reinterpret_cast<XrSystemBoundaryVisibilityPropertiesMETA *>(p)->supportsBoundaryVisibility = XR_TRUE;
      continue;
    }
    if (p->type == XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB && enabled("XR_FB_spatial_entity")) {
      reinterpret_cast<XrSystemSpatialEntityPropertiesFB *>(p)->supportsSpatialEntity = XR_TRUE;
      continue;
    }
    if (p->type == XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META && enabled("XR_META_spatial_entity_discovery")) {
      reinterpret_cast<XrSystemSpaceDiscoveryPropertiesMETA *>(p)->supportsSpaceDiscovery = XR_TRUE;
      continue;
    }
    if (p->type == XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB && enabled("XR_FB_color_space") &&
        !host_xr().enabled_extensions.contains("XR_FB_color_space")) {
      reinterpret_cast<XrSystemColorSpacePropertiesFB *>(p)->colorSpace = XR_COLOR_SPACE_REC709_FB;
      continue;
    }
    if (p->type == XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB && enabled("XR_FB_space_warp") &&
        full_rate_composition() && !host_xr().enabled_extensions.contains("XR_FB_space_warp")) {
      XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
      std::uint32_t count{};
      const auto result = ::xrEnumerateViewConfigurationViews(instance, system,
          XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, views);
      if (XR_FAILED(result)) return result;
      if (count != 2) return XR_ERROR_FEATURE_UNSUPPORTED;
      xr::apply_display_override(views, count);
      auto& properties = *reinterpret_cast<XrSystemSpaceWarpPropertiesFB*>(p);
      // Recommendations do not constrain application swapchain sizes. Native
      // full-rate composition does not extrapolate motion, so avoid inducing
      // a full-eye auxiliary pass that the host never consumes.
      const auto motion_size = [](std::uint32_t eye) {
        return ((std::max(16u, eye / 8) + 7u) / 8u) * 8u;
      };
      properties.recommendedMotionVectorImageRectWidth = motion_size(std::max(
          views[0].recommendedImageRectWidth, views[1].recommendedImageRectWidth));
      properties.recommendedMotionVectorImageRectHeight = motion_size(std::max(
          views[0].recommendedImageRectHeight, views[1].recommendedImageRectHeight));
      continue;
    }
    const StructureInfo *m = nullptr;
    for (auto &s : structure_metadata())
      if (s.type == p->type)
        m = &s;
    // OpenXR 1.0 section 2.9.7: unknown and unenabled next-chain nodes
    // must be ignored, including output chains. Leave their bytes untouched.
    if (!m || (*m->extension &&
               (!enabled(m->extension) || !host_xr().enabled_extensions.contains(m->extension)))) {
      log::debug("xr", "Skipping unavailable system property structure {}", int(p->type));
      continue;
    }
    if (!extends_structure(*m, XR_TYPE_SYSTEM_PROPERTIES))
      return XR_ERROR_VALIDATION_FAILURE;
    nodes.push_back({p, std::vector<std::uint64_t>((m->size + 7) / 8), m->size});
    std::memcpy(nodes.back().storage.data(), p, m->size);
  }
  void *chain = nullptr;
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
    auto *node = reinterpret_cast<XrBaseOutStructure *>(it->storage.data());
    node->next = static_cast<XrBaseOutStructure *>(chain);
    chain = node;
  }
  auto copy = *out;
  copy.next = chain;
  auto result = ::xrGetSystemProperties(instance, system, &copy);
  if (XR_SUCCEEDED(result)) {
    for (auto &n : nodes) {
      auto next = n.guest->next;
      std::memcpy(n.guest, n.storage.data(), n.size);
      n.guest->next = next;
    }
    copy.next = out->next;
    *out = copy;
    out->vendorId = 0x2833; // Oculus vendor identity, independent of host GPU/runtime.
    // Some hosts report zero for limits and tracking they don't enforce or
    // describe (SteamVR 2.18 with a Quest over Link); a guest gets what a Quest has.
    auto& graphics = out->graphicsProperties;
    if (!graphics.maxLayerCount) graphics.maxLayerCount = XR_MIN_COMPOSITION_LAYERS_SUPPORTED;
    if (!graphics.maxSwapchainImageWidth || !graphics.maxSwapchainImageHeight) {
      std::uint32_t count = 0;
      XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
      if (XR_SUCCEEDED(::xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                           2, &count, views)) && count) {
        graphics.maxSwapchainImageWidth = views[0].maxImageRectWidth;
        graphics.maxSwapchainImageHeight = views[0].maxImageRectHeight;
      }
    }
    if (!out->trackingProperties.orientationTracking && !out->trackingProperties.positionTracking)
      out->trackingProperties.orientationTracking = out->trackingProperties.positionTracking = XR_TRUE;
    const auto name = process_config().device_identity->system_name;
    std::snprintf(out->systemName, sizeof(out->systemName), "%.*s",
                  static_cast<int>(name.size()), name.data());
    log::debug("xr", "Guest system identity queried: {}", out->systemName);
  }
  return result;
}
XrResult xrCreateSession(XrInstance instance, const XrSessionCreateInfo *info, XrSession *out) {
  // Engine SDK policy runs guest code, so it reads the negotiated state first
  // and applies it without the OpenXR locks.
  bool space_warp;
  {
    std::lock_guard lock(state().mutex);
    space_warp = enabled("XR_FB_space_warp") &&
        host_xr().enabled_extensions.contains("XR_FB_space_warp");
  }
  if (auto *thread = GuestThread::current()) engine_policy::on_xr_session(*thread, space_warp);
  // A 2D app's panel may hold the host session (xr/panel_window.h): it ends first.
  venture::xr::panel::release_headset();
  std::lock_guard lock(state().mutex);
  std::lock_guard session_lock(session().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (!out || !info || info->type != XR_TYPE_SESSION_CREATE_INFO || info->createFlags ||
      !info->next)
    return XR_ERROR_VALIDATION_FAILURE;
  *out = XR_NULL_HANDLE;
  if (info->systemId != host_xr().system)
    return XR_ERROR_SYSTEM_INVALID;
  auto b = static_cast<const XrBaseInStructure *>(info->next);
  if (b->next)
    return XR_ERROR_VALIDATION_FAILURE;
  bool gles = b->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR;
  if (gles) {
    auto binding = reinterpret_cast<const GlesBinding *>(b);
    if (!enabled("XR_KHR_opengl_es_enable") || !xr_images())
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (!binding->context || !binding->display)
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
  } else if (b->type != XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR ||
             (!enabled("XR_KHR_vulkan_enable") && !enabled("XR_KHR_vulkan_enable2"))) {
    return XR_ERROR_GRAPHICS_DEVICE_INVALID;
  }
  // The host runtime binds the host queue behind the guest's queue index.
  XrGraphicsBindingVulkanKHR vulkan_binding{};
  if (!gles) {
    vulkan_binding = *reinterpret_cast<const XrGraphicsBindingVulkanKHR *>(b);
    vulkan_binding.queueIndex = vulkan::host_queue_index(vulkan_binding.device, vulkan_binding.queueFamilyIndex,
                                                         vulkan_binding.queueIndex);
  }
  auto result = session().create(SessionOwner::openxr, gles ? nullptr : &vulkan_binding);
  if (XR_SUCCEEDED(result)) {
    venture::xr::forget_located_stereo_fov();
    *out = state().reconnect.guest = session().handle;
    state().gles = gles;
    state().color_space = XR_COLOR_SPACE_REC709_FB;
    state().color_spaces_logged = state().color_space_set_logged = false;
    if (gles) {
      auto& gpu = gfx::gpu_device();
      state().graphics = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, gpu.instance,
          gpu.physical_device, gpu.device, gpu.queue_family, gpu.queue_index};
    } else {
      state().graphics = vulkan_binding;
      state().guest_graphics_queue_index = reinterpret_cast<const XrGraphicsBindingVulkanKHR*>(b)->queueIndex;
    }
    track_handle(*out, "XrSession", instance);
    note_session_ran();
  }
  return result;
}
// Destroys the host copies of guest-destroyed spaces that this frame (null: none) does not submit.
void destroy_retired_spaces(const XrFrameEndInfo* frame) {
  std::erase_if(state().retired_spaces, [&](XrSpace space) {
    for (std::uint32_t i = 0; frame && i < frame->layerCount; ++i)
      if (frame->layers[i] && frame->layers[i]->space == space) return false;
    session().finish_host_end();
    ::xrDestroySpace(host_space(space));
    state().reconnect.spaces.erase(space);
    return true;
  });
}
XrResult xrDestroySession(XrSession handle) {
  std::lock_guard lock(state().mutex);
  std::lock_guard session_lock(session().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  for (const auto& [chain, image] : state().swapchains)
    if (image.operation_in_progress) return XR_ERROR_CALL_ORDER_INVALID;
  auto passthrough_result = destroy_passthrough_session(handle);
  if (XR_FAILED(passthrough_result)) return passthrough_result;
  if (auto spheres = destroy_sphere_layers(); XR_FAILED(spheres)) return spheres;
  while (!state().swapchains.empty()) {
    auto result = guest::xrDestroySwapchain(state().swapchains.begin()->first);
    if (XR_FAILED(result))
      return result;
  }
  destroy_retired_spaces(nullptr);
  controls::reset_session(handle);
  if (session().handle) {
    venture::xr::cancel_sequence(session().handle);
    venture::xr::clear_haptic_bindings(session().handle);
  }
  auto result = session().handle ? session().destroy(SessionOwner::openxr) : XR_SUCCESS;
  if (XR_SUCCEEDED(result)) {
    forget_pcm_device_rates();
    forget_handle(handle);
    state().attached_sets.erase(handle);
    state().performance_metrics.erase(handle);
    state().graphics = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    state().guest_graphics_queue_index = 0;
    state().presentation_epoch = 0;
    state().host_swapchain_limit = 0;
    state().host_evictions = 0;
    state().foveation.clear();
    state().hands.clear();
    state().reconnect = {};
    venture::xr::forget_located_stereo_fov();
  }
  if (shutdown_trace::enabled) log::info("shutdown", "xrDestroySession returned result={}", int(result));
  return result;
}
namespace {
// A host without XR_EXT_local_floor (Virtual Desktop's runtime) gets the floor
// space that extension specifies: LOCAL lowered to the STAGE floor, measured
// now. Until the floor height is known, STAGE itself is the floor.
// https://registry.khronos.org/OpenXR/specs/1.1/man/html/XR_EXT_local_floor.html
XrReferenceSpaceCreateInfo emulated_local_floor(XrSession handle, XrReferenceSpaceCreateInfo native) {
  native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  XrReferenceSpaceCreateInfo probe{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                   {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{}, stage{};
  bool ok = XR_SUCCEEDED(::xrCreateReferenceSpace(handle, &probe, &local));
  probe.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  ok = ok && XR_SUCCEEDED(::xrCreateReferenceSpace(handle, &probe, &stage));
  XrTime now{};
  std::int64_t monotonic{};
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  ok = ok && XR_SUCCEEDED(venture::xr::clock_sample(&now, &monotonic)) &&
       XR_SUCCEEDED(::xrLocateSpace(local, stage, now, &where)) &&
       (where.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
  if (ok) {
    native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    native.poseInReferenceSpace.position.y -= where.pose.position.y;
  }
  if (local) ::xrDestroySpace(local);
  if (stage) ::xrDestroySpace(stage);
  static std::atomic_flag reported = ATOMIC_FLAG_INIT;
  if (!reported.test_and_set(std::memory_order_relaxed))
    log::info("xr", "Host cannot provide LOCAL_FLOOR; floor space is {}", ok
        ? std::format("LOCAL lowered {:.3f} m to the STAGE floor", where.pose.position.y) : std::string("STAGE"));
  return native;
}
}  // namespace
XrResult xrDestroySpace(XrSpace space) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  forget_handle(space);
  controls::destroy_space(space);
  state().reconnect.references.erase(space);
  state().reconnect.actions.erase(space);
  // The host copy stays until no submitted frame uses it (destroy_retired_spaces).
  if (session().handle) {
    state().retired_spaces.push_back(space);
    return XR_SUCCESS;
  }
  session().finish_host_end();
  return XR_SUCCESS; // the host session and its children are already gone
}
XrResult xrCreateReferenceSpace(XrSession handle, const XrReferenceSpaceCreateInfo* info,
                                XrSpace* out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!out || XR_FAILED(validate_struct(info, XR_TYPE_REFERENCE_SPACE_CREATE_INFO)))
    return XR_ERROR_VALIDATION_FAILURE;
  const auto guest = handle;
  handle = host_session(handle);
  auto native = *info;
  // Legacy XR_OCULUS_common_reference_spaces ABI, verified in Job Simulator
  // OVRPlugin 1.88 (SHA256 8310b817e740547afc746ebfa66812a4126369788fb2cfafb5686f17b63b05e7):
  // 0x18faa8/0x18fb4c create raw/floor spaces with next=null unconditionally,
  // even without enabling that private extension. 0x193840 selects floor for
  // FloorLevel; 0x1a465c locates m_xrRawSpace relative to m_xrAppSpace.
  // Use the host's fixed STAGE coordinates for raw tracking and LOCAL_FLOOR
  // for the calibrated floor origin (OpenXR EXT_local_floor). Keep this narrow
  // legacy compatibility independent of extension advertising; unknown types
  // still reach the host's XR_ERROR_REFERENCE_SPACE_UNSUPPORTED path.
  if (int(info->referenceSpaceType) == 1000043000) {
    native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  } else if (int(info->referenceSpaceType) == 1000043001) {
    // Our native instance is OpenXR 1.0 and must enable this host extension.
    if (host_xr().enabled_extensions.contains("XR_EXT_local_floor"))
      native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
    else
      native = emulated_local_floor(handle, native);
  }
  native = venture::xr::upright_reference_space(handle, native);
  auto result = ::xrCreateReferenceSpace(handle, &native, out);
  // A host can negotiate local-floor yet refuse it for this session. Only
  // retry that specific refusal, with the same calibrated floor as a host
  // lacking the extension. Never reinterpret a different space or chain.
  if (result == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED &&
      native.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR && !native.next) {
    native = emulated_local_floor(handle, native);
    native = venture::xr::upright_reference_space(handle, native);
    result = ::xrCreateReferenceSpace(handle, &native, out);
  }
  if (XR_SUCCEEDED(result)) {
    *out = guest_space(*out);
    track_handle(*out, "XrSpace", guest);
    // Never retain a pointer into guest memory. A non-empty extension
    // chain cannot be replayed and leaves this space outside recovery.
    if (!native.next) state().reconnect.references[*out] = native;
  }
  const auto& p = info->poseInReferenceSpace;
  log::info("xr", "Reference space guest_type={} host_type={} result={} space={} offset=[{:.3f},{:.3f},{:.3f},{:.3f}]/[{:.3f},{:.3f},{:.3f}]",
            int(info->referenceSpaceType), int(native.referenceSpaceType), int(result),
            XR_SUCCEEDED(result) ? reinterpret_cast<std::uintptr_t>(*out) : 0, p.orientation.x, p.orientation.y,
            p.orientation.z, p.orientation.w, p.position.x, p.position.y, p.position.z);
  return result;
}
XrResult xrGetReferenceSpaceBoundsRect(XrSession handle, XrReferenceSpaceType type, XrExtent2Df* bounds) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!bounds) return XR_ERROR_VALIDATION_FAILURE;
  // The play area is the host's STAGE rectangle. The floor spaces Venture
  // builds from STAGE (the legacy raw and floor types above, and LOCAL_FLOOR,
  // native or emulated) share its extent, as on a Quest, so their bounds are
  // STAGE's rather than a host refusal that reads as no play area.
  const int guest = int(type);
  auto native = type;
  if (guest == 1000043000 || guest == 1000043001 || type == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR)
    native = XR_REFERENCE_SPACE_TYPE_STAGE;
  const auto result = venture::xr::host_call<PFN_xrGetReferenceSpaceBoundsRect, "xrGetReferenceSpaceBoundsRect">(host_session(handle), native, bounds);
  static std::atomic<int> reports{0};
  if (reports.fetch_add(1, std::memory_order_relaxed) < 8)
    log::info("xr", "Reference space bounds guest_type={} host_type={} result={} extent={:.2f}x{:.2f} m", guest,
              int(native), int(result), bounds->width, bounds->height);
  return result;
}
XrResult xrBeginSession(XrSession handle, const XrSessionBeginInfo *info) {
  std::lock_guard lock(state().mutex);
  std::lock_guard sl(session().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (XR_FAILED(validate_struct(info, XR_TYPE_SESSION_BEGIN_INFO)))
    return XR_ERROR_VALIDATION_FAILURE;
  const auto result = session().begin_session(info);
  if (XR_SUCCEEDED(result) && result != XR_SESSION_LOSS_PENDING) {
    state().adaptive_resolution = {};
    session().passthrough_suspended = false;
  }
  return result;
}
using ResumePhase = State::Reconnect::Phase;
XrResult xrEndSession(XrSession handle) {
  std::lock_guard lock(state().mutex);
  std::lock_guard sl(session().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  auto& reconnect = state().reconnect;
  venture::xr::cancel_sequence(session().handle);
  if (reconnect.phase == ResumePhase::stopping) {
    reconnect.phase = ResumePhase::waiting;
    session().running = false;
    session().state = XR_SESSION_STATE_IDLE;
    queue_event(XrEventDataSessionStateChanged{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED,
        nullptr, handle, XR_SESSION_STATE_IDLE, reconnect.loss_time});
    return XR_SUCCESS;
  }
  const auto result = session().end_session();
  if (result == XR_SUCCESS && !session().guest_exit_requested && !session().host_stop_requested)
    reconnect.phase = ResumePhase::resuming;
  if (XR_SUCCEEDED(result)) suspend_passthrough_source();
  return result;
}
XrResult xrRequestExitSession(XrSession handle) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  return session().request_exit();
}
namespace {
// A restart can reach SYNCHRONIZED and immediately lose the display (Link).
// Let the guest quiesce through its usual STOPPING -> EndSession -> IDLE
// path. Rebuild only resources we can reproduce without changing guest GPU
// handles. Never swallow an explicit exit or an instance loss.
bool can_reconnect() {
  const auto& s = state();
  const auto& r = s.reconnect;
  if (session().guest_exit_requested || session().host_stop_requested ||
      session().lost == XR_ERROR_INSTANCE_LOST || !s.hands.empty()) return false;
  for (const auto& [id, object] : s.objects) {
    if (object.parent_type != "XrSession") continue;
    if (id.first == "XrSwapchain" || id.first == "XrFoveationProfileFB") continue;
    if (id.first != "XrSpace") return false;
    auto space = reinterpret_cast<XrSpace>(id.second);
    if (!r.references.contains(space) && !r.actions.contains(space)) return false;
  }
  return true;
}

XrResult rebuild_session() {
  auto& s = state();
  auto& r = s.reconnect;
  auto& xr = session();
  const auto now = monotonic_ns();
  if (now < r.retry_ns || xr.wait_in_progress) return XR_EVENT_UNAVAILABLE;
  if (!can_reconnect()) return XR_ERROR_SESSION_LOST;
  for (auto& [_, chain] : s.swapchains) {
    if (chain.operation_in_progress) return XR_EVENT_UNAVAILABLE;
    // The game can release these at STOPPING. Otherwise it still owns views
    // of the runtime's images and destroying the host would invalidate them.
    if (chain.direct_handle) {
      log::warn("xr", "Cannot replace a lost session with live zero-copy images");
      return XR_ERROR_SESSION_LOST;
    }
  }
  auto& h = host_xr();
  r.retry_ns = now + 250'000'000;
  XrSystemGetInfo get{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
  XrSystemId system{};
  auto result = ::xrGetSystem(h.instance, &get, &system);
  if (result == XR_ERROR_FORM_FACTOR_UNAVAILABLE) return XR_EVENT_UNAVAILABLE;
  if (XR_FAILED(result)) return result;
  if (system != h.system) return XR_ERROR_SYSTEM_INVALID;
  xr.finish_host_end();
  if (auto rc = destroy_passthrough_session(r.guest); XR_FAILED(rc)) return rc;
  if (auto rc = destroy_sphere_layers(); XR_FAILED(rc)) return rc;
  for (auto& [_, chain] : s.swapchains) {
    if (auto rc = destroy_host_swapchain(chain); XR_FAILED(rc)) return rc;
  }
  destroy_retired_spaces(nullptr);
  if (auto rc = xr.destroy(SessionOwner::openxr); XR_FAILED(rc)) return rc;
  forget_pcm_device_rates();
  controls::invalidate_session_spaces();
  r.spaces.clear();
  result = xr.create(SessionOwner::openxr, s.gles ? nullptr : &s.graphics);
  if (XR_FAILED(result)) return result;
  if (!r.sets.empty()) {
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr,
        static_cast<std::uint32_t>(r.sets.size()), r.sets.data()};
    result = venture::xr::attach_with_menu_chord(xr.handle, &attach);
    if (XR_FAILED(result)) return result;
  }
  for (const auto& [space, info] : r.references) {
    result = ::xrCreateReferenceSpace(xr.handle, &info, &r.spaces[space]);
    if (XR_FAILED(result)) return result;
  }
  for (const auto& [space, info] : r.actions) {
    result = ::xrCreateActionSpace(xr.handle, &info, &r.spaces[space]);
    if (XR_FAILED(result)) return result;
  }
  s.host_swapchain_limit = 0;
  if (h.enabled_extensions.contains("XR_FB_color_space"))
    host_call<PFN_xrSetColorSpaceFB, "xrSetColorSpaceFB">(xr.handle, s.color_space);
  log::info("xr", "Recreated the host session after display loss, waiting for READY");
  return XR_SUCCESS;
}
void schedule_space_probe();
void log_hidden_focus_dip(const venture::xr::FocusDips::Hidden &dip) {
  static std::atomic<unsigned> logged{};
  const auto n = logged.fetch_add(1, std::memory_order_relaxed);
  if (n < 20 || n % 100 == 0)
    log::info("xr", "Host focus came back after {:.0f} ms; the game kept focus ({} state changes hidden, {} so far)",
              dip.ns / 1e6, dip.changes, n + 1);
}
}  // namespace
XrResult xrPollEvent(XrInstance instance, XrEventDataBuffer *out) {
  xr_call_trace::Call trace("guest.xrPollEvent");
  return trace.finish([&]() -> XrResult {
  std::lock_guard lock(state().mutex);
  std::lock_guard sl(session().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_EVENT_DATA_BUFFER || out->next)
    return XR_ERROR_VALIDATION_FAILURE;
  if (!state().events.empty()) {
    *out = state().events.front();
    state().events.pop_front();
    if (out->type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
      trace.state(reinterpret_cast<XrEventDataSessionStateChanged*>(out)->state);
    return XR_SUCCESS;
  }
  auto& reconnect = state().reconnect;
  if (reconnect.phase == ResumePhase::stopping) return XR_EVENT_UNAVAILABLE;
  if (reconnect.phase == ResumePhase::waiting) {
    auto rc = rebuild_session();
    if (rc == XR_EVENT_UNAVAILABLE) return rc;
    reconnect.phase = XR_FAILED(rc) ? ResumePhase::normal : ResumePhase::recreated;
    reconnect.retry_ns = 0;
    if (XR_FAILED(rc)) {
      log::warn("xr", "Host session recovery failed ({}), reporting loss to the game", int(rc));
      session().lose(XR_ERROR_SESSION_LOST);
      session().state = XR_SESSION_STATE_LOSS_PENDING;
      const XrEventDataSessionStateChanged loss{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED,
          nullptr, reconnect.guest, XR_SESSION_STATE_LOSS_PENDING, reconnect.loss_time};
      std::memcpy(out, &loss, sizeof(loss));
      return XR_SUCCESS;
    }
  }
  XrResult result;
  for (;;) {
    venture::xr::FocusDips::Hidden hidden;
    bool late = false;
    result = session().focus_dips.poll(session().handle, monotonic_ns(), *out,
        [&](XrEventDataBuffer &e) { return ::xrPollEvent(instance, &e); }, &hidden, &late);
    if (hidden.ns) log_hidden_focus_dip(hidden);
    if (late) log::info("xr", "Host focus away for over {} s: the game now sees it",
                        venture::xr::FocusDips::kMaxDipNs / 1'000'000'000.0);
    if (result != XR_SUCCESS)
      return result;
    if (!session().deliver_host_event(*out)) continue;
    session().observe_host_event(*out);
    if (out->type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
      auto& change = reinterpret_cast<XrEventDataSessionStateChanged&>(*out);
      if (change.session == session().handle && reconnect.phase == ResumePhase::recreated) {
        reconnect.phase = ResumePhase::normal;
        if (change.state == XR_SESSION_STATE_IDLE) continue; // already issued at guest EndSession
      }
    }
    const StructureInfo *metadata = nullptr;
    for (const auto &m : structure_metadata())
      if (m.type == out->type) {
        metadata = &m;
        break;
      }
    // The single host instance enables a superset of each guest's extensions.
    // Never deliver an extension event that the guest did not opt into.
    if (metadata && (!*metadata->extension || enabled(metadata->extension)))
      break;
    log::debug("xr", "Filtered host event type {}", int(out->type));
  }
  if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
    // Rare (recenter, remount, boundary change) and decisive for orientation bugs.
    const auto* e = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(out);
    const auto& p = e->poseInPreviousSpace;
    log::info("xr", "Host reference space change type={} change_time={} pose_valid={} pose=[{:.3f},{:.3f},{:.3f},{:.3f}]/[{:.3f},{:.3f},{:.3f}]",
              int(e->referenceSpaceType), e->changeTime, e->poseValid, p.orientation.x, p.orientation.y,
              p.orientation.z, p.orientation.w, p.position.x, p.position.y, p.position.z);
    schedule_space_probe();  // locate the head in each host space over the next ~5 s
  }
  if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
    forget_pcm_device_rates();
    venture::xr::clear_haptic_bindings(session().handle);
    venture::xr::note_menu_profiles_changed(session().handle);
    controls::profiles_changed();
  }
  if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
    auto e = reinterpret_cast<XrEventDataSessionStateChanged *>(out);
    if (e->session == session().handle) {
      if (e->state == XR_SESSION_STATE_FOCUSED || e->state == XR_SESSION_STATE_EXITING) {
        engine_policy::end_unity_xr_restart();
        reconnect.phase = ResumePhase::normal;
      }
      if (e->state == XR_SESSION_STATE_LOSS_PENDING && reconnect.phase == ResumePhase::resuming &&
          session().running && session().state == XR_SESSION_STATE_SYNCHRONIZED &&
          !session().guest_exit_requested && !session().host_stop_requested &&
          session().lost != XR_ERROR_INSTANCE_LOST) {
        // Unity can recreate even direct swapchains. Deliver the real loss
        // to its provider while OVRManager waits for the restart.
        if (engine_policy::begin_unity_xr_restart()) {
          reconnect.phase = ResumePhase::normal;
        } else if (can_reconnect()) {
          log::info("xr", "Display lost during resume, stopping for session recovery");
          reconnect.phase = ResumePhase::stopping;
          reconnect.loss_time = e->time;
          session().lose(XR_ERROR_SESSION_LOST);
          e->state = XR_SESSION_STATE_STOPPING;
        }
      }
      trace.state(e->state);
      session().state = e->state;
      if (e->state == XR_SESSION_STATE_STOPPING || e->state == XR_SESSION_STATE_EXITING ||
          e->state == XR_SESSION_STATE_LOSS_PENDING) suspend_passthrough_source();
      if (e->state != XR_SESSION_STATE_FOCUSED) venture::xr::cancel_sequence(e->session, nullptr, false);
      log::info("xr", "Host session state={}", int(e->state));
      startup_diagnostics::note_host_session_state(int(e->state));
      // Frame functions of a session pending loss return SESSION_LOST; do
      // not leave a pipelined xrWaitFrame blocked on a BeginFrame that the
      // render thread can no longer complete.
      if (e->state == XR_SESSION_STATE_LOSS_PENDING) session().lose(XR_ERROR_SESSION_LOST);
    }
  }
  auto translate = [&](XrSession& id) {
    if (id == session().handle) id = reconnect.guest;
  };
  switch (out->type) {
    case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
      translate(reinterpret_cast<XrEventDataSessionStateChanged*>(out)->session);
      break;
    case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
      translate(reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(out)->session);
      break;
    case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
      translate(reinterpret_cast<XrEventDataInteractionProfileChanged*>(out)->session);
      break;
    default: break;
  }
  return result;

  }());
}
XrResult xrWaitFrame(XrSession handle, const XrFrameWaitInfo *info, XrFrameState *out) {
  xr_call_trace::Call trace("guest.xrWaitFrame");
  return trace.finish([&]() -> XrResult {
  float previous_rate = 0;
  {
    std::lock_guard lock(state().mutex);
    if (!valid_handle(handle, "XrSession"))
      return XR_ERROR_HANDLE_INVALID;
    if ((info && XR_FAILED(validate_struct(info, XR_TYPE_FRAME_WAIT_INFO))) ||
        XR_FAILED(validate_struct(out, XR_TYPE_FRAME_STATE)))
      return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard sl(session().mutex);
    if (state().reconnect.phase == ResumePhase::waiting) return XR_ERROR_SESSION_NOT_RUNNING;
    previous_rate = session().display_timing.rate_before_wait();
  }
  auto result = session().wait(info, out);
  if (result == XR_ERROR_SESSION_LOST || result == XR_ERROR_INSTANCE_LOST || result == XR_SESSION_LOSS_PENDING) {
    std::lock_guard lock(state().mutex);
    suspend_passthrough_source();
    if (result == XR_ERROR_SESSION_LOST && (state().reconnect.phase == ResumePhase::stopping ||
        state().reconnect.phase == ResumePhase::waiting)) return XR_ERROR_SESSION_NOT_RUNNING;
  }
  if (XR_SUCCEEDED(result)) trace.frame(out->predictedDisplayTime, out->predictedDisplayPeriod, out->shouldRender);
  if (XR_SUCCEEDED(result) && (venture::environment::getenv("VENTURE_TRACE_XR") ||
       venture::environment::getenv("VENTURE_TRACE_XR_FRAMES"))) {
    static std::atomic<unsigned> traced_waits{};
    if (traced_waits.fetch_add(1, std::memory_order_relaxed) < 64)
      log::info("xr-frame", "wait_frame should_render={} display_time={} period={}",
          bool(out->shouldRender), out->predictedDisplayTime, out->predictedDisplayPeriod);
  }
  if (XR_SUCCEEDED(result) && previous_rate > 0 && out->predictedDisplayPeriod > 0) {
    std::lock_guard lock(state().mutex);
    std::lock_guard sl(session().mutex);
    float rate = session().display_timing.rate();
    if (std::abs(rate - previous_rate) > .01f && enabled("XR_FB_display_refresh_rate") &&
        !host_xr().enabled_extensions.contains("XR_FB_display_refresh_rate")) {
      XrEventDataDisplayRefreshRateChangedFB changed{
          XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB, nullptr, previous_rate, rate};
      XrEventDataBuffer buffer{};
      std::memcpy(&buffer, &changed, sizeof(changed));
      state().events.push_back(buffer);
    }
  }
  return result;

  }());
}
XrResult xrBeginFrame(XrSession handle, const XrFrameBeginInfo *info) {
  xr_call_trace::Call trace("guest.xrBeginFrame");
  return trace.finish([&]() -> XrResult {
  std::lock_guard lock(state().mutex);
  std::lock_guard sl(session().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (info && XR_FAILED(validate_struct(info, XR_TYPE_FRAME_BEGIN_INFO)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (state().reconnect.phase == ResumePhase::waiting) return XR_ERROR_SESSION_NOT_RUNNING;
  return session().begin(info);

  }());
}
namespace {
// Diagnostic: the head in each host reference space, located by Venture's own spaces (never the
// guest's), shortly after a host recenter and every ~50 s. Tells a host space that turns over
// from a guest that misapplies XrEventDataReferenceSpaceChangePending.
struct SpaceProbe {
  XrSession session{};
  XrSpace view{};
  std::vector<std::pair<XrReferenceSpaceType, XrSpace>> bases;
  std::uint64_t frames = 0;
};
SpaceProbe& space_probe() { static SpaceProbe probe; return probe; }
// Set by the event thread, counted down by the render thread.
std::atomic<int> recenter_frames{-1};
void schedule_space_probe() { recenter_frames.store(360, std::memory_order_relaxed); }
void probe_spaces(XrSession session, XrTime time, const char* why) {
  auto& probe = space_probe();
  if (probe.session != session) {
    probe = {session};
    const XrReferenceSpaceType types[]{XR_REFERENCE_SPACE_TYPE_VIEW, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                       XR_REFERENCE_SPACE_TYPE_STAGE, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR};
    for (auto type : types) {
      XrReferenceSpaceCreateInfo ci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, {{0, 0, 0, 1}, {0, 0, 0}}};
      XrSpace space{};
      if (XR_FAILED(::xrCreateReferenceSpace(session, &ci, &space))) continue;
      if (type == XR_REFERENCE_SPACE_TYPE_VIEW) probe.view = space;
      else probe.bases.emplace_back(type, space);
    }
  }
  if (!probe.view) return;
  for (const auto& [type, base] : probe.bases) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    const auto result = ::xrLocateSpace(probe.view, base, time, &location);
    const auto& q = location.pose.orientation;
    // The head's up axis (+Y rotated by q) in the base space.
    const float up_x = 2 * (q.x * q.y - q.w * q.z), up_y = 1 - 2 * (q.x * q.x + q.z * q.z),
                up_z = 2 * (q.y * q.z + q.w * q.x);
    log::info("xr-space", "{} host_space={} result={} flags={:#x} head_up=[{:+.2f},{:+.2f},{:+.2f}] head_y={:+.2f}",
              why, int(type), int(result), location.locationFlags, up_x, up_y, up_z, location.pose.position.y);
  }
}
}  // namespace
namespace {
// The image area a layer shows, to choose what a host over its layer limit
// leaves out; projection, cube and other layers are never left out.
std::uint64_t layer_pixels(const XrCompositionLayerBaseHeader* layer) {
  auto area = [](const XrSwapchainSubImage& image) {
    return std::uint64_t(std::max(0, image.imageRect.extent.width)) *
           std::uint64_t(std::max(0, image.imageRect.extent.height));
  };
  switch (layer->type) {
    case XR_TYPE_COMPOSITION_LAYER_QUAD:
      return area(reinterpret_cast<const XrCompositionLayerQuad*>(layer)->subImage);
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR:
      return area(reinterpret_cast<const XrCompositionLayerCylinderKHR*>(layer)->subImage);
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR:
      return area(reinterpret_cast<const XrCompositionLayerEquirectKHR*>(layer)->subImage);
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR:
      return area(reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer)->subImage);
    default:
      return UINT64_MAX;
  }
}
// The host's maxLayerCount, read once per session (0 when unknown).
std::uint32_t host_layer_limit(XrSession session) {
  static std::mutex mutex;
  static XrSession cached{};
  static std::uint32_t limit = 0;
  std::lock_guard lock(mutex);
  if (cached != session) {
    cached = session;
    limit = 0;
    auto& host = venture::xr::host_xr();
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    if (host.available && XR_SUCCEEDED(::xrGetSystemProperties(host.instance, host.system, &properties)))
      limit = properties.graphicsProperties.maxLayerCount;
  }
  return limit;
}
// A frame over the host's layer limit fails whole (XR_ERROR_LAYER_LIMIT_EXCEEDED,
// every frame after, so the game freezes) where a Quest takes it. The smallest
// layers are left out instead; the projection always stays.
void fit_layer_limit(XrSession session, std::vector<const XrCompositionLayerBaseHeader*>& layers) {
  const auto limit = host_layer_limit(session);
  if (!limit || layers.size() <= limit) return;
  std::vector<std::size_t> order(layers.size());
  for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::ranges::stable_sort(order, {}, [&](std::size_t i) { return layer_pixels(layers[i]); });
  std::vector<bool> drop(layers.size());
  std::size_t excess = layers.size() - limit, dropped = 0;
  for (auto i : order)
    if (dropped < excess && layer_pixels(layers[i]) != UINT64_MAX) drop[i] = true, ++dropped;
  static std::atomic_uint reports{};
  if (reports.fetch_add(1, std::memory_order_relaxed) < 4)
    log::warn("xr", "The game submits {} layers and the host takes {}; the {} smallest are left out",
              layers.size(), limit, dropped);
  std::size_t out = 0;
  for (std::size_t i = 0; i < layers.size(); ++i)
    if (!drop[i]) layers[out++] = layers[i];
  layers.resize(out);
}
// OpenXR composites layers in submission order, whatever their depth. A host that turns quads into
// depth-sorted overlays (SteamVR) shows two quads on one plane dithered into each other: CitraVR's
// bottom screen on its panel. A later quad on an earlier quad's plane in the same space moves 1 mm
// toward its front face, past every quad it lies on, so depth agrees with the order.
void separate_coplanar_quads(std::vector<const XrCompositionLayerBaseHeader*>& layers,
                             LayerStorage& storage) {
  struct Placed { const XrCompositionLayerQuad* quad; float lift; };
  std::vector<Placed> placed;
  for (auto& layer : layers) {
    if (!layer || layer->type != XR_TYPE_COMPOSITION_LAYER_QUAD) continue;
    const auto* quad = reinterpret_cast<const XrCompositionLayerQuad*>(layer);
    const auto& q = quad->pose.orientation;
    // The quad's front normal (+Z turned by its orientation).
    const float nx = 2 * (q.x * q.z + q.w * q.y), ny = 2 * (q.y * q.z - q.w * q.x), nz = 1 - 2 * (q.x * q.x + q.y * q.y);
    float lift = -1;
    for (const auto& [other, other_lift] : placed) {
      if (other->space != quad->space) continue;
      if (other->eyeVisibility != XR_EYE_VISIBILITY_BOTH && quad->eyeVisibility != XR_EYE_VISIBILITY_BOTH &&
          other->eyeVisibility != quad->eyeVisibility)
        continue;
      const auto& o = other->pose.orientation;
      const float dot = q.x * o.x + q.y * o.y + q.z * o.z + q.w * o.w;
      if (std::abs(dot) < 0.99999f) continue;
      const auto& a = quad->pose.position;
      const auto& b = other->pose.position;
      // `other` already sits other_lift in front of its submitted plane.
      const float along = (a.x - b.x) * nx + (a.y - b.y) * ny + (a.z - b.z) * nz;
      if (std::abs(along) > 0.0005f) continue;
      lift = std::max(lift, other_lift + 0.001f - along);
    }
    if (lift <= 0) {
      placed.push_back({quad, 0});
      continue;
    }
    auto* moved = reinterpret_cast<XrCompositionLayerQuad*>(storage.copy(quad, sizeof(*quad)));
    moved->pose.position.x += nx * lift;
    moved->pose.position.y += ny * lift;
    moved->pose.position.z += nz * lift;
    layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(moved);
    placed.push_back({quad, lift});
    static std::atomic_flag reported = ATOMIC_FLAG_INIT;
    if (!reported.test_and_set(std::memory_order_relaxed))
      log::info("xr", "Quads on one plane: later ones move {:.1f} mm toward the viewer to keep their order", lift * 1000);
  }
}
// How each projection view reaches the host, logged when it changes (at most 8
// times): the guest chain and slice the game submitted, the host chain, slice and
// rect the host is given. A single-eye report then shows whether the second eye
// names the slice the copy filled (prepare_swapchains copies every slice).
void log_eye_routing(std::span<const XrCompositionLayerBaseHeader* const> host_layers) {
  static std::string previous;
  static unsigned reports = 0;
  if (reports >= 8) return;
  std::string line;
  for (auto* layer : host_layers) {
    if (!layer || layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
    const auto& projection = *reinterpret_cast<const XrCompositionLayerProjection*>(layer);
    const auto guest_for = [](XrSwapchain host) -> const Swapchain* {
      for (const auto& [handle, chain] : state().swapchains)
        if (host && presented_handle(chain) == host) return &chain;
      return nullptr;
    };
    // The guest API mutex protects this history just like the report limit.
    // Compare the fields printed below before formatting either eye.
    struct Route {
      std::uintptr_t host;
      std::uint32_t slice;
      std::int32_t x, y, width, height;
      bool guest, direct;
      std::uint32_t guest_width, guest_height, guest_arrays;
      std::int64_t guest_format;
      std::uint32_t host_width, host_height, host_arrays;
      bool operator==(const Route&) const = default;
    };
    static std::optional<std::array<Route, 2>> last;
    if (projection.views && projection.viewCount == 2) {
      std::array<Route, 2> routes;
      for (std::size_t i = 0; i < routes.size(); ++i) {
        const auto& sub = projection.views[i].subImage;
        const auto& rect = sub.imageRect;
        const auto* guest = guest_for(sub.swapchain);
        const XrSwapchainCreateInfo none{};
        const auto& from = guest ? guest->info : none;
        const auto& to = guest && !guest->present_direct ? guest->host_info : none;
        routes[i] = {reinterpret_cast<std::uintptr_t>(sub.swapchain), sub.imageArrayIndex, rect.offset.x, rect.offset.y,
                     rect.extent.width, rect.extent.height, guest != nullptr, guest && guest->present_direct,
                     from.width, from.height, from.arraySize, from.format, to.width, to.height, to.arraySize};
      }
      if (last && *last == routes) return;
      last = routes;
    } else {
      last.reset();
    }
    for (std::uint32_t i = 0; i < projection.viewCount && projection.views; ++i) {
      const auto& sub = projection.views[i].subImage;
      const auto* guest = guest_for(sub.swapchain);
      line += std::format("{}view {}: ", line.empty() ? "" : "; ", i);
      if (guest && guest->present_direct)
        line += std::format("guest {}x{} arrays={} format={} zero-copy -> host {:#x} slice {} rect {}x{}+{}+{}",
                            guest->info.width, guest->info.height, guest->info.arraySize, guest->info.format,
                            reinterpret_cast<std::uintptr_t>(sub.swapchain), sub.imageArrayIndex,
                            sub.imageRect.extent.width, sub.imageRect.extent.height, sub.imageRect.offset.x,
                            sub.imageRect.offset.y);
      else if (guest)
        line += std::format("guest {}x{} arrays={} format={} -> host {:#x} {}x{} arrays={} slice {} rect {}x{}+{}+{}",
                            guest->info.width, guest->info.height, guest->info.arraySize, guest->info.format,
                            reinterpret_cast<std::uintptr_t>(sub.swapchain), guest->host_info.width,
                            guest->host_info.height, guest->host_info.arraySize, sub.imageArrayIndex,
                            sub.imageRect.extent.width, sub.imageRect.extent.height, sub.imageRect.offset.x,
                            sub.imageRect.offset.y);
      else
        line += std::format("host {:#x} (not a guest chain) slice {} rect {}x{}+{}+{}",
                            reinterpret_cast<std::uintptr_t>(sub.swapchain), sub.imageArrayIndex,
                            sub.imageRect.extent.width, sub.imageRect.extent.height, sub.imageRect.offset.x,
                            sub.imageRect.offset.y);
    }
    break;  // the first projection layer carries the eyes
  }
  if (line.empty() || line == previous) return;
  previous = line;
  ++reports;
  log::info("xr", "Eye routing: {}", line);
}
// XrViewConfigurationProperties::fovMutable of the host's stereo views, asked
// once per host instance; a failed query counts as mutable (nothing changes).
bool host_fov_mutable() {
  static XrInstance asked = XR_NULL_HANDLE;
  static bool mutable_fov = true;
  const auto& h = host_xr();
  if (asked != h.instance) {
    asked = h.instance;
    XrViewConfigurationProperties properties{XR_TYPE_VIEW_CONFIGURATION_PROPERTIES};
    mutable_fov = XR_FAILED(::xrGetViewConfigurationProperties(h.instance, h.system,
                                                                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, &properties)) ||
                  properties.fovMutable;
  }
  return mutable_fov;
}
std::string fov_text(const XrFovf& f) {
  constexpr double degrees = 180.0 / std::numbers::pi;
  return std::format("{:.1f}/{:.1f}/{:.1f}/{:.1f}", f.angleLeft * degrees, f.angleRight * degrees,
                     f.angleUp * degrees, f.angleDown * degrees);
}
// A host whose stereo field of view is not mutable (fovMutable false: the Meta
// Horizon PC runtime) may compose every projection view with its own field of
// view whatever the game submits. A game that renders a wider one (Unity's
// Symmetric Projection) then shows each eye's image stretched over the host's
// field and shifted outward, so the eyes no longer converge. Such a view is
// given to the host as the crop of its image that covers the host's field of
// view, with that field of view, which every host shows the same way. Depth
// and motion subimages chained to the view get the same crop. Views whose
// field does not contain the host's, or that already match it, are unchanged.
// `vflip`: the layer asks XR_FB_composition_layer_image_layout's vertical flip.
const XrCompositionLayerProjection* fit_projection_fov(const XrCompositionLayerProjection& projection, bool vflip,
                                                       LayerStorage& storage) {
  const auto host = venture::xr::located_stereo_fov();
  if (!host || projection.viewCount != 2 || !projection.views) return &projection;
  const bool fov_mutable = host_fov_mutable();
  std::array<std::optional<FovCrop>, 2> crops;
  if (!fov_mutable) {
    for (std::uint32_t v = 0; v < 2; ++v)
      if (std::memcmp(&projection.views[v].fov, &(*host)[v], sizeof(XrFovf)) != 0)
        crops[v] = venture::xr::fov_crop(projection.views[v].fov, (*host)[v]);
  }
  // Only the fields of view form the diagnostic key. A moving head does
  // not change it. Retain the formatted comparison for sub-degree jitter.
  static unsigned reports = 0;
  static std::array<XrFovf, 4> last{};
  const std::array fovs{projection.views[0].fov, projection.views[1].fov, (*host)[0], (*host)[1]};
  if (reports < 8 && (!reports || std::memcmp(fovs.data(), last.data(), fovs.size() * sizeof(XrFovf)) != 0)) {
    last = fovs;
    static std::string previous;
    std::string key;
    for (std::uint32_t v = 0; v < 2; ++v)
      key += std::format("{}view {} fov {}, host fov {}", v ? "; " : "", v, fov_text(projection.views[v].fov),
                         fov_text((*host)[v]));
    const auto& p0 = projection.views[0].pose;
    const auto& p1 = projection.views[1].pose;
    const auto& q = p0.orientation;
    const float right[3]{1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z), 2 * (q.x * q.z - q.w * q.y)};
    const float d[3]{p1.position.x - p0.position.x, p1.position.y - p0.position.y, p1.position.z - p0.position.z};
    const auto line = std::format("{}; view 1 is {:.1f} mm from view 0, {:+.1f} mm along its right axis", key,
                                  1000 * std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]),
                                  1000 * (d[0] * right[0] + d[1] * right[1] + d[2] * right[2]));
    bool differs = false;
    for (std::uint32_t v = 0; v < 2; ++v) {
      const auto& a = projection.views[v].fov;
      const auto& b = (*host)[v];
      differs |= std::abs(a.angleLeft - b.angleLeft) > 1e-4f || std::abs(a.angleRight - b.angleRight) > 1e-4f ||
                 std::abs(a.angleUp - b.angleUp) > 1e-4f || std::abs(a.angleDown - b.angleDown) > 1e-4f;
    }
    if (key != previous) {
      previous = key;
      ++reports;
      log::info("xr", "Projection views: {}; host fovMutable={}{}", line, fov_mutable,
                !differs ? "; fields match"
                : fov_mutable ? "; the host applies the game's fields"
                : crops[0] && crops[1] ? "; the host keeps its own fields, so each view is presented through the crop that covers them"
                : "; the host keeps its own fields and a game field does not contain the host's, so the views are left as submitted");
    }
  }
  if (fov_mutable || (!crops[0] && !crops[1])) return &projection;
  // Copies of the projection, its views and their chains, with the crops applied.
  const auto up_low = [&](XrSwapchain chain) {
    const auto found = state().swapchains.find(chain);
    const bool gles = found != state().swapchains.end() && !found->second.textures.empty();
    return gles == vflip;
  };
  const auto crop_subimage = [&](XrSwapchainSubImage& sub, const FovCrop& crop) {
    if (sub.imageRect.extent.width > 0 && sub.imageRect.extent.height > 0)
      sub.imageRect = venture::xr::crop_view_rect(sub.imageRect, crop, up_low(sub.swapchain));
  };
  std::array<XrCompositionLayerProjectionView, 2> views{projection.views[0], projection.views[1]};
  for (std::uint32_t v = 0; v < 2; ++v) {
    if (!crops[v]) continue;
    // Copy the view's chain node by node; a node of unknown layout leaves the view as submitted.
    const XrBaseInStructure* head = nullptr;
    XrBaseInStructure* tail = nullptr;
    bool known = true;
    for (auto* node = static_cast<const XrBaseInStructure*>(views[v].next); node; node = node->next) {
      const auto* fields = PresentationLayers::fields(node->type);
      if (!fields || fields->size < sizeof(XrBaseInStructure)) { known = false; break; }
      auto* copy = storage.copy(node, fields->size);
      for (const auto offset : fields->subimages) {
        XrSwapchainSubImage sub;
        std::memcpy(&sub, copy + offset, sizeof(sub));
        crop_subimage(sub, *crops[v]);
        std::memcpy(copy + offset, &sub, sizeof(sub));
      }
      auto* base = reinterpret_cast<XrBaseInStructure*>(copy);
      base->next = nullptr;
      (tail ? tail->next : head) = base;
      tail = base;
    }
    if (!known) continue;
    views[v].next = head;
    crop_subimage(views[v].subImage, *crops[v]);
    views[v].fov = (*host)[v];
  }
  auto* fitted = reinterpret_cast<XrCompositionLayerProjection*>(storage.copy(&projection, sizeof(projection)));
  fitted->views = reinterpret_cast<const XrCompositionLayerProjectionView*>(storage.copy(views.data(), sizeof(views)));
  return fitted;
}
}  // namespace

XrResult xrEndFrame(XrSession handle, const XrFrameEndInfo *info) {
  xr_call_trace::Call trace("guest.xrEndFrame");
  return trace.finish([&]() -> XrResult {
  // The guest's whole call; the host runtime's share is the xr_end_frame record inside it.
  vulkan::ScopedHostWait timing("guest_end_frame");
  const auto entered_ns = monotonic_ns();
  std::unique_lock lock(state().mutex);
  std::unique_lock sl(session().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (XR_FAILED(validate_struct(info, XR_TYPE_FRAME_END_INFO)) ||
      (info->layerCount && !info->layers))
    return XR_ERROR_VALIDATION_FAILURE;
  if (state().reconnect.phase == ResumePhase::waiting) return XR_ERROR_SESSION_NOT_RUNNING;
  if (!state().retired_spaces.empty()) destroy_retired_spaces(info);
  {
    auto& probe = space_probe();
    if (recenter_frames.load(std::memory_order_relaxed) >= 0) {
      const auto left = recenter_frames.fetch_sub(1, std::memory_order_relaxed);
      if (left == 359 || left == 288 || left == 144 || left == 0)
        probe_spaces(host_session(handle), info->displayTime, "after-recenter");
    } else if (probe.frames++ % 3600 == 0) {
      probe_spaces(host_session(handle), info->displayTime, "periodic");
    }
  }
  trace.display(info->displayTime);
  trace.layers(info->layerCount);
  // A changed layer arrangement is logged once, with the host layers it became.
  struct LayoutReport {
    std::optional<std::string> line;
    std::string host = "the frame failed";
    ~LayoutReport() { if (line) log::info("xr-layers", "{} -> host: {}", *line, host); }
  } layout_report;
  {
    static LayerLayouts layouts;
    const LayerLayoutQueries queries{
        [](XrSwapchain chain) -> std::optional<XrExtent2Di> {
          const auto found = state().swapchains.find(chain);
          if (found == state().swapchains.end()) return std::nullopt;
          return XrExtent2Di{std::int32_t(found->second.info.width), std::int32_t(found->second.info.height)};
        },
        [](const char* extension) { return enabled(extension); }};
    layout_report.line = layouts.change(*info, queries);
  }
  // Native composition must follow accepted work on the guest queue. Pump
  // issuance before taking a physical queue lock so other producers can enter.
  if (!state().gles && [] {
        vulkan::ScopedHostWait timing("guest_end_flush");
        return vulkan::flush_queue_submissions(state().graphics.device, state().graphics.queueFamilyIndex,
                                               state().guest_graphics_queue_index);
      }() != VK_SUCCESS)
    return XR_ERROR_RUNTIME_FAILURE;
  if (venture::environment::getenv("VENTURE_TRACE_XR") ||
      venture::environment::getenv("VENTURE_TRACE_XR_FRAMES")) {
    static unsigned traced_ends{};
    if (traced_ends++ < 64) {
      log::info("xr-frame", "end_frame layers={} display_time={}", info->layerCount, info->displayTime);
      for (std::uint32_t i = 0; i < info->layerCount; ++i)
        log::info("xr-frame", "layer index={} type={} flags={:#x}", i, info->layers[i] ? int(info->layers[i]->type) : -1,
                  info->layers[i] ? info->layers[i]->layerFlags : 0);
    }
  }
  std::vector<const XrCompositionLayerBaseHeader*> layers;
  auto surface_result = [] { vulkan::ScopedHostWait timing("guest_end_surfaces"); return present_android_surfaces(); }();
  if (XR_FAILED(surface_result)) return surface_result;
  PassthroughFrame passthrough;
  bool handled = false;
  auto passthrough_result = prepare_passthrough_frame(handle, *info, passthrough, handled);
  if (XR_FAILED(passthrough_result)) return passthrough_result;
  if (handled) {
    // Keep this stereo cohort synchronous: a queued host End must not outlive
    // the source permission observed for these two independent images.
    if (passthrough.permission && !passthrough_permission_current(passthrough.permission)) {
      const auto result = make_passthrough_frame_opaque(handle, passthrough);
      if (XR_FAILED(result)) return result;
    }
    layout_report.host = "the external passthrough source's frame";
    lock.unlock();
    const auto result = session().end(&passthrough.info);
    if (XR_FAILED(result) || result == XR_SESSION_LOSS_PENDING) {
      sl.unlock();
      lock.lock();
      if (result == XR_SESSION_LOSS_PENDING || result == XR_ERROR_SESSION_LOST || result == XR_ERROR_INSTANCE_LOST)
        suspend_passthrough_source();
      else withdraw_passthrough_source();
    }
    return result;
  }
  std::vector<XrCompositionLayerEquirectKHR> spheres;
  SphereLayers drawn_spheres;
  std::vector<InputChain> chains;
  LayerStorage storage;
  PresentationLayers rects(storage);
  // The largest view rect of each projection color chain (prepare_swapchains).
  std::map<XrSwapchain, VkExtent2D> eye_rects;
  layers.reserve(info->layerCount);
  spheres.reserve(info->layerCount);
  chains.reserve(info->layerCount);
  std::uint32_t i = passthrough.first_layer;
  // Guest passthrough layers in their backend's form, and the lowest
  // remaining layer's swapchains when it carries a reconstruction opacity.
  PassthroughLayerStorage passthrough_storage;
  UnderlayAlpha underlay{.opacity = passthrough.underlay_opacity, .key = passthrough.key};
  bool underlay_pending = passthrough.underlay_opacity < 1 || passthrough.key;
  // SteamVR's OpenVR compositor treats quads as overlays on a scene and
  // can ignore colour scale on a projection even when the extension is
  // exposed. Bake transforms into the pixels once on that path.
  const bool steamvr = host_xr().runtime_name.starts_with("SteamVR");
  const bool local_color = steamvr ||
      !host_xr().enabled_extensions.contains("XR_KHR_composition_layer_color_scale_bias");
  // Takes one host layer: copies its chain, validates it and maps its swapchains.
  auto append = [&](const XrCompositionLayerBaseHeader* layer, bool converted) -> XrResult {
    const bool passthrough_layer = layer && layer->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB;
    if (passthrough_layer) {
      const auto result = validate_passthrough_layer(handle, layer);
      if (XR_FAILED(result)) return result;
    }
    if (layer && layer->next) {
      chains.emplace_back();
      auto result = chains.back().copy(layer, false);
      if (XR_FAILED(result)) return result;
      layer = static_cast<const XrCompositionLayerBaseHeader*>(chains.back().head());
    }
    bool space_ok = passthrough_layer || (layer && valid_handle(layer->space, "XrSpace"));
    if (!space_ok && layer && std::ranges::contains(state().retired_spaces, layer->space)) {
      space_ok = true;
      static std::atomic_flag reported = ATOMIC_FLAG_INIT;
      if (!reported.test_and_set(std::memory_order_relaxed))
        log::info("xr", "The game submitted a frame on a space it had just destroyed (a recenter); the frame is kept");
    }
    if (!layer || !space_ok ||
        XR_FAILED(converted ? validate_chain(layer->next) : validate_chain(layer))) {
      static unsigned reports = 0;
      if (reports++ < 8)
        log::warn("xr", "xrEndFrame rejected layer {}: type={} space_valid={}", i,
                  layer ? int(layer->type) : -1, layer && valid_handle(layer->space, "XrSpace"));
      return XR_ERROR_VALIDATION_FAILURE;
    }
    if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
      auto p = reinterpret_cast<const XrCompositionLayerProjection *>(layer);
      if (!p->views || p->viewCount != 2) {
        log::warn("xr", "xrEndFrame invalid projection view count {}", p->viewCount);
        return XR_ERROR_VALIDATION_FAILURE;
      }
      for (std::uint32_t j = 0; j < p->viewCount; ++j)
        if (p->views[j].type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW ||
            XR_FAILED(validate_chain(p->views[j].next, true, XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, true)) ||
            !valid_handle(p->views[j].subImage.swapchain, "XrSwapchain")) {
          static unsigned reports = 0;
          if (reports++ < 8)
            log::warn("xr", "xrEndFrame rejected projection view {}: type={} swapchain_valid={}", j,
                      int(p->views[j].type), valid_handle(p->views[j].subImage.swapchain, "XrSwapchain"));
          return XR_ERROR_VALIDATION_FAILURE;
        }
      bool vflip = false;
      if (enabled("XR_FB_composition_layer_image_layout"))
        for (auto* node = static_cast<const XrBaseInStructure*>(p->next); node; node = node->next)
          if (node->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB &&
              (reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(node)->flags &
               XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB))
            vflip = true;
      p = fit_projection_fov(*p, vflip, storage);
      layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(p);
      for (std::uint32_t j = 0; j < p->viewCount; ++j) {
        const auto& rect = p->views[j].subImage.imageRect;
        if (rect.extent.width <= 0 || rect.extent.height <= 0) continue;
        auto& eye = eye_rects[p->views[j].subImage.swapchain];
        eye.width = std::max(eye.width, std::uint32_t(rect.extent.width));
        eye.height = std::max(eye.height, std::uint32_t(rect.extent.height));
      }
    }
    // InputChain has removed disabled nodes and checked for cycles. Only
    // pay for local composition during an actual fade or colour adjustment.
    if (layer->next && local_color && !underlay_pending && !passthrough.force_opaque) {
      for (auto* n = static_cast<const XrBaseInStructure*>(layer->next); n; n = n->next) {
        if (n->type != XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR) continue;
        const auto& color = *reinterpret_cast<const XrCompositionLayerColorScaleBiasKHR*>(n);
        const auto& s = color.colorScale;
        const auto& b = color.colorBias;
        if (s.r == 1 && s.g == 1 && s.b == 1 && s.a == 1 &&
            b.r == 0 && b.g == 0 && b.b == 0 && b.a == 0) break;
        if (!SphereLayers::drawable(layer)) break;
        if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION)
          return drawn_spheres.add_projection(*reinterpret_cast<const XrCompositionLayerProjection*>(layer), layers);
        return drawn_spheres.add(layer, layers);
      }
    }
    const auto* mapped = static_cast<const XrCompositionLayerBaseHeader*>(rects.layer(layer));
    // A layer may need both a flag change and a host-space substitution.
    XrCompositionLayerBaseHeader* edited = nullptr;
    const auto writable = [&] {
      if (!edited) {
        if (const auto* fields = PresentationLayers::fields(mapped->type)) {
          edited = reinterpret_cast<XrCompositionLayerBaseHeader*>(storage.copy(mapped, fields->size));
          mapped = edited;
        }
      }
      return edited;
    };
    if (std::exchange(underlay_pending, false) && (mapped->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT)) {
      // The first layer over the world: its host copy carries the opacity in its
      // alpha (A' = 1 - P(1 - A)). Straight colour is premultiplied by A there,
      // so the host must not multiply it again.
      underlay.swapchains.insert(rects.submitted.begin(), rects.submitted.end());
      // A color key copy is opaque: the host must not blend it with anything.
      if (underlay.key || (mapped->layerFlags & XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT)) {
        if (auto* copy = writable()) {
          underlay.premultiply = copy->layerFlags & XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
          copy->layerFlags &= ~XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
          if (underlay.key) copy->layerFlags &= ~XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        }
      }
    }
    // A layer in a hand's action space goes to the host space that hand's pose is at now.
    if (const auto host_space = controls::located_space(mapped->space); host_space != mapped->space)
      if (auto* copy = writable()) copy->space = host_space;
    layers.push_back(mapped);
    return XR_SUCCESS;
  };
  // Underlays (sphere_layers.h): the layers from here up to the first
  // projection layer that blends by source alpha, all quads or sphere types,
  // are drawn with that projection into one projection layer. Not with a
  // color key or reconstruction opacity, which the host copy of the lowest
  // layer carries.
  // Loading screens can consist solely of panels and backdrops. Give
  // SteamVR a scene for such frames, preserving their submission order.
  std::uint32_t drawable_end = i;
  std::uint32_t underlay_top = info->layerCount;
  if (!underlay_pending)
    for (std::uint32_t j = i; j < info->layerCount; ++j) {
      const auto* layer = info->layers[j];
      if (!layer || !valid_handle(layer->space, "XrSpace") || !SphereLayers::drawable(layer)) break;
      if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
        if (j > i && (layer->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT) &&
            XR_SUCCEEDED(validate_chain(layer->next, false, layer->type, true))) underlay_top = j;
        break;
      }
      // Drawn here, so only the guest's enabled extensions count (the host's need not).
      if (XR_FAILED(validate_chain(layer->next, false, layer->type, true))) break;
      drawable_end = j + 1;
    }
  if (steamvr && !passthrough.first_layer && !passthrough.force_opaque && drawable_end == info->layerCount)
    for (; i < drawable_end; ++i)
      if (auto result = drawn_spheres.add(info->layers[i], layers); XR_FAILED(result)) return result;
  for (; i <= underlay_top && underlay_top < info->layerCount; ++i) {
    const auto* layer = info->layers[i];
    const auto result = i < underlay_top ? drawn_spheres.add(layer, layers)
        : drawn_spheres.add_projection(*reinterpret_cast<const XrCompositionLayerProjection*>(layer), layers);
    if (XR_FAILED(result)) return result;
  }
  for (; i < info->layerCount; ++i) {
    auto layer = info->layers[i];
    // Each backend gives a guest passthrough layer its form at this place:
    // forwarded, a host layer, guest-form layers (camera planes), or nothing
    // (paused, or shown through the blend mode); the other layers stay on
    // ordinary presentation.
    if (layer && layer->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB) {
      if (auto result = validate_passthrough_layer(handle, layer); XR_FAILED(result)) return result;
      PassthroughLayerForm form;
      if (auto result = passthrough_layer_form(handle, layer, passthrough_storage, form); XR_FAILED(result)) return result;
      if (form.forward) {
        if (auto result = append(form.forward, false); XR_FAILED(result)) return result;
      } else if (form.host) {
        layers.push_back(form.host);
      }
      for (const auto* plane : form.guest)
        if (auto result = append(plane, false); XR_FAILED(result)) return result;
      continue;
    }
    if (layer && layer->type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR &&
        degenerate_equirect2(*reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer)))
      continue;
    bool converted = false;
    if (layer && valid_handle(layer->space, "XrSpace")) {
      const StructureInfo* metadata = nullptr;
      for (const auto& candidate : structure_metadata())
        if (candidate.type == layer->type) { metadata = &candidate; break; }
      if (metadata && *metadata->extension &&
          !host_xr().enabled_extensions.contains(metadata->extension)) {
        if (layer->type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR &&
            host_xr().enabled_extensions.contains("XR_KHR_composition_layer_equirect")) {
          const auto& source = *reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer);
          constexpr float pi = std::numbers::pi_v<float>;
          // Full-sphere Equirect2 has exactly the original extension's unit
          // scale/zero bias mapping. Cropped spheres need clipping/composition.
          if (std::abs(source.centralHorizontalAngle - 2*pi) < 1e-5f &&
              std::abs(source.upperVerticalAngle - pi/2) < 1e-5f &&
              std::abs(source.lowerVerticalAngle + pi/2) < 1e-5f) {
            spheres.push_back({XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR, source.next,
                source.layerFlags, source.space, source.eyeVisibility, source.subImage,
                source.pose, source.radius, {1, 1}, {0, 0}});
            layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&spheres.back());
            converted = true;
          }
        }
        // Cylinders (SteamVR has none), cubes and equirects the host cannot
        // take are drawn into a projection layer at their true geometry.
        if (!converted && sphere_layer_type(layer->type)) {
          if (auto result = validate_chain(layer->next, false, layer->type, true); XR_FAILED(result)) return result;
          if (auto result = drawn_spheres.add(layer, layers); XR_FAILED(result)) return result;
          continue;
        }
        if (!converted) {
          static std::set<XrStructureType> reported;
          if (reported.insert(layer->type).second)
            log::warn("xr", "Host lacks {}; omitting layer type {} while preserving supported layers",
                      metadata->extension, int(layer->type));
          continue;
        }
      }
    }
    if (auto result = append(layer, converted); XR_FAILED(result)) return result;
  }
  fit_layer_limit(host_session(handle), layers);
  separate_coplanar_quads(layers, storage);
  for (auto chain : rects.submitted) {
    auto& r = state().swapchains.at(chain);
    r.ever_submitted = true;
    // Blits, which reverse rows, take single-sample images only.
    r.flip_rows = r.flip_for_layer(rects.flipped.contains(chain)) && r.info.sampleCount == 1;
  }
  // Foveation describes what the game rendered. A host crop changes the
  // rect and a locally composited projection is still a viewless placeholder.
  foveate_eye_views({info->layers, info->layerCount}, info->displayTime);
  if (venture::environment::getenv("VENTURE_XR_SWAPCHAIN_STATS")) {
    const auto ever = std::count_if(state().swapchains.begin(), state().swapchains.end(),
        [](const auto& entry) { return entry.second.ever_submitted; });
    static std::array<std::size_t, 3> previous{};
    const std::array<std::size_t, 3> counts{state().swapchains.size(), rects.submitted.size(), std::size_t(ever)};
    if (counts != previous) {
      log::info("xr-budget", "guest_live={} submitted_this_frame={} live_ever_submitted={}", counts[0], counts[1], counts[2]);
      previous = counts;
    }
  }
  // The desktop mirror shows the first projection layer's chosen eye.
  // A drawn run's placeholder has no views yet: the run gives the mirror its
  // eye once drawn (SphereLayers::present).
  std::optional<MirrorEye> mirror;
  const bool mirroring = venture::xr::mirror_ready();
  if (mirroring) mirror = mirror_eye(layers, venture::xr::mirror_eye());
  const auto prepared = [&] {
    vulkan::ScopedHostWait timing("guest_end_prepare");
    return prepare_swapchains(rects.submitted, passthrough.force_opaque,
                              underlay.swapchains.empty() ? nullptr : &underlay, mirror ? &*mirror : nullptr,
                              &eye_rects);
  }();
  if (prepared != XR_SUCCESS && prepared != XR_SESSION_LOSS_PENDING) return prepared;
  const auto drawn = drawn_spheres.present(host_session(handle), info->displayTime, layers,
      mirroring && !mirror ? std::optional<std::uint32_t>(venture::xr::mirror_eye()) : std::nullopt);
  if (XR_FAILED(drawn)) return drawn;
  PresentationLayers mapped(storage, true);
  for (auto& layer : layers)
    layer = static_cast<const XrCompositionLayerBaseHeader*>(mapped.chain(layer));
  log_eye_routing(layers);
  if (layout_report.line) layout_report.host = layer_type_list(layers);
  // Zero-copy images this frame presents go back to the host before it gets the frame.
  if (const auto released = release_direct_images(rects.submitted); XR_FAILED(released)) return released;
  auto host_info = *info;
  host_info.layerCount = static_cast<std::uint32_t>(layers.size());
  host_info.layers = layers.data();
  if (passthrough.blend_mode != XR_ENVIRONMENT_BLEND_MODE_OPAQUE) host_info.environmentBlendMode = passthrough.blend_mode;
  // The host submission can block for the compositor. Session::end needs only
  // the session mutex and the host queue lock; holding the state lock across it
  // stalled other threads' OpenXR calls (Batman main thread: 5% of samples in
  // xrConvertTimespecTimeToTimeKHR waiting for it).
  std::shared_ptr<OwnedFrameEnd> owned;
  if (session().async_end_ready()) {
    owned = std::make_shared<OwnedFrameEnd>();
    if (!owned->copy(host_info)) owned.reset();
  }
  auto& adaptive = state().adaptive_resolution;
  if (adaptive.tracking()) {
    const auto previous = adaptive.percent();
    const auto& timing = session().display_timing;
    const auto known = timing.source == DisplayTiming::Source::host || timing.source == DisplayTiming::Source::predicted;
    // Respect a slower user cap. The fallback display rate before the
    // runtime reports its actual timing is not a GPU budget.
    const auto period = known ? std::max(session().cap.period_ns, timing.period.load()) : 0;
    const auto sample = gpu_frames::completed_sample();
    static const auto tuning = DynamicResolution::parse(environment::getenv("VENTURE_XR_ADAPTIVE_MINIMUM"),
                                                       environment::getenv("VENTURE_XR_ADAPTIVE_RESPONSE"));
    adaptive.observe(*info, period, sample, tuning);
    if (adaptive.percent() != previous)
      log::info("xr", "Recommended eye viewport {}% (GPU {:.2f} ms, budget {:.2f} ms)",
                adaptive.percent(), sample.gpu_ns / 1e6, period / 1e6);
  }
  lock.unlock();
  session_timeline::end_prep(monotonic_ns() - entered_ns);
  const auto result = owned ? session().end(&owned->info, owned) : session().end(&host_info);
  return result == XR_SUCCESS ? prepared : result;

  }());
}
XrResult xrSetAndroidApplicationThreadKHR(XrSession handle, std::int32_t type, std::uint32_t tid) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_KHR_android_thread_settings"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (type < 1 || type > 4 || !tid)
    return XR_ERROR_VALIDATION_FAILURE;
  // Android runtimes raise the application and renderer main threads (types 1
  // and 3) above ordinary work. Apply the setpriority mapping for nice -10, the
  // highest ordinary host priority; worker hints keep their current priority.
  // The hint stays advisory: an unknown or exited thread is not an error.
  if ((type == 1 || type == 3) && platform::thread_hints_enabled()) {
    const int result = platform::set_thread_priority(static_cast<std::int32_t>(tid), -10);
    log::info("openxr", "android thread type={} tid={} priority result={}", type, tid, result);
  }
  return XR_SUCCESS;
}
} // namespace venture::hle::openxr::guest
